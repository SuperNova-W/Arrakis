#!/usr/bin/env bash
set -euo pipefail

command -v docker >/dev/null && docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
project="arrakis-digest-${$}"
port=$((30000 + ($$ % 20000)))
export POSTGRES_HOST_PORT=$port
export POSTGRES_PASSWORD=arrakis-digest-test-only
compose=(docker compose --project-name "$project" -f "$backend_root/docker-compose.yml")
cleanup() { "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true; }
trap cleanup EXIT

"${compose[@]}" up -d postgres postgres-migrations
for _ in $(seq 1 60); do
    if "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
        "SELECT 1 FROM schema_migrations WHERE version='V016'" 2>/dev/null | grep -qx 1; then
        break
    fi
    sleep 1
done
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    "SELECT 1 FROM schema_migrations WHERE version='V016'" 2>/dev/null | grep -qx 1; then
    echo 'V016 migration did not complete before the recovery provenance smoke test' >&2
    exit 1
fi
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -v ON_ERROR_STOP=1 <<'SQL'
DO $$
DECLARE
    changed_rows INTEGER;
    pending BOOLEAN;
BEGIN
    IF NOT EXISTS (
        SELECT 1 FROM information_schema.columns
        WHERE table_name = 'market_processed_trade_events'
          AND column_name = 'payload_sha256'
    ) THEN
        RAISE EXCEPTION 'V014 payload_sha256 column is missing';
    END IF;
    IF to_regclass('market_aggregation_checkpoints') IS NULL OR
       to_regclass('market_aggregation_symbol_state') IS NULL OR
       to_regclass('market_aggregation_trade_state') IS NULL OR
       to_regclass('market_aggregation_bar_constituents') IS NULL THEN
        RAISE EXCEPTION 'V015 checkpoint tables are missing';
    END IF;

    INSERT INTO market_processed_trade_events(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','digest-smoke-same',NOW(),repeat('a',64))
    ON CONFLICT(symbol,event_id) DO UPDATE
      SET payload_sha256=COALESCE(market_processed_trade_events.payload_sha256,EXCLUDED.payload_sha256)
      WHERE market_processed_trade_events.payload_sha256 IS NULL
         OR market_processed_trade_events.payload_sha256=EXCLUDED.payload_sha256;
    GET DIAGNOSTICS changed_rows = ROW_COUNT;
    IF changed_rows <> 1 THEN RAISE EXCEPTION 'initial semantic digest insert failed'; END IF;

    INSERT INTO market_processed_trade_events(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','digest-smoke-same',NOW(),repeat('a',64))
    ON CONFLICT(symbol,event_id) DO UPDATE
      SET payload_sha256=COALESCE(market_processed_trade_events.payload_sha256,EXCLUDED.payload_sha256)
      WHERE market_processed_trade_events.payload_sha256 IS NULL
         OR market_processed_trade_events.payload_sha256=EXCLUDED.payload_sha256;
    GET DIAGNOSTICS changed_rows = ROW_COUNT;
    IF changed_rows <> 1 THEN RAISE EXCEPTION 'same-ID/same-digest replay was not idempotent'; END IF;

    INSERT INTO market_processed_trade_events(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','digest-smoke-same',NOW(),repeat('b',64))
    ON CONFLICT(symbol,event_id) DO UPDATE
      SET payload_sha256=COALESCE(market_processed_trade_events.payload_sha256,EXCLUDED.payload_sha256)
      WHERE market_processed_trade_events.payload_sha256 IS NULL
         OR market_processed_trade_events.payload_sha256=EXCLUDED.payload_sha256;
    GET DIAGNOSTICS changed_rows = ROW_COUNT;
    IF changed_rows <> 0 THEN RAISE EXCEPTION 'same-ID/conflicting-digest was not rejected'; END IF;

    INSERT INTO market_processed_trade_events(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','digest-smoke-legacy',NOW(),NULL);
    INSERT INTO market_processed_trade_events(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','digest-smoke-legacy',NOW(),repeat('c',64))
    ON CONFLICT(symbol,event_id) DO UPDATE
      SET payload_sha256=COALESCE(market_processed_trade_events.payload_sha256,EXCLUDED.payload_sha256)
      WHERE market_processed_trade_events.payload_sha256 IS NULL
         OR market_processed_trade_events.payload_sha256=EXCLUDED.payload_sha256;
    GET DIAGNOSTICS changed_rows = ROW_COUNT;
    IF changed_rows <> 1 THEN RAISE EXCEPTION 'nullable legacy digest was not upgraded'; END IF;

    INSERT INTO market_processed_trade_events(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','late-intent-occurrence',NOW(),repeat('d',64));
    INSERT INTO market_bar_outbox(event_id,topic,message_key,payload)
    VALUES ('late-intent-output','market.late.trades','late-intent-output',decode('010203','hex'));
    UPDATE market_bar_outbox SET published_at=NOW() WHERE event_id='late-intent-output';
    INSERT INTO market_processed_trade_events AS stored(symbol,event_id,event_time,payload_sha256)
    VALUES ('XLK','late-intent-occurrence',NOW(),repeat('d',64))
    ON CONFLICT(symbol,event_id) DO UPDATE
      SET payload_sha256=COALESCE(stored.payload_sha256,EXCLUDED.payload_sha256)
      WHERE stored.payload_sha256 IS NULL OR stored.payload_sha256=EXCLUDED.payload_sha256;
    GET DIAGNOSTICS changed_rows = ROW_COUNT;
    IF changed_rows <> 1 THEN RAISE EXCEPTION 'late occurrence replay identity was not idempotent'; END IF;
    INSERT INTO market_bar_outbox AS stored(event_id,topic,message_key,payload)
    VALUES ('late-intent-output','market.late.trades','late-intent-output',decode('010203','hex'))
    ON CONFLICT(event_id) DO UPDATE SET event_id=stored.event_id
      WHERE stored.topic=EXCLUDED.topic AND stored.message_key=EXCLUDED.message_key AND stored.payload=EXCLUDED.payload
    RETURNING published_at IS NULL INTO pending;
    IF pending THEN RAISE EXCEPTION 'published late output intent became pending after replay'; END IF;

    INSERT INTO market_aggregation_checkpoints(stream_id,consumer_group,input_topic,partition_id,
      owner_token,owner_epoch,checkpoint_version,config_fingerprint,processed_next_offset)
    VALUES ('smoke-stream','smoke-group','market.trades.raw',0,'owner-a',1,1,repeat('e',64),7);
    INSERT INTO market_aggregation_symbol_state(stream_id,consumer_group,input_topic,partition_id,
      symbol,maximum_event_time_ms,watermark_ms)
    VALUES ('smoke-stream','smoke-group','market.trades.raw',0,'XLK',60000,55000);
    INSERT INTO market_aggregation_identity_ledger(stream_id,consumer_group,input_topic,occurrence_id,
      symbol,source_partition,source_offset,event_time,payload_sha256)
    VALUES ('smoke-stream','smoke-group','market.trades.raw','capture:1','XLK',0,6,to_timestamp(60),repeat('f',64));
    INSERT INTO market_aggregation_trade_state(stream_id,consumer_group,input_topic,partition_id,
      symbol,occurrence_id,event_time,normalized_trade,payload_sha256,source_offset)
    VALUES ('smoke-stream','smoke-group','market.trades.raw',0,'XLK','capture:1',to_timestamp(60),decode('01','hex'),repeat('f',64),6);
    INSERT INTO market_bar_outbox(event_id,topic,message_key,payload)
    VALUES ('checkpoint-output','market.bars.1m','XLK',decode('02','hex'));
    INSERT INTO market_aggregation_output_links(output_event_id,stream_id,consumer_group,input_topic,
      source_partition,through_offset,owner_token,owner_epoch,config_fingerprint)
    VALUES ('checkpoint-output','smoke-stream','smoke-group','market.trades.raw',0,7,'owner-a',1,repeat('e',64));
    INSERT INTO etf_bars_1m(bar_id,symbol,bar_start,bar_end,open,high,low,close,volume,trade_count,
      first_trade_timestamp,last_trade_timestamp,source,source_min_received_timestamp_unix_ms,source_max_received_timestamp_unix_ms)
    VALUES ('checkpoint-bar','XLK',to_timestamp(0),to_timestamp(60),100,101,99,101,1,1,
      to_timestamp(1),to_timestamp(59),'finnhub',1000,1000);
    INSERT INTO market_aggregation_bar_constituents(bar_id,stream_id,consumer_group,input_topic,source_partition,
      symbol,occurrence_id,event_time_ms,payload_sha256,received_time_ms)
    VALUES ('checkpoint-bar','smoke-stream','smoke-group','market.trades.raw',0,'XLK','capture:1',1000,repeat('f',64),1000);
    INSERT INTO market_aggregation_identity_ledger(stream_id,consumer_group,input_topic,occurrence_id,
      symbol,source_partition,source_offset,event_time,payload_sha256)
    VALUES ('smoke-stream','smoke-group','market.trades.raw','capture:1','SPY',0,6,to_timestamp(60),repeat('a',64))
    ON CONFLICT(stream_id,consumer_group,input_topic,occurrence_id) DO UPDATE
      SET payload_sha256=EXCLUDED.payload_sha256 WHERE market_aggregation_identity_ledger.payload_sha256=EXCLUDED.payload_sha256
       AND market_aggregation_identity_ledger.symbol=EXCLUDED.symbol;
    GET DIAGNOSTICS changed_rows = ROW_COUNT;
    IF changed_rows <> 0 THEN RAISE EXCEPTION 'cross-symbol capture occurrence conflict was not rejected'; END IF;
    IF (SELECT processed_next_offset FROM market_aggregation_checkpoints
        WHERE stream_id='smoke-stream' AND consumer_group='smoke-group'
          AND input_topic='market.trades.raw' AND partition_id=0) <> 7 THEN
        RAISE EXCEPTION 'V015 checkpoint offset did not persist';
    END IF;
END $$;
SELECT 'PASS: V014 digest/outbox, V015 scoped checkpoints, and V016 exact bar provenance';
SQL
