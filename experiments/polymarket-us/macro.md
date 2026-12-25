# US macro prediction-market study: GDP and CPI

**Status:** retrospective research protocol and first-observation memo; no trade placed.  
**Captured:** 2026-12-24 (America/New_York).  
**Budget:** $0 research spend. This is a student research exercise, not financial advice or evidence of edge.

## Question

Can public macro forecasts and release-vintage data produce calibrated probabilities for US GDP/CPI event-contract outcomes, and do those probabilities beat contemporaneous executable market prices after fees? The immediate example is a Q4 GDP contract whose threshold is reported as 1.0%. Forecast error and contract payoff are separate outcomes: a good point forecast does not automatically imply a profitable Yes/No position.

## First observation: aligned quarter, different release semantics

The Atlanta Fed's Dec 23, 2026 GDPNow commentary reports a Q4 2026 real GDP growth nowcast of **0.8% SAAR**, down from 1.5% on Dec 17. ALFRED's Dec 23 real-time vintage records 0.7758 for Q4 2026. GDPNow is a model nowcast, not the BEA result and not itself a probability of clearing a strike. The Atlanta Fed reports final-nowcast absolute error 0.76 percentage points and RMSE 1.15 points against initial BEA estimates over 2011:Q3–2026:Q3; this is useful context, but it is not a calibrated conditional distribution for a specific 2026 forecast date.

The event slug `us-saa-q4-2027-01-28` is misleading if read as the GDP reference quarter. Its API metadata title and market description explicitly say **Q4 2026**, settle on the BEA Advance Estimate currently scheduled Jan 28, 2027, and state that later revisions do not count. The `gt1pt0` market is the >1.0% threshold. Thus the Dec 23 Q4 2026 GDPNow 0.8% and the market are aligned by reference quarter and specified release. The “2027-01-28” portion denotes the scheduled release date, not the measured quarter. Metadata further says if no release on that date, use the first officially published Q4 2026 figure; if no qualifying figure within three months, fall back to the most recent previous quarter with available data. These event-specific contingencies matter and should be retained alongside generic class terms.

At an earlier Dec 24 observation the project lead reported $0.67 bid / $0.72 ask and last trade $0.78; that quote’s BBO capture time was not supplied. A subsequent read-only API response showed best bid $0.67 / ask $0.71 and event `updatedAt` 22:09:57Z. This later event update timestamp is not necessarily the individual BBO observation timestamp. The API documentation exposes price history, but the returned long/short series are book-derived display prices without size and are not executable BBO history. Preserve snapshots with their own retrieval UTC timestamp and do not substitute last-trade time or metadata update time for quote time.

At the earlier $0.72 ask, a one-dollar Yes payout has a gross break-even probability of 72% before fees; at the later $0.71 ask, 71%. These are price arithmetic illustrations, not recommendations. The earlier bid/ask midpoint 69.5% is not an executable purchase price. The live event metadata reports `feeCoefficient: 0.11`; project lead separately reports 11% app/web Tier 1 and 6.95% API fee references with no temporary rebates. Fee base and contract-specific applicability require confirmation before net-payoff calculations. A contract's ask, midpoint, or last trade is not a forecast score.

## Settlement: use the exact listed contract terms

CFTC-filed Polymarket US GDP terms say the contract settles on the release named in its specific terms (advance, second, or third estimate), and subsequent GDP revisions do not alter that settlement. The term sheet also says a same-publication correction can be used; unofficial nowcasts and predictions are not settlement data. If the named release is delayed, expiration moves to the release date. If publication is cancelled or indefinitely delayed, the exchange may use last fair market prices or its outcome-review process. The event-specific metadata resolves this case: it names the BEA Advance Estimate and includes a fallback to the first officially published Q4 figure if the date is missed, then prior-quarter fallback after three months without a qualifying figure. Do not collapse this event wording into a generic “first GDP print” rule.

CPI terms differ in details but likewise settle on the initial official BLS release of the exact measure, reference month, seasonal-adjustment basis, precision, and strike specified; later revisions do not change settlement, while same-release corrections can. Delays extend expiry; indefinite delay/cancellation may trigger discretionary review or last-fair-price settlement. Store the exact contract terms with each row. Core CPI is not a single target: monthly vs year-over-year and seasonally adjusted vs not seasonally adjusted are different labels.

## Reproducible zero-dollar prototype

**Completed forecast-only check (not a contract backtest):** downloaded the Atlanta Fed's official `GDPTrackingModelDataAndForecasts.xlsx` workbook on Dec 24, 2026 into `/tmp/arrakis-gdpnow.xlsx`. On the `TrackRecord` sheet, used one row per quarter with columns B (model forecast right before BEA's Advance Estimate) and C (BEA Advance Estimate). For error `forecast - advance`, the 62 available quarters from 2011 Q3 through 2026 Q3 produce **MAE 0.7527 pp** and **RMSE 1.1364 pp** (population denominator, N=62). The most recent row is Q3 2026: 3.2721% forecast versus 3.3696% advance, error −0.0976 pp. This reproduces the direction and scale of the Atlanta Fed's published 0.76 pp / 1.15 pp but is slightly lower at the displayed workbook precision; do not silently call the two estimates identical. Workbook SHA-256: `bd3609b7b25829084779ea5f12cee5b62fd38c9c666d29769af4cbfbc56c1e0b`. The workbook is dynamic; a reproduction should preserve the downloaded bytes and checksum. This is only the **final** nowcast immediately before BEA's advance release, not a lead-time curve or a score of the Dec 23 Q4 2026 nowcast. It does not test threshold calibration, market forecasting, quote execution, or P&L.

