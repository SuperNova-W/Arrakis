ALTER TABLE market_processed_trade_events
    ADD COLUMN IF NOT EXISTS payload_sha256 TEXT;

DO $$
BEGIN
  IF NOT EXISTS (
    SELECT 1 FROM pg_constraint
    WHERE conname = 'market_processed_trade_events_payload_sha256_check'
      AND conrelid = 'market_processed_trade_events'::regclass
  ) THEN
    ALTER TABLE market_processed_trade_events
      ADD CONSTRAINT market_processed_trade_events_payload_sha256_check
      CHECK (payload_sha256 IS NULL OR payload_sha256 ~ '^[0-9a-f]{64}$');
  END IF;
END $$;
