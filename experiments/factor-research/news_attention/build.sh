#!/usr/bin/env bash
set -euo pipefail
repo_root=$(CDPATH= cd -- "${1:?usage: build.sh <repo_root> <data_dir>}" && pwd)
data_dir=$(CDPATH= cd -- "${2:?usage: build.sh <repo_root> <data_dir>}" && pwd)
src=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build_dir="$data_dir/.build"
cmake -S "$src" -B "$build_dir" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$build_dir" --parallel 2
"$build_dir/news_attention_factor" --build "$data_dir" "$repo_root/backend/data/history/SPY.csv" "$repo_root/backend/config/etf_universe.json"
