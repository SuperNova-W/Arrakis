# H011 shrunk sector tilt results — 2026-12-24

## Protocol

H011 is a development-only follow-up to H007, preregistered in
`2026-12-24-H011-sector-tilt-preregistration.md`. It tests a fixed long-only portfolio construction
rule, not a new model: at every H007 5-session rebalance date, center the predicted rank score
cross-sectionally and use `10% * centered_score / sum(abs(centered_score))` as the active weight
around 1/11 equal weights. The resulting tilt has 10% gross active weight and a 90% equal-weight
core. No parameter was selected from the results.

The C++20 evaluator uses the H007 out-of-sample predictions through 2022-10-31 and the exact
executable `open[t+1]` to `close[t+5]` outcomes. It forms 168 non-overlapping 5-session intervals
across 40 monthly folds, from 2019-07-01 through 2022-10-21 signal dates; the final interval ends
2022-10-28. There are no signal or outcome dates after 2022-10-31. Costs are 1 bp fee + 2 bp
spread + 2 bp slippage per one-way weight turnover, with initial entry and terminal liquidation.
The portfolio is compared against 11-sector equal weight and the existing 21-session momentum
top-three strategy.

## Results

| Strategy | Net Sharpe | Net CAGR | Max drawdown | Turnover | Hit rate | Profit factor | Mean interval net excess vs equal weight (block-bootstrap 95% CI) |
|---|---:|---:|---:|---:|---:|---:|---:|
| H011 10% shrunk rank tilt | 0.363 | 5.32% | 23.78% | 17.04 | 61.90% | 1.160 | -0.000216 [-0.000402, -0.000047] |
| Equal weight 11 | 0.420 | 6.49% | 23.00% | 2.00 | 60.71% | 1.187 | 0 |
| Momentum top 3 | 0.204 | 2.08% | 27.20% | 128.67 | 57.14% | 1.083 | -0.000789 [-0.003025, 0.001533] |

The shrinkage sharply lowers turnover relative to top-three momentum, but it does not beat equal
weight. Equal weight has higher net Sharpe and CAGR, lower drawdown, lower turnover and higher
profit factor; H011's paired excess interval is below zero. The tilt is not promoted and does not
justify opening any holdout. This result is dependent on H007's model and reused development OOS
periods; its bootstrap interval is descriptive and does not account for H007 selection or the
broader experiment family.

## Reproduction and limits

The standalone C++20 implementation is `experiments/H011_sector_tilt_backtest.cpp`. Rebuild and
run it with:

```sh
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic \
  experiments/H011_sector_tilt_backtest.cpp \
  -o /private/tmp/H011-sector-tilt-20261224/H011_sector_tilt_backtest
/private/tmp/H011-sector-tilt-20261224/H011_sector_tilt_backtest \
  backend/artifacts/forward-return-ranker-20261224/report_5d_with_baselines.json.oos_predictions.csv \
  backend/data/history /private/tmp/H011-sector-tilt-20261224/report.csv
```

The generated report and interval series are in `/private/tmp/H011-sector-tilt-20261224/`.
Prediction CSV SHA-256: `305cad3f30f2068307b096c7693d537ef05dfda6ee27be2c01aa0b5d6b0debbd`.
Report SHA-256: `4d4368d97c0e60006e4ddaacd6e74ae2dcd9a204de27aabb842f1b1890fddcb5`.
Interval-series SHA-256: `7f41ad75e7135833e8371097b82cb2c9a6310d8593842c7a9f7f736e356d46c6`.

This backtest measures a short historical development interval, not a probability or calibrated
recommendation. Its OOS predictions were already used in H007 development analysis, and it cannot
be represented as independent or untouched evidence. Prior XLK notes contain 2024–2026 tests, but
H011 neither read nor relies on those outcomes. H011 is research-only; it is not production wiring,
an investment recommendation, or evidence of profitability.
