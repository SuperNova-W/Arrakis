ALTER TABLE etf_bars_1m
    ADD COLUMN IF NOT EXISTS source_min_received_timestamp_unix_ms BIGINT NOT NULL DEFAULT 0,
    ADD COLUMN IF NOT EXISTS source_max_received_timestamp_unix_ms BIGINT NOT NULL DEFAULT 0;
ALTER TABLE etf_bars_5m
    ADD COLUMN IF NOT EXISTS source_min_received_timestamp_unix_ms BIGINT NOT NULL DEFAULT 0,
    ADD COLUMN IF NOT EXISTS source_max_received_timestamp_unix_ms BIGINT NOT NULL DEFAULT 0;

-- Exact primary-bar membership cannot be reconstructed from event-time ranges:
-- late records may share that range without contributing to the finalized bar.
CREATE TABLE IF NOT EXISTS market_aggregation_bar_constituents (
    bar_id TEXT NOT NULL,
    stream_id TEXT NOT NULL DEFAULT 'legacy-unscoped',
    consumer_group TEXT NOT NULL DEFAULT 'legacy-unscoped',
    input_topic TEXT NOT NULL DEFAULT 'legacy-unscoped',
    source_partition INTEGER NOT NULL DEFAULT 0 CHECK (source_partition >= 0),
    symbol TEXT NOT NULL REFERENCES etf_metadata(symbol),
    occurrence_id TEXT NOT NULL,
    source_offset BIGINT NOT NULL DEFAULT -1 CHECK (source_offset >= -1),
    event_time_ms BIGINT NOT NULL CHECK (event_time_ms >= 0),
    payload_sha256 CHAR(64) NOT NULL CHECK (payload_sha256 ~ '^[0-9a-f]{64}$'),
    received_time_ms BIGINT NOT NULL CHECK (received_time_ms >= 0),
    PRIMARY KEY (bar_id, occurrence_id)
);

CREATE INDEX IF NOT EXISTS idx_market_aggregation_bar_constituents_occurrence
    ON market_aggregation_bar_constituents(stream_id, consumer_group, input_topic, source_partition, symbol, occurrence_id);
CREATE INDEX IF NOT EXISTS idx_market_aggregation_bar_constituents_restore_order
    ON market_aggregation_bar_constituents(stream_id, consumer_group, input_topic, source_partition, bar_id, source_offset);

ALTER TABLE market_aggregation_bar_constituents ENABLE ROW LEVEL SECURITY;
DO $$
BEGIN
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'anon') THEN
    REVOKE ALL ON TABLE market_aggregation_bar_constituents FROM anon;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'authenticated') THEN
    REVOKE ALL ON TABLE market_aggregation_bar_constituents FROM authenticated;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'service_role') THEN
    GRANT ALL ON TABLE market_aggregation_bar_constituents TO service_role;
  END IF;
END $$;
