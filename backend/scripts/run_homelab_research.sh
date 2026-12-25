#!/usr/bin/env bash
set -euo pipefail
umask 077

cd "$(dirname "$0")/../.."
exec 9>./research.lock
flock -n 9 || exit 0

signal_date=$(TZ=America/New_York date +%F)
weekday=$(TZ=America/New_York date +%u)
local_time=$(TZ=America/New_York date +%H%M)
if (( weekday > 5 || 10#$local_time < 1615 )); then
  exit 0
fi
if [[ -f research.last-success && $(<research.last-success) == "$signal_date" ]]; then
  exit 0
fi

compose=(docker compose -p arrakis --env-file homelab.env
  -f backend/docker-compose.yml -f backend/docker-compose.homelab.yml)
sectors="XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY"
symbols="$sectors SPY QQQ IWM TLT HYG GLD USO"
window_start=$(TZ=America/New_York date -d "$signal_date 00:00:00" +%s)
cutoff=$(TZ=America/New_York date -d "$signal_date 16:00:00" +%s)
history_end=$(date -u -d "@$((window_start + 36 * 3600))" +%FT%TZ)
history_dir=$(mktemp -d "$PWD/.research-bars.XXXXXXXX")
trap 'rm -rf -- "$history_dir"' EXIT

query() {
  "${compose[@]}" exec -T postgres sh -ec \
    'psql -X -v ON_ERROR_STOP=1 -At -U "$POSTGRES_USER" -d "$POSTGRES_DB" "$@"' sh "$@"
}

printf 'Refreshing daily bars for %s\n' "$signal_date"
"${compose[@]}" run --rm --no-deps -T \
  --entrypoint /bin/bash -v "$history_dir:/research" -e "HISTORY_END=$history_end" \
  -e "RESEARCH_SYMBOLS=$symbols" news-ingestion -euc '
    : "${FINNHUB_API_KEY:?FINNHUB_API_KEY is missing}"
    for symbol in $RESEARCH_SYMBOLS; do
      timeout 90 /opt/arrakis/fetch-historical-data --symbol "$symbol" --resolution D \
        --start 2019-01-01T00:00:00Z --end "$HISTORY_END" --output /research
    done
  '
"${compose[@]}" run --rm --no-deps -T \
  -v "$history_dir:/research:ro" daily-bar-loader /opt/arrakis/daily-bar-loader /research
missing=$(query -c "
  SELECT string_agg(wanted.symbol, ' ' ORDER BY wanted.symbol)
  FROM unnest(string_to_array('$symbols', ' ')) AS wanted(symbol)
  WHERE NOT EXISTS (
    SELECT FROM etf_bars_daily
    WHERE symbol = wanted.symbol AND trading_date = '$signal_date'
  )")
if [[ -n "$missing" ]]; then
  printf 'Waiting for completed %s bars for %s\n' "$signal_date" "$missing"
  exit 0
fi

"${compose[@]}" run --rm --no-deps -T -e "NEWS_TRADING_DATE=$signal_date" \
  -e "RESEARCH_SECTORS=$sectors" --entrypoint /bin/bash news-ingestion -euc '
    for symbol in $RESEARCH_SECTORS; do
      timeout --signal=INT --kill-after=30s 600 /opt/arrakis/news-ingestion --finnhub-once "$symbol"
    done
  '
"${compose[@]}" run --rm --no-deps -T \
  -e "NEWS_TARGET_SYMBOLS=$sectors" \
  -e "NEWS_TRADING_DATE=$signal_date" \
  -e "NEWS_PREDICTION_CUTOFF_UNIX_MS=$((cutoff * 1000))" \
  -e "NEWS_PREDICTION_CUTOFF_ISO=$(date -u -d "@$cutoff" +%FT%TZ)" \
  -e "NEWS_PREDICTION_WINDOW_START_UNIX_MS=$((window_start * 1000))" \
  -e NEWS_ENRICHER_ONCE=true -e ARRAKIS_FINBERT_MAX_TOKENS=64 \
  news-enricher timeout --signal=INT --kill-after=30s 900 /opt/arrakis/news-enricher

for attempt in {1..12}; do
  count=$(query -c "
    SELECT count(DISTINCT symbol) FROM research_signals
    WHERE trading_date = '$signal_date' AND run_kind = 'post_close'
      AND source_event_id IS NOT NULL AND symbol = ANY(string_to_array('$sectors', ' '))
  ")
  if [[ "$count" == 11 ]]; then
    printf '%s\n' "$signal_date" > research.last-success
    printf 'Verified %s sector research signals for %s\n' "$count" "$signal_date"
    exit 0
  fi
  sleep 5
done
printf 'Expected 11 persisted sector signals for %s, got %s\n' "$signal_date" "$count" >&2
exit 1
