-- Deterministic Kafka event identity lets consumers replay the same inference
-- without accumulating duplicate research rows. Kafka delivery remains
-- at-least-once; this key makes the PostgreSQL sink idempotent.
ALTER TABLE research_signals
    ADD COLUMN IF NOT EXISTS source_event_id TEXT;

CREATE UNIQUE INDEX IF NOT EXISTS research_signals_source_event_id_unique
    ON research_signals(source_event_id)
    WHERE source_event_id IS NOT NULL;
