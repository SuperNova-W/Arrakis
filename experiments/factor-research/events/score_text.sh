#!/usr/bin/env bash
# FinBERT scoring of saved Fed statements and minutes, 2015 to now. Resumable: finished documents are kept
# under raw/fed_text_parts. Runs at most 4 ONNX threads.
# Usage: score_text.sh <repo_root> <data_dir> [minutes_sentence_limit]   (0 = all sentences)
set -euo pipefail
root=${1:?repo root required}
data=${2:?data directory required}
limit=${3:-0}
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$here/.build-score"
cmake -S "$here" -B "$here/.build-score" -DCMAKE_BUILD_TYPE=Release -DEVENTS_SANITIZERS=OFF > "$here/.build-score/build.log" 2>&1 \
  || { tail -20 "$here/.build-score/build.log"; exit 1; }
cmake --build "$here/.build-score" --target score_text --parallel 2 >> "$here/.build-score/build.log" 2>&1 \
  || { tail -40 "$here/.build-score/build.log"; exit 1; }
ARRAKIS_FINBERT_THREADS=4 ARRAKIS_FINBERT_INTER_THREADS=1 "$here/.build-score/score_text" "$root" "$data" "$limit"
