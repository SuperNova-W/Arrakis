-- One row per Kafka input occurrence (topic/partition/offset), including
-- source duplicates that share the same captured occurrence ID.
CREATE TABLE IF NOT EXISTS market_aggregation_admission_dispositions (
    stream_id TEXT NOT NULL CHECK (stream_id <> ''),
    consumer_group TEXT NOT NULL CHECK (consumer_group <> ''),
    input_topic TEXT NOT NULL CHECK (input_topic <> ''),
    source_partition INTEGER NOT NULL CHECK (source_partition >= 0),
    source_offset BIGINT NOT NULL CHECK (source_offset >= 0),
    occurrence_id TEXT,
    disposition TEXT NOT NULL CHECK (disposition IN
        ('admitted_to_bar', 'late_side_output', 'exact_duplicate', 'rejected_malformed')),
    reason TEXT NOT NULL CHECK (reason <> ''),
    recorded_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY (stream_id, consumer_group, input_topic, source_partition, source_offset),
    FOREIGN KEY (stream_id, consumer_group, input_topic, source_partition)
        REFERENCES market_aggregation_checkpoints(stream_id, consumer_group, input_topic, partition_id)
        ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_market_aggregation_admission_occurrence
    ON market_aggregation_admission_dispositions(stream_id, consumer_group, occurrence_id)
    WHERE occurrence_id IS NOT NULL;

ALTER TABLE market_aggregation_admission_dispositions ENABLE ROW LEVEL SECURITY;
DO $$
BEGIN
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'anon') THEN
    REVOKE ALL ON TABLE market_aggregation_admission_dispositions FROM anon;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'authenticated') THEN
    REVOKE ALL ON TABLE market_aggregation_admission_dispositions FROM authenticated;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'service_role') THEN
    GRANT ALL ON TABLE market_aggregation_admission_dispositions TO service_role;
  END IF;
END $$;
