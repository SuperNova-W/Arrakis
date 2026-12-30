CREATE TABLE IF NOT EXISTS market_processed_trade_events (
    symbol TEXT NOT NULL REFERENCES etf_metadata(symbol),
    event_id TEXT NOT NULL,
    event_time TIMESTAMPTZ NOT NULL,
    persisted_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY (symbol, event_id)
);

CREATE INDEX IF NOT EXISTS idx_market_processed_trade_events_symbol_time
    ON market_processed_trade_events(symbol, event_time DESC);

CREATE TABLE IF NOT EXISTS market_bar_outbox (
    event_id TEXT PRIMARY KEY,
    topic TEXT NOT NULL,
    message_key TEXT NOT NULL,
    payload BYTEA NOT NULL,
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    published_at TIMESTAMPTZ
);

CREATE INDEX IF NOT EXISTS idx_market_bar_outbox_pending
    ON market_bar_outbox(created_at, event_id) WHERE published_at IS NULL;

CREATE INDEX IF NOT EXISTS idx_market_bar_outbox_published_at
    ON market_bar_outbox(published_at) WHERE published_at IS NOT NULL;

ALTER TABLE market_processed_trade_events ENABLE ROW LEVEL SECURITY;
ALTER TABLE market_bar_outbox ENABLE ROW LEVEL SECURITY;

DO $$
BEGIN
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'anon') THEN
    REVOKE ALL ON TABLE market_processed_trade_events FROM anon;
    REVOKE ALL ON TABLE market_bar_outbox FROM anon;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'authenticated') THEN
    REVOKE ALL ON TABLE market_processed_trade_events FROM authenticated;
    REVOKE ALL ON TABLE market_bar_outbox FROM authenticated;
  END IF;
  IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'service_role') THEN
    GRANT ALL ON TABLE market_processed_trade_events TO service_role;
    GRANT ALL ON TABLE market_bar_outbox TO service_role;
  END IF;
END $$;
