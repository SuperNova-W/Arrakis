#!/usr/bin/env bash
# Daily tone and coverage share from the GDELT DOC API for the fixed queries in gdelt_queries.tsv.
# GDELT asks for at most one request every 5 seconds; this waits 25 and backs off when refused. Resumable.
# Usage: download_gdelt.sh <data_dir>
set -euo pipefail
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${1:?usage: download_gdelt.sh <data_dir>}/raw/gdelt
mkdir -p "$out"
refused=0
fetch() { # file, query, mode, start, end
  local f="$out/$1" try code wait=120
  [ -s "$f" ] && return 0
  for try in 1 2 3 4 5 6; do
    sleep 25
    code=$(curl -sS -m 120 -G -o "$f.part" -w '%{http_code}' https://api.gdeltproject.org/api/v2/doc/doc \
      --data-urlencode "query=$2 sourcelang:english" -d "mode=$3&format=csv&startdatetime=$4&enddatetime=$5" || true)
    if [ "$code" = 200 ] && head -c 40 "$f.part" | grep -q 'Date,Series,Value' && [ "$(wc -l < "$f.part")" -gt 300 ]; then
      sed '1s/^\xEF\xBB\xBF//' "$f.part" > "$f"; rm -f "$f.part"; refused=0
      echo "ok $1 $(($(wc -l < "$f") - 1)) days"; return 0
    fi
    echo "retry $1: HTTP $code $(head -c 90 "$f.part" 2>/dev/null | tr '\n' ' ')"
    [ "$code" = 429 ] || [ "$code" = 000 ] || [ "$try" -lt 3 ] || break
    sleep "$wait"; wait=$((wait * 2)); [ "$wait" -le 600 ] || wait=600
  done
  rm -f "$f.part"; refused=$((refused + 1)); echo "FAILED $1"
  [ "$refused" -lt 4 ] || { echo "stopping: refused repeatedly"; exit 1; }
}
# Development years first, because scoring needs only those.
for span in 2017_2022:20170101000000:20221231235959 2023_2026:20230101000000:20261225235959; do
  IFS=: read -r label start end <<< "$span"
  while IFS=$'\t' read -r id query _ <&3; do
    [ "$id" = id ] && continue
    for mode in timelinetone timelinevol; do
      fetch "${id}.${mode}.${label}.csv" "$query" "$mode" "$start" "$end"
    done
  done 3< "$here/gdelt_queries.tsv"
  echo "done: $label"
done
