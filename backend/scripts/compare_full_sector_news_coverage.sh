#!/usr/bin/env bash
set -euo pipefail

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${ARRAKIS_BUILD_DIR:-"$backend_root/build/local"}
full_cache=${ARRAKIS_FULL_SECTOR_CACHE_DIR:-"$backend_root/data/fnspid/sector_training_full/finbert_cache_v1"}
capped_cache=${ARRAKIS_CAPPED_SECTOR_CACHE_DIR:-"$backend_root/artifacts/fnspid-evenly-spaced-parity/cache"}
market_dir=${ARRAKIS_MARKET_TRAINING_DIR:-"$backend_root/data/fnspid/sector_training"}
artifact_dir=${ARRAKIS_COMPARISON_ARTIFACT_DIR:-"$backend_root/artifacts/full-sector-news-comparison-$(date +%Y%m%d-%H%M%S)"}
builder="$build_dir/services/news_nlp/arrakis-build-full-sector-training"
trainer="$build_dir/arrakis-train-xgboost"
sectors=(XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY)

for path in "$builder" "$trainer" "$full_cache/index.csv" "$capped_cache/index.csv"; do
  [[ -e "$path" ]] || { echo "Required comparison input is missing: $path" >&2; exit 1; }
done
[[ ! -e "$artifact_dir" ]] || { echo "Refusing to overwrite comparison directory: $artifact_dir" >&2; exit 1; }
mkdir -p "$artifact_dir/panels/full" "$artifact_dir/panels/capped" \
  "$artifact_dir/models/full" "$artifact_dir/models/capped"

cd "$backend_root"
normalized=${ARRAKIS_FNSPID_NORMALIZED:-"$backend_root/data/fnspid/normalized/sector_articles_fresh_2026-11-08.csv"}
"$builder" "$normalized" "$full_cache" "$market_dir" "$artifact_dir/panels/full"
"$builder" "$normalized" "$capped_cache" "$market_dir" "$artifact_dir/panels/capped"

summary="$artifact_dir/before_after_2023.tsv"
printf 'ETF\tpanel\t2023_test_rows\tnews_days_covered\tROC_AUC\tbalanced_accuracy\tlog_loss\tbase_rate_log_loss\tlog_loss_minus_base_rate\ttree_count\n' > "$summary"
for symbol in "${sectors[@]}"; do
  for panel in full capped; do
    dataset="$artifact_dir/panels/$panel/$symbol.csv"
    model="$artifact_dir/models/$panel/$symbol.ubj"
    "$trainer" --input "$dataset" --symbol "$symbol" --feature-subset combined \
      --model-output "$model" --train-end 2020-12-31 --validation-end 2022-12-31 \
      --test-end 2023-12-31 --rounds 75 --early-stopping-rounds 20 --seed 42

    predictions="$model.test_predictions.csv"
    metrics="$model.metrics.json"
    # Confirm each comparison uses the same chronological held-out rows and labels.
    if [[ "$panel" == capped ]]; then
      cmp <(tail -n +2 "$artifact_dir/models/full/$symbol.ubj.test_predictions.csv" | cut -d, -f1-2) \
          <(tail -n +2 "$predictions" | cut -d, -f1-2) >/dev/null || {
        echo "$symbol: full and capped test rows/labels differ" >&2; exit 1;
      }
    fi
    news_days=$(awk -F, 'NR==1{for(i=1;i<=NF;i++)if($i=="article_count")c=i;next} $1>="2023-01-01"&&$1<="2023-12-31"&&c>0&&$c+0>0{n++} END{print n+0}' "$dataset")
    balanced=$(awk -F, 'NR>1{if($2==1){p++;if($3>=0.5)tp++}else{n++;if($3<0.5)tn++}} END{if(p&&n)printf "%.9f",(tp/p+tn/n)/2;else print "nan"}' "$predictions")
    base_loss=$(awk -F, 'NR>1{if($2==1)p++; rows++} END{if(rows){q=p/rows;if(q<=0)q=1e-15;if(q>=1)q=1-1e-15;printf "%.9f",-(q*log(q)+(1-q)*log(1-q))}else print "nan"}' "$predictions")
    auc=$(jq -r '.roc_auc' "$metrics")
    loss=$(jq -r '.log_loss' "$metrics")
    rounds=$(jq -r '.rounds_run' "$metrics")
    delta=$(awk -v l="$loss" -v b="$base_loss" 'BEGIN{printf "%.9f",l-b}')
    rows=$(jq -r '.test_rows' "$metrics")
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$symbol" "$panel" "$rows" "$news_days" "$auc" "$balanced" "$loss" "$base_loss" "$delta" "$rounds" >> "$summary"
  done
done

cat > "$artifact_dir/README.md" <<'EOF'
# Full sector news coverage comparison

- `panels/full/<ETF>.csv` is the uncapped FinBERT occurrence aggregation over the full normalized corpus.
- `panels/capped/<ETF>.csv` is the capped panel from the cached deterministic evenly spaced per-sector sample.
- Both panels use the same C++ builder, market rows, label, feature schema, split boundaries, XGBoost options, and seed.
- `before_after_2023.tsv` reports metrics on matching 2023 test dates and labels. Base-rate log loss uses the held-out label prevalence; the delta is model log loss minus that baseline.
- `panels/full/<ETF>.csv` has the date and named news columns consumed by the news join in `services/ml_model/src/build_features_v3.cpp`; it is the full-coverage feature input artifact. That existing builder currently selects its news directory in source, so this output is ready for that join when pointed at this directory in an integration change.
- Article availability remains constrained by the source's date-only/unverified publication timestamps and the 2019 SEC N-PORT coverage boundary.
EOF
printf 'Comparison outputs: %s\n' "$artifact_dir"
