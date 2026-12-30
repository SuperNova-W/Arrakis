#!/usr/bin/env bash
set -euo pipefail
out="${1:-backend/data/factors/long_history/raw}"
mkdir -p "$out"
base=https://mba.tuck.dartmouth.edu/pages/faculty/ken.french/ftp
curl -sSL "$base/F-F_Research_Data_Factors_daily_CSV.zip" -o "$out/F-F_Research_Data_Factors_daily_CSV.zip"
curl -sSL "$base/49_Industry_Portfolios_daily_CSV.zip" -o "$out/49_Industry_Portfolios_daily_CSV.zip"
unzip -oq "$out/F-F_Research_Data_Factors_daily_CSV.zip" -d "$out"
unzip -oq "$out/49_Industry_Portfolios_daily_CSV.zip" -d "$out"
for id in NASDAQCOM NASDAQ100 VIXCLS DGS10 DGS3MO DGS2 BAA10Y; do curl -sSL "https://fred.stlouisfed.org/graph/fredgraph.csv?id=$id" -o "$out/$id.csv"; done
if command -v shasum >/dev/null 2>&1; then hash_cmd=(shasum -a 256); else hash_cmd=(sha256sum); fi
retrieved="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
{
  printf '{\n  "retrieved_utc": "%s",\n  "terms_summary": "Private non-commercial research only; attribute FRED sources. Do not redistribute raw data. French histories are revised current reconstructions, not point-in-time vintages.",\n  "sources": [\n' "$retrieved"
  printf '    {"file":"F-F_Research_Data_Factors_daily_CSV.zip","url":"%s/F-F_Research_Data_Factors_daily_CSV.zip"},\n' "$base"
  printf '    {"file":"49_Industry_Portfolios_daily_CSV.zip","url":"%s/49_Industry_Portfolios_daily_CSV.zip"},\n' "$base"
  for id in NASDAQCOM NASDAQ100 VIXCLS DGS10 DGS3MO DGS2 BAA10Y; do printf '    {"file":"%s.csv","url":"https://fred.stlouisfed.org/graph/fredgraph.csv?id=%s"}%s\n' "$id" "$id" "$([[ "$id" == BAA10Y ]] && printf '' || printf ',')"; done
  printf '  ],\n  "sha256": {\n'
  files=(F-F_Research_Data_Factors_daily_CSV.zip 49_Industry_Portfolios_daily_CSV.zip F-F_Research_Data_Factors_daily.csv 49_Industry_Portfolios_Daily.csv NASDAQCOM.csv NASDAQ100.csv VIXCLS.csv DGS10.csv DGS3MO.csv DGS2.csv BAA10Y.csv)
  for i in "${!files[@]}"; do digest="$("${hash_cmd[@]}" "$out/${files[$i]}" | awk '{print $1}')"; comma=','; [[ "$i" == "$(( ${#files[@]} - 1 ))" ]] && comma=''; printf '    "%s": "%s"%s\n' "${files[$i]}" "$digest" "$comma"; done
  printf '  }\n}\n'
} > "$(dirname "$out")/manifest.json"
