#!/usr/bin/env bash
# Builds both macro_liquidity panels. Source code comes from this script's directory. <repo_root> supplies only
# backend/data/history and backend/config. <data_dir> supplies raw/ and receives the panels, dictionary and manifest.
set -euo pipefail
root=${1:?usage: build.sh <repo_root> <data_dir>}
data=${2:?usage: build.sh <repo_root> <data_dir>}
code=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build="$data/.build"
cmake -S "$code" -B "$build" -DCMAKE_BUILD_TYPE=Debug -DMACRO_SANITIZERS=ON >/dev/null
cmake --build "$build" --parallel 2 >/dev/null
"$build/macro_liquidity_factor" "$root" "$data"

dev_sha=$(shasum -a 256 "$data/panel_dev.csv" | awk '{print $1}')
later_sha=$(shasum -a 256 "$data/panel_later.csv" | awk '{print $1}')
raw_hashes="$data/raw_sha256.tsv"
: > "$raw_hashes"
while IFS= read -r f; do
  printf '%s\t%s\n' "$(shasum -a 256 "$f" | awk '{print $1}')" "${f#"$data/raw/"}" >> "$raw_hashes"
done < <(find "$data/raw" -type f | sort)

manifest="$data/manifest.json"
{
  printf '{\n  "retrieved_utc": "%s",\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  printf '  "terms": "Public U.S. Treasury, Fiscal Data, New York Fed and FRED/ALFRED series used for personal research; no account or API key. Raw data is local and not committed.",\n'
  printf '  "source_urls": ["https://home.treasury.gov/resource-center/data-chart-center/interest-rates/daily-treasury-rates.csv/", "https://api.fiscaldata.treasury.gov/services/api/fiscal_service/v1/accounting/dts/operating_cash_balance", "https://api.fiscaldata.treasury.gov/services/api/fiscal_service/v1/accounting/od/auctions_query", "https://markets.newyorkfed.org/api/rp/reverserepo/propositions/search.json", "https://markets.newyorkfed.org/api/rates/secured/sofr/search.json", "https://fred.stlouisfed.org/graph/fredgraph.csv", "https://alfred.stlouisfed.org/graph/alfredgraph.csv"],\n'
  printf '  "rows_dev": %s,\n' "$(($(wc -l < "$data/panel_dev.csv") - 1))"
  printf '  "rows_later": %s,\n' "$(($(wc -l < "$data/panel_later.csv") - 1))"
  printf '  "columns": %s,\n' "$(($(awk -F, 'NR==1{print NF}' "$data/panel_dev.csv") - 2))"
  printf '  "panel_dev_sha256": "%s",\n  "panel_later_sha256": "%s",\n' "$dev_sha" "$later_sha"
  printf '  "raw_sha256": {\n'
  total=$(wc -l < "$raw_hashes" | tr -d ' '); i=0
  while IFS="$(printf '\t')" read -r hash file; do
    i=$((i+1)); comma=','; [ "$i" -eq "$total" ] && comma=''
    printf '    "%s": "%s"%s\n' "$file" "$hash" "$comma"
  done < "$raw_hashes"
  printf '  }\n}\n'
} > "$manifest.tmp"
mv "$manifest.tmp" "$manifest"
