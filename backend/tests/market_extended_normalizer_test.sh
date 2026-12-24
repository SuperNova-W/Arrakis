#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
c++ -std=c++20 -Wall -Wextra -Wpedantic "$root/scripts/market_extended_normalize.cpp" -o "$tmp/normalizer"
printf '2020-01-02\t10\t12\t9\t11\t10.5\t100\n2020-01-03\t11\t13\t10\t12\t11.5\t120\n' > "$tmp/input.tsv"
"$tmp/normalizer" "$tmp/input.tsv" "$tmp/out.csv" 2> "$tmp/stats"
test "$(wc -l < "$tmp/out.csv" | tr -d ' ')" = 3
grep -q '^2020-01-02,10,12,9,11,10.5,100$' "$tmp/out.csv"
printf '2020-01-02\t10\t12\t9\t11\t10.5\t100\n2020-01-02\t11\t13\t10\t12\t11.5\t120\n' > "$tmp/duplicate.tsv"
if "$tmp/normalizer" "$tmp/duplicate.tsv" "$tmp/bad.csv" 2>/dev/null; then
  echo 'duplicate date unexpectedly accepted' >&2
  exit 1
fi
echo 'market extended normalizer test passed'
