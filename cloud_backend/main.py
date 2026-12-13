"""REST API analitik EV + (opsional) static dashboard. Worker MQTT berjalan sebagai background task."""
import asyncio
import csv
import io
import logging
import os
from contextlib import asynccontextmanager
from datetime import datetime, timezone
from typing import Optional

import asyncpg
from fastapi import FastAPI, HTTPException
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import StreamingResponse
from fastapi.staticfiles import StaticFiles

import config
from worker import run_worker

logging.basicConfig(level=logging.INFO)

NUM_COLS = ["volt", "cur", "power", "speed", "rpm", "ctrl_temp", "mot_temp",
            "bms_volt", "bms_cur", "bms_soc", "bms_rem_ah", "bms_bal_cur",
            "bms_t_mosfet", "bms_t1", "bms_t2",
            "cell_min_mv", "cell_max_mv", "cell_delta_mv", "ds_temp",
            "gps_spd", "gps_lat", "gps_lon", "gps_alt", "gps_sats",
            "roll", "pitch", "yaw", "acc_x", "acc_y", "acc_z", "gyro_x", "gyro_y", "gyro_z", "imu_temp"]
CSV_COLS = ["ts", "trip_id", "volt", "cur", "power", "speed", "rpm", "ctrl_temp", "mot_temp",
            "gear", "is_reverse", "is_parking", "bms_volt", "bms_cur", "bms_soc", "bms_rem_ah", "bms_bal_cur",
            "bms_chg_on", "bms_dsg_on", "bms_bal_on", "bms_t_mosfet",
            "bms_t1", "bms_t2", "cell_min_mv", "cell_max_mv", "cell_delta_mv", "ds_temp",
            "gps_spd", "gps_lat", "gps_lon", "gps_alt", "gps_sats",
            "roll", "pitch", "yaw", "acc_x", "acc_y", "acc_z", "gyro_x", "gyro_y", "gyro_z", "imu_temp"]
CELL_COLS = [f"c{i}" for i in range(1, 25)]


@asynccontextmanager
async def lifespan(app: FastAPI):
    pool_kwargs = {"min_size": 1, "max_size": 8, "statement_cache_size": 0}
    if config.DB_SSL:
        pool_kwargs["ssl"] = "require"
    app.state.pool = await asyncpg.create_pool(config.DATABASE_URL, **pool_kwargs)
    task = asyncio.create_task(run_worker(app.state.pool))
    yield
    task.cancel()
    await app.state.pool.close()


app = FastAPI(title="EV Telemetry API", lifespan=lifespan)
app.add_middleware(CORSMiddleware, allow_origins=config.CORS_ORIGINS, allow_methods=["GET"], allow_headers=["*"])


def _utc(dt: datetime) -> datetime:
    return dt if dt.tzinfo else dt.replace(tzinfo=timezone.utc)


async def resolve_range(conn, start, end, trip_id):
    if trip_id is not None:
        r = await conn.fetchrow("SELECT started_at, COALESCE(ended_at, now()) AS e FROM trips WHERE id=$1", trip_id)
        if not r:
            raise HTTPException(404, "Trip tidak ditemukan")
        return r["started_at"], r["e"]
    if not (start and end):
        raise HTTPException(422, "Isi start & end, atau trip_id")
    return _utc(start), _utc(end)


# ------------------------------------------------------------------ trips
TRIP_SQL = """
WITH s AS (
  SELECT trip_id, ts, power, speed, cell_delta_mv,
         LEAST(COALESCE(EXTRACT(EPOCH FROM ts - LAG(ts) OVER (PARTITION BY trip_id ORDER BY ts)), 0), 5) AS dt
  FROM telemetry_logs
  WHERE trip_id IS NOT NULL AND ($1::int IS NULL OR trip_id = $1)
)
SELECT t.id AS trip_id, t.started_at,
       COALESCE(t.ended_at, MAX(s.ts), t.started_at) AS ended_at,
       COALESCE(SUM(s.speed * s.dt) / 3600.0, 0)                  AS distance_km,
       COALESCE(SUM(GREATEST(s.power, 0) * s.dt) / 3600.0, 0)     AS energy_wh,
       COALESCE(SUM(GREATEST(-s.power, 0) * s.dt) / 3600.0, 0)    AS regen_wh,
       MAX(s.cell_delta_mv)                                       AS max_cell_delta_mv
FROM trips t LEFT JOIN s ON s.trip_id = t.id
WHERE ($1::int IS NULL OR t.id = $1)
GROUP BY t.id
ORDER BY t.started_at DESC
LIMIT 200
"""


