# H010: Causal probability-bias correction (development only)

## Scope and data

This retrospective diagnostic uses the existing `full_minus_context_regime` walk-forward predictions and labels from 2019-01-02 through 2022-12-29. The 2022-12-30 feature session is excluded because its next-session target resolves on 2023-01-03. The resulting export has 11,077 ETF-day rows, including 1,007 XLK rows. Input `experiments/feature-screening-2026-12-23/fold_predictions.csv` SHA-256: `c1e36ba10beaf7dfc80d0b1b74a6f3f09ac8bd03ef4607193942506c4c5e7d40`.

For each prediction, the correction adds the mean `(label - probability)` from the preceding six complete calendar months, with the immediately preceding calendar month omitted. This leaves a conservative label-completion gap of at least one session (and avoids using outcomes from the current month). It pools past residuals across the 11 sectors. The correction is enabled after 60 prior rows; before that it leaves the raw probability unchanged. Outputs are clipped to `[1e-6, 1-1e-6]`. No current or future outcomes enter the correction.

## Results

| Group | Method | Rows | Log loss | Brier |
|---|---|---:|---:|---:|
| All sectors | Raw model | 11,077 | 0.684674 | 0.246584 |
| All sectors | Fold training base rate | 11,077 | 0.691031 | 0.248942 |
| All sectors | Causal six-month pooled bias | 11,077 | 0.684512 | 0.246479 |
| XLK | Raw model | 1,007 | 0.691802 | 0.249331 |
| XLK | Fold training base rate | 1,007 | 0.690514 | 0.248684 |
| XLK | Causal six-month pooled bias | 1,007 | 0.690475 | 0.248654 |

Paired circular moving-block bootstrap, resampling three-month blocks 10,000 times with seed `20261224`. Delta is raw score minus corrected score, so positive values favor the correction.

| Group | Metric | Delta | 95% bootstrap interval |
|---|---|---:|---:|
| All sectors | Log loss | 0.000162 | [-0.001732, 0.002196] |
| All sectors | Brier | 0.000105 | [-0.000823, 0.001111] |
| XLK | Log loss | 0.001326 | [-0.002194, 0.004874] |
| XLK | Brier | 0.000677 | [-0.001079, 0.002451] |

Every interval includes zero. The point gains are small; this is inconclusive and does not justify promotion.

## Rationale and prior calibration

The v2 XLK experiment already uses fold-local Platt calibration fitted on its trailing validation window, with slope constrained to `[0.75, 1.25]` and intercept constrained to `[-2, 2]`. This diagnostic avoids duplicating that path and evaluates the separate feature-screening export. A low-capacity residual bias shift preserves ranking except where clipping applies, but it cannot fix slope errors or conditional miscalibration.

Proper scores are useful probability diagnostics, and calibration transformations need separated evaluation data. See [Guo et al., On Calibration of Modern Neural Networks (ICML 2017)](https://proceedings.mlr.press/v70/guo17a). This residual shift is not temperature scaling and makes no general superiority claim.

## Reproduction

```sh
mkdir -p /private/tmp/h010-calibration
c++ -std=c++20 -O2 experiments/H010_calibration_diagnostics.cpp \
  -o /private/tmp/h010-calibration/H010
/private/tmp/h010-calibration/H010 \
  experiments/feature-screening-2026-12-23/fold_predictions.csv
```

The program prints all score and bootstrap rows above. Only the two H010 files were added; no production code or prediction exports were changed. Results stop before 2023. Any future candidate requires a preregistered untouched evaluation and uncertainty analysis.
