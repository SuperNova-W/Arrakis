# News train/live parity and drift evidence — 2026-12-23

## Root cause and holdings coverage

`backend/src/news_stream.cpp` used `XlkMembershipResolver` and explicitly returned only the ETF symbol for every non-XLK sector. The hourly workflow supplied only `XLK_HOLDINGS_HISTORY`, so the other ten sector feeds never selected company holdings.

The repository has a consolidated `backend/data/metadata/sector_holdings_history.csv` with SEC N-PORT holdings for all 11 sectors. Its latest snapshot and filing availability date are 2023-09-30 and 2023-11-28 respectively. No N-PORT ZIP archives or SEC company-ticker reference are present locally, so newer holdings cannot be regenerated from local source material. The live selector retains the existing strict point-in-time and 180-day freshness checks; for 2026 dates it will log `no_constituents_resolved` and poll only the ETF until fresh SEC history is supplied. No current holdings were fabricated.

The ingestion selects the top 20 pollable holdings by reported SEC weight, plus the ETF feed, with symbol ordering as a deterministic tie-breaker. This caps an hourly all-sector pass at 231 provider requests when all 11 holdings snapshots resolve. Existing request spacing defaults to 1.5 seconds and request failures retain the existing retry and fail-closed one-shot behavior. `skipped_non_pollable` continues to count provider-incompatible filing instruments.

## Feature parity

Live enrichment and the training builder both use `aggregate_daily`, `kFinbertDailyAggregationVersion` (`finbert-daily-news-aggregation-v1`), publication-window filtering, and content-hash deduplication per ETF. The enrichment daily output is the same aggregation function used for the training CSV generation.

Remaining input differences: training news originates in FNSPID and assigns the SEC filing weight to `entity_weight`; live news originates in Finnhub and currently assigns unit article weight. Vendor coverage, timestamp quality, publisher weights, and embedding cache/version also differ. As a result, shared aggregation code does not imply identical feature distributions. Drift output reports observed live vectors against the committed sector training CSV, but does not alter predictions or assert model quality.

## Drift diagnostic

At each daily feature assembly, the enricher computes population means and standard deviations from `data/fnspid/sector_training/<ETF>.csv`, then logs one structured `feature_drift` JSON record containing each of the 36 combined feature values, training mean, training standard deviation, and z-score. It exposes each z-score as a Prometheus gauge named `news_feature_drift_zscore_milli{symbol,feature}`, scaled by 1,000 to preserve three decimal places in the integer gauge API. Diagnostics do not feed inference and do not change model outputs.

## Verification

GoogleTest coverage is in `backend/tests/news_polling_test.cpp`: top-weight selection, deterministic count bounding, non-pollable skips, point-in-time filing gating, and a nonzero constituents path. Validation uses fixture holdings and local training CSVs only; no Finnhub/provider request is part of the tests.
