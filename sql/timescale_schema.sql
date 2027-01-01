-- Companion PostgreSQL/TimescaleDB schema for esp32-telemetry-pipeline.
-- Matches telemetry::SensorSample fields (ts_ms, temp_centi_c, humidity_bp, battery_mv).

CREATE EXTENSION IF NOT EXISTS timescaledb;

CREATE TABLE IF NOT EXISTS telemetry_samples (
    ts            TIMESTAMPTZ NOT NULL,
    device_id     TEXT        NOT NULL,
    temp_centi_c  INTEGER     NOT NULL,
    humidity_bp   INTEGER     NOT NULL CHECK (humidity_bp BETWEEN 0 AND 10000),
    battery_mv    INTEGER     NOT NULL CHECK (battery_mv BETWEEN 0 AND 65535),
    PRIMARY KEY (device_id, ts)
);

SELECT create_hypertable(
    'telemetry_samples',
    by_range('ts', INTERVAL '1 day'),
    if_not_exists => TRUE
);

SELECT add_retention_policy(
    'telemetry_samples',
    INTERVAL '90 days',
    if_not_exists => TRUE
);

CREATE MATERIALIZED VIEW IF NOT EXISTS telemetry_1m
WITH (timescaledb.continuous) AS
SELECT
    time_bucket('1 minute', ts) AS bucket,
    device_id,
    count(*)                    AS sample_count,
    avg(temp_centi_c) / 100.0   AS temp_c_avg,
    min(temp_centi_c) / 100.0   AS temp_c_min,
    max(temp_centi_c) / 100.0   AS temp_c_max,
    avg(humidity_bp) / 100.0    AS humidity_pct_avg,
    min(battery_mv)             AS battery_mv_min,
    max(battery_mv)             AS battery_mv_max
FROM telemetry_samples
GROUP BY bucket, device_id
WITH NO DATA;

SELECT add_continuous_aggregate_policy(
    'telemetry_1m',
    start_offset      => INTERVAL '1 hour',
    end_offset        => INTERVAL '1 minute',
    schedule_interval => INTERVAL '1 minute',
    if_not_exists     => TRUE
);
