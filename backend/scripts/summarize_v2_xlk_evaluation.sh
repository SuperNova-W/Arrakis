#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 PRIVATE_RUN_DIRECTORY" >&2
  exit 2
fi
run_dir="$1"
monthly="$run_dir/monthly-evaluation.json"
backtest="$run_dir/strategy-backtest.json"
verification="$monthly.verification.json"
input_verification="$run_dir/input-artifact-verification.json"
[[ -f "$monthly" && -f "$backtest" && -f "$verification" && -f "$input_verification" ]] || {
  echo "Run outputs or artifact verification are incomplete." >&2; exit 2;
}

printf '# XLK next-close evaluation summary\n\n'
printf 'Status: experimental research only. These figures come from local historical derived features and remain subject to source-time and holdings limitations.\n\n'
printf 'Target: `%s`; windows: %s; held-out rows: %s; test dates: %s through %s.\n\n' \
  "$(jq -r .protocol.target "$monthly")" \
  "$(jq -r '.windows|length' "$monthly")" \
  "$(jq -r .out_of_sample.rows "$backtest")" \
  "$(jq -r .out_of_sample.start "$backtest")" \
  "$(jq -r .out_of_sample.end "$backtest")"

printf 'Input verification: dataset SHA-256 `%s`; schema `%s`; exact ONNX/vocabulary files present: %s; FinBERT article inference rerun: no.\n' \
  "$(jq -r .dataset_sha256 "$input_verification")" \
  "$(jq -r .feature_schema_sha256 "$input_verification")" \
  "$(jq -r .finbert_model_files_present "$input_verification")"
printf 'Saved-artifact verification: %s folds, %s rows; max probability/calibrated-probability error %s / %s (tolerance %s).\n\n' \
  "$(jq -r .folds_verified "$verification")" \
  "$(jq -r .rows_verified "$verification")" \
  "$(jq -r .maximum_absolute_probability_delta "$verification")" \
  "$(jq -r .maximum_absolute_calibrated_probability_delta "$verification")" \
  "$(jq -r .tolerance "$verification")"

printf '| Classifier output | Accuracy | ROC AUC | Log loss | Mean probability |\n'
printf '|---|---:|---:|---:|---:|\n'
jq -r '[["Raw XGBoost", .pooled_test], ["Fold calibrated", .pooled_calibrated_test]][] |
  "| \(.[0]) | \(.[1].accuracy) | \(.[1].roc_auc) | \(.[1].log_loss) | \(.[1].mean_probability) |"' "$monthly"
jq -r '"| Fold calibrated (strategy report) | \(.out_of_sample.classification.accuracy) | \(.out_of_sample.classification.roc_auc) | \(.out_of_sample.classification.log_loss) | n/a |"' "$backtest"

printf '\n| Return series | Total return | CAGR | Sharpe | Sortino | Max drawdown | Turnover | Profit factor |\n'
printf '|---|---:|---:|---:|---:|---:|---:|---:|\n'
jq -r '.out_of_sample as $o |
  [["Model, next-open to same close", $o.strategy], ["Buy and hold, continuous", $o.baselines.buy_and_hold],
   ["Momentum 20, intraday", $o.baselines.momentum_20], ["MA 20/50, intraday", $o.baselines.moving_average_20_50]][] |
  "| \(.[0]) | \(.[1].total_return) | \(.[1].cagr) | \(.[1].sharpe) | \(.[1].sortino) | \(.[1].maximum_drawdown) | \(.[1].turnover) | \(.[1].profit_factor) |"' "$backtest"

printf '\nExecution uses 1 bp fee, 2 bp half-spread and 2 bp slippage per unit turnover; model signals are long-or-cash at threshold 0.5. The target label `close[t+1] > close[t]` is separate from the modeled next-session open-to-close return. The continuous buy-and-hold benchmark has a different holding interval.\n'
printf 'Calibration is a bounded Platt-style heuristic; the trailing validation window also selects early stopping, so the coefficient fit is not independent of that selection. Its calibrated out-of-sample log loss is shown even when it worsens the raw score.\n'
