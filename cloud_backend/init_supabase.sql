-- Skema PostgreSQL standar untuk Supabase (tanpa TimescaleDB).
-- Jalankan sekali di SQL Editor Supabase (atau otomatis via setup_supabase.py).

CREATE TABLE IF NOT EXISTS trips (
    id         SERIAL PRIMARY KEY,
    started_at TIMESTAMPTZ NOT NULL,
    ended_at   TIMESTAMPTZ
);

CREATE TABLE IF NOT EXISTS telemetry_logs (
    id            BIGSERIAL PRIMARY KEY,
    ts            TIMESTAMPTZ NOT NULL DEFAULT now(),
    trip_id       INTEGER REFERENCES trips(id) ON DELETE SET NULL,
    -- Fardriver
    volt          REAL,
    cur           REAL,
    power         REAL,
    speed         REAL,
    rpm           INTEGER,
    ctrl_temp     REAL,
    mot_temp      REAL,
    gear          SMALLINT,
    is_reverse    BOOLEAN,
    is_parking    BOOLEAN,
    -- JK BMS
    bms_volt      REAL,
    bms_cur       REAL,
    bms_soc       REAL,
    bms_rem_ah    REAL,
    bms_bal_cur   REAL,
    bms_chg_on    BOOLEAN,
    bms_dsg_on    BOOLEAN,
    bms_bal_on    BOOLEAN,
    bms_t_mosfet  REAL,
    bms_t1        REAL,
    bms_t2        REAL,
    cell_min_mv   INTEGER,
    cell_max_mv   INTEGER,
    cell_delta_mv INTEGER,
    -- Sensor eksternal: DS18B20, GPS GY-NEO6MV2, Gyro SEN0386
    ds_temp       REAL,
    gps_spd       REAL,
    gps_lat       REAL,
    gps_lon       REAL,
    gps_alt       REAL,
    gps_sats      SMALLINT,
    roll          REAL,
    pitch         REAL,
    yaw           REAL,
    acc_x         REAL,
    acc_y         REAL,
    acc_z         REAL,
    gyro_x        REAL,
    gyro_y        REAL,
    gyro_z        REAL,
    imu_temp      REAL
);
CREATE INDEX IF NOT EXISTS telemetry_ts_idx      ON telemetry_logs (ts DESC);
CREATE INDEX IF NOT EXISTS telemetry_trip_ts_idx ON telemetry_logs (trip_id, ts DESC);

CREATE TABLE IF NOT EXISTS cell_voltage_logs (
    id      BIGSERIAL PRIMARY KEY,
    ts      TIMESTAMPTZ NOT NULL DEFAULT now(),
    trip_id INTEGER REFERENCES trips(id) ON DELETE SET NULL,
    c1 SMALLINT,  c2 SMALLINT,  c3 SMALLINT,  c4 SMALLINT,
    c5 SMALLINT,  c6 SMALLINT,  c7 SMALLINT,  c8 SMALLINT,
    c9 SMALLINT,  c10 SMALLINT, c11 SMALLINT, c12 SMALLINT,
    c13 SMALLINT, c14 SMALLINT, c15 SMALLINT, c16 SMALLINT,
    c17 SMALLINT, c18 SMALLINT, c19 SMALLINT, c20 SMALLINT,
    c21 SMALLINT, c22 SMALLINT, c23 SMALLINT, c24 SMALLINT
);
CREATE INDEX IF NOT EXISTS cells_ts_idx      ON cell_voltage_logs (ts DESC);
CREATE INDEX IF NOT EXISTS cells_trip_ts_idx ON cell_voltage_logs (trip_id, ts DESC);

ALTER TABLE trips ENABLE ROW LEVEL SECURITY;
ALTER TABLE telemetry_logs ENABLE ROW LEVEL SECURITY;
ALTER TABLE cell_voltage_logs ENABLE ROW LEVEL SECURITY;

-- Policy read-only untuk Dashboard Netlify (menggunakan Supabase anon/publishable key)
DROP POLICY IF EXISTS "allow_anon_select_trips" ON trips;
CREATE POLICY "allow_anon_select_trips" ON trips FOR SELECT TO anon USING (true);

DROP POLICY IF EXISTS "allow_anon_select_telemetry" ON telemetry_logs;
CREATE POLICY "allow_anon_select_telemetry" ON telemetry_logs FOR SELECT TO anon USING (true);

DROP POLICY IF EXISTS "allow_anon_select_cells" ON cell_voltage_logs;
CREATE POLICY "allow_anon_select_cells" ON cell_voltage_logs FOR SELECT TO anon USING (true);

-- Grant hak akses eksplisit untuk PostgREST (Supabase REST API)
GRANT USAGE ON SCHEMA public TO anon, authenticated, service_role;
GRANT SELECT ON TABLE public.trips, public.telemetry_logs, public.cell_voltage_logs TO anon, authenticated;
GRANT ALL PRIVILEGES ON TABLE public.trips, public.telemetry_logs, public.cell_voltage_logs TO service_role;
GRANT USAGE, SELECT ON ALL SEQUENCES IN SCHEMA public TO service_role;
