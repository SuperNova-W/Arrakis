#!/usr/bin/env bash
# Save each night's company news, so sentiment can later be tested on what was known at the time.
# The free news history is only about a year long and stories can be edited, so nights not saved are lost.
# Scores are not stored: every scoring model is frozen, so scoring a saved story later gives the same answer.
# Output is private provider data: news-archive/YYYY-MM-DD.jsonl.gz, one story per line, `seen` = when we fetched it.
# Consecutive nights overlap by a day; drop duplicates by symbol and id, keeping the first `seen`.
set -euo pipefail
umask 077

app_dir=${ARRAKIS_APP_DIR:-$(cd "$(dirname "$0")/../.." && pwd)}
cd "$app_dir"
exec 9>"$app_dir/.news-archive.lock"
flock -n 9 || { echo "another run is active" >&2; exit 0; }

out=$app_dir/news-archive
mkdir -p "$out"
today=$(date -u +%F)
last=$(find "$out" -name '????-??-??.jsonl.gz' -printf '%f\n' | sort | grep -v "^$today" | tail -1 | cut -c1-10 || true)
from=$(date -u -d "${last:-$today - 6 days} - 1 day" +%F)
key=$(sed -n 's/^FINNHUB_API_KEY=//p' homelab.env)
[ -n "$key" ] || { echo "FINNHUB_API_KEY is missing" >&2; exit 1; }
read -r -d '' -a symbols < <(cat "${NEWS_ARCHIVE_SYMBOLS:-backend/config/news_archive_symbols.txt}"; printf '\0')
tmp=$(mktemp -d "$out/.run.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# get SYMBOL FROM TO -> $tmp/page.json; the key goes through a file descriptor so it never shows in `ps`.
get() {
    local try
    for try in 1 2 3; do
        sleep "${NEWS_ARCHIVE_PAUSE:-2.5}"   # the live services share the 60-a-minute quota
        if curl -fsS --max-time 40 -A research-client -o "$tmp/page.json" \
            -K <(printf 'header = "X-Finnhub-Token: %s"\n' "$key") \
            "https://finnhub.io/api/v1/company-news?symbol=$1&from=$2&to=$3" 2>"$tmp/error" \
            && jq -e 'type == "array"' "$tmp/page.json" >/dev/null 2>&1; then return 0; fi
        sleep $((try * 20))
    done
    echo "$1 $2..$3 failed: $(head -c 200 "$tmp/error")" >&2
    return 1
}
keep() {
    jq -c --arg s "$1" --argjson seen "$(date -u +%s)" \
        '.[] | {s: $s, id, datetime, seen: $seen, source, headline, summary: (.summary // "")[:500], url}' \
        "$tmp/page.json" >> "$tmp/stories.jsonl"
}

: > "$tmp/stories.jsonl"
failed=0
for s in "${symbols[@]}"; do
    get "$s" "$from" "$today" || { failed=$((failed + 1)); continue; }
    # A response holds at most about 250 stories and drops the oldest, so ask again one day at a time.
    if [ "$(jq length "$tmp/page.json")" -ge 200 ]; then
        day=$from
        while [[ ! $day > $today ]]; do
            get "$s" "$day" "$day" || { failed=$((failed + 1)); break; }
            if [ "$(jq length "$tmp/page.json")" -ge 245 ]; then echo "$s $day hit the size limit; its oldest stories are missing"; fi
            keep "$s"
            day=$(date -u -d "$day + 1 day" +%F)
        done
    else
        keep "$s"
    fi
done

# Without a file for tonight, the next run reaches back to the last good night.
if [ $((failed * 10)) -gt "${#symbols[@]}" ]; then echo "$failed of ${#symbols[@]} symbols failed; nothing saved" >&2; exit 1; fi
gzip -c "$tmp/stories.jsonl" > "$tmp/done.gz"
mv "$tmp/done.gz" "$out/$today.jsonl.gz"
echo "$today: $(wc -l < "$tmp/stories.jsonl") stories since $from for ${#symbols[@]} symbols, $failed failed, $(du -h "$out/$today.jsonl.gz" | cut -f1)"
