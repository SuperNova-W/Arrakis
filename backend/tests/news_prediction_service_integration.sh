#!/usr/bin/env bash
set -euo pipefail

command -v docker >/dev/null && docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
prediction_binary=${1:?news prediction service binary is required}
fixture_binary=${2:?news prediction fixture binary is required}
[ -f "$backend_root/deploy/news_models/XLK.json" ] &&
    [ -f "$backend_root/models/finbert/model_with_pooled_embedding.onnx" ] || exit 77

project="arrakis-news-prediction-${$}"
port_base=$((24000 + ($$ % 15000)))
kafka_external_port=$port_base
postgres_port=$((port_base + 1))
news_metrics_port=$((port_base + 3))
task_tmp=$(mktemp -d)
prediction_pid=''
compose=(docker compose --project-name "$project" --file "$backend_root/docker-compose.yml")

cleanup() {
    if [ -n "$prediction_pid" ]; then
        kill -TERM "$prediction_pid" 2>/dev/null || true
        wait "$prediction_pid" 2>/dev/null || true
    fi
    "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
    if [ "${ARRAKIS_KEEP_NEWS_PREDICTION_LOGS:-0}" = 1 ]; then
        echo "News prediction integration logs: $task_tmp" >&2
    else
        rm -rf "$task_tmp"
    fi
}
trap cleanup EXIT

export KAFKA_INTERNAL_HOST_PORT=$((port_base + 2))
export KAFKA_EXTERNAL_HOST_PORT=$kafka_external_port
export POSTGRES_HOST_PORT=$postgres_port
export POSTGRES_PASSWORD=arrakis-news-prediction-test-only
"${compose[@]}" up -d kafka kafka-init postgres postgres-migrations

wait_for() {
    local description=$1
    local command=$2
    for _ in $(seq 1 60); do
        if eval "$command"; then return 0; fi
        sleep 1
    done
    echo "Timed out waiting for $description" >&2
    return 1
}

wait_for 'news feature and signal topics' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list 2>/dev/null | grep -qx research.signals"
wait_for 'research-signal replay key migration' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT COUNT(*) FROM information_schema.columns WHERE table_name='research_signals' AND column_name='source_event_id'\" 2>/dev/null | grep -qx 1"

"${compose[@]}" exec -i -T postgres psql -U market_app -d market_data -v ON_ERROR_STOP=1 -q <<'SQL'
INSERT INTO news_articles(article_id,canonical_url,normalized_content_hash,source_id,headline,body,published_at,retrieved_at)
VALUES ('citation-fixture','https://example.com/citation-fixture','news-prediction-fixture-hash',
        'fixture-source','Microsoft cloud software test article','',
        '2023-12-28T19:00:00Z','2023-12-28T19:01:00Z');
INSERT INTO news_article_entities(article_id,entity_type,entity_id)
VALUES ('citation-fixture','etf','XLK'),('citation-fixture','company','MSFT');
INSERT INTO news_nlp_features(article_id,model_version,tokenizer_version,positive_probability,
                              neutral_probability,negative_probability,sentiment_score,pooled_embedding,
                              feature_schema_hash)
VALUES ('citation-fixture','finbert-v1','finbert-tokenizer-v1',0.5,0.3,0.2,0.3,
        '[0,0,0,0,0,0,0,0]'::jsonb,'xlk-news-features-v1');
SQL

KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
SUPABASE_DB_URL="postgresql://market_app:arrakis-news-prediction-test-only@127.0.0.1:${postgres_port}/market_data" \
NEWS_PREDICTION_SYMBOLS=XLK \
NEWS_PREDICTION_METRICS_PORT="$news_metrics_port" \
ARRAKIS_NEWS_MODEL_DIR="$backend_root/deploy/news_models" \
ARRAKIS_FINBERT_ONNX_PATH="$backend_root/models/finbert/model_with_pooled_embedding.onnx" \
ARRAKIS_FINBERT_VOCAB_PATH="$backend_root/models/finbert/vocab.txt" \
ARRAKIS_SECTOR_HOLDINGS_HISTORY="$backend_root/data/metadata/sector_holdings_history.csv" \
"$prediction_binary" > "$task_tmp/prediction.log" 2>&1 &
prediction_pid=$!
wait_for 'prediction service startup' "grep -q '\"event\":\"started\"' '$task_tmp/prediction.log'"

"$fixture_binary" "localhost:$kafka_external_port" "$backend_root/deploy/news_models/XLK.json.smoke.json"
wait_for 'daily-feature-to-signal checkpoint latency histogram' \
    "curl -fsS http://127.0.0.1:$news_metrics_port/metrics 2>/dev/null | grep -q '^news_prediction_daily_feature_to_signal_checkpoint_seconds_count 1$'"
"${compose[@]}" exec -i -T postgres psql -U market_app -d market_data -Atq <<'SQL' | grep -qx '1|false|Neutral|1'
SELECT COUNT(*) || '|' || BOOL_AND(model_validated)::text || '|' ||
       MIN(document->'prediction'->>'direction') || '|' ||
       MIN(jsonb_array_length(document->'articles'))
FROM research_signals
WHERE source_event_id='news-prediction-integration-fixture:XLK-finbert-xgboost-v1';
SQL

"${compose[@]}" exec -i -T postgres psql -U market_app -d market_data -Atq <<'SQL' | grep -qx '1'
SELECT (abs((document #>> '{prediction,uncalibrated_signal_strength}')::double precision -
            abs((document #>> '{prediction,probability_positive_return}')::double precision -
                (document #>> '{prediction,threshold}')::double precision)) < 1e-12)::int
FROM research_signals
WHERE source_event_id='news-prediction-integration-fixture:XLK-finbert-xgboost-v1';
SQL

"${compose[@]}" exec -i -T postgres psql -U market_app -d market_data -Atq <<'SQL' | grep -qx '1'
SELECT (COUNT(*) = 1
    AND BOOL_AND(document->'affected_holdings'->>'status' = 'partial_sec_nport_symbol_mapping')
    AND BOOL_AND(document->'affected_companies' @> '["MSFT"]'::jsonb)
    AND BOOL_AND(document #>> '{affected_holdings,items,0,symbol}' = 'MSFT')
    AND BOOL_AND((document #>> '{affected_holdings,items,0,weight_percent}')::numeric
                 BETWEEN 22.8366 AND 22.8367)
    AND BOOL_AND(document->>'theme_methodology_version' = 'headline-body-keyword-themes-v1')
    AND BOOL_AND(document->>'theme_coverage_status' = 'available')
    AND BOOL_AND(document->'dominant_themes' @> '["cloud_computing"]'::jsonb)
    AND BOOL_AND(document #>> '{supporting_themes,0,article_ids,0}' = 'citation-fixture'))::int
FROM research_signals
WHERE source_event_id='news-prediction-integration-fixture:XLK-finbert-xgboost-v1';
SQL

kill -TERM "$prediction_pid"
wait "$prediction_pid" 2>/dev/null || true
prediction_pid=''
echo 'PASS: versioned daily features inferred, cited, persisted, and published through Kafka'
