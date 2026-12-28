#!/usr/bin/env bash
set -euo pipefail
repo_root=${1:?usage: build.sh <repo_root> <data_dir>}
data_dir=${2:?usage: build.sh <repo_root> <data_dir>}
code_root=$(CDPATH= cd -- "$(dirname -- "$0")/../harness" && pwd)
build_dir="$data_dir/.harness-build"
cmake -S "$code_root" -B "$build_dir" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$build_dir" --parallel 2
"$build_dir/factor_harness" build_panel "$repo_root" "$data_dir"