No fresh market purchase or account action is required. For a broader study, build one row per **release event**, not one row per strike:

1. Archive source release timestamp (UTC and ET), period, release type/version, first published value, and the archived source document/response hash.
2. GDP: use `TrackRecord` for a final-nowcast replication like the completed calculation above; use `TrackingArchives` for a prespecified earlier cutoff and score against the exact specified BEA release vintage. The official GDPNow page says the workbook includes historical forecasts and initial BEA comparisons. ALFRED vintages audit values, but quarterly final values alone are not the dated intraperiod forecast path.
3. CPI comparator: use BLS archived CPI releases for the initial reported value and a forecast source that can be archived with timestamp (e.g. a documented consensus archive if access is available). Current/revised FRED series can help inspect history but must not silently replace first-release values.
4. For each market observation, store market ID, exact terms, BBO bid/ask and sizes, retrieval UTC timestamp, last trade and its own timestamp, plus fee schedule/version. Read-only endpoints: BBO `https://gateway.polymarket.us/v1/markets/gdpc-us-saa-q4-2027-01-28-gt1pt0/bbo`; event metadata `https://gateway.polymarket.us/v1/events/slug/us-saa-q4-2027-01-28`; documented price-history API `https://docs.polymarket.us/api-reference/price-history/get-price-history`. Price history can support market-score research, but book-derived long/short display prices without size are not executable historical bid/ask quotes.
5. Forecast evaluation: report MAE/RMSE for continuous GDP forecasts; for a binary threshold, derive a probability only from a prespecified, out-of-sample calibrated forecast-error distribution (or other declared probabilistic model), then report Brier score, log loss, and calibration. A point estimate below 1.0% does not mean the probability of GDP >1.0% is zero or below 50%.
6. Market evaluation: compare calibrated probability with executable ask for buying Yes and executable bid for selling/shorting only if that position is actually available. Compute fee-adjusted payoff separately, include spread/size and no-trade cases, and use strictly earlier information. Quote availability and fill assumptions must be explicit.
7. Keep all strikes on a given release grouped. Above-threshold contracts are nested, while a complete set of disjoint brackets partitions the same outcome. Use release-level folds and uncertainty estimates. Count each GDP release once regardless of its number of strikes or quotes.

A next offline target is score comparison only: (a) historical GDPNow forecasts vs initial BEA releases, and (b) timestamped forecasts vs contract outcome labels when matching contracts and archived quotes exist. No net strategy result is currently claimed because timestamp-aligned historical executable quote/size data and the dated GDPNow forecast path have not yet been joined.

## CPI comparator design

CPI provides a higher-frequency monthly panel and tests whether forecast-vs-market evaluation is operationally feasible, but its observations remain serially related. Start with one precisely specified series, preferably seasonally adjusted core CPI m/m if the contract universe lists it; pin the displayed precision. For each month, record a timestamped forecast distribution or consensus, initial BLS release, exact market outcome and BBO at the pre-release cutoff. Report first-release accuracy and probability calibration first, then separately estimate fee-adjusted execution results. Avoid mixing headline and core, m/m and y/y, or SA and NSA values.

## Data/coverage limitations

- The event slug visually suggests 2027, but metadata confirms the contract measures Q4 2026; scheduled release date is Jan 28, 2027.
- Public release archives support forecast and outcome research, but an archival contemporaneous BBO stream has not been established here. A current snapshot cannot be backfilled as if it were a historical quote.
- The initial supplied BBO observation time is unknown; later event `updatedAt` is not a proven BBO timestamp. Last-trade time must not be substituted for it.
- GDPNow's published overall error statistics are not a threshold probability model and do not establish market edge.
- Exact contract-level settlement terms and market fee mechanics must be archived before a payoff is labeled.
- No strategy performance, profitability, Sharpe, or expected return is claimed.

## Sources

- Atlanta Fed, [Current and Past GDPNow Commentaries](https://www.atlantafed.org/en/research-and-data/data/gdpnow/current-and-past-gdpnow-commentaries) (Dec 23, 2026 update).
- St. Louis Fed ALFRED, [GDPNow vintage for Dec 23, 2026](https://alfred.stlouisfed.org/release?rd=2026-12-23&rid=386) (Q4 2026 value 0.7758).
- Atlanta Fed, [GDPNow explainer and historical accuracy/archives](https://www.atlantafed.org/research-and-data/data/gdpnow/explainer) and [GDPNow page/workbook links](https://www.atlantafed.org/research-and-data/data/gdpnow).
- CFTC, [Polymarket US GDP contract certification/terms](https://www.cftc.gov/sites/default/files/filings/orgrules/26/03/rules03262642038.pdf) (specified-release settlement and revision treatment).
- CFTC, [Polymarket US CPI contract certification/terms](https://www.cftc.gov/filings/orgrules/rules03262642008.pdf) (initial BLS release, precision, revision and delay terms).
- BLS, [archived CPI news releases](https://www.bls.gov/bls/news-release/cpi.htm).
- Project-provided read-only market endpoints: [BBO](https://gateway.polymarket.us/v1/markets/gdpc-us-saa-q4-2027-01-28-gt1pt0/bbo) and [event metadata](https://gateway.polymarket.us/v1/events/slug/us-saa-q4-2027-01-28). The endpoints and payload fields were inspected read-only on Dec 24, 2026; archive raw payloads plus retrieval time in future snapshots.
