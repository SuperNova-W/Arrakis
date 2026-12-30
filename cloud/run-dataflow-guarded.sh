#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'HELP'
Cost-guarded Dataflow Flex Template runner. Dry-run is the default and makes no cloud calls.
Inputs are mandatory; no env/default project, prices, run limits, or credentials are supplied.

Required: --project --region --job-name --template-uri gs://... --input-subscription projects/.../subscriptions/...
  --output-topic projects/.../topics/... --staging-location gs://... --temp-location gs://...
  --pipeline-contract FILE (DataflowRunner/PubSub path and hard-cap manifest)
  --max-messages (<=100000) --duration-minutes (<=30) --max-workers (<=2)
  --machine-type e2-standard-2|e2-standard-4 --disk-gib (30..50) --message-bytes (<=1048576)
  --pubsub-passes (1..4) --pubsub-usd-per-tib --vcpu-usd-per-hour
  --memory-usd-per-gib-hour --disk-usd-per-gib-hour --other-charges-usd (>0)
  --contingency-usd (>0) --estimate-file PATH

Launch only after reviewing the dry-run JSON and SHA-256: repeat the same inputs with
--launch --approved-budget-usd AMOUNT --approved-estimate-sha256 HASH --confirm-estimate.
The template must enforce maxMessages/maxRuntimeSeconds in the running pipeline. The local
BeamOracle is not a Dataflow template. The script creates no topic, bucket, IAM role, or credential.
HELP
}

# Parse named options; all remain empty unless passed explicitly.
while (($#)); do
  case "$1" in
    --project) project="${2:-}";; --region) region="${2:-}";; --job-name) job="${2:-}";;
    --template-uri) template="${2:-}";; --input-subscription) sub="${2:-}";; --output-topic) topic="${2:-}";;
    --staging-location) staging="${2:-}";; --temp-location) temp="${2:-}";; --pipeline-contract) contract="${2:-}";;
    --max-messages) messages="${2:-}";; --duration-minutes) minutes="${2:-}";; --max-workers) workers="${2:-}";;
    --machine-type) machine="${2:-}";; --disk-gib) disk="${2:-}";; --message-bytes) bytes="${2:-}";;
    --pubsub-passes) passes="${2:-}";; --pubsub-usd-per-tib) pubsub_rate="${2:-}";;
    --vcpu-usd-per-hour) cpu_rate="${2:-}";; --memory-usd-per-gib-hour) mem_rate="${2:-}";;
    --disk-usd-per-gib-hour) disk_rate="${2:-}";; --other-charges-usd) other="${2:-}";;
    --contingency-usd) contingency="${2:-}";; --estimate-file) estimate_file="${2:-}";;
    --approved-budget-usd) budget="${2:-}";; --approved-estimate-sha256) approved_hash="${2:-}";;
    --launch) launch=1;; --confirm-estimate) confirm=1;; -h|--help) usage; exit 0;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 2;;
  esac
  if [[ "$1" == --launch ]]; then shift; elif [[ "$1" == --confirm-estimate ]]; then shift; else shift 2; fi
done

: "${launch:=0}" "${confirm:=0}"
required=("${project:-}" "${region:-}" "${job:-}" "${template:-}" "${sub:-}" "${topic:-}" "${staging:-}" "${temp:-}" "${contract:-}"
  "${messages:-}" "${minutes:-}" "${workers:-}" "${machine:-}" "${disk:-}" "${bytes:-}" "${passes:-}"
  "${pubsub_rate:-}" "${cpu_rate:-}" "${mem_rate:-}" "${disk_rate:-}" "${other:-}" "${contingency:-}" "${estimate_file:-}")
for item in "${required[@]}"; do [[ -n "$item" ]] || { echo "All estimate inputs are required; no defaults are read." >&2; usage >&2; exit 2; }; done

