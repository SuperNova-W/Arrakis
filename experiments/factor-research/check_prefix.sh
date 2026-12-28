#!/usr/bin/env bash
# Independent lookahead check. Cuts the real inputs at a date, rebuilds the family, and requires every
# development row up to that date to be identical to the full build. Does not score anything.
#
# Each family provides build.sh, called as: build.sh <repo_root> <data_dir>
#   reads  <repo_root>/backend/data/history, <repo_root>/backend/config and <data_dir>/raw
#   writes <data_dir>/panel_dev.csv and <data_dir>/panel_later.csv
#
# Usage: check_prefix.sh <family>
set -euo pipefail

family=${1:?usage: check_prefix.sh <family>}
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
code="$root/experiments/factor-research/$family"
data="$root/backend/data/factors/$family"
[ -f "$code/build.sh" ] || { echo "FAIL: missing $code/build.sh"; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

# Raw files are cut by the observation date in column 1 (ISO, YYYYMMDD or MM/DD/YYYY). A row that is not
# yet published by its observation date is still a lag question, which the family's own tests must cover.
cut_raw() { # source, destination, date
  awk -F, -v d="$3" 'NR==1 {print; next}
    { x=$1; gsub(/["\r]/,"",x); iso=""
      if (x ~ /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]/) iso=substr(x,1,10)
      else if (x ~ /^[0-9][0-9]\/[0-9][0-9]\/[0-9][0-9][0-9][0-9]$/) iso=substr(x,7,4) "-" substr(x,1,2) "-" substr(x,4,2)
      else if (x ~ /^(19|20)[0-9][0-9][0-9][0-9][0-9][0-9]$/) iso=substr(x,1,4) "-" substr(x,5,2) "-" substr(x,7,2)
      if (iso=="" || iso<=d) print }' "$1" > "$2"
}

build() { # name, cut date
  local r="$work/$1" d="$work/$1/backend/data/factors/$family"
  mkdir -p "$r/backend/data/history" "$r/backend/config" "$d/raw"
  cp "$root"/backend/config/etf_universe.json "$r/backend/config/"
  local end; end=$(date -j -u -f '%Y-%m-%d %H:%M:%S' "$2 23:59:59" +%s)
  for f in "$root"/backend/data/history/*.csv; do
    if head -1 "$f" | grep -q timestamp_utc; then awk -F, -v e="$end" 'NR==1 || $2<=e' "$f" > "$r/backend/data/history/${f##*/}"
    else cut_raw "$f" "$r/backend/data/history/${f##*/}" "$2"; fi
  done
  if [ -d "$data/raw" ]; then
    (cd "$data/raw" && find . -type d -exec mkdir -p "$d/raw/{}" \;)
    (cd "$data/raw" && find . -type f) | while read -r f; do
      case "$f" in
        *.csv) cut_raw "$data/raw/$f" "$d/raw/$f" "$2";;
        *) ln "$data/raw/$f" "$d/raw/$f" 2>/dev/null || cp "$data/raw/$f" "$d/raw/$f";;
      esac
    done
  fi
  bash "$code/build.sh" "$r" "$d" > "$work/$1.log" 2>&1 || { tail -20 "$work/$1.log"; echo "FAIL: build at $2"; exit 1; }
}

if [ -d "$data/raw" ]; then
  others=$(cd "$data/raw" && find . -type f ! -name '*.csv' | sed 's/.*\.//' | sort | uniq -c | tr '\n' ' ')
  [ -z "$others" ] || echo "note: raw files not cut by this check: $others"
fi

build full 2026-07-27
full="$work/full/backend/data/factors/$family/panel_dev.csv"
cmp -s "$full" "$data/panel_dev.csv" || { echo "FAIL: a fresh build differs from the delivered panel_dev.csv"; fail=1; }

for d in 2017-09-29 2018-08-31 2020-03-31 2021-09-30; do
  build "$d" "$d"
  got="$work/$d/backend/data/factors/$family/panel_dev.csv"
  awk -F, -v d="$d" 'NR==1 || $1<=d' "$full" > "$work/want.csv"
  if cmp -s "$work/want.csv" "$got"; then echo "ok: identical through $d ($(($(wc -l < "$got") - 1)) rows)"
  else
    echo "FAIL: rows through $d change when later data is removed"; fail=1
    paste -d'\n' "$work/want.csv" "$got" 2>/dev/null | awk -F, '
      NR==1 {n=split($0,h,",")} NR%2==1 {a=$0; next}
      a!=$0 {split(a,x,","); split($0,y,","); for(i=1;i<=n;i++) if (x[i]!=y[i]) {c[h[i]]++; if(!(h[i] in e)) e[h[i]]=x[1] " " x[2] ": " x[i] " vs " y[i]}}
      END {k=0; for (i in c) if (k++<12) print "  " i ": " c[i] " rows, first " e[i]}'
  fi
done
[ "$fail" -eq 0 ] && echo "PASS: prefix $family" || exit 1
