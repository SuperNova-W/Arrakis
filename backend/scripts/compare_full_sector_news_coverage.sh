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
summarizer="$build_dir/arrakis-summarize-news-coverage"
backtester="$build_dir/arrakis-research-backtest"
sectors=(XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY)

for path in "$builder" "$trainer" "$summarizer" "$backtester" "$full_cache/index.csv" "$capped_cache/index.csv"; do
  [[ -e "$path" ]] || { echo "Required comparison input is missing: $path" >&2; exit 1; }
done
[[ ! -e "$artifact_dir" ]] || { echo "Refusing to overwrite comparison directory: $artifact_dir" >&2; exit 1; }
mkdir -p "$artifact_dir/panels/full" "$artifact_dir/panels/capped" \
  "$artifact_dir/models/full" "$artifact_dir/models/capped"

cd "$backend_root"
normalized=${ARRAKIS_FNSPID_NORMALIZED:-"$backend_root/data/fnspid/normalized/sector_articles_fresh_2026-11-08.csv"}
"$builder" "$normalized" "$full_cache" "$market_dir" "$artifact_dir/panels/full"
"$builder" "$normalized" "$capped_cache" "$market_dir" "$artifact_dir/panels/capped"

for symbol in "${sectors[@]}"; do
  project_development_labels() {
    awk -F, '
      NR==1 { for(i=1;i<=NF;i++) if($i=="target_next_close_up") label=i; if(label==0) exit 2; next }
      $1<="2022-12-31" { print $1 "," $label }
    ' "$1"
  }
  cmp <(project_development_labels "$artifact_dir/panels/full/$symbol.csv") \
      <(project_development_labels "$artifact_dir/panels/capped/$symbol.csv") >/dev/null || {
    echo "$symbol: full and capped development dates/labels differ" >&2; exit 1;
  }
done

summary="$artifact_dir/before_after_2023.tsv"
coverage="$artifact_dir/news_days_covered.tsv"
printf 'ETF\tpanel\tnews_days_covered\n' > "$coverage"
summary_header_written=0
for symbol in "${sectors[@]}"; do
  full_base_rate=''
  capped_base_rate=''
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
    train_base_rate=$(awk -F, -v end='2020-12-31' '
      NR==1 { for(i=1;i<=NF;i++) if($i=="target_next_close_up") label=i; next }
      $1<=end && label>0 { if($label==1) positive++; rows++ }
      END { if(rows==0 || positive==0 || positive==rows) exit 2; printf "%.12f",positive/rows }
    ' "$dataset")
    if [[ "$panel" == full ]]; then full_base_rate=$train_base_rate; else capped_base_rate=$train_base_rate; fi
    printf '%s\t%s\t%s\n' "$symbol" "$panel" "$news_days" >> "$coverage"
    "$backtester" --symbol "$symbol" --predictions "$predictions" \
      --prices "$backend_root/data/history/$symbol.csv" --output "$model.strategy.json" \
      --returns-output "$model.strategy_returns.csv" --target-name target_next_close_up \
      --execution-delay-sessions 1 --position-hold intraday --probability-source raw \
      --threshold 0.5 --fee-bps 1 --half-spread-bps 2 --slippage-bps 2 \
      --bootstrap-block-sessions 20 --bootstrap-samples 10000 --bootstrap-seed 42
  done
  full_predictions="$artifact_dir/models/full/$symbol.ubj.test_predictions.csv"
  capped_predictions="$artifact_dir/models/capped/$symbol.ubj.test_predictions.csv"
  sector_summary="$artifact_dir/models/$symbol.coverage_summary.tsv"
  "$build_dir/arrakis-summarize-news-coverage" "$full_predictions" "$capped_predictions" \
    "$full_base_rate" "$capped_base_rate" "$sector_summary"
  if [[ "$summary_header_written" == 0 ]]; then
    awk -F '\t' 'BEGIN{OFS="\t"} NR==1{printf "ETF\t"; for(i=1;i<=NF;i++) printf "%s%s",$i,(i==NF?ORS:OFS)}' "$sector_summary" > "$summary"
    summary_header_written=1
  fi
  awk -F '\t' -v symbol="$symbol" 'BEGIN{OFS="\t"} NR>1{printf "%s\t",symbol;for(i=1;i<=NF;i++)printf "%s%s",$i,(i==NF?ORS:OFS)}' \
    "$sector_summary" >> "$summary"
done

cat > "$artifact_dir/README.md" <<'EOF'
# Full sector news coverage comparison

- `panels/full/<ETF>.csv` is the uncapped FinBERT occurrence aggregation over the full normalized corpus.
- `panels/capped/<ETF>.csv` is the capped panel from the cached deterministic evenly spaced per-sector sample.
- Both panels use the same C++ builder, market rows, label, feature schema, split boundaries, XGBoost options, and seed.
- `before_after_2023.tsv` reports metrics on matching 2023 test dates and labels. The constant-probability baseline uses each panel's 2019–2020 training-label prevalence; log loss and Brier are reported against that baseline.
- Paired full-minus-capped confidence intervals for AUC, balanced accuracy, log loss and Brier resample 12 calendar-month blocks with replacement (10,000 draws per metric). The intervals preserve within-month date dependence but are not fold-bootstrap intervals; per-sector results across eleven ETFs are reported without multiplicity adjustment.
- `news_days_covered.tsv` reports 2023 nonzero-news dates for each panel and ETF.
- `models/<panel>/<ETF>.ubj.strategy.json` and `.strategy_returns.csv` contain cost-aware next-session strategy metrics with buy-and-hold, momentum-20 and MA20/50 baselines. The return outcome uses next-session open-to-close execution while the classifier target is next-close direction; interpret predictive and strategy metrics separately.
- `panels/full/<ETF>.csv` has the date and named news columns consumed by the news join in `services/ml_model/src/build_features_v3.cpp`; it is the full-coverage feature input artifact. That existing builder currently selects its news directory in source, so this output is ready for that join when pointed at this directory in an integration change.
- Article availability remains constrained by the source's date-only/unverified publication timestamps and the 2019 SEC N-PORT coverage boundary.
EOF
(
  cd "$artifact_dir"
  {
    find panels models -type f -print
    printf '%s\n' README.md before_after_2023.tsv news_days_covered.tsv
  } | sort | while IFS= read -r path; do shasum -a 256 "$path"; done
) > "$artifact_dir/SHA256SUMS"
printf 'Comparison outputs: %s\n' "$artifact_dir"
