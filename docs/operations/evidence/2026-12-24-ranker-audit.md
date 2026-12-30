# Existing XGBoost ranker audit — 2026-12-24

## Scope

Source-only inspection of `backend/services/ml_model/src/train_xgboost_ranker.cpp`,
`backend/services/ml_model/src/build_features_v3.cpp`, the feature builder manifest and the ranker
CMake target. No training ran and no 2023 evaluation output was opened for this audit.

## Findings

The ranker currently consumes `target_next_close_up`, a binary label for whether the next available
ETF close exceeds the current close. It groups the 11 ETF rows in a session and applies
`rank:pairwise`; it does not rank return magnitude, predict SPY-relative return, or produce
calibrated probabilities. Its main output is pooled row-level AUC and a top-one hit rate conditional
on a session having at least one positive label.

The feature builder writes separate `date` and `sector_id` columns. The ranker instead expects the
date column to contain `YYYY-MM-DD|ETF`, so the feature-builder panel cannot be used directly. It
also maps `nan` feature cells to NaN and immediately rejects them as non-finite, although XGBoost
uses NaN as the missing-value marker. Those are interface defects, not evidence of signal quality.

The current walk-forward loop has a six-month validation window and expanding training history,
but always iterates to the last month in its input. Limiting the input to dates through 2022 would
prevent test rows from including 2023. It purges a caller-supplied number of rows; with exactly 11
rows per date, 11 rows represents one whole session. A dedicated test does not currently cover
these CSV, session-group, purge or month-boundary contracts.

The JSON includes a promotion gate requiring validation and test AUC above a threshold in every
month. Test folds must not be used as a promotion gate. It also reports pooled AUC across scores
from separately trained monthly models; the score scales may differ, making that pooled AUC a poor
headline. The conditional top-one denominator and the absence of a comparable baseline further
limit interpretation.

## Decision

Do not run or promote this binary-label ranker as the multi-week sector allocation experiment.
Implement a forward-return ranking target first, then make the input contract accept the C++
feature panel and missing values safely. Report within-date rank IC/Spearman, pairwise ranking AUC,
top-k return and turnover with fold-bootstrap intervals. Keep all selection folds through 2022 and
register any later holdout look before accessing it. If a direction-probability output is included,
also report balanced accuracy, log loss and Brier against the fold-local training base rate.

The builder manifest currently declares an after-close feature cutoff and warns that monthly FRED
histories are revised rather than vintage snapshots. The daily news joins use date keys; this audit
did not establish that all article publication timestamps were available by the row cutoff. Treat
publication-time and macro vintage verification as unresolved leakage risks before calling a news
experiment strictly point-in-time safe.
