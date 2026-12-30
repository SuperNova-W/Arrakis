#!/usr/bin/env bash
set -euo pipefail
root=${1:?usage: build.sh <repo_root> <data_dir>}
data=${2:?usage: build.sh <repo_root> <data_dir>}
code=$(cd "$(dirname "$0")" && pwd)
build="$code/.build"
if [ ! -s "$data/raw/cot_tff.csv" ] || [ ! -s "$data/raw/cot_disagg.csv" ]; then
  echo "missing normalized COT files; run $code/download.sh first" >&2
  exit 1
fi
cmake -S "$code" -B "$build" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$build" --parallel 2
"$build/vol_positioning_builder" "$root" "$data"
bash "$code/write_manifest.sh" "$data"
