#!/usr/bin/env bash
# Builds both panels from saved inputs. Never runs FinBERT: raw/fed_text.csv must exist (score_text.sh writes it).
# Usage: build.sh <repo_root> <data_dir>
set -euo pipefail
root=${1:?repo root required}
data=${2:?data directory required}
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$data" "$here/.build"
cmake -S "$here" -B "$here/.build" -DCMAKE_BUILD_TYPE=Debug -DEVENTS_SANITIZERS=ON > "$here/.build/build.log" 2>&1 \
  || { tail -20 "$here/.build/build.log"; exit 1; }
cmake --build "$here/.build" --target events_factor --parallel 2 >> "$here/.build/build.log" 2>&1 \
  || { tail -40 "$here/.build/build.log"; exit 1; }
"$here/.build/events_factor" "$root" "$data"
