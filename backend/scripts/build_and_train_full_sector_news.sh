#!/usr/bin/env bash
set -euo pipefail

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${ARRAKIS_BUILD_DIR:-"$backend_root/build/local"}
cache_dir=${ARRAKIS_FULL_SECTOR_CACHE_DIR:-"$backend_root/data/fnspid/sector_training_full/finbert_cache_v1"}
artifact_dir=${ARRAKIS_FULL_SECTOR_ARTIFACT_DIR:-"$backend_root/artifacts/full-sector-news-comparison-$(date +%Y%m%d-%H%M%S)"}

if [[ "${ARRAKIS_FULL_SECTOR_UNCAPPED:-0}" != 1 ]]; then
  echo "Refusing the ~7.8-hour FinBERT run unless ARRAKIS_FULL_SECTOR_UNCAPPED=1 is set." >&2
  exit 2
fi
if [[ -e "$artifact_dir" ]]; then
  echo "Refusing to overwrite artifact directory: $artifact_dir" >&2
  exit 1
fi

cd "$backend_root"
if [[ "${ARRAKIS_SKIP_BUILD:-0}" != 1 ]]; then
  cmake --build "$build_dir" --target arrakis-build-full-sector-training arrakis-train-xgboost \
    arrakis-build-sector-finbert-embedding-cache arrakis-summarize-news-coverage \
    arrakis-research-backtest -j 4
fi
ARRAKIS_FULL_SECTOR_UNCAPPED=1 ./scripts/build_full_sector_finbert_cache.sh
ARRAKIS_COMPARISON_ARTIFACT_DIR="$artifact_dir" \
  ./scripts/compare_full_sector_news_coverage.sh
