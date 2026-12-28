#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
out="$root/backend/data/factors/news_attention"
mkdir -p "$out/raw/wiki"
pages=("Recession" "Inflation" "Stock_market_crash" "S%26P_500" "Nasdaq-100" "Federal_Reserve_System" "Bear_market" "Gold_as_an_investment" "Petroleum" "Unemployment" "Bankruptcy" "Telecommunications" "Retail" "Food_industry" "Petroleum_industry" "Bank" "Pharmaceutical_industry" "Aerospace" "Mining" "Real_estate" "Electric_power_industry" "Technology" "Treasury_security" "Corporate_bond" "War")
start=2015010100
end=2026123100
if [[ ! -s "$out/raw/wiki.csv" ]]; then
for page in "${pages[@]}"; do
  file="$out/raw/wiki/${page}.json"
  if [[ ! -s "$file" ]]; then
    url="https://wikimedia.org/api/rest_v1/metrics/pageviews/per-article/en.wikipedia/all-access/user/${page}/daily/${start}/${end}"
    if ! curl --fail --location --silent --show-error "$url" -o "$file" 2>"$out/raw/wiki/${page}.error"; then
      err=$(cat "$out/raw/wiki/${page}.error")
      if [[ "$err" == *429* ]]; then
        echo "Wikimedia HTTP 429 for $page; backing off 180 seconds" >&2
        sleep 180
        if ! curl --fail --location --silent --show-error "$url" -o "$file" 2>"$out/raw/wiki/${page}.error"; then
          err=$(cat "$out/raw/wiki/${page}.error")
          echo -e "Wikimedia_${page}\tdropped\t$err" >> "$out/source_status.tsv"
          rm -f "$file"
          break
        fi
      else
        echo -e "Wikimedia_${page}\tdropped\t$err" >> "$out/source_status.tsv"
        rm -f "$file"
        continue
      fi
    fi
    rm -f "$out/raw/wiki/${page}.error"
    sleep 7
  fi
done
fi
curl --fail --location --retry 3 --retry-delay 5 --silent --show-error 'https://www.policyuncertainty.com/media/All_Daily_Policy_Data.csv' -o "$out/raw/epu_source.csv"
if command -v jq >/dev/null; then
  if [[ ! -s "$out/raw/wiki.csv" ]]; then
    : > "$out/raw/wiki.csv"
    for file in "$out"/raw/wiki/*.json; do
      page=$(basename "$file" .json)
      jq -r --arg p "$page" '.items[]? | [(.timestamp[0:4] + "-" + .timestamp[4:2] + "-" + .timestamp[6:2]),$p,.views] | @csv' "$file" >> "$out/raw/wiki.csv"
    done
    sort -u "$out/raw/wiki.csv" -o "$out/raw/wiki.csv"
  fi
  { echo 'date,daily_policy_index'; awk -F, 'NR>1 {printf "%04d-%02d-%02d,%s\n",$3,$2,$1,$4}' "$out/raw/epu_source.csv"; } > "$out/raw/epu.csv"
  rm -f "$out/raw/epu_source.csv"
  rm -rf "$out/raw/wiki"
else
  echo 'jq required to normalize Wikimedia JSON' >&2
  exit 2
fi
