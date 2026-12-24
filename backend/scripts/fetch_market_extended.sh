#!/usr/bin/env bash
set -euo pipefail

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=${ARRAKIS_EXTENDED_DATA_DIR:-"$root/data/market_extended"}
mkdir -p "$out/raw/fred" "$out/normalized/fred"

# FRED series are downloaded from its public CSV route. Market OHLCV collection
# is intentionally excluded: Yahoo's terms restrict automated collection.
series="DGS10 DGS2 DGS3MO T10Y2Y T10Y3M BAMLH0A0HYM2 BAMLC0A0CM DTWEXBGS DCOILWTICO VIXCLS NFCI ICSA CPIAUCSL UNRATE FEDFUNDS DFII10 DEXUSEU M2SL INDPRO RSAFS"
printf 'series\tsource\turl\tretrieved_utc\trows\tstart\tend\traw_sha256\tnormalized_sha256\tstatus\tlag_rule\n' > "$out/fred_manifest.tsv"
for id in $series; do
  raw="$out/raw/fred/${id}.csv"; norm="$out/normalized/fred/${id}.csv"
  url="https://fred.stlouisfed.org/graph/fredgraph.csv?id=${id}"
  if ! curl -fsSL --retry 2 --max-time 45 "$url" -o "$raw" || ! head -n 1 "$raw" | grep -q '^observation_date,'; then
    retrieved=$(date -u '+%Y-%m-%dT%H:%M:%SZ')
    printf '%s\tFRED fredgraph.csv\t%s\t%s\t0\t\t\t\t\tFAILED\tSee evidence note\n' "$id" "$url" "$retrieved" >> "$out/fred_manifest.tsv"
    continue
  fi
  awk -F, 'NR==1{next} $1 ~ /^[0-9]{4}-[0-9]{2}-[0-9]{2}$/ {v=$2; gsub(/"/,"",v); if(v!="." && v!="") print $1 "," v}' "$raw" > "$norm"
  rows=$(wc -l < "$norm" | tr -d ' '); start=$(head -n 1 "$norm" | cut -d, -f1); end=$(tail -n 1 "$norm" | cut -d, -f1)
  raw_hash=$(shasum -a 256 "$raw" | awk '{print $1}')
  normalized_hash=$(shasum -a 256 "$norm" | awk '{print $1}')
  retrieved=$(date -u '+%Y-%m-%dT%H:%M:%SZ')
  case "$id" in
    ICSA) lag='Weekly initial claims: conservative 1 week lag';;
    NFCI) lag='Weekly: conservative 1 week lag';;
    CPIAUCSL|UNRATE|M2SL|INDPRO|RSAFS) lag='Monthly: conservative 1 month lag; revised-vintage caveat';;
    DCOILWTICO|DTWEXBGS|DEXUSEU) lag='Daily with publication delay: conservative 1 business day';;
    *) lag='Daily market observation: use beginning next US trading session';;
  esac
  printf '%s\tFRED fredgraph.csv\t%s\t%s\t%s\t%s\t%s\t%s\t%s\tOK\t%s\n' "$id" "$url" "$retrieved" "$rows" "$start" "$end" "$raw_hash" "$normalized_hash" "$lag" >> "$out/fred_manifest.tsv"
done
echo "FRED extension written to $out"
