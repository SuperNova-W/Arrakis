# Feature library v3 — implementation and screening status

Date: 2026-12-23  
Schema version: `features-v3.1`  
Schema fingerprint (FNV-1a 64): `26da20dc3013e5f5`

## What was built

The pure C++20 feature calculator lives in `backend/services/ml_model/src/feature_library.cpp`. It calculates only from bars at or before index `i`. Its documented availability point is after the official close for date `t`; news values must have been published by that cutoff. The builder copies the current `target_next_close_up` field from each source row and does not recalculate labels.

The schema contains 105 ordered fields:

| Family | Count | Current state |
|---|---:|---|
| Price and momentum | 24 | OHLCV derived, rolling windows through 252 sessions |
| Volatility | 12 | OHLCV derived; annualized realized/Parkinson/Garman–Klass, ATR and moments |
| Volume and liquidity | 6 | OHLCV derived, including rolling price/volume correlation |
| News | 10 | Existing point-in-time daily news inputs; rolling surprise, momentum, shock and decay calculated by builder |
| News embedding | 8 | Existing FinBERT dimensions copied; no PCA or fold-local reduction |
| Calendar | 5 | Weekday, month, turn-of-month, month-end and approximate third-week expiry flags |
| Context and regime | 33 | Schema reserved; values remain NaN pending aligned point-in-time context/macro joins |
| Relative and cross-sectional | 7 | Schema reserved; values remain NaN pending sector-universe joins |
| **Total** | **105** | |

The builder wrote 11 sector panels and one pooled panel under `backend/data/features_v3/`. The pooled file has 13,827 data rows. `checksums.sha256` contains SHA-256 checksums for generated CSVs. The manifest records selected input paths and availability assumptions. Existing OHLCV files are used by default; a matching symbol file in `backend/data/market_extended/` is preferred automatically. The currently present `sector_training_full` tree is a FinBERT cache, not aligned sector training CSVs, so it was not treated as a substitute input.

## Screening

The requested walk-forward importance and family ablation was **not run**. The feature table is not complete enough to support an honest comparison: context and cross-sectional groups are entirely missing, some calendar values are missing, and no fold-local PCA implementation exists. Reporting XGBoost importance from this table would rank missingness patterns and incomplete groups. The 2023 holdout was not read for feature selection.

| Family | Pre-2023 fold importance / ablation | Finding |
|---|---|---|
| Price and momentum | Not run | No additive OOS claim |
| Volatility | Not run | No additive OOS claim |
| Volume and liquidity | Not run | No additive OOS claim |
| News | Not run | No additive OOS claim |
| News embedding | Not run | PCA not fit; no additive OOS claim |
| Calendar | Not run | Incomplete fields; no additive OOS claim |
| Context and regime | Not run | No populated values; not evaluable |
| Relative and cross-sectional | Not run | No populated values; not evaluable |

No predictive or financial edge is claimed. Correlation-based duplicate pruning was also not run; the schema retains all named fields. Fold-level confidence intervals, importance stability, and cost-aware financial ablation remain outstanding.

## Verification and reproduction

GoogleTest coverage checks schema/value order, selected golden calculations, supplied news propagation, and future-perturbation invariance.

```sh
cmake -S backend -B backend/build/pooled-sector
cmake --build backend/build/pooled-sector --target arrakis_feature_library_tests arrakis-build-features-v3 -j2
ctest --test-dir backend/build/pooled-sector -R arrakis_feature_library_tests --output-on-failure
backend/build/pooled-sector/services/ml_model/arrakis-build-features-v3 "$PWD" "$PWD/backend/data/features_v3"
```

Observed test result: 4 tests passed. The dataset build completed with 105 features and schema fingerprint `26da20dc3013e5f5`.

## Limitations and next work

- Context and cross-sectional features need explicit joins to SPY/QQQ/IWM/TLT/HYG/GLD/USO/VIX and release-lagged macro data. The current output leaves them `nan`.
- `market_extended` is selected by same-symbol OHLCV filename only; FRED release timestamps and revised macro values are not consumed.
- News aggregates are daily inputs from the existing sector CSVs. Publication-time completeness, historical holdings joins, and all source lineage were not revalidated in this builder.
- The 8 embedding columns are raw existing coordinates. There is no train-window-only PCA.
- Holiday distances and FOMC dates require a point-in-time public calendar; expiry is currently a simple third-week proxy. Sector rank and rolling beta/correlation require implementation.
- The schema fingerprint is a non-cryptographic ordering/version fingerprint; artifact integrity is separately SHA-256 for output CSVs.
- The output should not be used as a complete production training dataset or as evidence of out-of-sample performance until the unavailable families and screening are completed.
