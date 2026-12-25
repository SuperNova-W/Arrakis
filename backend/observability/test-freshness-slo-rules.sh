#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
generator="$repo_root/backend/observability/generate-freshness-slo-rules.sh"
test_dir="$(mktemp -d)"
trap 'rm -rf "$test_dir"' EXIT

if "$generator" --target-le 1.000 --error-budget-ratio 0.01 --slo-window-days 30 --output "$test_dir/should-not-exist.yml"; then
  echo "generator unexpectedly enabled an SLO without explicit --enable" >&2
  exit 1
fi
if "$generator" --enable --target-le 0.200 --error-budget-ratio 0.01 --slo-window-days 30 --output "$test_dir/invalid-bucket.yml"; then
  echo "generator unexpectedly accepted an unsupported histogram bucket" >&2
  exit 1
fi
if "$generator" --enable --target-le 1.000 --error-budget-ratio 0 --slo-window-days 30 --output "$test_dir/invalid-budget.yml"; then
  echo "generator unexpectedly accepted a zero error budget" >&2
  exit 1
fi
printf 'protected input\n' > "$test_dir/protected.yml"
if "$generator" --enable --target-le 1.000 --error-budget-ratio 0.01 --slo-window-days 30 --output "$test_dir/protected.yml"; then
  echo "generator unexpectedly overwrote an existing file" >&2
  exit 1
fi
grep -q '^protected input$' "$test_dir/protected.yml"

"$generator" --enable --target-le 1.000 --error-budget-ratio 0.01 --slo-window-days 30 --output "$test_dir/slo-rules.yml"
promtool check rules "$test_dir/slo-rules.yml"

cat > "$test_dir/test.yml" <<EOF
rule_files:
  - $test_dir/slo-rules.yml
evaluation_interval: 1m
tests:
  # Test-only series: 20% of synthetic observations exceed the configured 1s boundary.
  - interval: 1m
    input_series:
      - series: 'feature_source_first_receive_to_checkpoint_seconds_bucket{job="test-only-feature-engine",le="1.000"}'
        values: '80+80x359 28900+100x360'
      - series: 'feature_source_first_receive_to_checkpoint_seconds_count{job="test-only-feature-engine"}'
        values: '100+100x359 36100+100x360'
    alert_rule_test:
      - eval_time: 1h
        alertname: ArrakisFreshnessFastBurn
        exp_alerts:
          - exp_labels:
              job: test-only-feature-engine
              severity: warning
              slo: freshness
            exp_annotations:
              summary: "Arrakis freshness error budget is burning quickly"
              description: "test-only-feature-engine exceeds the configured 1.000 second threshold with a >14.4 x burn over both 5m and 1h (rolling 30 day budget). Check source receive timestamps, window maturation, and feature checkpoint progress."
      - eval_time: 1h
        alertname: ArrakisFreshnessSlowBurn
        exp_alerts:
          - exp_labels:
              job: test-only-feature-engine
              severity: warning
              slo: freshness
            exp_annotations:
              summary: "Arrakis freshness error budget is burning steadily"
              description: "test-only-feature-engine exceeds the configured 1.000 second threshold with a >6 x burn over both 30m and 6h (rolling 30 day budget). Check source receive timestamps, window maturation, and feature checkpoint progress."
      # The last six hours contain no bad observations, so the multiwindow burn alert recovers.
      - eval_time: 12h
        alertname: ArrakisFreshnessFastBurn
        exp_alerts: []
      - eval_time: 12h
        alertname: ArrakisFreshnessSlowBurn
        exp_alerts: []
  # Zero traffic produces no bad-ratio sample and must not be interpreted as a burn.
  - interval: 1m
    input_series:
      - series: 'feature_source_first_receive_to_checkpoint_seconds_bucket{job="test-only-zero-traffic",le="1.000"}'
        values: '0+0x360'
      - series: 'feature_source_first_receive_to_checkpoint_seconds_count{job="test-only-zero-traffic"}'
        values: '0+0x360'
    promql_expr_test:
      - expr: arrakis:freshness_bad_ratio:5m
        eval_time: 1h
        exp_samples: []
    alert_rule_test:
      - eval_time: 1h
        alertname: ArrakisFreshnessFastBurn
        exp_alerts: []
      - eval_time: 1h
        alertname: ArrakisFreshnessSlowBurn
        exp_alerts: []
  # Missing histogram input is unknown; it must not fire a bad-ratio alert or be reported compliant.
  - interval: 1m
    promql_expr_test:
      - expr: arrakis:freshness_bad_ratio:5m
        eval_time: 1h
        exp_samples: []
    alert_rule_test:
      - eval_time: 1h
        alertname: ArrakisFreshnessFastBurn
        exp_alerts: []
      - eval_time: 1h
        alertname: ArrakisFreshnessSlowBurn
        exp_alerts: []
EOF

promtool test rules "$test_dir/test.yml"
echo "Freshness SLO rules passed firing, recovery, zero-traffic, unavailable, and explicit-enable tests (test-only targets)."
