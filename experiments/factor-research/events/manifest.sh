#!/usr/bin/env bash
# Writes data_dir/manifest.json: sources, terms, row counts and SHA-256 of raw inputs and panels.
set -euo pipefail
data=${1:?data directory required}
raw_entries=$(cd "$data" && find raw -type f ! -name '*.tmp' -print | LC_ALL=C sort | while IFS= read -r f; do
  printf '    "%s": "%s",\n' "$f" "$(shasum -a 256 "$data/$f" | awk '{print $1}')"
done | sed '$ s/,$//')
panel_dev_rows=$(($(wc -l < "$data/panel_dev.csv") - 1))
panel_later_rows=$(($(wc -l < "$data/panel_later.csv") - 1))
text_rows=$(($(wc -l < "$data/raw/fed_text.csv") - 1))
cat > "$data/manifest.json" <<JSON
{
  "family": "events",
  "builder": "experiments/factor-research/events (events_factor, score_text)",
  "written_utc": "$(date -u +%Y-%m-%dT%H:%M:%SZ)",
  "sources": [
    "https://www.federalreserve.gov/monetarypolicy/fomccalendars.htm (meeting calendars, minutes release dates, press conference links)",
    "https://www.federalreserve.gov/monetarypolicy/fomchistorical2015.htm through fomchistorical2020.htm",
    "https://www.federalreserve.gov/newsevents/pressreleases/monetaryYYYYMMDDa.htm (statements) and fomcminutesYYYYMMDD.htm (minutes)",
    "https://alfred.stlouisfed.org/release/downloaddates?rid=50, 10, 9, 13, 46 (release dates; revision dates are filtered)",
    "backend/data/history/SPY.csv (session list only; no prices are used)",
    "https://www.nyse.com/markets/hours-calendars, https://www.cboe.com/ (expiry rules), https://www.irs.gov/filing/individuals/when-to-file"
  ],
  "terms_summary": "Federal Reserve public pages, St. Louis Fed ALFRED release-date lists (personal research use), NYSE, Cboe and IRS public rules. No Finnhub data and no ETF returns are used.",
  "finbert": {"model": "backend/models/finbert/model.onnx", "vocab": "backend/models/finbert/vocab.txt", "threads": 4, "documents_scored": $text_rows},
  "row_counts": {"panel_dev": $panel_dev_rows, "panel_later": $panel_later_rows},
  "raw_sha256": {
$raw_entries
  },
  "derived_sha256": {
    "events.tsv": "$(shasum -a 256 "$data/events.tsv" | awk '{print $1}')",
    "event_counts.tsv": "$(shasum -a 256 "$data/event_counts.tsv" | awk '{print $1}')",
    "panel_dev.csv": "$(shasum -a 256 "$data/panel_dev.csv" | awk '{print $1}')",
    "panel_later.csv": "$(shasum -a 256 "$data/panel_later.csv" | awk '{print $1}')"
  }
}
JSON
