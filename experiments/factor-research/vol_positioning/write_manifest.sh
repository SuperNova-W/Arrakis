#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd)
data=${1:-"$root/backend/data/factors/vol_positioning"}
raw="$data/raw"
dev=$(($(wc -l < "$data/panel_dev.csv")-1))
later=$(($(wc -l < "$data/panel_later.csv")-1))
{
  printf '{\n  "sources": ["https://fred.stlouisfed.org/graph/fredgraph.csv?id=VIXCLS", "https://fred.stlouisfed.org/graph/fredgraph.csv?id=VXVCLS", "https://fred.stlouisfed.org/graph/fredgraph.csv?id=VXNCLS", "https://fred.stlouisfed.org/graph/fredgraph.csv?id=RVXCLS", "https://fred.stlouisfed.org/graph/fredgraph.csv?id=OVXCLS", "https://fred.stlouisfed.org/graph/fredgraph.csv?id=GVZCLS", "https://www.cftc.gov/MarketReports/CommitmentsofTraders/index.htm", "https://www.cftc.gov/PressRoom/PressReleases/7864-19", "https://www.cftc.gov/PressRoom/PressReleases/9147-25"],\n'
  printf '  "retrieved_utc": "2026-12-26",\n  "terms_summary": "FRED and CFTC public files downloaded; CFTC archives retained as raw inputs. FINRA excluded because terms prohibit scraping and predictive analytics. SEC FTD skipped because automated requests require contact details.",\n'
  printf '  "rows_dev": %s, "rows_later": %s,\n  "sha256": {\n' "$dev" "$later"
  find "$raw" -type f -print | sort | while IFS= read -r file; do
    hash=$(shasum -a 256 "$file" | awk '{print $1}')
    printf '    "%s": "%s",\n' "${file#"$data"/}" "$hash"
  done
  for file in panel_dev.csv panel_later.csv; do
    hash=$(shasum -a 256 "$data/$file" | awk '{print $1}')
    comma=,; [ "$file" = panel_later.csv ] && comma=
    printf '    "%s": "%s"%s\n' "$file" "$hash" "$comma"
  done
  printf '  }\n}\n'
} > "$data/manifest.json"
