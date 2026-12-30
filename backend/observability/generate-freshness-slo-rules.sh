#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Generate opt-in freshness burn alerts for Prometheus.

Required explicit inputs:
  --enable                         Acknowledge that this is an operator-selected SLO.
  --target-le SECONDS              Exact finite histogram bucket (e.g. 1.000).
  --error-budget-ratio FRACTION    Allowed fraction of observations above target (0 < x < 1).
  --slo-window-days DAYS           Explicit rolling SLO budget period (positive integer).
  --output PATH                    Generated rules file.

No target is supplied by default. The metric is first raw receive to feature checkpoint and
excludes missing, future and over-one-hour timestamps; those exclusions are diagnostic counters.
EOF
}

enabled=0
target_le=""
budget=""
window_days=""
output=""
while (($#)); do
  case "$1" in
    --enable) enabled=1; shift ;;
    --target-le) target_le="${2:-}"; shift 2 ;;
    --error-budget-ratio) budget="${2:-}"; shift 2 ;;
    --slo-window-days) window_days="${2:-}"; shift 2 ;;
    --output) output="${2:-}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
done

if [[ "$enabled" != 1 || -z "$target_le" || -z "$budget" || -z "$window_days" || -z "$output" ]]; then
  echo "SLO rule generation requires --enable, explicit bucket, error budget, budget period and output path" >&2
  usage >&2
  exit 2
fi

case "$target_le" in
  0.001|0.005|0.010|0.025|0.050|0.100|0.250|0.500|1.000|2.500|5.000|10.000|30.000|60.000|120.000|300.000|600.000) ;;
  *) echo "target must exactly match a finite feature histogram bucket" >&2; exit 2 ;;
esac

if ! awk -v value="$budget" 'BEGIN { if (value ~ /^[0-9]*\.?[0-9]+$/ && value > 0 && value < 1) exit 0; exit 1 }'; then
  echo "error budget ratio must be a numeric fraction strictly between 0 and 1" >&2
  exit 2
fi
if ! [[ "$window_days" =~ ^[1-9][0-9]*$ ]] || ((window_days > 366)); then
  echo "SLO window must be an integer from 1 to 366 days" >&2
  exit 2
fi
if [[ -e "$output" || -L "$output" ]]; then
  echo "refusing to overwrite existing file or symlink: $output" >&2
  exit 2
fi

fast_burn="$(awk -v days="$window_days" 'BEGIN { printf "%.4g", 0.48 * days }')"
slow_burn="$(awk -v days="$window_days" 'BEGIN { printf "%.4g", 0.2 * days }')"

mkdir -p "$(dirname "$output")"
cat > "$output" <<EOF
groups:
  - name: arrakis-configured-freshness-slo
    interval: 1m
    rules:
      - record: arrakis:freshness_bad_ratio:5m
        expr: >-
          (1 - (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_bucket{le="$target_le"}[5m]))
          / sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[5m]))))
          and on (job) (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[5m])) > 0)
      - record: arrakis:freshness_bad_ratio:30m
        expr: >-
          (1 - (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_bucket{le="$target_le"}[30m]))
          / sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[30m]))))
          and on (job) (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[30m])) > 0)
      - record: arrakis:freshness_bad_ratio:1h
        expr: >-
          (1 - (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_bucket{le="$target_le"}[1h]))
          / sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[1h]))))
          and on (job) (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[1h])) > 0)
      - record: arrakis:freshness_bad_ratio:6h
        expr: >-
          (1 - (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_bucket{le="$target_le"}[6h]))
          / sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[6h]))))
          and on (job) (sum by (job) (rate(feature_source_first_receive_to_checkpoint_seconds_count[6h])) > 0)
      - alert: ArrakisFreshnessFastBurn
        expr: (arrakis:freshness_bad_ratio:5m / $budget > $fast_burn) and on (job) (arrakis:freshness_bad_ratio:1h / $budget > $fast_burn)
        labels:
          severity: warning
          slo: freshness
        annotations:
          summary: "Arrakis freshness error budget is burning quickly"
          description: "{{ \$labels.job }} exceeds the configured $target_le second threshold with a >$fast_burn x burn over both 5m and 1h (rolling $window_days day budget). Check source receive timestamps, window maturation, and feature checkpoint progress."
      - alert: ArrakisFreshnessSlowBurn
        expr: (arrakis:freshness_bad_ratio:30m / $budget > $slow_burn) and on (job) (arrakis:freshness_bad_ratio:6h / $budget > $slow_burn)
        labels:
          severity: warning
          slo: freshness
        annotations:
          summary: "Arrakis freshness error budget is burning steadily"
          description: "{{ \$labels.job }} exceeds the configured $target_le second threshold with a >$slow_burn x burn over both 30m and 6h (rolling $window_days day budget). Check source receive timestamps, window maturation, and feature checkpoint progress."
EOF
printf 'Generated %s\n' "$output"
