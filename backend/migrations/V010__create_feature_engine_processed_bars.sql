CREATE TABLE IF NOT EXISTS feature_engine_processed_bars (
    event_id TEXT PRIMARY KEY,
    symbol TEXT NOT NULL,
    event_time TIMESTAMPTZ NOT NULL,
    processed_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

CREATE INDEX IF NOT EXISTS idx_feature_engine_processed_bars_symbol_time
    ON feature_engine_processed_bars(symbol, event_time DESC);

ALTER TABLE feature_engine_processed_bars ENABLE ROW LEVEL SECURITY;

DO $$
BEGIN
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'anon') THEN
    REVOKE ALL ON TABLE feature_engine_processed_bars FROM anon;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'authenticated') THEN
    REVOKE ALL ON TABLE feature_engine_processed_bars FROM authenticated;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'service_role') THEN
    GRANT ALL ON TABLE feature_engine_processed_bars TO service_role;
  END IF;
END $$;
