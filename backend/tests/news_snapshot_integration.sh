#!/usr/bin/env bash
# Isolated PostgreSQL regression for the actual C++ API query. No production writes.
set -euo pipefail
command -v docker >/dev/null && command -v jq >/dev/null || exit 77
docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
api_binary=${1:?market-api binary is required}
api_port=${ARRAKIS_NEWS_QUERY_TEST_PORT:-18089}
task_tmp=$(mktemp -d)
container_id=''
api_pid=''
cat > "$task_tmp/sector_holdings.csv" <<'CSV'
sector,symbol,effective_from,available_from,effective_to,weight,source
XLK,MSFT,2026-06-30,2026-08-20,2099-12-31,25.0,SEC-fixture
XLK,NVDA,2026-08-31,2026-09-08,2099-12-31,12.0,SEC-same-day-fixture
CSV
cleanup() {
    [ -z "$api_pid" ] || kill "$api_pid" 2>/dev/null || true
    [ -z "$container_id" ] || docker rm -f "$container_id" >/dev/null
    rm -rf "$task_tmp"
}
trap cleanup EXIT
container_id=$(docker run --rm -d -e POSTGRES_PASSWORD=test-only -p 127.0.0.1::5432 postgres:16-alpine)
for _ in {1..30}; do
    docker exec "$container_id" pg_isready -U postgres >/dev/null 2>&1 && break
    sleep 1
done
pg_port=$(docker port "$container_id" 5432/tcp | sed 's/.*://')
for migration in V001__create_etf_metadata.sql V007__create_news_nlp_tables.sql \
    V009__create_research_signal_surface.sql V012__add_research_signal_event_id.sql; do
    docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -q < "$backend_root/migrations/$migration"
done
docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -q <<'SQL'
INSERT INTO etf_metadata(symbol,name,category) VALUES ('XLK','Technology','sector');
INSERT INTO etf_daily_news_features(symbol,trading_date,cutoff_timestamp,feature_schema_hash,features,article_count,coverage_status)
VALUES ('XLK','2026-09-08','2026-09-08T20:00:00Z','test-schema','{"article_count":2}',2,'complete');
INSERT INTO news_articles(article_id,canonical_url,normalized_content_hash,source_id,headline,published_at,retrieved_at)
VALUES ('eligible','https://example.com/eligible','hash1','Example','Cloud computing growth','2026-09-08T15:00:00Z','2026-09-08T15:05:00Z'),
('opening-boundary','https://example.com/boundary','hash2','Example','Semiconductor suppliers see AI demand','2026-09-08T04:00:00Z','2026-09-08T04:05:00Z'),
('too-old','https://example.com/old','hash3','Example','Prior day','2026-09-08T03:59:59Z','2026-09-08T04:05:00Z'),
('too-new','https://example.com/new','hash4','Example','After cutoff','2026-09-08T20:00:01Z','2026-09-08T20:05:00Z');
INSERT INTO news_article_entities(article_id,entity_type,entity_id) SELECT article_id,'etf','XLK' FROM news_articles;
INSERT INTO news_article_entities(article_id,entity_type,entity_id) VALUES
('eligible','company','MSFT'),('eligible','company','NVDA');
SQL
SUPABASE_DB_URL="postgresql://postgres:test-only@127.0.0.1:${pg_port}/postgres" \
ARRAKIS_ETF_UNIVERSE="$backend_root/config/etf_universe.json" \
ARRAKIS_SECTOR_HOLDINGS_HISTORY="$task_tmp/sector_holdings.csv" \
ARRAKIS_XLK_NEWS_MODEL_ENABLED=false ARRAKIS_XLK_NEWS_MODEL_VALIDATED=false ARRAKIS_MARKET_MODEL_DIR='' ARRAKIS_FEATURE_SCHEMA_HASH=test-schema \
KAFKA_BOOTSTRAP_SERVERS=127.0.0.1:1 MARKET_API_PORT="$api_port" \
"$api_binary" > "$task_tmp/api.log" 2>&1 &
api_pid=$!
for _ in {1..30}; do
    curl -fsS "http://127.0.0.1:${api_port}/health" >/dev/null 2>&1 && break
    kill -0 "$api_pid"
    sleep 1
done
url="http://127.0.0.1:${api_port}/api/v1/etfs/XLK"
curl -fsS "$url/news?date=2026-09-08" > "$task_tmp/news.json"
jq -e '[.articles[].article_id] == ["eligible","opening-boundary"]' "$task_tmp/news.json" >/dev/null
jq -e '.theme_methodology_version == "headline-body-keyword-themes-v1" and
    .theme_coverage_status == "available" and
    .dominant_themes == ["artificial_intelligence","cloud_computing","semiconductors"] and
    .articles[0].themes == [{"theme":"cloud_computing","label":"Cloud computing","matched_terms":["cloud"]}] and
    .supporting_themes[0].article_ids == ["opening-boundary"]' "$task_tmp/news.json" >/dev/null
jq -e '.articles[0].entities | sort == ["MSFT","NVDA"]' "$task_tmp/news.json" >/dev/null
jq -e '.mentioned_companies | sort == ["MSFT","NVDA"]' "$task_tmp/news.json" >/dev/null
if ! jq -e '.affected_companies == ["MSFT"] and
    .affected_holdings.status == "partial_sec_nport_symbol_mapping" and
    .affected_holdings.effective_from == "2026-06-30" and
    .affected_holdings.available_from == "2026-08-20" and
    .affected_holdings.items == [{"symbol":"MSFT","weight_percent":25,"article_ids":["eligible"]}]' \
    "$task_tmp/news.json" >/dev/null; then
    jq '{affected_companies, affected_holdings, mentioned_companies, articles: [.articles[] | {article_id, entities}]}' \
        "$task_tmp/news.json" >&2
    exit 1
