# Polymarket US daily high temperature: research note

**Status:** feasibility review; no trade recommendation. **Budget:** $0. Do not deposit funds or place orders. **Initial scope:** one city, New York City/Central Park, then expand only if the first study is reproducible. The user has about $500 total; that is personal context, not a research bankroll.

## Question

Can a point-in-time forecast of the *settlement station's* daily maximum assign better calibrated probabilities to the listed mutually exclusive temperature ranges than the market's executable asks, after spread and contract fees? The hypothesis is unproven. This note does not claim an edge or profitability.

## What settles

Read the complete contract terms for each market/date before including it. Polymarket US's general temperature terms say settlement uses the source's reported precision and first finalized data; boundaries between ranges belong to the range for which the boundary is the inclusive lower bound. General temperature terms give a source hierarchy and allow exchange review/delay/no-data handling; exact source, city/station, period, and range bounds are market-specific. The terms reviewed for the older Daily Climate Report product name NWS/NOAA reporting, and use the first finalized value, with possible delay or last-fair-price/review outcome if no data. Do not assume these older terms govern a current listing.

Exchange notice dated Nov. 18, 2026 describes a changed METAR product: routine METARs from the Aviation Weather Center are primary; where insufficient, NCEI GHCN-Daily/GSOM fallback; daily periods use the station's local calendar date (local standard time is explicitly specified for longer calendar periods). A later policy change means the settlement description from a prior market cannot be reused blindly. The cited notice is an amendment, and the exact active product terms and market contract terms must be checked directly for the target listing. For NYC under Daily Climate Report markets, Central Park is the relevant station (GHCN station `USW00094728`); confirm the individual contract's source text before treating this as current.

NOAA's Central Park historical page notes its 1:30 a.m. daily report contains 24 hours beginning at midnight EST (1 a.m. EDT) on the previous day. This is a reason to use the contract's stated period/source mapping, not casually label a report by its web publication date. Official outcomes are available from NCEI GHCN-Daily `TMAX` for `USW00094728`, with source QC and subsequent corrections recorded; use the named contract settlement report as the ground truth whenever that is the contract's source, and NCEI as an independent check/fallback only when terms permit.

**Concrete listing check:** the public NYC event page for Dec. 6, 2026 (`temp-nychigh-2026-12-06`) explicitly says “highest temperature recorded at Central Park (KNYC) ... as reported by the National Weather Service's Climatological Report (Daily)” and its market close is 11:59 p.m. EST. This is direct evidence for that dated listing's station/source/close, not proof that every later NYC market uses the same product. Use the listing's individual rule text and bucket ladder as the specimen contract. The page's UI was already showing settled outcomes, so do not use its post-resolution prices as historical quote evidence.

## Free data and archive feasibility

- **Forecasts:** NOAA NCEI says the National Digital Forecast Database (NDFD) contains NWS/WFO-enhanced forecasts, with about ten years online and by-WMO-header archive from June 6, 2004; the AWS Open Data Registry has NDFD from April 16, 2020 onward. The verified NDFD maximum temperature field is deterministic guidance, not a ready-made calibrated distribution for the exact settlement bucket. A simple initial model can use the archived forecast maximum-temperature field and estimate forecast-error distributions using *past training dates only*, then integrate those errors over each bucket. Save issuance/valid timestamps, grid/point mapping, units and original files. Never use a later NDFD run than the simulated quote decision time. NCEI archive operations may take extra setup; availability is not the same as a ready-to-download city CSV.
- **Outcome:** NOAA NCEI Daily Summaries has the Central Park station (`USW00094728`) and long period of record. GHCN-Daily is a practical free source for daily maxima; retain raw download, retrieval timestamp, station ID, TMAX, quality flags and checksum. The public NWS climate report is preferable for validating exact contract resolution.
- **Market history:** Polymarket US documents a public price-history endpoint keyed by market slug. `INTERVAL_ALL&fidelity=180` is the long-history setting (3-hour newer points / daily older points); custom timestamp bounds require `fidelity=1` and are intended for at most 24 hours. `longPrice` is book-derived Yes display price, usually best ask; `shortPrice` is No display price, usually one minus best bid. They can sum above $1 due to spread and are not trades or guaranteed fills. Parent research observed 2,123 rows on one NYC history request and a sample Yes `.60`, No `.76`; this demonstrates archive observations exist for at least one NYC contract, not coverage completeness, fillability or an edge. The sampled series is much coarser than the decision horizon for many older rows. Public `/v1/markets/{slug}/bbo` snapshots can support explicit best-bid/ask scenarios; store each response and retrieval timestamp. `lastPriceSample.ts` is last-trade time, not BBO time.

