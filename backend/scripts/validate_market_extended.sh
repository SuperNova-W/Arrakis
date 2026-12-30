#!/usr/bin/env bash
set -euo pipefail
backend=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
extended=${ARRAKIS_EXTENDED_DATA_DIR:-"$backend/data/market_extended"}
echo 'series,rows,start,end,duplicate_or_bad_rows'
for file in "$extended"/normalized/fred/*.csv; do
  id=${file##*/}; id=${id%.csv}
  awk -F, -v id="$id" '
    NF!=2 || $1 !~ /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$/ || $2 !~ /^-?[0-9]+([.][0-9]+)?$/ || (NR>1 && $1<=prev) {bad++; next}
    NR==1 {first=$1} {prev=$1; last=$1; rows++}
    END {printf "%s,%d,%s,%s,%d\n",id,rows,first,last,bad+0; if(rows==0 || bad>0) exit 1}
  ' "$file"
done
