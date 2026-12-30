#!/usr/bin/env bash
# Checks that a factor family meets the panel contract in PROTOCOL.md. Does not score anything.
# Usage: check_family.sh <family>
set -euo pipefail

family=${1:?usage: check_family.sh <family>}
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
code="$root/experiments/factor-research/$family"
data="$root/backend/data/factors/$family"
spy="$root/backend/data/history/SPY.csv"
fail=0
bad() { echo "FAIL: $*"; fail=1; }

for f in "$code/README.md" "$code/CMakeLists.txt" "$data/panel_dev.csv" "$data/panel_later.csv" \
         "$data/dictionary.tsv" "$data/manifest.json"; do
  [ -s "$f" ] || bad "missing or empty $f"
done
[ "$fail" -eq 0 ] || exit 1

sessions=$(mktemp)
trap 'rm -f "$sessions"' EXIT
awk -F, 'NR>1{print $2}' "$spy" | while read -r t; do date -u -r "$t" +%F; done > "$sessions"

check_panel() { # file, first allowed date, last allowed date, fail on constant columns
  awk -F, -v lo="$2" -v hi="$3" -v name="$(basename "$1")" -v sess="$sessions" -v strict="$4" '
    BEGIN { while ((getline d < sess) > 0) ok[d]=1 }
    NR==1 { n=NF; if ($1!="session_date" || $2!="symbol" || n<3) { print "FAIL: " name " header"; e=1; exit }
            for (i=3;i<=n;i++) { h[i]=$i; if (seen[$i]++) { print "FAIL: " name " duplicate column " $i; e=1 } } next }
    { if (NF!=n) { print "FAIL: " name " field count, line " NR; e=1; exit }
      if ($1<lo || $1>hi) { print "FAIL: " name " date out of range: " $1; e=1; exit }
      if ($1<="2026-07-27" && !($1 in ok)) { print "FAIL: " name " not a SPY session: " $1; e=1; exit }
      k=$1 "," $2; if (k in key) { print "FAIL: " name " duplicate key " k; e=1; exit } key[k]=1
      if ($1<prev) { print "FAIL: " name " not sorted, line " NR; e=1; exit } prev=$1
      if (NR==2) first=$1
      for (i=3;i<=n;i++) if ($i=="") miss[i]++
        else { if ($i !~ /^-?[0-9.]+([eE][-+]?[0-9]+)?$/) { print "FAIL: " name " non-numeric " h[i] ": " $i; e=1; exit }
               if (!(i in v)) v[i]=$i; else if (v[i]!=$i) vary[i]=1 } }
    END { if (e) exit 1
      r=NR-1; if (r<1) { print "FAIL: " name " has no rows"; exit 1 }
      printf "%s: %d rows, %d features, %s to %s\n", name, r, n-2, first, prev
      for (i=3;i<=n;i++) { m=100*miss[i]/r
        if (m>=99.5) { print "FAIL: " name " " h[i] " is empty"; e=1 }
        else if (m>50) printf "  note: %s %.0f%% missing\n", h[i], m
        if (!(i in vary) && m<99.5) { if (strict) { print "FAIL: " name " " h[i] " is constant"; e=1 } else print "  note: " h[i] " is constant" } }
      exit e }' "$1" || fail=1
}
check_panel "$data/panel_dev.csv" 1900-01-01 2022-12-30 1
check_panel "$data/panel_later.csv" 2022-12-31 2099-12-31 0

cmp -s <(head -1 "$data/panel_dev.csv") <(head -1 "$data/panel_later.csv") || bad "panel headers differ"
diff <(head -1 "$data/panel_dev.csv" | tr ',' '\n' | tail -n +3 | sort) \
     <(tail -n +2 "$data/dictionary.tsv" | cut -f1 | sort) > /dev/null || bad "dictionary does not match panel columns"
awk -F'\t' 'NR>1 && NF!=9 {print "FAIL: dictionary line " NR " has " NF " fields, expected 9"; e=1} END{exit e}' \
  "$data/dictionary.tsv" || fail=1

build="$root/backend/build/factor-$family"
if cmake -S "$code" -B "$build" -DCMAKE_BUILD_TYPE=Debug > "$build.log" 2>&1 \
   && cmake --build "$build" --parallel 2 >> "$build.log" 2>&1; then
  ctest --test-dir "$build" --output-on-failure --no-tests=error || bad "tests"
else
  tail -20 "$build.log"; bad "build"
fi

[ "$fail" -eq 0 ] && echo "PASS: $family" || exit 1
