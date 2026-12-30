# H012: XLK news activity × sentiment interaction (development diagnostic)

Date: 2026-12-24

## Decision

Do not promote. After removing the last trading-date row at each train,
validation, and test boundary (whose next-close target crosses that boundary),
adding the prespecified feature `time_decayed_sentiment * log1p(max(0,
abnormal_news_volume))` did not improve the development diagnostic. On the 2022
test slice, ROC AUC fell from 0.5226 to 0.5054 and log loss increased from 0.7224
to 0.7227. Both models selected one boosting round on 2021 validation. This is a
weak, single-window result, not evidence that the interaction is generally
harmful.

## Protocol and exact results

The feature is calculated from two existing, date-t `finbert-daily-news-aggregation-v1`
fields, with no target input. Dataset: H006 full XLK panel, clipped to rows through
2022-12-31 and excluding 2020-12-31, 2021-12-31, and 2022-12-30. Removing those
final rows prevents the next-close label from falling beyond its train,
validation, or test boundary. The clipped dataset SHA-256 is
`b4f8de1a761e9599f8e3d966f2a9baeadd02a5dbea8c113bccea3009328d78f5`. XGBoost:
seed 42, at most 75 rounds, early-stopping patience 20; train through
2020-12-31, validation through 2021-12-31, test through 2022-12-31. The comparison
uses 504 train, 251 validation, and 250 test rows.

| Input | Features | Validation AUC / log loss | Test AUC | Test log loss | Test accuracy |
|---|---:|---:|---:|---:|---:|
| H006 full panel | 36 | 0.4558 / 0.7023 | 0.5226 | 0.7224 | 0.4560 |
| + activity-sentiment interaction | 37 | 0.4558 / 0.7023 | 0.5054 | 0.7227 | 0.4560 |

The held-out 2022 rows were already part of H006's 2021–2022 validation interval.
This is not a fresh confirmation period, and no inference about an independent
test distribution is warranted. No 2023+ metric was calculated for H012.

## Point-in-time audit

H006's C++ builder groups each occurrence under its normalized `trading_date`,
maps that date to the prior ETF session, and passes the next ETF session's 09:20 ET
cutoff to daily aggregation. Market fields are from close[t], the target is
close[t+1] > close[t], and articles eligible by next-session 09:20 ET are shifted
onto row t. The H006 panel is therefore aligned as a pre-open next-session
prediction, not a prediction made immediately after close[t]. The repository's
older XLK manifest records the same alignment. This is consistent with the
historical high-development-AUC setup described in the August research note.

The operational gap is timestamp provenance: the normalized FNSPID importer
explicitly marks timestamps `fnspid_utc_unverified`; most rows are date-only, and
the source audit says publication times are not independently verified. Thus the
09:20 filter enforces a software cutoff on normalized timestamps, but does not
prove that the underlying article was public by 09:20 ET. Treat the large
historical development AUC reported for the pre-open aligned candidate as a
data-risk diagnostic, especially since the later news-absent market holdout was
poor. Do not describe the high development result as verified predictive edge.

The current hourly serving workflow is verifiably different in timing. Its
workflow window step skips pre-close runs and sets the signal-of-record cutoff
to the same trading date's 16:00 ET close. `news-enricher` assembles daily
features for that `window.trading_date` and cutoff; `market-api` serves the
persisted signal matching that same date/cutoff. H006 instead includes next
session articles through 09:20 ET on row t. If an H006-trained model were wired
to this workflow, this is a train/serve timing mismatch independent of FNSPID
timestamp accuracy. H006's comparison models remain under `backend/artifacts`
and were not deployed, so this audit does not claim the currently served model
is H006 or that an active deployment is presently mismatched.

## Repository audit and rationale

