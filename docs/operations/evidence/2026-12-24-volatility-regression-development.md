# Volatility regression development attempt — 2026-12-24

## Outcome

H008 was registered before the development attempt. The C++ trainer's input cutoff was implemented
and independently built. Its cutoff fixture passed: all four market/VIX inputs stop at the explicit
market-date cutoff, feature rows stop at the feature-date cutoff, next-session labels are checked
against the market cutoff, and folds are capped at November 2022.

The first run exited before model construction with `Missing market feature`. The trainer expects
the legacy nine-column market schema (`ret_1`, `ret_3`, `ret_6`, `volatility_6`, `volume_mean_6`,
`rel_volume`, `rsi_14`, `spy_ret_1`, `sector_spy_diff`). The available `features_v3_1/XLK.csv` panel
uses a different schema and does not contain those fields. The legacy sector-training file is news
day sampled and therefore was not substituted after registration. This attempt has no model or
performance result and uses no 2023 data.

H008 is closed without holdout access. A future volatility study needs a preregistered adapter or
feature builder with an explicit fixed schema, complete date coverage, point-in-time inputs and
the same cutoff checks. It must be registered before any new training.

## Verification

Built `arrakis-train-volatility-regression` and `arrakis_volatility_regression_cutoff_tests` in
`backend/build/v2-ranking-dev`; the cutoff test passed. The run command and failure log are local
under `backend/artifacts/xlk-volatility-regression-20261224/`. No OOS prediction or model artifact
was produced.
