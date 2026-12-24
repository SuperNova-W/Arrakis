#!/usr/bin/env bash
set -euo pipefail

command -v docker >/dev/null && command -v jq >/dev/null && command -v npm >/dev/null || exit 77
docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$backend_root"
frontend_root=$(cd -- "$backend_root/../frontend" && pwd)
[ -x "$frontend_root/node_modules/.bin/vite" ] || exit 77
market_ingestion=${1:?market-ingestion binary is required}
bar_aggregator=${2:?bar-aggregator binary is required}
feature_engine=${3:?feature-engine binary is required}
daily_bar_loader=${4:?daily-bar-loader binary is required}
news_ingestion=${5:?news-ingestion binary is required}
news_enricher=${6:?news-enricher binary is required}
news_prediction=${7:?news-prediction-service binary is required}
market_api=${8:?market-api binary is required}
[ -f "$backend_root/models/finbert/model_with_pooled_embedding.onnx" ] &&
    [ -f "$backend_root/deploy/news_models/XLK.json" ] || exit 77

project="arrakis-product-e2e-${$}"
port_base=$((27000 + ($$ % 8000)))
kafka_internal_port=$port_base
kafka_external_port=$((port_base + 1))
postgres_port=$((port_base + 2))
bar_metrics_port=$((port_base + 3))
feature_metrics_port=$((port_base + 4))
api_port=$((port_base + 5))
ui_port=$((port_base + 7))
task_tmp=$(mktemp -d)
bar_pid=''
feature_pid=''
prediction_pid=''
api_pid=''
ui_pid=''
compose=(docker compose --project-name "$project" --file "$backend_root/docker-compose.yml")
trading_date=2023-12-28
cutoff_unix_ms=1703797200000

