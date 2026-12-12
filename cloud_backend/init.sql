-- Skema TimescaleDB untuk telemetri EV. Dijalankan otomatis saat container db pertama kali dibuat.
CREATE EXTENSION IF NOT EXISTS timescaledb;

-- Sesi perjalanan (trip segmentation otomatis oleh worker)
CREATE TABLE IF NOT EXISTS trips (
    id         SERIAL PRIMARY KEY,
    started_at TIMESTAMPTZ NOT NULL,
    ended_at   TIMESTAMPTZ
);

CREATE TABLE IF NOT EXISTS telemetry_logs (
    ts            TIMESTAMPTZ NOT NULL DEFAULT now(),   -- UTC
    trip_id       INTEGER,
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
    -- Sensor eksternal: GPS GY-NEO6MV2, Gyro SEN0386, DS18B20 & CAN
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
SELECT create_hypertable('telemetry_logs', 'ts', if_not_exists => TRUE);
CREATE INDEX IF NOT EXISTS telemetry_trip_ts_idx ON telemetry_logs (trip_id, ts DESC);

CREATE TABLE IF NOT EXISTS cell_voltage_logs (
    ts      TIMESTAMPTZ NOT NULL DEFAULT now(),
    trip_id INTEGER,
    c1 SMALLINT,
    c2 SMALLINT,
    c3 SMALLINT,
    c4 SMALLINT,
    c5 SMALLINT,
    c6 SMALLINT,
    c7 SMALLINT,
    c8 SMALLINT,
    c9 SMALLINT,
    c10 SMALLINT,
    c11 SMALLINT,
    c12 SMALLINT,
    c13 SMALLINT,
    c14 SMALLINT,
    c15 SMALLINT,
    c16 SMALLINT,
    c17 SMALLINT,
    c18 SMALLINT,
    c19 SMALLINT,
    c20 SMALLINT,
    c21 SMALLINT,
    c22 SMALLINT,
    c23 SMALLINT,
    c24 SMALLINT
);
SELECT create_hypertable('cell_voltage_logs', 'ts', if_not_exists => TRUE);
CREATE INDEX IF NOT EXISTS cells_trip_ts_idx ON cell_voltage_logs (trip_id, ts DESC);
