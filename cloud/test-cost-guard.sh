#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
runner="$root/cloud/run-dataflow-guarded.sh"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cat > "$tmp/contract.json" <<'JSON'
{"runner":"DataflowRunner","input_io":"PubSubIO","output_io":"PubSubIO","hard_limits_enforced":true,"max_messages_parameter":"maxMessages","max_runtime_parameter":"maxRuntimeSeconds","template_uri":"gs://test-bucket/test-template.json","artifact_sha256":"sha256:0000000000000000000000000000000000000000000000000000000000000000"}
JSON

base=(--project test-project --region us-central1 --job-name arrakis-test-run
  --template-uri gs://test-bucket/test-template.json
  --input-subscription projects/test-project/subscriptions/arrakis-test
  --output-topic projects/test-project/topics/arrakis-test
  --staging-location gs://test-bucket/staging --temp-location gs://test-bucket/temp
  --pipeline-contract "$tmp/contract.json" --max-messages 1000 --duration-minutes 10
  --max-workers 1 --machine-type e2-standard-2 --disk-gib 30 --message-bytes 700
  --pubsub-passes 2 --pubsub-usd-per-tib 40 --vcpu-usd-per-hour 0.1
  --memory-usd-per-gib-hour 0.01 --disk-usd-per-gib-hour 0.0001
  --other-charges-usd 0.1 --contingency-usd 0.1 --estimate-file "$tmp/estimate.json")

PATH="$tmp:$PATH" "$runner" "${base[@]}" > "$tmp/dry-run.out"
grep -q 'Dry-run only; no gcloud command or cloud API call was made.' "$tmp/dry-run.out"
jq -e '.estimate_usd.total > 0 and .estimate_usd.total < 1 and .max_messages == 1000 and .duration_minutes == 10' "$tmp/estimate.json" >/dev/null
estimate_hash="$(shasum -a 256 "$tmp/estimate.json" | awk '{print $1}')"

if "$runner" "${base[@]}" --launch --confirm-estimate --approved-budget-usd 1 --approved-estimate-sha256 "$(printf '%064d' 0)" >"$tmp/wrong-hash.out" 2>&1; then
  echo "guard accepted a mismatched estimate hash" >&2; exit 1
fi
grep -q 'Approved hash does not match' "$tmp/wrong-hash.out"
if "$runner" "${base[@]}" --launch --confirm-estimate --approved-budget-usd 0.01 --approved-estimate-sha256 "$estimate_hash" >"$tmp/low-budget.out" 2>&1; then
  echo "guard accepted a budget below estimate" >&2; exit 1
fi
grep -q 'Estimate exceeds' "$tmp/low-budget.out"
if "$runner" "${base[@]}" --max-messages 100001 >"$tmp/over-cap.out" 2>&1; then
  echo "guard accepted a message cap above the hard ceiling" >&2; exit 1
fi
grep -q 'Message cap must be' "$tmp/over-cap.out"
echo "Cloud cost guard passed local-only dry-run, hash approval, budget, and hard-cap tests."
