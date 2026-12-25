CREATE TABLE IF NOT EXISTS market_aggregation_checkpoints (
    stream_id TEXT NOT NULL CHECK (stream_id <> ''),
    consumer_group TEXT NOT NULL CHECK (consumer_group <> ''),
    input_topic TEXT NOT NULL CHECK (input_topic <> ''),
    partition_id INTEGER NOT NULL CHECK (partition_id >= 0),
    owner_token TEXT NOT NULL CHECK (owner_token <> ''),
    owner_epoch BIGINT NOT NULL CHECK (owner_epoch >= 0),
    checkpoint_version INTEGER NOT NULL CHECK (checkpoint_version > 0),
    config_fingerprint CHAR(64) NOT NULL CHECK (config_fingerprint ~ '^[0-9a-f]{64}$'),
    processed_next_offset BIGINT NOT NULL CHECK (processed_next_offset >= 0),
    updated_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY (stream_id, consumer_group, input_topic, partition_id)
);

CREATE TABLE IF NOT EXISTS market_aggregation_symbol_state (
    stream_id TEXT NOT NULL,
    consumer_group TEXT NOT NULL,
    input_topic TEXT NOT NULL,
    partition_id INTEGER NOT NULL,
    symbol TEXT NOT NULL REFERENCES etf_metadata(symbol),
    maximum_event_time_ms BIGINT NOT NULL CHECK (maximum_event_time_ms >= 0),
    watermark_ms BIGINT NOT NULL CHECK (watermark_ms >= 0),
    PRIMARY KEY (stream_id, consumer_group, input_topic, partition_id, symbol),
    FOREIGN KEY (stream_id, consumer_group, input_topic, partition_id)
        REFERENCES market_aggregation_checkpoints(stream_id, consumer_group, input_topic, partition_id)
        ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS market_aggregation_symbol_partition_owners (
    stream_id TEXT NOT NULL,
    consumer_group TEXT NOT NULL,
    input_topic TEXT NOT NULL,
    symbol TEXT NOT NULL REFERENCES etf_metadata(symbol),
    partition_id INTEGER NOT NULL CHECK (partition_id >= 0),
    owner_token TEXT NOT NULL CHECK (owner_token <> ''),
    owner_epoch BIGINT NOT NULL CHECK (owner_epoch >= 0),
    PRIMARY KEY (stream_id,consumer_group,input_topic,symbol),
    FOREIGN KEY (stream_id,consumer_group,input_topic,partition_id)
        REFERENCES market_aggregation_checkpoints(stream_id,consumer_group,input_topic,partition_id)
        ON DELETE CASCADE
);

-- Unfinalized events are stored incrementally instead of rewriting a growing
-- per-window ID vector on every record. Their values plus the symbol state
-- deterministically rebuild active 1m windows; IDs/digests also cover replay.
CREATE TABLE IF NOT EXISTS market_aggregation_trade_state (
    stream_id TEXT NOT NULL,
    consumer_group TEXT NOT NULL,
    input_topic TEXT NOT NULL,
    partition_id INTEGER NOT NULL,
    symbol TEXT NOT NULL REFERENCES etf_metadata(symbol),
    occurrence_id TEXT NOT NULL,
    event_time TIMESTAMPTZ NOT NULL,
    normalized_trade BYTEA NOT NULL,
    payload_sha256 CHAR(64) NOT NULL CHECK (payload_sha256 ~ '^[0-9a-f]{64}$'),
    source_offset BIGINT NOT NULL CHECK (source_offset >= 0),
    PRIMARY KEY (stream_id, consumer_group, input_topic, occurrence_id),
    FOREIGN KEY (stream_id, consumer_group, input_topic, partition_id)
        REFERENCES market_aggregation_checkpoints(stream_id, consumer_group, input_topic, partition_id)
        ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_market_aggregation_trade_state_window
    ON market_aggregation_trade_state(stream_id, consumer_group, input_topic, partition_id, symbol, event_time);

CREATE TABLE IF NOT EXISTS market_aggregation_identity_ledger (
    stream_id TEXT NOT NULL,
    consumer_group TEXT NOT NULL,
    input_topic TEXT NOT NULL,
    occurrence_id TEXT NOT NULL CHECK (occurrence_id <> ''),
    symbol TEXT NOT NULL REFERENCES etf_metadata(symbol),
    source_partition INTEGER NOT NULL CHECK (source_partition >= 0),
    source_offset BIGINT NOT NULL CHECK (source_offset >= 0),
    event_time TIMESTAMPTZ NOT NULL,
    payload_sha256 CHAR(64) NOT NULL CHECK (payload_sha256 ~ '^[0-9a-f]{64}$'),
    PRIMARY KEY (stream_id, consumer_group, input_topic, occurrence_id)
);

ALTER TABLE market_aggregation_trade_state
    ADD CONSTRAINT market_aggregation_trade_state_identity_fk
    FOREIGN KEY (stream_id, consumer_group, input_topic, occurrence_id)
    REFERENCES market_aggregation_identity_ledger(stream_id, consumer_group, input_topic, occurrence_id)
    ON DELETE CASCADE;

CREATE TABLE IF NOT EXISTS market_aggregation_output_links (
    output_event_id TEXT PRIMARY KEY REFERENCES market_bar_outbox(event_id) ON DELETE CASCADE,
    stream_id TEXT NOT NULL,
    consumer_group TEXT NOT NULL,
    input_topic TEXT NOT NULL,
    source_partition INTEGER NOT NULL CHECK (source_partition >= 0),
    through_offset BIGINT NOT NULL CHECK (through_offset >= 0),
    owner_token TEXT NOT NULL CHECK (owner_token <> ''),
    owner_epoch BIGINT NOT NULL CHECK (owner_epoch >= 0),
    config_fingerprint CHAR(64) NOT NULL CHECK (config_fingerprint ~ '^[0-9a-f]{64}$'),
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    FOREIGN KEY (stream_id, consumer_group, input_topic, source_partition)
        REFERENCES market_aggregation_checkpoints(stream_id, consumer_group, input_topic, partition_id)
);

CREATE INDEX IF NOT EXISTS idx_market_aggregation_output_links_scope
    ON market_aggregation_output_links(stream_id, consumer_group, input_topic, source_partition, through_offset);

ALTER TABLE market_aggregation_checkpoints ENABLE ROW LEVEL SECURITY;
ALTER TABLE market_aggregation_symbol_state ENABLE ROW LEVEL SECURITY;
ALTER TABLE market_aggregation_symbol_partition_owners ENABLE ROW LEVEL SECURITY;
ALTER TABLE market_aggregation_trade_state ENABLE ROW LEVEL SECURITY;
ALTER TABLE market_aggregation_identity_ledger ENABLE ROW LEVEL SECURITY;
ALTER TABLE market_aggregation_output_links ENABLE ROW LEVEL SECURITY;

DO $$
BEGIN
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'anon') THEN
    REVOKE ALL ON TABLE market_aggregation_checkpoints FROM anon;
    REVOKE ALL ON TABLE market_aggregation_symbol_state FROM anon;
    REVOKE ALL ON TABLE market_aggregation_symbol_partition_owners FROM anon;
    REVOKE ALL ON TABLE market_aggregation_trade_state FROM anon;
    REVOKE ALL ON TABLE market_aggregation_identity_ledger FROM anon;
    REVOKE ALL ON TABLE market_aggregation_output_links FROM anon;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'authenticated') THEN
    REVOKE ALL ON TABLE market_aggregation_checkpoints FROM authenticated;
    REVOKE ALL ON TABLE market_aggregation_symbol_state FROM authenticated;
    REVOKE ALL ON TABLE market_aggregation_symbol_partition_owners FROM authenticated;
    REVOKE ALL ON TABLE market_aggregation_trade_state FROM authenticated;
    REVOKE ALL ON TABLE market_aggregation_identity_ledger FROM authenticated;
    REVOKE ALL ON TABLE market_aggregation_output_links FROM authenticated;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'service_role') THEN
    GRANT ALL ON TABLE market_aggregation_checkpoints TO service_role;
    GRANT ALL ON TABLE market_aggregation_symbol_state TO service_role;
    GRANT ALL ON TABLE market_aggregation_symbol_partition_owners TO service_role;
    GRANT ALL ON TABLE market_aggregation_trade_state TO service_role;
    GRANT ALL ON TABLE market_aggregation_identity_ledger TO service_role;
    GRANT ALL ON TABLE market_aggregation_output_links TO service_role;
  END IF;
END $$;