The existing XLK/sector news schema already contains entity-weighted and
holding-weighted sentiment, abnormal news volume, article novelty, freshness,
coverage, cross-article disagreement, and an eight-component embedding summary.
Historical work already tested richer news coverage and dispersion, broad
market/news joins, and alternative timestamp policies; those branches were
rejected or left inconclusive. H012 therefore tests one transparent interaction
without changing source data, model selection policy, production paths, or
deployed artifacts. Full versus capped coverage in H006 itself showed no
consistent improvement. Existing experiment notes also warn that the supplied
FinBERT graph/cache lineage and point-in-time data quality constrain what can be
claimed.

The motivation is limited to prior evidence that news content and attention can
interact with price dynamics: [Tetlock (2007), *Giving Content to Investor
Sentiment*](https://doi.org/10.1111/j.1540-6261.2007.01232.x) reports relations
between media pessimism, returns, and trading volume; [Jeon, McCurdy, and Zhao (2022), *News as sources of jumps in stock returns*](https://doi.org/10.1016/j.jfineco.2021.08.002)
studies news flow and content alongside return jumps. This is motivation only;
neither paper validates this particular interaction or the FNSPID timing.

## Reproduction

From repository root, compile the research-only C++20 feature constructor, clip
the H006 XLK panel to the development window, construct the candidate, then run
the same C++ XGBoost trainer settings on both files:

```sh
c++ -std=c++20 -O2 experiments/H012_news_activity_sentiment_interaction.cpp \
  -o /private/tmp/H012_news_activity_sentiment_interaction
awk -F, 'NR==1 || ($1 <= "2022-12-31" && $1 != "2020-12-31" && $1 != "2021-12-31" && $1 != "2022-12-30")' \
  backend/artifacts/finbert-full-run-20261224T021753Z/comparison/panels/full/XLK.csv \
  > /private/tmp/H012_XLK_through_2022_excluded_boundaries.csv
/private/tmp/H012_news_activity_sentiment_interaction \
  /private/tmp/H012_XLK_through_2022_excluded_boundaries.csv \
  /private/tmp/H012_XLK_interaction_excluded_boundaries.csv
backend/build/local/arrakis-train-xgboost --input /private/tmp/H012_XLK_through_2022_excluded_boundaries.csv \
  --symbol XLK --feature-subset combined --model-output /private/tmp/H012_XLK_baseline_excluded_boundaries.ubj \
  --train-end 2020-12-31 --validation-end 2021-12-31 --test-end 2022-12-31 \
  --rounds 75 --early-stopping-rounds 20 --seed 42
backend/build/local/arrakis-train-xgboost --input /private/tmp/H012_XLK_interaction_excluded_boundaries.csv \
  --symbol XLK --feature-subset combined --model-output /private/tmp/H012_XLK_interaction_excluded_boundaries.ubj \
  --train-end 2020-12-31 --validation-end 2021-12-31 --test-end 2022-12-31 \
  --rounds 75 --early-stopping-rounds 20 --seed 42
```

The constructor source is `experiments/H012_news_activity_sentiment_interaction.cpp`.
Run outputs were written under `/private/tmp/H012_*`; no production code, model,
training dataset, or deployed artifact was changed.

## Sources within this repository

- `docs/operations/evidence/2026-12-24-h006-h009-results.md`
- `docs/operations/evidence/2026-12-24-full-coverage-comparison-preregistration.md`
- `docs/operations/evidence/2026-12-23-fnspid-full-coverage-cap-audit.md`
- `backend/docs/xlk-xgboost-retrain-2026-08-10.md` (git tag `pre-cleanup-2026-12-25`), especially the canonical
  FNSPID timing audit and follow-up alignment sections.
- `backend/services/news_nlp/src/build_full_sector_training.cpp`
- `backend/src/news_enricher.cpp` and
  `backend/services/news_nlp/include/arrakis/news/market_window.hpp`
- `.github/workflows/hourly-signal.yml` (signal-of-record cutoff) and
  `backend/services/market_api/src/main.cpp`
- `backend/data/fnspid/sector_training/XLK.csv.manifest.json`