## Zero-cost experiment plan

1. **Inventory contracts first.** Save each NYC daily-high market slug, contract terms text/PDF, date, station/source, local period, exact inclusive/exclusive bucket bounds, listing/expiry timestamps, and archive endpoint response. Exclude a market if contract terms cannot be recovered. Do not merge Daily Climate Report and METAR-rule regimes as if identical.
2. **Choose decision time in advance.** For example, 18:00 America/New_York on the prior calendar date; require an archived NDFD issuance available by that exact instant and a market quote observation no later than it. For a secondary late-forecast study, define its time before inspecting outcomes. Record UTC and local timestamps with DST handling.
3. **Construct probability forecasts.** Start with a simple seasonal/climatological bucket baseline from earlier years. Compare with NDFD point forecast plus a calibrated forecast-error distribution, fit only on earlier years/dates (rolling/expanding chronological split). Map distribution mass to the contract's exact settlement buckets; probabilities must sum to one. Report Brier score/log loss and calibration by lead time and season, not accuracy alone. For temporal dependence, cluster uncertainty by weather episode/storm and date; nearby days and bucket outcomes are not independent trials.
4. **Compare with prices honestly.** At each time, use the Yes ask (`longPrice`) as the conservative entry price only when the underlying observation is contemporaneous; otherwise label the point indicative and do not claim a fill. For executable scenarios, retrieve/store BBO and use ask plus visible size for a hypothetical buy; do not assume a fill larger than displayed size. Compare forecast probability to ask, not to last trade or `1-No`. Include spread, fees, capital lockup and settlement delay. Report both gross and net estimates, with no assumed rebates.
5. **Freeze the protocol and evaluate forward.** Keep the latest chronological block untouched until model choices are fixed. Store raw inputs and checksums, code/version, forecasts, quote timestamps, exact contract terms, outcomes and exclusions. A useful minimum is a predeclared full season and enough distinct weather episodes; do not treat many buckets from one day's mutually exclusive ladder as independent bets. Report all attempted markets and missingness.

### Cost arithmetic

Use the shared conservative fee assumption: app/web Tier 1 fee `0.11 * Q * p * (1-p)` and API fee `0.0695 * Q * p * (1-p)`, rounded to cents using bankers' rounding, with no temporary rebates. Here `Q` is contracts and `p` is contract price in dollars. For a Yes contract bought at ask `p`, gross expiry P&L is `Q * (outcome - p)` and estimated net is gross minus the applicable fee; still model exit/sell costs separately if exiting before expiry. Fees are nonlinear in price and size. Recheck current fee schedule before any future live use. Avoid the tempting but invalid claim that a market quote is a probability estimate with no spread: Yes ask and No ask are separate sides, and their sum may exceed $1.

### Small illustration, not a result

The Dec. 24 snapshot supplied in the parent brief: NYC Dec. 25 `$1.11`, LA Dec. 24 `$1.06`, and Miami Dec. 25 `$1.03` are **sums of the six Yes asks in each complete mutually exclusive outcome ladder**, not individual contract prices. If all six NYC legs could be bought at those quoted asks and exactly one pays `$1` under normal settlement, the basket's gross maximum payout is `$1` against `$1.11` cost, hence an 11¢ gross loss per one-contract-per-bucket basket before fees. The analogous losses are 6¢ and 3¢ for those LA and Miami baskets. This is an indicative basket-arbitrage check only: it is not a probability estimate, backtest, or demonstrated executable fill. It assumes all six displayed asks are contemporaneous and fillable at the stated size; inspect each BBO and size before making even a hypothetical execution claim. These three city/date baskets are separate and weather outcomes are not independent.

