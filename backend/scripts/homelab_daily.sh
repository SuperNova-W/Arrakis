#!/usr/bin/env bash
# Post-close research publication for the homelab Compose deployment.
# Usage: homelab_daily.sh [YYYY-MM-DD]   (defaults to today in New York)
set -euo pipefail

app_dir=$(cd "$(dirname "$0")/../.." && pwd)
cd "$app_dir"
exec 9>"$app_dir/.daily.lock"
flock -n 9 || { echo "another run is active" >&2; exit 0; }

compose() {
    docker compose -p arrakis --env-file homelab.env \
        -f backend/docker-compose.yml -f backend/docker-compose.homelab.yml "$@" </dev/null
}
sql() { docker exec -i arrakis-postgres-1 psql -X -v ON_ERROR_STOP=1 -U market_app -d market_data -tA "$@"; }

signal_date=${1:-$(TZ=America/New_York date +%F)}
cutoff=$(TZ=America/New_York date -d "$signal_date 16:00:00" +%s)
window_start=$(TZ=America/New_York date -d "$signal_date 00:00:00" +%s)
if [ "$(date +%s)" -lt "$cutoff" ]; then echo "$signal_date has not closed yet"; exit 0; fi
if [ "$(TZ=America/New_York date -d "$signal_date" +%u)" -gt 5 ]; then echo "weekend"; exit 0; fi
cutoff_iso=$(date -u -d "@$cutoff" +%FT%TZ)
window_iso=$(date -u -d "@$window_start" +%FT%TZ)
history_end=$(date -u -d "@$((window_start + 36 * 3600))" +%FT%TZ)

sectors="XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY"
context="SPY QQQ IWM TLT HYG GLD USO"

for symbol in $sectors $context; do
    compose run --rm --no-deps -T --user "$(id -u):$(id -g)" \
        -v "$app_dir/backend/data/history:/history" -e FINNHUB_API_KEY="$(sed -n 's/^FINNHUB_API_KEY=//p' homelab.env)" \
        --entrypoint /opt/arrakis/fetch-historical-data daily-bar-loader \
        --symbol "$symbol" --resolution D --start 2019-01-01T00:00:00Z --end "$history_end" --output /history
done
compose run --rm -T daily-bar-loader

have=$(sql -c "SELECT count(DISTINCT symbol) FROM etf_bars_daily WHERE trading_date='$signal_date'")
if [ "$have" -lt 18 ]; then echo "only $have of 18 bars for $signal_date (holiday or lagging data); nothing published"; exit 0; fi

for symbol in $sectors; do
    compose run --rm -T -e NEWS_POLL_LOOKBACK_DAYS=3 -e NEWS_TRADING_DATE="$signal_date" \
        news-ingestion /opt/arrakis/news-ingestion --finnhub-once "$symbol"
done

compose run --rm -T \
    -e NEWS_TRADING_DATE="$signal_date" \
    -e NEWS_PREDICTION_CUTOFF_UNIX_MS="$((cutoff * 1000))" \
    -e NEWS_PREDICTION_CUTOFF_ISO="$cutoff_iso" \
    -e NEWS_PREDICTION_WINDOW_START_UNIX_MS="$((window_start * 1000))" \
    -e NEWS_ENRICHER_ONCE=true -e NEWS_ENRICHER_IDLE_POLLS=10 \
    -e NEWS_TARGET_SYMBOLS="$sectors" news-enricher

# Context ETFs: market-only models, exported through the API and stored directly.
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
ARRAKIS_MARKET_API_URL="http://127.0.0.1:$(sed -n 's/^ARRAKIS_HOMELAB_PORT=//p' homelab.env)" \
ARRAKIS_SIGNAL_SYMBOLS="$context" ARRAKIS_SIGNAL_DATE="$signal_date" ARRAKIS_SIGNAL_OUT_DIR="$out" \
ARRAKIS_SIGNAL_RUN_KIND=post_close ARRAKIS_SIGNAL_WINDOW_START_ISO="$window_iso" \
ARRAKIS_SIGNAL_CUTOFF_ISO="$cutoff_iso" GITHUB_SHA=homelab GITHUB_REPOSITORY=homelab \
    bash backend/scripts/export_market_signals.sh

for symbol in $context; do
    doc=$(cat "$out/$symbol-$signal_date.json")
    sql -v symbol="$symbol" -v d="$signal_date" -v cutoff="$cutoff_iso" -v ws="$window_iso" -v doc="$doc" <<'SQL'
INSERT INTO research_signals (source_event_id, symbol, trading_date, generated_at, run_kind,
    cutoff_timestamp, window_start_timestamp, coverage_status, article_count, model_validated,
    feature_schema_hash, document)
SELECT 'homelab:' || :'symbol' || ':' || :'d', :'symbol', :'d'::date, (j->>'generated_at')::timestamptz,
    'post_close', :'cutoff'::timestamptz, :'ws'::timestamptz, j->>'coverage_status', 0,
    COALESCE((j->>'model_validated')::boolean, false), j->>'feature_schema_hash', j
FROM (SELECT :'doc'::jsonb AS j) s
ON CONFLICT (source_event_id) WHERE source_event_id IS NOT NULL DO UPDATE SET
    generated_at = EXCLUDED.generated_at, document = EXCLUDED.document;
SQL
done

published=$(sql -c "SELECT count(DISTINCT symbol) FROM research_signals WHERE trading_date='$signal_date' AND source_event_id IS NOT NULL")
echo "research documents for $signal_date: $published/18"
