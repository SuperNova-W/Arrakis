#!/usr/bin/env bash
# Resumable raw download for macro_liquidity. Existing non-empty files are skipped. Writes raw data under
# backend/data/factors/macro_liquidity/raw. Requests are sequential, with a pause between them.
set -u
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
out="$root/backend/data/factors/macro_liquidity/raw"
mkdir -p "$out"
errors="$out/download_errors.txt"
: > "$errors"
fetch() {
  local name=$1 url=$2
  [ -s "$out/$name" ] && return 0
  if ! curl -fLsS --retry 3 --retry-delay 2 "$url" -o "$out/$name.tmp"; then
    printf '%s\t%s\n' "$name" "$url" >> "$errors"
    rm -f "$out/$name.tmp"
  else
    mv "$out/$name.tmp" "$out/$name"
  fi
  sleep 1
}
# Fiscal Data returns at most 10000 rows a page. Read pages until a short page, keeping one header.
fetch_paged() {
  local name=$1 base=$2 page=1 rows
  [ -s "$out/$name" ] && return 0
  : > "$out/$name.tmp"
  while :; do
    if ! curl -fLsS --retry 3 --retry-delay 2 "$base&page%5Bsize%5D=10000&page%5Bnumber%5D=$page&format=csv" -o "$out/$name.page"; then
      printf '%s\t%s\n' "$name" "$base page $page" >> "$errors"
      rm -f "$out/$name.tmp" "$out/$name.page"
      return 0
    fi
    if [ "$page" -eq 1 ]; then cat "$out/$name.page" >> "$out/$name.tmp"; else tail -n +2 "$out/$name.page" >> "$out/$name.tmp"; fi
    rows=$(($(wc -l < "$out/$name.page") - 1))
    rm -f "$out/$name.page"
    [ "$rows" -lt 10000 ] && break
    page=$((page + 1))
    sleep 1
  done
  mv "$out/$name.tmp" "$out/$name"
}
normalize_vintage() {
  local name=$1 vintage=$2
  [ -s "$out/$name" ] || return 0
  if head -1 "$out/$name" | grep -q '^vintage_date,'; then return 0; fi
  awk -F, -v v="$vintage" 'BEGIN{OFS=","} NR==1{print "vintage_date","observation_date","value";next} {gsub(/\r/,"");print v,$1,$2}' \
    "$out/$name" > "$out/$name.normalized" && mv "$out/$name.normalized" "$out/$name"
}

for year in $(seq 2015 2026); do
  for kind in daily_treasury_yield_curve daily_treasury_real_yield_curve; do
    name="treasury_${kind}_${year}.csv"
    url="https://home.treasury.gov/resource-center/data-chart-center/interest-rates/daily-treasury-rates.csv/$year/all?type=$kind&field_tdr_date_value=$year&page&_format=csv"
    fetch "$name" "$url"
  done
done

fetch_paged tga.csv 'https://api.fiscaldata.treasury.gov/services/api/fiscal_service/v1/accounting/dts/operating_cash_balance?filter=record_date%3Agte%3A2015-01-01&sort=record_date'
fetch_paged auctions.csv 'https://api.fiscaldata.treasury.gov/services/api/fiscal_service/v1/accounting/od/auctions_query?filter=auction_date%3Agte%3A2015-01-01&sort=auction_date'
fetch reverse_repo.json 'https://markets.newyorkfed.org/api/rp/reverserepo/propositions/search.json?startDate=01%2F01%2F2015&endDate=12%2F26%2F2026'
fetch sofr.json 'https://markets.newyorkfed.org/api/rates/secured/sofr/search.json?startDate=01%2F01%2F2015&endDate=12%2F26%2F2026'
for id in WALCL WTREGEN WRESBAL BAA10Y T5YIE T10YIE DFII10 DTWEXBGS DEXUSEU DCOILWTICO DHHNGSP; do
  fetch "fred_${id}.csv" "https://fred.stlouisfed.org/graph/fredgraph.csv?id=$id"
done

# Resumable monthly first-release vintages, 2015-01 through 2026-12.
today=$(date -u +%Y-%m-%d)
for id in PAYEMS UNRATE CPIAUCSL CPILFESL RSAFS INDPRO; do
  for year in $(seq 2015 2026); do
    for m in $(seq 1 12); do
      month=$(printf '%02d' "$m")
      case "$m" in 1|3|5|7|8|10|12) day=31;; 4|6|9|11) day=30;; 2) day=28; (( year % 4 == 0 && (year % 100 != 0 || year % 400 == 0) )) && day=29;; esac
      date="$year-$month-$day"
      [[ "$date" > "$today" ]] && continue
      name="alfred_${id}_${date}.csv"
      fetch "$name" "https://alfred.stlouisfed.org/graph/alfredgraph.csv?id=$id&vintage_date=$date&cosd=2015-01-01"
      normalize_vintage "$name" "$date"
    done
  done
done
for id in ICSA NFCI; do
  for year in $(seq 2015 2026); do
    for m in $(seq 1 12); do
      month=$(printf '%02d' "$m")
      date="$year-$month-28"
      [[ "$date" > "$today" ]] && continue
      name="alfred_${id}_${date}.csv"
      fetch "$name" "https://alfred.stlouisfed.org/graph/alfredgraph.csv?id=$id&vintage_date=$date&cosd=2015-01-01"
      normalize_vintage "$name" "$date"
    done
  done
done

# The builder reads CSV only. Convert the NY Fed JSON here: one row per date, dollars, ISO date first.
if [ -s "$out/reverse_repo.json" ]; then
  { echo "date,value"
    jq -r '.repo.operations | group_by(.operationDate)[] | "\(.[0].operationDate),\(map(.totalAmtAccepted // 0) | add)"' \
      "$out/reverse_repo.json" | sort
  } > "$out/reverse_repo.csv.tmp" && mv "$out/reverse_repo.csv.tmp" "$out/reverse_repo.csv"
fi
if [ -s "$out/sofr.json" ]; then
  { echo "date,value"
    jq -r '.refRates[] | select(.type == "SOFR") | "\(.effectiveDate),\(.percentRate)"' "$out/sofr.json" | sort
  } > "$out/sofr.csv.tmp" && mv "$out/sofr.csv.tmp" "$out/sofr.csv"
fi