The verified NYC Dec. 25 event endpoint `https://gateway.polymarket.us/v1/events/slug/temp-nychigh-2026-12-25` has rule text specifying Central Park (KNYC) and the NWS Daily Climatological Report. One representative market, `tc-temp-nychigh-2026-12-25-gte55lt56f`, had a BBO snapshot at 22:21:50 UTC with bid `$0.38` (1,400 displayed) and ask `$0.42` (2,500 displayed). That one leg illustrates the spread and available size; it does not establish a full ladder basket fill. Keep the source event response, quote snapshot, and retrieval time with any reproduction.

## Reproducible API capture (manual, public, no auth)

Use a slug obtained from a public market listing; don't guess one. `curl` examples below only download public data. Save the exact response and timestamp alongside the manifest. The price-history endpoint's documented query parameters are `symbol`, `fixedInterval`, and `fidelity`. For example, the verified NYC event slug is `temp-nychigh-2026-12-25`; an individual market slug is `tc-temp-nychigh-2026-12-25-gte55lt56f`:

```sh
slug='REPLACE_WITH_VERIFIED_MARKET_SLUG'
curl -sS --get 'https://gateway.polymarket.us/v1/price-history' \
  --data-urlencode "symbol=$slug" \
  --data-urlencode 'fixedInterval=INTERVAL_ALL' \
  --data-urlencode 'fidelity=180' > history.json
```

For an explicitly bounded period no longer than 24 hours, pass both Unix-second timestamps instead of `fixedInterval`, with `fidelity=1`; use `jq` or a small parser to retain each `timestamp,longPrice,shortPrice`. Public docs also specify up to 20 requests/second/IP and at least 30 seconds caching for identical requests. Archive returned raw JSON, HTTP status/headers, UTC capture time, slug-to-contract-terms mapping and SHA-256. To reproduce the reported count, the exact slug/request/response from the parent observation is needed; this note does not invent that missing slug or data file.

## Decision / limits

**Worth investigating, not yet validated.** Public sources and at least one NYC price-history sample make a no-cost retrospective/forward paper study feasible. The biggest obstacle is aligned, point-in-time archived NDFD issuance data plus trustworthy, contemporaneous BBO history. Long-history price samples are book-derived observations, not individual executions, and are too coarse for fill claims. The supplied complete-ladder ask sums above `$1` in three snapshots, which is a useful warning that apparent “buy every bucket” baskets can be negative before fees, but it is not enough to establish a reusable strategy or whether each leg can be executed at displayed size. Historical contract terms can change (notably the Nov. 2026 METAR amendment), and NDFD forecast fields may not map exactly to Central Park's reported maximum. If point-in-time forecasts or quote timestamps cannot be recovered, restrict the claim to forecast verification or forward paper tracking; do not backfill market edge from current observations or hindsight.

This is educational market research, not financial advice, a recommendation, or an automated trading system. No orders, accounts, funding, or live trading are part of this study.

## Sources

- [Polymarket US temperature contract terms (TC)](https://www.polymarketexchange.com/files/product-terms/TC.pdf)
- [Polymarket US temperature METAR amendment, Nov. 18, 2026](https://www.polymarketexchange.com/files/notices/Exchange%20Notice%20-%20TEMPMETAR%20Amendment%20%282026.11.18%29.pdf)
- [NOAA NCEI National Digital Forecast Database](https://www.ncei.noaa.gov/products/weather-climate-models/national-digital-forecast-database)
- [NCEI Central Park GHCND station record](https://www.ncei.noaa.gov/cdo-web/datasets/GHCND/stations/GHCND%3AUSW00094728/detail)
- [NWS Central Park historical climate reports](https://www.weather.gov/okx/centralparkhistorical)
- [Example NYC contract listing and exact rule text (Dec. 6, 2026)](https://polymarket.us/event/temp-nychigh-2026-12-06)
- [Polymarket US price history API docs](https://docs.polymarket.us/api-reference/price-history/get-price-history)