[[ "$template" == gs://* && "$staging" == gs://* && "$temp" == gs://* ]] || { echo "Template, staging and temp paths must use gs://" >&2; exit 2; }
[[ "$sub" == projects/*/subscriptions/* && "$topic" == projects/*/topics/* ]] || { echo "Use fully-qualified subscription/topic resource names." >&2; exit 2; }
[[ -f "$contract" && ! -L "$contract" ]] || { echo "Pipeline contract must be a local JSON file." >&2; exit 2; }
jq -e --arg uri "$template" '.runner == "DataflowRunner" and .input_io == "PubSubIO" and .output_io == "PubSubIO" and .hard_limits_enforced == true and .max_messages_parameter == "maxMessages" and .max_runtime_parameter == "maxRuntimeSeconds" and .template_uri == $uri and (.artifact_sha256 | test("^sha256:[0-9a-f]{64}$"))' "$contract" >/dev/null || { echo "Pipeline manifest must prove Dataflow/PubSub execution, immutable artifact digest, and in-job caps." >&2; exit 2; }
[[ "$job" =~ ^[a-z][a-z0-9-]{2,39}$ ]] || { echo "Job name must be 3..40 lowercase letters/digits/hyphens." >&2; exit 2; }
[[ "$machine" == e2-standard-2 || "$machine" == e2-standard-4 ]] || { echo "Machine type must be e2-standard-2 or e2-standard-4." >&2; exit 2; }
[[ "$messages" =~ ^[1-9][0-9]*$ ]] && ((messages <= 100000)) || { echo "Message cap must be 1..100000." >&2; exit 2; }
[[ "$minutes" =~ ^[1-9][0-9]*$ ]] && ((minutes <= 30)) || { echo "Duration cap must be 1..30 minutes." >&2; exit 2; }
[[ "$workers" =~ ^[1-9][0-9]*$ ]] && ((workers <= 2)) || { echo "Worker cap must be 1..2." >&2; exit 2; }
[[ "$disk" =~ ^[0-9]+$ ]] && ((disk >= 30 && disk <= 50)) || { echo "Disk must be 30..50 GiB." >&2; exit 2; }
[[ "$bytes" =~ ^[1-9][0-9]*$ ]] && ((bytes <= 1048576)) || { echo "Message size must be 1..1048576 bytes." >&2; exit 2; }
[[ "$passes" =~ ^[1-9][0-9]*$ ]] && ((passes <= 4)) || { echo "Pub/Sub pass count must be 1..4." >&2; exit 2; }
for price in "$pubsub_rate" "$cpu_rate" "$mem_rate" "$disk_rate" "$other" "$contingency"; do
  awk -v n="$price" 'BEGIN { if (n !~ /^[0-9]+([.][0-9]+)?$/ || n < 0) exit 1 }' || { echo "Price/allowance inputs must be explicit non-negative decimals." >&2; exit 2; }
done
for rate in "$pubsub_rate" "$cpu_rate" "$mem_rate" "$disk_rate" "$other" "$contingency"; do
  awk -v n="$rate" 'BEGIN { if (n <= 0) exit 1 }' || { echo "Unit prices, other-charge allowance and contingency must all be positive." >&2; exit 2; }
done
if ((launch == 0)); then
  [[ ! -e "$estimate_file" && ! -L "$estimate_file" ]] || { echo "Refusing to overwrite existing estimate file or symlink." >&2; exit 2; }
  generated_estimate="$estimate_file"
else
  [[ -f "$estimate_file" && ! -L "$estimate_file" ]] || { echo "Launch requires the reviewed dry-run estimate file." >&2; exit 2; }
  generated_estimate="${estimate_file}.recheck.$$"
  trap 'rm -f "$generated_estimate"' EXIT
fi

if [[ "$machine" == e2-standard-2 ]]; then vcpus=2; memory=8; else vcpus=4; memory=16; fi
worker_cost="$(awk -v w="$workers" -v h="$minutes" -v c="$vcpus" -v cp="$cpu_rate" -v m="$memory" -v mp="$mem_rate" -v d="$disk" -v dp="$disk_rate" 'BEGIN { printf "%.8f", w*h/60*(c*cp+m*mp+d*dp) }')"
pubsub_cost="$(awk -v n="$messages" -v b="$bytes" -v p="$passes" -v r="$pubsub_rate" 'BEGIN { if (b<1024) b=1024; printf "%.8f", n*b*p/1099511627776*r }')"
total="$(awk -v a="$worker_cost" -v b="$pubsub_cost" -v c="$other" -v d="$contingency" 'BEGIN { printf "%.8f", a+b+c+d }')"
mkdir -p "$(dirname "$estimate_file")"
jq -n --arg project "$project" --arg region "$region" --arg job "$job" --arg template "$template" \
  --arg contract_sha256 "$(shasum -a 256 "$contract" | awk '{print $1}')" \
  --arg input_subscription "$sub" --arg output_topic "$topic" --arg machine "$machine" \
  --argjson max_messages "$messages" --argjson duration_minutes "$minutes" --argjson max_workers "$workers" \
  --argjson worker_vcpus "$vcpus" --argjson worker_memory_gib "$memory" --argjson worker_disk_gib "$disk" \
  --argjson message_bytes "$bytes" --argjson pubsub_passes "$passes" --argjson worker_cost "$worker_cost" \
  --argjson pubsub_cost "$pubsub_cost" --argjson other_charges "$other" --argjson contingency "$contingency" --argjson total "$total" \
  '{project:$project,region:$region,job:$job,template:$template,pipeline_contract_sha256:$contract_sha256,input_subscription:$input_subscription,output_topic:$output_topic,
    max_messages:$max_messages,duration_minutes:$duration_minutes,max_workers:$max_workers,machine_type:$machine,
    worker_vcpus:$worker_vcpus,worker_memory_gib:$worker_memory_gib,worker_disk_gib:$worker_disk_gib,
    message_bytes:$message_bytes,pubsub_message_passes:$pubsub_passes,
    estimate_usd:{dataflow_worker_resources:$worker_cost,pubsub_throughput:$pubsub_cost,other_usage_allowance:$other_charges,contingency:$contingency,total:$total},
    pricing_note:"Rates supplied by operator. No free tier/credits deducted. Pub/Sub applies 1 KiB minimum per message pass. Other allowance must cover Streaming Engine, storage, logging, network, and unmodeled charges. Not a quote."}' > "$generated_estimate"
hash="$(shasum -a 256 "$generated_estimate" | awk '{print $1}')"
if ((launch == 1)); then
  prior_hash="$(shasum -a 256 "$estimate_file" | awk '{print $1}')"
  [[ "$prior_hash" == "$hash" ]] || { echo "Inputs differ from the reviewed estimate file." >&2; exit 2; }
  rm -f "$generated_estimate"
fi
printf 'Estimated USD: %s\nEstimate JSON: %s\nEstimate SHA-256: %s\n' "$total" "$estimate_file" "$hash"

if ((launch == 0)); then echo "Dry-run only; no gcloud command or cloud API call was made."; exit 0; fi
if ((confirm != 1)) || [[ -z "${budget:-}" || -z "${approved_hash:-}" ]]; then echo "Launch requires --confirm-estimate, --approved-budget-usd, and --approved-estimate-sha256." >&2; exit 2; fi
[[ "$approved_hash" == "$hash" ]] || { echo "Approved hash does not match this exact estimate/config." >&2; exit 2; }
awk -v t="$total" -v b="$budget" 'BEGIN { if (b !~ /^[0-9]+([.][0-9]+)?$/ || b <= 0 || t > b) exit 1 }' || { echo "Estimate exceeds or lacks valid approved budget." >&2; exit 2; }
command -v gcloud >/dev/null || { echo "gcloud is needed only for an explicitly approved launch." >&2; exit 2; }

echo "Launching approved template. The template must self-terminate at both maxMessages and maxRuntimeSeconds."
gcloud dataflow flex-template run "$job" --project "$project" --region "$region" --template-file-gcs-location "$template" \
  --max-workers "$workers" --worker-machine-type "$machine" --staging-location "$staging" --temp-location "$temp" \
  --parameters "inputSubscription=$sub,outputTopic=$topic,maxMessages=$messages,maxRuntimeSeconds=$((minutes*60))" \
  --additional-pipeline-options "diskSizeGb=$disk" --additional-user-labels "arrakis-cost-guard=true,arrakis-estimate=${hash:0:16}"
echo "Cleanup if the template has not stopped: gcloud dataflow jobs cancel $job --project $project --region $region --quiet"
