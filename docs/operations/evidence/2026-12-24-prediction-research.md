# ETF prediction research and feature warmup audit

## Decision

The development evidence does not support replacing the existing research models.
The most consequential change is a fix to the v3.2 research feature builder. Three
52-week fields used the following bar in the first 252 rows of each ETF history.
The 21-session on-balance-volume change also indexed past the known prefix during
warmup. The builder now emits missing values until the relevant history is
available and identifies the output as `features-v3.3` (`a65b2b539f2733dc`).
The change is confined to research feature generation.

## Matched classifier rerun

The rebuilt panel matched 17,322 historical feature rows by ETF and date, with
zero unmatched rows. Exactly four columns changed. `dist_52w_high`,
`dist_52w_low`, and `drawdown_252` each changed on 2,772 rows, and
`obv_slope_21` changed on 231. All changes replace warmup values with missing
values. The existing label and other feature bytes matched row for row.

The frozen H001 feature selection and trainer settings were reused on the old
and fixed panels. Both scored 11,077 ETF-sessions over the same 48 monthly
development folds. The final 2022 session was excluded because its label
resolves in 2023. A third diagnostic excludes the news columns, sector news
rank, and the VIX-backed volatility regime from the fixed panel.

| Candidate | ROC AUC | Balanced accuracy | Log loss | Brier |
|---|---:|---:|---:|---:|
| v3.2 prior warmup | 0.51813 | 0.50593 | 0.68467 | 0.24658 |
| v3.3 fixed warmup | 0.48443 | 0.50028 | 0.69296 | 0.24988 |
| v3.3 market-only diagnostic | 0.48023 | 0.49515 | 0.69345 | 0.25014 |
| Fold-local training base rate | 0.48639 | 0.50000 | 0.69103 | 0.24894 |

The fixed model's paired **within-month** mean AUC difference versus the
constant-per-fold base rate had a 95% fold bootstrap interval of
[-0.00927, 0.02173]. The corresponding market-only interval was
[-0.03027, 0.00804]. Those intervals summarize monthly AUC differences, while
the table shows pooled AUC. The latter reflects between-month probability
ordering as well. These are reused development folds. The mixed panel was
rebuilt with the legacy news join, so this audit does not certify its historical
news availability or turn it into a point-in-time product panel.

Nine feature tests passed under AddressSanitizer and UndefinedBehaviorSanitizer.
The prefix test checks all emitted columns during and after warmup.

## Other development checks

- **Abstention.** On the original predictions, the 0.60 confidence threshold
  added 60 correct calls over the same-row baseline, all in 2019. At the same
  threshold on corrected pooled predictions, 61 of 11,077 calls qualified,
  and their directions exactly matched the base-rate calls. On XLK, the 0.55
  threshold accepted 205 of 1,007 rows and scored 53.66% versus 54.15% for
  the matched baseline. These are fixed retrospective threshold diagnostics.
  See [the evaluator](../../../experiments/selective_direction_dev.cpp).
- **Calibration.** A six-month residual correction had inconclusive effects
  on the initial data and the corrected data. On corrected XLK rows the log
  loss improvement over raw was 0.00129, with a paired three-month bootstrap
  interval of [-0.00267, 0.00546]. On all corrected rows the point estimate
  worsened by 0.00038. See [H010](../../../experiments/H010_calibration_diagnostics.md).
- **Portfolio construction.** The 10% active sector tilt was lower turnover than
  top-three momentum and lagged equal weight after 1/2/2 bp costs. Retraining the
  ranker on the warmup-fixed panel and repeating the tilt over 40 folds produced
  net Sharpe of 0.371 versus 0.420 for equal weight, and net CAGR of 5.49% versus
  6.49%. The original tilt Sharpe was 0.363. See
  [H011](2026-12-24-H011-sector-tilt-results.md) for the cost conventions.
- **News model.** The single news activity–sentiment interaction lowered XLK's
  AUC from 0.5226 to 0.5054 on 250 reused 2022 rows after purging split boundary
  labels. The H006 research panel includes next-session news that the
  post-close hourly workflow would not yet have. See
  [H012](2026-12-24-H012-news-activity-interaction.md) for the timing audit.

## Research priorities

