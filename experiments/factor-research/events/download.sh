#!/usr/bin/env bash
set -euo pipefail
root=${1:-$(cd "$(dirname "$0")/../../.." && pwd)}
raw="$root/backend/data/factors/events/raw"
mkdir -p "$raw/fed_docs"
for file in "$raw"/fomchistorical*.htm "$raw"/fomccalendars.htm; do
  [ -f "$file" ] || continue
  sed -nE 's/.*href="([^"]*(pressreleases\/monetary[0-9]{8}a\.htm|fomcminutes[0-9]{8}\.htm))".*/\1/p' "$file"
done | sort -u | while IFS= read -r path; do
  name=${path##*/}
  dest="$raw/fed_docs/$name"
  if [ ! -s "$dest" ]; then
    curl -fLsS "https://www.federalreserve.gov$path" -o "$dest"
    sleep 1
  fi
done
