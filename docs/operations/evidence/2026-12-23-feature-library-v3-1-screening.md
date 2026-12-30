# Feature library v3.1 data build and screening status

Date: 2026-12-23  
Schema version: `features-v3.2`  
Schema fingerprint (FNV-1a 64): `9b2b14121f5742f9`

## Data build

The C++ builder now writes `backend/data/features_v3_1/` using local daily market history for the 11 sector ETFs and the seven context ETFs. It emits 11 sector CSVs and one pooled CSV, with 27,145 pooled data rows from 2016-07-28 through the last date shared with the local source files. The next-close target is derived from the next local daily close; a final observation without a future close is omitted.

The former 40 fully empty fields now receive point-in-time joins when the necessary history exists:

- Context returns and realized volatility use trailing local OHLCV windows for SPY, QQQ, IWM, TLT, HYG, GLD and USO.
- VIX, Treasury spreads, broad dollar and oil values use local normalized FRED series. Daily series use a one-calendar-day lag; weekly NFCI and ICSA use seven days; monthly CPIAUCSL, UNRATE, M2SL, INDPRO and RSAFS use 45 days.
- `credit_spread` is explicitly a proxy: HYG 21-session return minus TLT 21-session return. It is not a quoted spread series.
- Sector equal-weight return and dispersion use sectors present on each date. Momentum and news ranks use the available values on that date. Beta and correlation use trailing 63-session paired returns, and idiosyncratic return uses the resulting beta.
- News features and embeddings are `nan` when no aligned sector-news row exists. `has_news` identifies whether an aligned source row exists.

The output checksums are in `backend/data/features_v3_1/checksums.sha256`; the input paths, lags, availability cutoff and caveats are in `manifest.json`. No new ETF prices were downloaded. The original `backend/data/features_v3/` output was left intact.

Monthly FRED data is a revised series, not a vintage snapshot. A 45-day lag is conservative but cannot reconstruct historical vintages, so monthly-series features retain a vintage leakage caveat. There are also expected warm-up `nan` values for rolling windows and values before the relevant source series begins. No feature column was entirely missing in the generated pooled file.

## Verification

Built `arrakis_feature_library_tests` and `arrakis-build-features-v3` in `backend/build/pooled-sector`. The feature test target passed 8 tests, including schema/value alignment, existing OHLCV golden values, future-bar perturbation invariance, missing-news behavior, weekly and monthly release-lag boundaries, and invariance to future FRED changes. The builder completed with 106 ordered features and fingerprint `9b2b14121f5742f9`.

## Screening and holdout

The requested pre-2023 expanding monthly XGBoost screening, 36-feature versus full comparison, leave-one-family-out ablations, fold-bootstrap confidence intervals, gain/permutation importance, and 2023 holdout evaluation were **not run**. The existing `train_pooled_xgboost.cpp` driver includes 2023 folds and is not suitable for this selection protocol; it was not edited or run. No performance values or feature-selection result are claimed. The selection and held-out evaluation remain outstanding.

The requested train-window near-duplicate pruning (absolute correlation above 0.95) is also not implemented. Consequently, no dropped-feature list is reported. The 2023 period remains untouched by this work.

## Reproducibility note

The prior generated `features_v3/` dataset and its recorded fingerprint `26da20dc3013e5f5` remain on disk. The calculator source has moved to v3.2; a legacy v3.1 build mode has not been added, so the old output is preserved but not regenerable from the current builder alone.