def _trip_row(r):
    km, wh, regen = float(r["distance_km"]), float(r["energy_wh"]), float(r["regen_wh"])
    return {
        "trip_id": r["trip_id"],
        "started_at": r["started_at"],
        "ended_at": r["ended_at"],
        "duration_s": (r["ended_at"] - r["started_at"]).total_seconds(),
        "distance_km": round(km, 3),
        "energy_wh": round(wh, 1),                       # konsumsi bruto (daya > 0)
        "regen_wh": round(regen, 1),                     # energi regeneratif (daya < 0)
        "wh_per_km": round((wh - regen) / km, 2) if km > 0.05 else None,   # efisiensi netto
        "max_cell_delta_mv": r["max_cell_delta_mv"],
    }


@app.get("/api/trips")
async def trips():
    async with app.state.pool.acquire() as conn:
        rows = await conn.fetch(TRIP_SQL, None)
    return [_trip_row(r) for r in rows]


# ------------------------------------------------------------------ history
@app.get("/api/telemetry/history")
async def history(start: Optional[datetime] = None, end: Optional[datetime] = None,
                  trip_id: Optional[int] = None, bucket_s: int = 0):
    async with app.state.pool.acquire() as conn:
        t0, t1 = await resolve_range(conn, start, end, trip_id)
        span = (t1 - t0).total_seconds()
        bucket = bucket_s if bucket_s > 0 else max(1, int(span / 2000))   # sekitar 2000 titik maksimum
        if bucket <= 1:
            cols = ", ".join(NUM_COLS + ["gear", "is_reverse", "is_parking"])
            rows = await conn.fetch(
                f"SELECT ts, {cols} FROM telemetry_logs WHERE ts BETWEEN $1 AND $2 ORDER BY ts", t0, t1)
        else:
            avgs = ", ".join(f"avg({c}) AS {c}" for c in NUM_COLS)
            rows = await conn.fetch(
                f"""SELECT date_bin(make_interval(secs => $3), ts, TIMESTAMPTZ '2020-01-01 00:00:00+00') AS ts, {avgs},
                           max(gear) AS gear, bool_or(is_reverse) AS is_reverse, bool_or(is_parking) AS is_parking
                    FROM telemetry_logs WHERE ts BETWEEN $1 AND $2 GROUP BY 1 ORDER BY 1""",
                t0, t1, float(bucket))
    return {"start": t0, "end": t1, "bucket_s": bucket, "count": len(rows), "rows": [dict(r) for r in rows]}


