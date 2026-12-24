#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "Usage: $0 RUN_ID" >&2
  echo "RUN_ID is required and becomes a new private directory under backend/artifacts/v2-xlk-next-close/." >&2
}

if [[ $# -ne 1 ]]; then usage; exit 2; fi
run_id="$1"
[[ "$run_id" =~ ^[A-Za-z0-9][A-Za-z0-9._-]{0,49}$ && "$run_id" != "." && "$run_id" != ".." ]] || { usage; exit 2; }

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
backend_root="$repo_root/backend"
build_dir="$backend_root/build/v2-model-repro"
dataset="$backend_root/data/fnspid/normalized/xlk_combined_features_finbert_pooled_v3.csv"
dataset_manifest="$dataset.manifest.json"
prices="$backend_root/data/history/XLK.csv"
finbert_manifest="$backend_root/models/finbert/manifest.json"
finbert_base_model="$backend_root/models/finbert/model.onnx"
finbert_pooled_model="$backend_root/models/finbert/model_with_pooled_embedding.onnx"
run_root="$backend_root/artifacts/v2-xlk-next-close"
output_dir="$run_root/$run_id"

[[ -f "$dataset" && -f "$dataset_manifest" && -f "$prices" && -f "$finbert_manifest" ]] || {
  echo "Required local XLK dataset, manifests, price history, or FinBERT manifest is missing." >&2
  exit 2
}
actual_dataset_sha="$(shasum -a 256 "$dataset" | awk '{print $1}')"
declared_dataset_sha="$(jq -r .dataset_sha256 "$dataset_manifest")"
[[ "$actual_dataset_sha" == "$declared_dataset_sha" ]] || {
  echo "Feature dataset checksum disagrees with its manifest." >&2
  exit 1
}
[[ ! -e "$output_dir" && ! -L "$output_dir" ]] || { echo "Refusing to overwrite existing run: $output_dir" >&2; exit 2; }
mkdir -p "$run_root"
mkdir "$output_dir"
mkdir "$output_dir/fold-models"
finbert_model_files_present=false
[[ "$(jq -r .finbert_model_sha256 "$dataset_manifest")" == "$(jq -r .derived_embedding_model_sha256 "$finbert_manifest")" &&
   "$(jq -r .tokenizer_sha256 "$dataset_manifest")" == "$(jq -r .vocabulary_sha256 "$finbert_manifest")" ]] || {
  echo "Feature dataset model/tokenizer hashes disagree with the pinned FinBERT manifest." >&2
  exit 1
}
if [[ -f "$finbert_base_model" && -f "$finbert_pooled_model" && -f "$backend_root/models/finbert/vocab.txt" ]]; then
  finbert_model_files_present=true
  actual_base_sha="$(shasum -a 256 "$finbert_base_model" | awk '{print $1}')"
  actual_pooled_sha="$(shasum -a 256 "$finbert_pooled_model" | awk '{print $1}')"
  actual_vocab_sha="$(shasum -a 256 "$backend_root/models/finbert/vocab.txt" | awk '{print $1}')"
  [[ "$actual_base_sha" == "$(jq -r .model_sha256 "$finbert_manifest")" &&
     "$actual_pooled_sha" == "$(jq -r .derived_embedding_model_sha256 "$finbert_manifest")" &&
     "$actual_vocab_sha" == "$(jq -r .vocabulary_sha256 "$finbert_manifest")" &&
     "$(jq -r .finbert_model_sha256 "$dataset_manifest")" == "$actual_pooled_sha" &&
     "$(jq -r .tokenizer_sha256 "$dataset_manifest")" == "$actual_vocab_sha" ]] || {
    echo "Local FinBERT/pooled/vocabulary hashes disagree with pinned manifests." >&2
    exit 1
  }
fi
jq -n \
  --arg dataset_sha "$actual_dataset_sha" \
  --arg manifest_dataset_sha "$declared_dataset_sha" \
  --arg pooled_sha "$(jq -r .finbert_model_sha256 "$dataset_manifest")" \
  --arg base_sha "$(jq -r .model_sha256 "$finbert_manifest")" \
  --arg tokenizer_sha "$(jq -r .tokenizer_sha256 "$dataset_manifest")" \
  --arg schema_sha "$(jq -r .feature_schema_sha256 "$dataset_manifest")" \
  --argjson model_files_present "$finbert_model_files_present" \
  '{status:"passed",dataset_sha256:$dataset_sha,manifest_dataset_sha256:$manifest_dataset_sha,
    feature_schema_sha256:$schema_sha,finbert_base_sha256:$base_sha,
    finbert_pooled_sha256:$pooled_sha,tokenizer_sha256:$tokenizer_sha,
    finbert_model_files_present:$model_files_present,cached_features_reused:true,
    finbert_inference_performed:false}' > "$output_dir/input-artifact-verification.json"

cmake -S "$backend_root" -B "$build_dir" \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DARRAKIS_BUILD_MARKET_STREAM=OFF \
  -DARRAKIS_BUILD_MARKET_API=OFF \
  -DARRAKIS_BUILD_ML_RUNTIME=OFF \
  -DARRAKIS_BUILD_PREDICTION_SERVICE=OFF \
  -DARRAKIS_BUILD_NEWS_PREDICTION_SERVICE=OFF \
  -DARRAKIS_BUILD_TCN_TRAINER=OFF > "$output_dir/cmake-configure.log" 2>&1
cmake --build "$build_dir" --target \
  arrakis-train-xgboost arrakis-research-backtest \
  arrakis-verify-next-close-labels arrakis_research_backtest_tests --parallel 4 > "$output_dir/build.log" 2>&1
ctest --test-dir "$build_dir" -R arrakis_research_backtest_tests --output-on-failure > "$output_dir/ctest.log" 2>&1

"$build_dir/arrakis-verify-next-close-labels" "$dataset" "$prices" \
  > "$output_dir/label-verification.json"

trainer="$build_dir/arrakis-train-xgboost"
trainer_args=(
  --input "$dataset"
  --symbol XLK
  --target target_next_close_up
  --feature-subset combined
  --monthly-walk-forward
  --monthly-walk-forward-output "$output_dir/monthly-evaluation.json"
  --monthly-save-models-dir "$output_dir/fold-models"
  --rounds 75
  --early-stopping-rounds 20
  --seed 42
  --purge-sessions 1
  --test-month-start 2021-01
  --test-month-end 2023-12
)
ARRAKIS_FINBERT_VERSION="$(jq -r .finbert_version "$dataset_manifest")" \
ARRAKIS_FINBERT_TOKENIZER_VERSION="$(jq -r .tokenizer_version "$dataset_manifest")" \
ARRAKIS_FINBERT_MODEL_SHA256="$(jq -r .finbert_model_sha256 "$dataset_manifest")" \
ARRAKIS_FINBERT_TOKENIZER_SHA256="$(jq -r .tokenizer_sha256 "$dataset_manifest")" \
  "$trainer" "${trainer_args[@]}" > "$output_dir/trainer.stdout.log" 2> "$output_dir/trainer.stderr.log"

monthly="$output_dir/monthly-evaluation.json"
predictions="$monthly.oos_predictions.csv"
jq -e '.protocol.target == "target_next_close_up" and .protocol.feature_subset == "combined" and (.windows | length >= 28) and (.protocol.calibration | contains("fold-local Platt"))' "$monthly" >/dev/null
jq -e --arg schema "$(jq -r .feature_schema_sha256 "$dataset_manifest")" \
  '.protocol.feature_schema_sha256 == $schema and .protocol.finbert_model_sha256 != "" and .protocol.tokenizer_sha256 != ""' \
  "$monthly" >/dev/null
jq -e '.status == "passed" and .folds_verified == 36 and .rows_verified == 752 and
  .maximum_absolute_probability_delta <= .tolerance and .maximum_absolute_calibrated_probability_delta <= .tolerance' \
  "$monthly.verification.json" >/dev/null
model_count="$(find "$output_dir/fold-models" -maxdepth 1 -type f -name 'combined.*.best.ubj' | wc -l | tr -d ' ')"
window_count="$(jq '.windows | length' "$monthly")"
[[ "$model_count" -eq "$window_count" ]] || {
  echo "Preserved fold model count ($model_count) does not match evaluation window count ($window_count)." >&2
  exit 1
}

backtest="$build_dir/arrakis-research-backtest"
backtest_args=(
  --symbol XLK
  --predictions "$predictions"
  --prices "$prices"
  --dataset "$dataset"
  --training-report "$monthly"
  --output "$output_dir/strategy-backtest.json"
  --returns-output "$output_dir/strategy-returns.csv"
  --target-name target_next_close_up
  --execution-delay-sessions 1
  --position-hold intraday
  --probability-source calibrated
  --threshold 0.5
  --fee-bps 1
  --half-spread-bps 2
  --slippage-bps 2
  --bootstrap-block-sessions 20
  --bootstrap-samples 1000
  --bootstrap-seed 42
)
"$backtest" "${backtest_args[@]}" > "$output_dir/backtest.stdout.log" 2> "$output_dir/backtest.stderr.log"

"$backend_root/scripts/summarize_v2_xlk_evaluation.sh" "$output_dir" > "$output_dir/summary.md"

model_index="$output_dir/fold-model-index.json"
(
  printf '[\n'
  first=1
  while IFS= read -r model; do
    month="$(basename "$model" | sed -E 's/^combined\.([0-9]{4}-[0-9]{2})\.best\.ubj$/\1/')"
    sha="$(shasum -a 256 "$model" | awk '{print $1}')"
    if (( first == 0 )); then printf ',\n'; fi
    first=0
    jq -n --arg month "$month" --arg path "${model#"$output_dir"/}" --arg sha "$sha" \
      '{test_month:$month,model_path:$path,model_sha256:$sha}'
  done < <(find "$output_dir/fold-models" -maxdepth 1 -type f -name 'combined.*.best.ubj' | sort)
  printf '\n]\n'
) > "$model_index"

jq -n \
  --arg run_id "$run_id" \
  --arg generated_utc "$(date -u +%Y-%m-%dT%H:%M:%SZ)" \
  --arg uname "$(uname -a)" \
  --arg cmake_version "$(cmake --version | head -1)" \
  --arg compiler_version "$(c++ --version | head -1)" \
  --arg host_arch "$(uname -m)" \
  --arg xgboost_version "$(brew list --versions xgboost 2>/dev/null || true)" \
  --arg dataset_path "$dataset" \
  --arg dataset_sha "$(shasum -a 256 "$dataset" | awk '{print $1}')" \
  --arg dataset_manifest_sha "$(shasum -a 256 "$dataset_manifest" | awk '{print $1}')" \
  --arg prices_path "$prices" \
  --arg prices_sha "$(shasum -a 256 "$prices" | awk '{print $1}')" \
  --arg finbert_manifest_sha "$(shasum -a 256 "$finbert_manifest" | awk '{print $1}')" \
  --arg finbert_base_sha "$(jq -r .model_sha256 "$finbert_manifest")" \
  --arg finbert_pooled_sha "$(jq -r .finbert_model_sha256 "$dataset_manifest")" \
  --argjson finbert_model_files_present "$finbert_model_files_present" \
  --arg tokenizer_sha "$(jq -r .tokenizer_sha256 "$dataset_manifest")" \
  --arg finbert_version "$(jq -r .finbert_version "$dataset_manifest")" \
  --arg tokenizer_version "$(jq -r .tokenizer_version "$dataset_manifest")" \
  --arg aggregation_version "$(jq -r .aggregation_version "$dataset_manifest")" \
  --arg predictions_sha "$(shasum -a 256 "$predictions" | awk '{print $1}')" \
  --arg artifact_verification_sha "$(shasum -a 256 "$output_dir/input-artifact-verification.json" | awk '{print $1}')" \
  --arg calibration_verification_sha "$(shasum -a 256 "$monthly.verification.json" | awk '{print $1}')" \
  --arg training_report_sha "$(shasum -a 256 "$monthly" | awk '{print $1}')" \
  --arg backtest_report_sha "$(shasum -a 256 "$output_dir/strategy-backtest.json" | awk '{print $1}')" \
  --arg summary_sha "$(shasum -a 256 "$output_dir/summary.md" | awk '{print $1}')" \
  --argjson verified_rows "$(jq -r .verified_rows "$output_dir/label-verification.json")" \
  --argjson monthly "$(cat "$monthly")" \
  --argjson backtest "$(cat "$output_dir/strategy-backtest.json")" \
  --slurpfile models "$model_index" \
  '{run_id:$run_id,status:"experimental_research_only",generated_utc:$generated_utc,
    environment:{uname:$uname,architecture:$host_arch,cmake:$cmake_version,compiler:$compiler_version,xgboost:$xgboost_version},
    source_label:"historical local dataset; no provider call made",
    inputs:{feature_dataset:$dataset_path,feature_dataset_sha256:$dataset_sha,
      feature_dataset_manifest_sha256:$dataset_manifest_sha,market_history:$prices_path,
      artifact_verification_path:"input-artifact-verification.json",
      artifact_verification_sha256:$artifact_verification_sha,
      market_history_sha256:$prices_sha,finbert_manifest_sha256:$finbert_manifest_sha,
      frozen_finbert:{version:$finbert_version,base_onnx_sha256:$finbert_base_sha,
        pooled_onnx_sha256:$finbert_pooled_sha,tokenizer_version:$tokenizer_version,
        tokenizer_sha256:$tokenizer_sha,aggregation_version:$aggregation_version,
        onnx_model_files_present:$finbert_model_files_present,cached_features_reused_without_inference:true}},
    target:{name:"target_next_close_up",definition:"1 iff close[t+1] > close[t]",
      label_verification_file:"label-verification.json",verified_rows:$verified_rows,mismatches:0},
    training:{model_type:"XGBoost only",feature_subset:"combined",rounds:75,early_stopping_rounds:20,
      seed:42,purge_sessions:1,outer_test:"2021-01 through 2023-12 monthly",validation:"trailing six months",
      calibration:{kind:"bounded_heuristic_platt",fit_window:"trailing six months; reused for early stopping and calibration",
        iterations_max:25,intercept_bounds:[-2,2],slope_bounds:[0.75,1.25],threshold:0.5,
        independent_reload_verification_path:"monthly-evaluation.json.verification.json",
        independent_reload_verification_sha256:$calibration_verification_sha},
      report_path:"monthly-evaluation.json",report_sha256:$training_report_sha,
      generated_summary_path:"summary.md",generated_summary_sha256:$summary_sha,
      pooled_raw_classification:$monthly.pooled_test,pooled_calibrated_classification:$monthly.pooled_calibrated_test,
      prediction_path:("monthly-evaluation.json.oos_predictions.csv"),predictions_sha256:$predictions_sha,
      window_count:($monthly.windows|length),feature_schema_sha256:$monthly.protocol.feature_schema_sha256,
      feature_order:$monthly.protocol.feature_order,folds:([$monthly.windows[] as $w |
        $models[0][] | select(.test_month == $w.test_month) |
        {test_month:$w.test_month,train_start:$w.train_start,train_end:$w.train_end,
         validation_start:$w.validation_start,validation_end:$w.validation_end,
         test_start:$w.test_start,test_end:$w.test_end,selected_best_iteration:$w.selected_best_iteration,
         platt_calibrator:$w.platt_calibrator,
         model_path:.model_path,model_sha256:.model_sha256}])},
    strategy:{target_definition:$backtest.protocol.target_definition,
      return_interval:"next-session open to same-session close, separate from close-to-close label",
      execution_delay_sessions:1,fee_bps:1,half_spread_bps:2,slippage_bps:2,
      report_path:"strategy-backtest.json",report_sha256:$backtest_report_sha,
      classification:$backtest.out_of_sample.classification,net_strategy:$backtest.out_of_sample.strategy,
      baselines:$backtest.out_of_sample.baselines},
    limitations:["FNSPID publication timestamps remain unverified", "FNSPID source data ends in 2023",
      "validated SEC N-PORT holdings begin in 2019", "historical provider-derived features and predictions remain private",
      "no performance or profitability conclusion follows from this one XLK experiment"]}' \
  > "$output_dir/run-manifest.json"

echo "XLK next-close evaluation complete: $output_dir"
echo "Outer windows: $window_count; preserved fold models: $model_count"
echo "Private results stay under backend/artifacts (ignored by Git)."
