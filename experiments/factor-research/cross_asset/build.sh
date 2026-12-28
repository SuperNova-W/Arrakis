#!/usr/bin/env bash
set -euo pipefail
repo_root=${1:?usage: build.sh <repo_root> <data_dir>}
data_dir=${2:?usage: build.sh <repo_root> <data_dir>}
code_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$data_dir"
build_dir="$data_dir/.build"
cmake -S "$code_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Debug >/dev/null
cmake --build "$build_dir" --parallel 2 >/dev/null
"$build_dir/cross_asset_factor" --build "$repo_root" "$data_dir"
