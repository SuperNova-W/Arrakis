#!/usr/bin/env bash
# Publishes market-only predictions for the 7 context ETFs from the API's current features.
# Usage: homelab_context_signals.sh live                 # cron, every 5 minutes; no-op when closed
#        homelab_context_signals.sh YYYY-MM-DD post_close # called by homelab_daily.sh
set -euo pipefail

app_dir=$(cd "$(dirname "$0")/../.." && pwd)
cd "$app_dir"
sql() { docker exec -i arrakis-postgres-1 psql -X -v ON_ERROR_STOP=1 -U market_app -d market_data -tA "$@"; }
context="SPY QQQ IWM TLT HYG GLD USO"

if [ "${1:?usage: live | YYYY-MM-DD post_close}" = live ]; then
    exec 9>"$app_dir/.context.lock"
    flock -n 9 || exit 0
    signal_date=$(TZ=America/New_York date +%F)
    run_kind=intraday
    clock=$(TZ=America/New_York date +%H%M)
    if [ "$(TZ=America/New_York date +%u)" -gt 5 ] || [ "$clock" -lt 0930 ] || [ "$clock" -ge 1600 ]; then exit 0; fi
    # Holidays and a stalled feed have no fresh bars; keep the last published prediction then.
    ready=$(sql -c "SELECT count(DISTINCT symbol) FROM etf_bars_5m WHERE bar_end > now() - interval '15 minutes'
                    AND symbol = ANY(string_to_array('$context', ' '))")
    if [ "$ready" -lt 7 ]; then exit 0; fi
    cutoff_iso=$(date -u +%FT%TZ)
    event_suffix=":intraday:$(date -u +%H%M)"
else
    signal_date=$1
    run_kind=${2:?run kind is required}
    [ "$run_kind" = post_close ] || { echo "run kind must be post_close" >&2; exit 2; }
    cutoff_iso=$(date -u -d "@$(TZ=America/New_York date -d "$signal_date 16:00:00" +%s)" +%FT%TZ)
    event_suffix=""
fi
window_iso=$(date -u -d "@$(TZ=America/New_York date -d "$signal_date 00:00:00" +%s)" +%FT%TZ)

out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
ARRAKIS_MARKET_API_URL="http://127.0.0.1:$(sed -n 's/^ARRAKIS_HOMELAB_PORT=//p' homelab.env)" \
ARRAKIS_SIGNAL_SYMBOLS="$context" ARRAKIS_SIGNAL_DATE="$signal_date" ARRAKIS_SIGNAL_OUT_DIR="$out" \
ARRAKIS_SIGNAL_RUN_KIND="$run_kind" ARRAKIS_SIGNAL_WINDOW_START_ISO="$window_iso" \
ARRAKIS_SIGNAL_CUTOFF_ISO="$cutoff_iso" GITHUB_SHA=homelab GITHUB_REPOSITORY=homelab \
    bash backend/scripts/export_market_signals.sh

for symbol in $context; do
    doc=$(cat "$out/$symbol-$signal_date.json")
    sql -v symbol="$symbol" -v d="$signal_date" -v cutoff="$cutoff_iso" -v ws="$window_iso" \
        -v kind="$run_kind" -v suffix="$event_suffix" -v doc="$doc" <<'SQL'
INSERT INTO research_signals (source_event_id, symbol, trading_date, generated_at, run_kind,
    cutoff_timestamp, window_start_timestamp, coverage_status, article_count, model_validated,
    feature_schema_hash, document)
SELECT 'homelab:' || :'symbol' || ':' || :'d' || :'suffix', :'symbol', :'d'::date,
    (j->>'generated_at')::timestamptz, :'kind', :'cutoff'::timestamptz, :'ws'::timestamptz,
    j->>'coverage_status', 0, COALESCE((j->>'model_validated')::boolean, false),
    j->>'feature_schema_hash', j
FROM (SELECT :'doc'::jsonb AS j) s
ON CONFLICT (source_event_id) WHERE source_event_id IS NOT NULL DO UPDATE SET
    generated_at = EXCLUDED.generated_at, document = EXCLUDED.document;
SQL
done
