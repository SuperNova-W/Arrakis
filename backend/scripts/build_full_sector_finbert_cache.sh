#!/bin/sh
set -eu

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${ARRAKIS_BUILD_DIR:-"$backend_root/build/local"}
input=${ARRAKIS_FNSPID_NORMALIZED:-"$backend_root/data/fnspid/normalized/sector_articles_fresh_2026-11-08.csv"}
output=${ARRAKIS_FULL_SECTOR_CACHE_DIR:-"$backend_root/data/fnspid/sector_training_full/finbert_cache_v1"}
from_date=${ARRAKIS_FULL_SECTOR_FROM_DATE:-2019-01-01}
to_date=${ARRAKIS_FULL_SECTOR_TO_DATE:-2023-12-31}
limit=${ARRAKIS_FULL_SECTOR_LIMIT:-1000}

if [ "${ARRAKIS_FULL_SECTOR_UNCAPPED:-0}" = 1 ]; then
    limit=none
fi
case "$limit" in
    none|unlimited|0) ;;
    *[!0-9]*|'') echo "ARRAKIS_FULL_SECTOR_LIMIT must be a positive integer or none" >&2; exit 2 ;;
esac
if [ ! -f "$input" ]; then
    echo "Normalized FNSPID input is missing: $input" >&2
    exit 1
fi
if [ ! -x "$build_dir/services/news_nlp/arrakis-build-sector-finbert-embedding-cache" ]; then
    echo "Build arrakis-build-sector-finbert-embedding-cache first" >&2
    exit 1
fi

mkdir -p "$output"
cd "$backend_root"
"$build_dir/services/news_nlp/arrakis-build-sector-finbert-embedding-cache" \
    "$input" "$output" "$limit" "$from_date" "$to_date"

(
    cd "$output"
    shasum -a 256 "$input" index.csv embeddings.f32 sentiment.f32 article_occurrences.csv manifest.json \
        > SHA256SUMS
)
echo "Full-range cache checksum manifest: $output/SHA256SUMS"
