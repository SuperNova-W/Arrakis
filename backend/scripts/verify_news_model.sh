#!/usr/bin/env bash
# Verify the exact deployment artifact and the audited v1 -> v2 compatibility.
set -euo pipefail
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
verified=0
for manifest in "$backend_root"/deploy/news_models/*.json.manifest.json; do
    model=${manifest%.manifest.json}
    symbol=$(jq -r '.symbol' "$manifest")
    actual=$(shasum -a 256 "$model" | cut -d' ' -f1)
    expected_model=$(jq -r '.model_sha256' "$manifest")
    [ "$actual" = "$expected_model" ] || { echo "Model checksum mismatch: $symbol" >&2; exit 1; }
    actual_schema=$(jq -r '.feature_names[]' "$manifest" | shasum -a 256 | cut -d' ' -f1)
    expected_schema=$(jq -r '.feature_schema_sha256 // empty' "$manifest")
    [ "$actual_schema" = "$expected_schema" ] || { echo "Feature-name SHA-256 mismatch: $symbol" >&2; exit 1; }
    jq -e --arg symbol "$symbol" --arg schema_hash "$expected_schema" '
      .symbol == $symbol and .model_type == "xgboost" and .target == "target_next_close_up" and
      .feature_schema_hash == "xlk-combined-features-v2" and
      .runtime_feature_schema_hash == "xlk-combined-features-v2" and
      .feature_schema_sha256 == $schema_hash and (.feature_names | length == 36)' "$manifest" >/dev/null
    jq -e '.learner.learner_model_param.num_feature == "36" and .learner.objective.name == "binary:logistic"' "$model" >/dev/null
    jq -e --slurpfile finbert "$backend_root/models/finbert/manifest.json" '
      .finbert_model_sha256 == $finbert[0].model_sha256 and
      .tokenizer_sha256 == $finbert[0].vocabulary_sha256 and
      .finbert_runtime_model_sha256 == $finbert[0].derived_embedding_model_sha256' "$manifest" >/dev/null
    verified=$((verified + 1))
done
echo "PASS: ${verified} sector model checksums, ordered-feature SHA-256 values, targets and FinBERT versions"
