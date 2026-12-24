#!/bin/sh
set -eu

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${ARRAKIS_BUILD_DIR:-"$backend_root/build/pooled-sector"}
artifact_dir=${ARRAKIS_POOLED_ARTIFACT_DIR:-"$backend_root/artifacts/pooled-sector-$(date +%F)"}
input_dir=${ARRAKIS_SECTOR_TRAINING_DIR:-"$backend_root/data/fnspid/sector_training"}
legacy_dir=${ARRAKIS_LEGACY_MODEL_DIR:-"$backend_root/deploy/news_models"}

if [ -e "$artifact_dir" ]; then
    echo "Refusing to overwrite artifact directory: $artifact_dir" >&2
    exit 1
fi
cmake -S "$backend_root" -B "$build_dir" -DARRAKIS_BUILD_XGBOOST_TRAINER=ON -DBUILD_TESTING=OFF
cmake --build "$build_dir" --target arrakis-train-pooled-xgboost -j2
"$build_dir/arrakis-train-pooled-xgboost" "$input_dir" "$artifact_dir" "$legacy_dir"
printf 'Artifacts: %s\n' "$artifact_dir"
