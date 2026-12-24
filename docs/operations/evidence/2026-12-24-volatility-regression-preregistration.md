# Volatility regression preregistration — 2026-12-24

## Question

Can a C++ XGBoost model forecast next-session XLK realized variance better than rolling-variance
and EWMA baselines using only prices and context information available after feature-date close?
This is a separate uncertainty signal, not a directional classifier. It cannot be called
calibrated confidence unless a later calibration study demonstrates that property.

## Fixed protocol

- Target: `log((close[t+1] / open[t+1])^2 + 1e-8)`, matching the existing C++ regression source.
- Features: the existing market feature schema plus the existing twelve OHLCV/volatility features;
  exclude news and embedding inputs. Only daily VIX/context values observed no later than feature
  date `t` may be used. Record the exact feature order and hash.
- Data cutoff: feature rows through 2022-11-30; price/VIX inputs through 2022-12-31. Test folds end
  2022-11 so next-session targets remain inside the development interval. Enforce the cutoff while
  reading each input file, before parsing targets or later rows.
- Validation: expanding monthly test folds January 2021–November 2022; six-month validation window,
  one-session purge, fixed seed 42. QLIKE early stopping and any multiplicative scale calibration
  must use only the validation slice. No 2023 row may be used for training, validation, calibration,
  tuning or selection.
- Primary metric: fold mean QLIKE difference vs EWMA and rolling-variance baselines, with paired
  fold-bootstrap 95% CIs (10,000 draws, seed 42). Secondary metrics: log-variance MAE/RMSE, variance
  ratio and within-fold Spearman correlation. Report all fold boundaries and the fold-local
  baseline values. Classification metrics and strategy Sharpe do not apply to this continuous
  variance target.

## Development gate and holdout boundary

Open H008 on 2023 only if the development-period mean QLIKE improvement over EWMA is positive and
its fold-bootstrap 95% lower bound is above zero; the model must also have finite predictions and
no worse log-variance error than the rolling-variance baseline. If the gate fails, do not open 2023.
If it passes, freeze the feature hash, data manifests, target, scale rule, training/validation
windows and model binary before one 2023 evaluation. Do not tune on the holdout.

No results are available at registration time. The earlier artifact named
`xlk_volatility_regression_dev_2019_2023.json` used 2023 folds and is excluded from this decision;
its saved protocol also does not match the current trainer source. This is not a retraining of that
run and must not use its outputs.
