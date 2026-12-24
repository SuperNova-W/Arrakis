#!/usr/bin/env bash
set -euo pipefail

backend_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir=${ARRAKIS_BUILD_DIR:-"$backend_root/build/v2-ranking-dev"}
artifact_dir=${ARRAKIS_RISK_RANK_ARTIFACT_DIR:-"$backend_root/artifacts/risk-adjusted-ranker-20261224"}
trainer="$build_dir/arrakis-train-forward-return-ranker"
backtester="$build_dir/arrakis-backtest-forward-rank-portfolio"
manifest="$artifact_dir/run-manifest.json"

[[ -x "$trainer" ]] || { echo "Missing ranker executable: $trainer" >&2; exit 1; }
[[ -x "$backtester" ]] || { echo "Missing portfolio backtester: $backtester" >&2; exit 1; }
[[ -f "$manifest" ]] || { echo "Missing H009 preregistered run manifest: $manifest" >&2; exit 1; }
[[ "$(jq -r '.holdout' "$manifest")" == "not accessed" ]] || {
  echo "Refusing run because the manifest no longer marks the holdout as untouched" >&2; exit 1;
}
expected_panel_sha=$(jq -r '.feature_panel_sha256' "$manifest")
actual_panel_sha=$(shasum -a 256 "$backend_root/data/features_v3_1/pooled.csv" | awk '{print $1}')
[[ "$actual_panel_sha" == "$expected_panel_sha" ]] || {
  echo "Feature panel checksum differs from the preregistered manifest" >&2; exit 1;
}

for horizon in 5 20; do
  dataset="$artifact_dir/dataset_${horizon}d.csv"
  report="$artifact_dir/report_${horizon}d.json"
  strategy="$artifact_dir/backtest_${horizon}d.csv"
  checkpoints="$artifact_dir/checkpoints_${horizon}d"
  [[ -f "$dataset" ]] || { echo "Missing dataset: $dataset" >&2; exit 1; }
  [[ ! -e "$report" ]] || { echo "Refusing to overwrite existing report: $report" >&2; exit 1; }
  [[ ! -e "$strategy" ]] || { echo "Refusing to overwrite existing strategy report: $strategy" >&2; exit 1; }
  expected_dataset_sha=$(jq -r ".dataset_${horizon}d_sha256" "$manifest")
  actual_dataset_sha=$(shasum -a 256 "$dataset" | awk '{print $1}')
  [[ "$actual_dataset_sha" == "$expected_dataset_sha" ]] || {
    echo "Horizon ${horizon}: dataset checksum differs from the preregistered manifest" >&2; exit 1;
  }
  "$trainer" "$dataset" "$report" "$checkpoints" 2019-07 2022-10 "$horizon" 20
  jq -e --argjson horizon "$horizon" \
    '.fold_count == 40 and .test_row_count > 0 and .horizon_sessions == $horizon and
     .feature_order_hash_fnv1a64 == "fcd1409a93c403f5"' "$report" >/dev/null
  awk -F, 'NR>1 { d=substr($1,1,10); if(d>"2022-10-31")bad++; if(d>last)last=d; if(first=="")first=d; rows++ } END { if(rows==0 || bad>0)exit 1; print "rows="rows ", first="first ", last="last }' \
    "$report.oos_predictions.csv"
  "$backtester" "$report.oos_predictions.csv" "$backend_root/data/history" "$strategy" "$horizon"
done

jq --arg report5_sha "$(shasum -a 256 "$artifact_dir/report_5d.json" | awk '{print $1}')" \
   --arg pred5_sha "$(shasum -a 256 "$artifact_dir/report_5d.json.oos_predictions.csv" | awk '{print $1}')" \
   --arg report20_sha "$(shasum -a 256 "$artifact_dir/report_20d.json" | awk '{print $1}')" \
   --arg pred20_sha "$(shasum -a 256 "$artifact_dir/report_20d.json.oos_predictions.csv" | awk '{print $1}')" \
   --arg strategy5_sha "$(shasum -a 256 "$artifact_dir/backtest_5d.csv" | awk '{print $1}')" \
   --arg returns5_sha "$(shasum -a 256 "$artifact_dir/backtest_5d.csv.returns.csv" | awk '{print $1}')" \
   --arg strategy20_sha "$(shasum -a 256 "$artifact_dir/backtest_20d.csv" | awk '{print $1}')" \
   --arg returns20_sha "$(shasum -a 256 "$artifact_dir/backtest_20d.csv.returns.csv" | awk '{print $1}')" \
   '.status="development folds complete; no 2023 evaluation" |
    .reports={"5d":{"json_sha256":$report5_sha,"predictions_sha256":$pred5_sha},
              "20d":{"json_sha256":$report20_sha,"predictions_sha256":$pred20_sha}} |
    .costed_backtests={"5d":{"report_sha256":$strategy5_sha,"returns_sha256":$returns5_sha},
                       "20d":{"report_sha256":$strategy20_sha,"returns_sha256":$returns20_sha}}' \
   "$manifest" > "$manifest.tmp"
mv "$manifest.tmp" "$manifest"
printf 'H009 development complete; 2023 holdout not accessed. Artifacts: %s\n' "$artifact_dir"
