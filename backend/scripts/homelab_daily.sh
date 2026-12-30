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

# The live enricher shares this job's consumer group, and both share one Finnhub quota.
# Restart only what was running, so a deliberate stop survives this job.
live_news=$(compose ps --services --status running news-ingestion news-enricher)
if [ -n "$live_news" ]; then
    # shellcheck disable=SC2086
    trap 'compose start $live_news || echo "could not restart: $live_news" >&2' EXIT
    # shellcheck disable=SC2086
    compose stop $live_news
fi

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
    -e NEWS_ENRICHER_REFRESH_SECONDS=0 -e NEWS_ENRICHER_ONCE=true -e NEWS_ENRICHER_IDLE_POLLS=10 \
    -e NEWS_TARGET_SYMBOLS="$sectors" news-enricher

bash backend/scripts/homelab_context_signals.sh "$signal_date" post_close

published=$(sql -c "SELECT count(DISTINCT symbol) FROM research_signals WHERE trading_date='$signal_date' AND run_kind='post_close' AND source_event_id IS NOT NULL")
echo "research documents for $signal_date: $published/18"
