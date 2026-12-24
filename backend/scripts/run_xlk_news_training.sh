#!/bin/sh
set -eu

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${ARRAKIS_BUILD_DIR:-"$backend_root/build/local"}
resolve_backend_path() {
    case "$1" in
        /*) printf '%s\n' "$1" ;;
        *) printf '%s/%s\n' "$backend_root" "$1" ;;
    esac
}

raw_news=$(resolve_backend_path "${ARRAKIS_FNSPID_RAW:-data/fnspid/raw/nasdaq_exteral_data.csv}")
holdings=$(resolve_backend_path "${ARRAKIS_SECTOR_HOLDINGS_HISTORY:-data/metadata/sector_holdings_history.csv}")
market_history=$(resolve_backend_path "${ARRAKIS_MARKET_HISTORY:-data/history/SPY.csv}")
market_history_dir=$(resolve_backend_path "${ARRAKIS_MARKET_HISTORY_DIR:-data/history}")
normalized=$(resolve_backend_path "${ARRAKIS_FNSPID_NORMALIZED:-data/fnspid/normalized/sector_articles.csv}")
manifest=$(resolve_backend_path "${ARRAKIS_FNSPID_IMPORT_MANIFEST:-data/fnspid/manifests/sector_import.json}")
combined=$(resolve_backend_path "${ARRAKIS_XLK_COMBINED_DATASET:-data/fnspid/normalized/xlk_combined_features.csv}")
finbert_cache=${ARRAKIS_FINBERT_CACHE_DIR:-"$backend_root/data/fnspid/cache/finbert"}
artifact=$(resolve_backend_path "${ARRAKIS_XLK_MODEL_OUTPUT:-artifacts/xlk_news_xgboost.json}")
skip_import=${ARRAKIS_SKIP_FNSPID_IMPORT:-0}

if [ ! -f "$holdings" ]; then
    echo "Historical XLK holdings are missing: $holdings" >&2
    exit 1
fi
if [ ! -f "$market_history" ]; then
    echo "Market history is missing: $market_history" >&2
    exit 1
fi

if [ "$skip_import" = 0 ]; then
    if [ ! -f "$raw_news" ]; then
        echo "FNSPID raw file is missing: $raw_news" >&2
        exit 1
    fi
    raw_bytes=$(wc -c < "$raw_news" | tr -d ' ')
    if [ "$raw_bytes" -lt 20000000000 ]; then
        echo "FNSPID download is incomplete: ${raw_bytes} bytes" >&2
        exit 1
    fi
elif [ "$skip_import" != 1 ]; then
    echo "ARRAKIS_SKIP_FNSPID_IMPORT must be 0 or 1" >&2
    exit 1
fi

cd "$backend_root"
if [ "$skip_import" = 0 ]; then
    "$build_dir/arrakis-import-fnspid-sectors" \
        --input "$raw_news" \
        --holdings "$holdings" \
        --market-calendar "$market_history" \
        --output "$normalized" \
        --manifest "$manifest" \
        --from 2019-01-01 \
        --to 2023-12-31
else
    if [ ! -f "$normalized" ] || [ ! -f "$manifest" ]; then
        echo "ARRAKIS_SKIP_FNSPID_IMPORT=1 requires both normalized CSV and import manifest" >&2
        exit 1
    fi
    "$build_dir/services/news_nlp/arrakis-build-xlk-combined" \
        "$normalized" "$market_history_dir" "$combined" \
        --source-manifest "$manifest" --verify-source-only true
fi

(
    cd "$backend_root"
    "$build_dir/services/news_nlp/arrakis-build-xlk-combined" \
        "$normalized" "$market_history_dir" "$combined" \
        --holdings-history "$holdings" \
        --cache-dir "$finbert_cache" \
        --source-manifest "$manifest"
)

mkdir -p "$(dirname -- "$artifact")"
ARRAKIS_FEATURE_SCHEMA_HASH=xlk-combined-features-v2 \
    "$build_dir/arrakis-train-xgboost" \
        --input "$combined" \
        --feature-subset combined \
        --model-output "$artifact" \
        --train-end 2020-12-31 \
        --validation-end 2022-12-31 \
        --test-end 2023-12-31 \
        --rounds 75