# ------------------------------------------------------------------ analytics
@app.get("/api/analytics/summary")
async def summary(trip_id: Optional[int] = None):
    async with app.state.pool.acquire() as conn:
        trip = None
        if trip_id is not None:
            rows = await conn.fetch(TRIP_SQL, trip_id)
            if not rows:
                raise HTTPException(404, "Trip tidak ditemukan")
            trip = _trip_row(rows[0])

        t = await conn.fetchrow(
            """SELECT corr(ds_temp, mot_temp) AS corr_motor, corr(ds_temp, ctrl_temp) AS corr_controller,
                      corr(ds_temp, bms_t_mosfet) AS corr_bms_mosfet, corr(ds_temp, (bms_t1 + bms_t2) / 2) AS corr_bms_cell,
                      avg(ds_temp) AS avg_ext, avg(mot_temp) AS avg_motor, max(mot_temp) AS max_motor,
                      avg(ctrl_temp) AS avg_controller, max(ctrl_temp) AS max_controller,
                      avg(bms_t_mosfet) AS avg_bms_mosfet, max(bms_t_mosfet) AS max_bms_mosfet
               FROM telemetry_logs WHERE ($1::int IS NULL OR trip_id = $1)""", trip_id)

        im = await conn.fetchrow(
            """SELECT avg(cell_delta_mv) AS avg_delta, max(cell_delta_mv) AS max_delta,
                      count(cell_delta_mv) AS n, count(*) FILTER (WHERE cell_delta_mv > $2) AS n_over
               FROM telemetry_logs WHERE ($1::int IS NULL OR trip_id = $1)""",
            trip_id, config.CELL_DELTA_WARN_MV)

        avgs = await conn.fetchrow(
            "SELECT " + ", ".join(f"avg({c}) AS {c}" for c in CELL_COLS)
            + " FROM cell_voltage_logs WHERE ($1::int IS NULL OR trip_id = $1)", trip_id)

    def r(x, n=2):
        return None if x is None else round(float(x), n)

    cell_avg = {c: float(avgs[c]) for c in CELL_COLS if avgs[c] is not None}
    weakest = min(cell_avg, key=cell_avg.get) if cell_avg else None
    strongest = max(cell_avg, key=cell_avg.get) if cell_avg else None
    max_delta = im["max_delta"]
    status = ("no_data" if max_delta is None
              else "critical" if max_delta >= config.CELL_DELTA_CRIT_MV
              else "warning" if max_delta >= config.CELL_DELTA_WARN_MV else "ok")

    return {
        "trip": trip,
        "efficiency": {"wh_per_km": trip["wh_per_km"] if trip else None},
        "temperature": {
            "correlation_ext_vs": {k: r(t[k]) for k in ("corr_motor", "corr_controller", "corr_bms_mosfet", "corr_bms_cell")},
            "avg_c": {"external": r(t["avg_ext"], 1), "motor": r(t["avg_motor"], 1),
                      "controller": r(t["avg_controller"], 1), "bms_mosfet": r(t["avg_bms_mosfet"], 1)},
            "max_c": {"motor": r(t["max_motor"], 1), "controller": r(t["max_controller"], 1),
                      "bms_mosfet": r(t["max_bms_mosfet"], 1)},
        },
        "cell_imbalance": {
            "status": status,
            "avg_delta_mv": r(im["avg_delta"], 1),
            "max_delta_mv": max_delta,
            "pct_samples_over_warn": r(100.0 * im["n_over"] / im["n"], 1) if im["n"] else None,
            "weakest_cell": weakest and int(weakest[1:]),
            "strongest_cell": strongest and int(strongest[1:]),
            "warn_mv": config.CELL_DELTA_WARN_MV, "crit_mv": config.CELL_DELTA_CRIT_MV,
        },
    }


# ------------------------------------------------------------------ CSV export
@app.get("/api/export/csv")
async def export_csv(start: Optional[datetime] = None, end: Optional[datetime] = None,
                     trip_id: Optional[int] = None):
    async with app.state.pool.acquire() as conn:
        t0, t1 = await resolve_range(conn, start, end, trip_id)

    sql = f"SELECT {', '.join(CSV_COLS)} FROM telemetry_logs WHERE ts BETWEEN $1 AND $2 ORDER BY ts"

    async def gen():
        buf = io.StringIO()
        w = csv.writer(buf)
        w.writerow(CSV_COLS)
        yield buf.getvalue()
        async with app.state.pool.acquire() as conn:
            async with conn.transaction():
                async for rec in conn.cursor(sql, t0, t1):
                    buf.seek(0); buf.truncate()
                    w.writerow([v.isoformat() if isinstance(v, datetime) else ("" if v is None else v) for v in rec.values()])
                    yield buf.getvalue()

    name = f"telemetry_{t0:%Y%m%d_%H%M%S}_{t1:%Y%m%d_%H%M%S}.csv"
    return StreamingResponse(gen(), media_type="text/csv",
                             headers={"Content-Disposition": f'attachment; filename="{name}"'})


@app.get("/api/health")
async def health():
    return {"status": "ok"}


# Dashboard statis (Docker mount di ./web, atau langsung ../web_dashboard saat run lokal)
for _web_dir in ("web", os.path.join(os.path.dirname(__file__), "..", "web_dashboard")):
    if os.path.isdir(_web_dir):
        app.mount("/", StaticFiles(directory=_web_dir, html=True), name="web")
        break
