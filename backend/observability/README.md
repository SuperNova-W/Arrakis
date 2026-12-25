# Configurable freshness SLO alerts

The project has no approved numeric SLO. The generator is disabled unless its caller supplies an
explicit operator-selected latency boundary and error-budget fraction. The checked-in Prometheus
alerts remain general service diagnostics; this generated rules file is separate and must be added
to `rule_files` only after the operator accepts the target.

## Measured boundary

The input histogram is `feature_source_first_receive_to_checkpoint_seconds`. It measures the earliest
raw market receive timestamp represented by aligned bars through feature-engine checkpoint. It
includes bar maturation/alignment and feature calculation, and can include feature publication and
PostgreSQL marker persistence. It excludes model inference, API/UI delivery and source-offset commit.
The target must be one of the currently exposed finite histogram buckets from 1 ms through 600 s.
Samples with missing/future timestamps or timestamps older than one hour are not placed in this
histogram; the service reports those with `feature_source_latency_unavailable_total` and
`feature_source_latency_out_of_window_total`. The SLO percentage is conditional on valid observed
histogram samples; exclusions must be reviewed separately and this rule does not claim end-to-end
freshness.

## Generate rules

Run from repository root. The sample values below are **test-only**, not accepted Arrakis targets:

```sh
backend/observability/generate-freshness-slo-rules.sh \
  --enable \
  --target-le 1.000 \
  --error-budget-ratio 0.01 \
  --slo-window-days 30 \
  --output /tmp/arrakis-freshness-slo-test.yml
promtool check rules /tmp/arrakis-freshness-slo-test.yml
```

The target must exactly match a finite feature histogram boundary. The error-budget ratio must be a
fraction strictly between zero and one. The rolling budget period is explicit. The rules calculate
bad-observation share and create multiwindow burn alerts for a rolling budget: 2% consumed over both
5m and 1h, and 5% over both 30m and 6h. For a 30-day budget those are 14.4x and 6x. No target,
error-budget ratio, period, notification receiver or compliance assertion is baked into the
repository. Zero traffic is filtered out of the bad-ratio series; zero traffic and missing histogram
data produce no bad-ratio sample. Absence is **unknown**, not a passing SLO. Check input traffic and
timestamp exclusion counters. The generator refuses existing files and symlinks to protect source
and Prometheus configuration paths.

To enable an approved target, generate the file at a path mounted read-only into Prometheus, add
that path to `rule_files` in `backend/prometheus.yml`, validate with `promtool check rules`, and
reload/restart Prometheus. Keep a change record for who chose the target, why, start/end window,
measurement source and error-budget definition. Disable by removing the rule-file entry and generated
file. Do not infer selection from an environment default.

## Correctness SLO contract

Correctness cannot use duplicate, late or DLQ counts as violations. Those are causes/diagnostics,
not a complete audited denominator. A future correctness contract needs stable occurrence IDs and a
window-level expected contribution set. The auditor should expose low-cardinality counters such as:

```text
arrakis_correctness_checked_total{invariant="primary_contribution"}
arrakis_correctness_violations_total{invariant="primary_contribution"}
arrakis_correctness_audit_available{invariant="primary_contribution"}
```

For a closed replay window, `checked_total` counts expected unique capture occurrences that were
eligible for a primary window result, and `violations_total` counts expected occurrences absent
from every valid primary result after replay/recovery. Late side outputs, malformed records, true
duplicates and Bloom/cuckoo false positives remain separate diagnostics; a filter false positive
that suppresses a valid occurrence is a primary-contribution violation. The availability gauge is
false until the expected manifest and output scan are complete. These metrics are a contract proposal
for the primary implementation; they are not currently emitted or evidence of correctness. The
correctness burn rule must remain unavailable until those counters exist and a permitted denominator
is audited.

## Test-only rule validation

```sh
backend/observability/test-freshness-slo-rules.sh
```

The promtool test uses synthetic `test-only-*` series and a one-second boundary/one-percent budget
over a 30-day test window solely to demonstrate firing, recovery, zero-traffic behavior, no-data
behavior and explicit enable/overwrite guards. It does not select an operating SLO, assert production
compliance or test the running Prometheus/Docker stack.