stop_pid() {
    local pid=$1
    [ -z "$pid" ] && return 0
    kill -TERM "$pid" 2>/dev/null || true
    for _ in {1..20}; do
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.25
    done
    kill -KILL "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}

cleanup() {
    local status=$?
    stop_pid "$api_pid"
    stop_pid "$ui_pid"
    stop_pid "$prediction_pid"
    stop_pid "$feature_pid"
    stop_pid "$bar_pid"
    "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
    if [ "${ARRAKIS_KEEP_PRODUCT_E2E_LOGS:-0}" = 1 ] || [ "$status" -ne 0 ]; then
        echo "Market/news product integration logs: $task_tmp" >&2
        if [ "$status" -ne 0 ]; then
            for log in "$task_tmp"/*.log; do
                [ -f "$log" ] || continue
                echo "--- $(basename "$log") ---" >&2
                tail -n 100 "$log" >&2 || true
            done
        fi
    else
        rm -rf "$task_tmp"
    fi
    exit "$status"
}
trap cleanup EXIT

export KAFKA_INTERNAL_HOST_PORT=$kafka_internal_port
export KAFKA_EXTERNAL_HOST_PORT=$kafka_external_port
export POSTGRES_HOST_PORT=$postgres_port
export POSTGRES_PASSWORD=arrakis-product-e2e-test-only
"${compose[@]}" up -d kafka kafka-init postgres postgres-migrations

wait_for() {
    local description=$1
    local command=$2
    for _ in {1..90}; do
        if eval "$command"; then return 0; fi
        sleep 1
    done
    echo "Timed out waiting for $description" >&2
    return 1
}

wait_for 'Kafka topics' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list 2>/dev/null | grep -qx research.signals"
wait_for 'database migrations' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT to_regclass('public.research_signals')\" 2>/dev/null | grep -qx research_signals"

db_env=(POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data
        POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-product-e2e-test-only POSTGRES_SSLMODE=disable)
env "${db_env[@]}" "$daily_bar_loader" "$backend_root/data/history" \
    XLC XLY XLP XLE XLF XLV XLI XLB XLRE XLK XLU SPY QQQ IWM TLT HYG GLD USO \
    > "$task_tmp/daily-bars.log" 2>&1
# Remove the fixture session's preloaded close so the point-in-time model join must
# reconstruct that session from the XLK and SPY bars produced by Kafka.
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -v ON_ERROR_STOP=1 \
    -c "DELETE FROM etf_bars_daily WHERE symbol IN ('XLK','SPY') AND trading_date='$trading_date'" \
    > "$task_tmp/remove-fixture-session-bars.log" 2>&1

sed "s/\"metrics_port\":9102/\"metrics_port\":$bar_metrics_port/" \
    "$backend_root/config/bar_aggregator.json" > "$task_tmp/bar.json"
cp "$backend_root/config/etf_universe.json" "$task_tmp/etf_universe.json"
sed "s/\"metrics_port\":9103/\"metrics_port\":$feature_metrics_port/" \
    "$backend_root/config/feature_engine.json" |
    sed 's/"context_wait_timeout_seconds":10/"context_wait_timeout_seconds":30/' > "$task_tmp/feature.json"
sed "s/\"metrics_port\":9101/\"metrics_port\":$((port_base + 6))/" \
    "$backend_root/config/ingestion.json" > "$task_tmp/ingestion.json"

env "${db_env[@]}" KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    ARRAKIS_STAGE_TRACE="$task_tmp/bar-trace.jsonl" ARRAKIS_TRACE_SOURCE=synthetic \
    ARRAKIS_BAR_CONFIG="$task_tmp/bar.json" "$bar_aggregator" > "$task_tmp/bar.log" 2>&1 &
bar_pid=$!
env "${db_env[@]}" KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    ARRAKIS_STAGE_TRACE="$task_tmp/feature-trace.jsonl" ARRAKIS_TRACE_SOURCE=synthetic \
    ARRAKIS_FEATURE_CONFIG="$task_tmp/feature.json" "$feature_engine" > "$task_tmp/feature.log" 2>&1 &
feature_pid=$!

env KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    ARRAKIS_INGESTION_CONFIG="$task_tmp/ingestion.json" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$task_tmp/market-ingestion-spool" \
    ARRAKIS_STAGE_TRACE="$task_tmp/ingestion-trace.jsonl" ARRAKIS_TRACE_SOURCE=synthetic \
    "$market_ingestion" --fixture "$backend_root/tests/fixtures/finnhub_market_e2e.jsonl" \
    > "$task_tmp/market-ingestion.log" 2>&1

wait_for 'all fixture trades aggregated into XLK bars' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT COUNT(*) FROM etf_bars_5m WHERE symbol='XLK' AND bar_start='2023-12-28T19:30:00Z'::timestamptz\" 2>/dev/null | grep -qx 1"
wait_for 'aligned feature checkpoints for the 18-symbol stream' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time='2023-12-28T19:35:00Z'::timestamptz\" 2>/dev/null | grep -qx 18"

env KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    "$news_ingestion" --fixture "$backend_root/tests/fixtures/xlk_news_e2e.jsonl" \
    > "$task_tmp/news-ingestion.log" 2>&1

env "${db_env[@]}" KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    NEWS_DAILY_FEATURES_TOPIC=news.daily.features RESEARCH_SIGNALS_TOPIC=research.signals \
    NEWS_PREDICTION_SYMBOLS=XLK NEWS_PREDICTION_CONSUMER_GROUP="$project-prediction" \
    ARRAKIS_STAGE_TRACE="$task_tmp/news-prediction-trace.jsonl" ARRAKIS_TRACE_SOURCE=synthetic \
    ARRAKIS_NEWS_MODEL_DIR="$backend_root/deploy/news_models" \
    ARRAKIS_FINBERT_ONNX_PATH="$backend_root/models/finbert/model_with_pooled_embedding.onnx" \
    ARRAKIS_FINBERT_VOCAB_PATH="$backend_root/models/finbert/vocab.txt" \
    ARRAKIS_SECTOR_HOLDINGS_HISTORY="$backend_root/data/metadata/sector_holdings_history.csv" \
    "$news_prediction" > "$task_tmp/news-prediction.log" 2>&1 &
prediction_pid=$!
wait_for 'news prediction service startup' "grep -q '\"event\":\"started\"' '$task_tmp/news-prediction.log'"

env "${db_env[@]}" KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    MARKET_RAW_TOPIC=market.raw.trades MARKET_API_CONSUMER_GROUP="$project-api" \
    MARKET_API_PORT="$api_port" ARRAKIS_ETF_UNIVERSE="$backend_root/config/etf_universe.json" \
    ARRAKIS_NEWS_MODEL_DIR="$backend_root/deploy/news_models" ARRAKIS_NEWS_MODEL_ENABLED=true \
    ARRAKIS_MARKET_MODEL_DIR="$backend_root/deploy/market_models" \
    ARRAKIS_SECTOR_HOLDINGS_HISTORY="$backend_root/data/metadata/sector_holdings_history.csv" \
    ARRAKIS_FINBERT_ONNX_PATH="$backend_root/models/finbert/model_with_pooled_embedding.onnx" \
    ARRAKIS_FINBERT_VOCAB_PATH="$backend_root/models/finbert/vocab.txt" \
    "$market_api" > "$task_tmp/api.log" 2>&1 &
api_pid=$!
wait_for 'market API health endpoint' "curl -fsS 'http://127.0.0.1:$api_port/health' >/dev/null"

(cd "$frontend_root" && env \
    VITE_MARKET_API_BASE_URL=/api/v1 VITE_MARKET_API_WS_URL=/ws/v1/market \
    VITE_MARKET_API_PROXY_TARGET="http://127.0.0.1:$api_port" \
    npm run dev -- --host 127.0.0.1 --port "$ui_port" --strictPort) \
    > "$task_tmp/ui.log" 2>&1 &
ui_pid=$!
wait_for 'frontend dev server' "curl -fsS 'http://127.0.0.1:$ui_port/' | grep -q '<div id=\"root\">'"

env "${db_env[@]}" KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    NEWS_TARGET_SYMBOLS=XLK NEWS_RAW_TOPIC=news.raw.articles \
    NEWS_DAILY_FEATURES_TOPIC=news.daily.features \
    NEWS_PREDICTION_CUTOFF_UNIX_MS="$cutoff_unix_ms" \
    NEWS_PREDICTION_CUTOFF_ISO=2023-12-28T21:00:00Z NEWS_TRADING_DATE="$trading_date" \
    NEWS_ENRICHER_ONCE=true NEWS_ENRICHER_IDLE_POLLS=10 \
    ARRAKIS_FINBERT_ONNX_PATH="$backend_root/models/finbert/model_with_pooled_embedding.onnx" \
    ARRAKIS_FINBERT_VOCAB_PATH="$backend_root/models/finbert/vocab.txt" \
    "$news_enricher" > "$task_tmp/news-enricher.log" 2>&1

wait_for 'durable Kafka research signal for the replay date' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT COUNT(*) FROM research_signals WHERE symbol='XLK' AND trading_date='$trading_date' AND source_event_id IS NOT NULL\" 2>/dev/null | grep -qx 1"
wait_for 'daily model features reflect streamed XLK and SPY bars' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT (abs((SELECT (features->>'ret_1')::double precision FROM etf_daily_news_features WHERE symbol='XLK' AND trading_date='$trading_date') - ((SELECT close FROM etf_bars_5m WHERE symbol='XLK' AND (bar_end AT TIME ZONE 'America/New_York')::date='$trading_date' ORDER BY bar_end DESC LIMIT 1) / (SELECT close FROM etf_bars_daily WHERE symbol='XLK' AND trading_date<'$trading_date' ORDER BY trading_date DESC LIMIT 1) - 1.0)) < 1e-8 AND abs((SELECT (features->>'spy_ret_1')::double precision FROM etf_daily_news_features WHERE symbol='XLK' AND trading_date='$trading_date') - ((SELECT close FROM etf_bars_5m WHERE symbol='SPY' AND (bar_end AT TIME ZONE 'America/New_York')::date='$trading_date' ORDER BY bar_end DESC LIMIT 1) / (SELECT close FROM etf_bars_daily WHERE symbol='SPY' AND trading_date<'$trading_date' ORDER BY trading_date DESC LIMIT 1) - 1.0)) < 1e-8)\" 2>/dev/null | grep -qx t"

curl -fsS "http://127.0.0.1:$api_port/api/v1/etfs/XLK/intraday?interval=5m&date=$trading_date" \
    > "$task_tmp/market.json"
jq -e '.symbol == "XLK" and .interval == "5m" and
    any(.data[]; .open == 71 and .close == 71.01 and .trade_count == 2)' \
    "$task_tmp/market.json" >/dev/null

curl -fsS "http://127.0.0.1:$api_port/api/v1/etfs/XLK/insights?date=$trading_date" \
    > "$task_tmp/insights.json"
jq -e '.symbol == "XLK" and .date == "2023-12-28" and
    .prediction_source == "persisted_kafka_signal" and
    .prediction.model_id == "XLK-finbert-xgboost-v1" and .prediction.direction == "Neutral" and
    ((.prediction | (.uncalibrated_signal_strength - ((.probability_positive_return - .threshold) | if . < 0 then -. else . end)) | fabs) < 1e-12) and
    .prediction_status == "experimental" and .confidence_calibrated == false and
    any(.articles[]; .url == "https://fixture.local/articles/xlk-cloud-demand-20231228")' \
    "$task_tmp/insights.json" >/dev/null

curl -fsS "http://127.0.0.1:$ui_port/api/v1/etfs/XLK/intraday?interval=5m&date=$trading_date" \
    > "$task_tmp/proxied-market.json"
jq -e '.symbol == "XLK" and .interval == "5m" and
    any(.data[]; .open == 71 and .close == 71.01 and .trade_count == 2)' \
    "$task_tmp/proxied-market.json" >/dev/null
curl -fsS "http://127.0.0.1:$ui_port/api/v1/etfs/XLK/insights?date=$trading_date" \
    > "$task_tmp/proxied-insights.json"
jq -e '.prediction_source == "persisted_kafka_signal" and
    .prediction.model_id == "XLK-finbert-xgboost-v1" and
    .prediction_status == "experimental" and .confidence_calibrated == false' \
    "$task_tmp/proxied-insights.json" >/dev/null

echo 'PASS: Finnhub fixture trades flowed through Kafka, aggregation, aligned features, PostgreSQL, and market API; point-in-time news flowed through FinBERT, XGBoost, durable signal storage, citations, and the frontend API proxy.'
