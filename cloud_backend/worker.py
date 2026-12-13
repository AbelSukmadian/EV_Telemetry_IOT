"""MQTT -> TimescaleDB ingestion worker + trip segmentation."""
import asyncio
import json
import logging
import ssl
from datetime import datetime, timezone

import aiomqtt

import config

log = logging.getLogger("worker")

TEL_SQL = """
INSERT INTO telemetry_logs
 (ts, trip_id, volt, cur, power, speed, rpm, ctrl_temp, mot_temp, gear, is_reverse, is_parking,
  bms_volt, bms_cur, bms_soc, bms_rem_ah, bms_bal_cur, bms_chg_on, bms_dsg_on, bms_bal_on,
  bms_t_mosfet, bms_t1, bms_t2, cell_min_mv, cell_max_mv, cell_delta_mv,
  ds_temp, gps_spd, gps_lat, gps_lon, gps_alt, gps_sats,
  roll, pitch, yaw, acc_x, acc_y, acc_z, gyro_x, gyro_y, gyro_z, imu_temp)
VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13,$14,$15,$16,$17,$18,$19,$20,$21,$22,$23,$24,$25,$26,$27,$28,$29,$30,$31,$32,$33,$34,$35,$36,$37,$38,$39,$40,$41,$42)
"""

CELL_COLS = ", ".join(f"c{i}" for i in range(1, 25))
CELL_SQL = (
    f"INSERT INTO cell_voltage_logs (ts, trip_id, {CELL_COLS}) VALUES ("
    + ",".join(f"${i}" for i in range(1, 27))
    + ")"
)


class TripTracker:
    """Trip dimulai saat kendaraan aktif, berakhir setelah idle > TRIP_IDLE_TIMEOUT_S atau ESP32 offline."""

    def __init__(self, pool):
        self.pool = pool
        self.trip_id = None
        self.last_active = None

    async def close_dangling(self):
        await self.pool.execute(
            """UPDATE trips SET ended_at = COALESCE(
                   (SELECT max(ts) FROM telemetry_logs WHERE trip_id = trips.id), started_at)
               WHERE ended_at IS NULL"""
        )

    async def update(self, active, ts):
        if active:
            if self.trip_id is None:
                self.trip_id = await self.pool.fetchval(
                    "INSERT INTO trips (started_at) VALUES ($1) RETURNING id", ts)
                log.info("Trip #%s dimulai", self.trip_id)
            self.last_active = ts
        elif self.trip_id is not None and (ts - self.last_active).total_seconds() > config.TRIP_IDLE_TIMEOUT_S:
            await self.close()
        return self.trip_id

    async def close(self):
        if self.trip_id is not None:
            await self.pool.execute("UPDATE trips SET ended_at=$1 WHERE id=$2", self.last_active, self.trip_id)
            log.info("Trip #%s selesai", self.trip_id)
            self.trip_id = None


def _val(d, key, ok, cast=float):
    v = d.get(key)
    return cast(v) if (ok and v is not None) else None


_last_db_write = 0.0


async def handle_telemetry(pool, trips, d):
    global _last_db_write
    ts = datetime.now(timezone.utc)
    now_s = ts.timestamp()
    if config.DB_WRITE_INTERVAL_S > 0 and (now_s - _last_db_write) < config.DB_WRITE_INTERVAL_S:
        return
    _last_db_write = now_s

    fd, jk, gps, gps_fix, imu, ds = (bool(d.get(k)) for k in ("fd", "jk", "gps", "gps_fix", "imu", "ds"))

    cur = d.get("a", 0) or 0
    active = fd and not d.get("park") and (
        abs(cur) >= config.TRIP_ACTIVE_CUR_A or (d.get("spd", 0) or 0) >= 0.5 or (d.get("rpm", 0) or 0) > 0)
    trip_id = await trips.update(active, ts)

    await pool.execute(
        TEL_SQL, ts, trip_id,
        _val(d, "v", fd), _val(d, "a", fd), _val(d, "pwr", fd), _val(d, "spd", fd),
        _val(d, "rpm", fd, int), _val(d, "tc", fd), _val(d, "tm", fd),
        _val(d, "gear", fd, int), _val(d, "rev", fd, bool), _val(d, "park", fd, bool),
        _val(d, "bms_v", jk), _val(d, "bms_a", jk), _val(d, "bms_soc", jk),
        _val(d, "bms_rem", jk), _val(d, "bms_bal_a", jk),
        _val(d, "bms_chg", jk, bool), _val(d, "bms_dsg", jk, bool), _val(d, "bms_bal", jk, bool),
        _val(d, "bms_tm", jk), _val(d, "bms_t1", jk), _val(d, "bms_t2", jk),
        _val(d, "cmin", jk, int), _val(d, "cmax", jk, int), _val(d, "cdelta", jk, int),
        _val(d, "ds_t", ds),
        _val(d, "gps_spd", gps_fix), _val(d, "lat", gps_fix), _val(d, "lon", gps_fix),
        _val(d, "gps_alt", gps_fix), _val(d, "gps_sats", gps, int),
        _val(d, "roll", imu), _val(d, "pitch", imu), _val(d, "yaw", imu),
        _val(d, "ax", imu), _val(d, "ay", imu), _val(d, "az", imu),
        _val(d, "gx", imu), _val(d, "gy", imu), _val(d, "gz", imu), _val(d, "imu_t", imu),
    )


async def handle_cells(pool, trips, d):
    cells = [int(x) for x in (d.get("cells") or [])][:24]
    if not cells:
        return
    cells += [None] * (24 - len(cells))
    await pool.execute(CELL_SQL, datetime.now(timezone.utc), trips.trip_id, *cells)


async def run_worker(pool):
    trips = TripTracker(pool)
    await trips.close_dangling()
    prefix = config.TOPIC_PREFIX

    tls_params = aiomqtt.TLSParameters(cert_reqs=ssl.CERT_NONE) if config.MQTT_TLS_INSECURE else aiomqtt.TLSParameters()
    while True:
        try:
            async with aiomqtt.Client(
                hostname=config.MQTT_HOST, port=config.MQTT_PORT,
                username=config.MQTT_USER, password=config.MQTT_PASSWORD,
                tls_params=tls_params, tls_insecure=config.MQTT_TLS_INSECURE,
                identifier="ev-backend-worker",
            ) as client:
                log.info("MQTT terhubung ke %s:%s", config.MQTT_HOST, config.MQTT_PORT)
                for t in ("telemetry", "cells", "status"):
                    await client.subscribe(f"{prefix}/{t}")

                async for msg in client.messages:
                    topic = str(msg.topic)
                    payload = msg.payload.decode("utf-8", "replace")
                    try:
                        if topic.endswith("/status"):
                            if payload == "offline":
                                await trips.close()
                        elif topic.endswith("/cells"):
                            await handle_cells(pool, trips, json.loads(payload))
                        elif topic.endswith("/telemetry"):
                            await handle_telemetry(pool, trips, json.loads(payload))
                    except Exception:
                        log.exception("Gagal memproses pesan di %s", topic)
        except aiomqtt.MqttError as e:
            log.warning("MQTT terputus (%s), mencoba lagi dalam 5 detik", e)
            await trips.close()
            await asyncio.sleep(5)
