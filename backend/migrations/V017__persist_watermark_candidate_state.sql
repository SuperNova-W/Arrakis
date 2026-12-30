ALTER TABLE market_aggregation_checkpoints
    ADD COLUMN IF NOT EXISTS watermark_candidate_state JSONB NOT NULL DEFAULT '{}'::jsonb;