1. Freeze the decision time before engineering new FinBERT inputs. H006 used
   prior-close market fields and news through the next session's 09:20 ET
   cutoff. Date-only and unverified FNSPID timestamps cannot establish what
   was public then. Collect original publication time, first-seen time, content
   revision identifiers, and filing availability. Pair every news model with a
   market-only fit on identical ETF dates, and include publication-lag and
   date-block negative controls. Compare close-to-close prediction separately
   from returns achievable after the decision. News novelty should use text
   available by the decision time. [Tetlock's study of stale news](https://academic.oup.com/rfs/article-abstract/24/5/1481/1613314)
2. Fix feature semantics before expanding searches. The v3.3 builder still
   populates sentiment momentum, surprise and all three decay fields with the
   same daily sentiment value. Build these from strictly trailing, versioned
   session history and compare their incremental value as a group. For any
   macro experiment use vintage observations with publication times, with a
   clean market-only comparator. [ALFRED real-time periods](https://fred.stlouisfed.org/docs/api/fred/realtime_period.html)
3. Register one candidate and seal a genuinely unused, timestamp-verified
   later period. January 2024 through July 2026 already appears in the
   [prior market-only study](../../../backend/docs/xlk-xgboost-retrain-2026-08-10.md#later-untouched-market-holdout-and-per-etf-architecture-check-2026-08-11).
   Record all model variants and score the sealed period only after the candidate
   passes development gates for both predictive and cost-aware results.
   [Harvey, Liu and Zhu on multiple testing](https://academic.oup.com/rfs/article-abstract/29/1/5/1843824?login=false)

## Reproduction

The local folder `backend/artifacts/feature-warmup-audit-20261224/` retains the
exact screening-driver snapshots, monthly boundaries, prediction rows, metrics,
and SHA-256 checksums. Both driver snapshots use the existing screen's
chronological folds, training settings and metrics. They restrict the fit to one
feature set each and stop before the holdout stage. The market-only variant keeps
the same target and training parameters.

Rebuild the panels from development-only inputs:

```sh
scratch=$(mktemp -d /tmp/arrakis-feature-audit.XXXXXX)
mkdir -p "$scratch/backend/data/history" "$scratch/backend/data/fnspid/sector_training" \
  "$scratch/backend/data/market_extended/normalized/fred"
for symbol in XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY SPY QQQ IWM TLT HYG GLD USO; do
  awk -F, 'NR==1 || $2<1672531200' "backend/data/history/$symbol.csv" \
    > "$scratch/backend/data/history/$symbol.csv"
done
for symbol in XLB XLC XLE XLF XLI XLK XLP XLRE XLU XLV XLY; do
  awk -F, 'NR==1 || $1<"2023-01-01"' "backend/data/fnspid/sector_training/$symbol.csv" \
    > "$scratch/backend/data/fnspid/sector_training/$symbol.csv"
done
for file in backend/data/market_extended/normalized/fred/*.csv; do
  awk -F, 'NR==1 || $1<"2023-01-01"' "$file" \
    > "$scratch/backend/data/market_extended/normalized/fred/${file##*/}"
done
awk -F, 'NR==1 || $1<"2022-12-30"' backend/data/features_v3_1/pooled.csv > "$scratch/baseline.csv"
openssl=$(brew --prefix openssl@3)
xgboost=$(brew --prefix xgboost)
c++ -std=c++20 -O2 -Ibackend/services/ml_model/include -I"$openssl/include" \
  backend/services/ml_model/src/feature_library.cpp \
  backend/services/ml_model/src/build_features_v3.cpp \
  -L"$openssl/lib" -lcrypto -o "$scratch/build-features"
"$scratch/build-features" "$scratch" "$scratch/panel"
output=backend/artifacts/feature-warmup-audit-20261224
for variant in dev market; do
  c++ -std=c++20 -O2 -Ibackend/services/ml_model/include -I"$xgboost/include" \
    "$output/screen_$variant.cpp" -L"$xgboost/lib" -lxgboost -o "$scratch/screen_$variant"
done
"$scratch/screen_dev" "$scratch/baseline.csv" "$scratch/baseline"
"$scratch/screen_dev" "$scratch/panel/pooled.csv" "$scratch/fixed"
"$scratch/screen_market" "$scratch/panel/pooled.csv" "$scratch/market"
```

For the matched ranker rerun, use the existing H007 C++ targets and
H011 standalone backtester with the same development dates and cost model:

```sh
bin=backend/build/v2-ranking-dev
"$bin/arrakis-build-forward-return-rank-dataset" "$scratch/panel/pooled.csv" \
  "$scratch/backend/data/history" "$scratch/rank_5d.csv" 5 2022-10-31 2022-12-30
"$bin/arrakis-train-forward-return-ranker" "$scratch/rank_5d.csv" \
  "$scratch/rank_5d.json" "$scratch/rank_checkpoints" 2019-07 2022-10 5 20
c++ -std=c++20 -O2 experiments/H011_sector_tilt_backtest.cpp -o "$scratch/backtest-tilt"
"$scratch/backtest-tilt" "$scratch/rank_5d.json.oos_predictions.csv" \
  "$scratch/backend/data/history" "$scratch/tilt.csv"
```

Baseline input SHA-256
`90561a76991130511ea00aa7adfa2ede0408ecf9951e04216071f6affb601497`.
Rebuilt input SHA-256
`3c8bd4ec1bf11b789070ce0b257b9e73f2ebc2f80a3e517f48ea68cbf591497c`.