fi
# The XLK prediction route must use this news snapshot, not a market-only artifact.
curl -sS "$url/prediction?date=2026-09-08" | jq -e '.error.code == "NO_VALIDATED_MODEL"' >/dev/null
# Exercise the selected artifact against a held-out row when FinBERT is available.
if [ -f "$backend_root/models/finbert/model_with_pooled_embedding.onnx" ]; then
    kill "$api_pid"
    wait "$api_pid" 2>/dev/null || true
    fixture="$backend_root/deploy/news_models/XLK.json.smoke.json"
    features=$(jq -c '.features' "$fixture")
    docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -v features="$features" -q <<'SQL'
UPDATE etf_daily_news_features SET feature_schema_hash='xlk-combined-features-v2', features=:'features'::jsonb WHERE symbol='XLK';
SQL
    expected_probability=$(jq -r '.expected_probability' "$fixture")
    docker exec -i "$container_id" psql -U postgres -v ON_ERROR_STOP=1 \
        -v expected_probability="$expected_probability" -q <<'SQL'
INSERT INTO research_signals(source_event_id,symbol,trading_date,run_kind,cutoff_timestamp,
    window_start_timestamp,coverage_status,article_count,model_validated,feature_schema_hash,document)
VALUES ('stream-fixture','XLK','2026-09-08','post_close','2026-09-08T20:00:00Z',
    '2026-09-08T04:00:00Z','complete',2,false,'xlk-combined-features-v2',
    jsonb_build_object('symbol','XLK','date','2026-09-08','run_kind','post_close',
        'window_start','2026-09-08T04:00:00Z','publication_cutoff','2026-09-08T20:00:00Z',
        'prediction',jsonb_build_object('direction','Neutral','model_direction','Bullish',
            'probability_positive_return', :'expected_probability'::double precision,
            'threshold',0.5,'model_id','XLK-finbert-xgboost-v1'),
        'model_validated',false,'prediction_status','experimental','confidence_calibrated',false,
        'feature_schema_hash','xlk-combined-features-v2',
        'model_versions',jsonb_build_object('xgboost','XLK-finbert-xgboost-v1'),
        'articles','[]'::jsonb,'research_only_disclaimer',
        'Research signals only. Not investment advice. No trades are executed by this platform.'));
SQL
    SUPABASE_DB_URL="postgresql://postgres:test-only@127.0.0.1:${pg_port}/postgres" \
    ARRAKIS_ETF_UNIVERSE="$backend_root/config/etf_universe.json" \
    ARRAKIS_NEWS_MODEL_DIR="$backend_root/deploy/news_models" \
    ARRAKIS_NEWS_MODEL_ENABLED=true \
    ARRAKIS_SECTOR_HOLDINGS_HISTORY="$task_tmp/sector_holdings.csv" \
    ARRAKIS_FINBERT_ONNX_PATH="$backend_root/models/finbert/model_with_pooled_embedding.onnx" \
    ARRAKIS_FINBERT_VOCAB_PATH="$backend_root/models/finbert/vocab.txt" \
    ARRAKIS_FINBERT_REQUIRE_EMBEDDING=1 \
    ARRAKIS_MARKET_MODEL_DIR='' ARRAKIS_FEATURE_SCHEMA_HASH=xlk-combined-features-v2 \
    KAFKA_BOOTSTRAP_SERVERS=127.0.0.1:1 MARKET_API_PORT="$api_port" \
    "$api_binary" > "$task_tmp/api.log" 2>&1 &
    api_pid=$!
    for _ in {1..30}; do
        curl -fsS "http://127.0.0.1:${api_port}/health" >/dev/null 2>&1 && break
        kill -0 "$api_pid"
        sleep 1
    done
    curl -fsS "http://127.0.0.1:${api_port}/health" |
        jq -e '.status == "ok" and .news_model_count == 11' >/dev/null
    ARRAKIS_SIGNAL_DATE=2026-09-08 ARRAKIS_SIGNAL_OUT_DIR="$task_tmp/output" \
    ARRAKIS_MARKET_API_URL="http://127.0.0.1:${api_port}" ARRAKIS_NEWS_MODEL_VALIDATED=false \
        bash "$backend_root/scripts/export_daily_signal.sh"
    jq -e --argjson expected "$(jq '.expected_probability' "$fixture")" '
        .prediction_status == "experimental" and .model_validated == false and
        .prediction.model_id == "XLK-finbert-xgboost-v1" and
        .prediction_source == "persisted_kafka_signal" and .prediction.direction == "Neutral" and
        ((.prediction.probability_positive_return - $expected) | fabs < 0.000001)
    ' "$task_tmp/output/latest.json" >/dev/null
    curl -fsS "$url/insights?date=2026-09-09&latest=true" |
        jq -e '.symbol == "XLK" and .date == "2026-09-08" and
            .prediction_status == "experimental" and .prediction.model_id == "XLK-finbert-xgboost-v1" and
            .prediction_source == "persisted_kafka_signal"' >/dev/null
    echo 'PASS: selected model matches held-out probability through database, C++ API and export'
fi
# Break only our disposable schema: database errors must be HTTP failures, not empty arrays.
docker exec "$container_id" psql -U postgres -v ON_ERROR_STOP=1 -qc 'DROP TABLE news_nlp_features'
status=$(curl -sS -o "$task_tmp/error.json" -w '%{http_code}' "$url/news?date=2026-09-08")
[ "$status" = 500 ]
echo 'PASS: citations respect daily cutoffs, SEC holdings respect filing availability, and query failures reach the caller'
