# Market and macro data extension — 2026-12-23

## Scope and result

Added a private FRED series extension under `backend/data/market_extended/`. Each series has the original `fredgraph.csv` response in `raw/fred/`, a normalized two-column `date,value` CSV in `normalized/fred/`, and source URLs, retrieval UTC timestamps, row counts, ranges, and SHA-256 values in `fred_manifest.tsv`.

The requested ETF price-history extension is not included. The existing project history path is `backend/data/history/`; the scheduled refresh calls `backend/build/ci/fetch-historical-data`, whose daily fallback is Yahoo Finance. Yahoo's published terms/help say automated collection requires prior permission and Finance information may not be redistributed. That fails the requested source condition for this new automated collection. A brief direct endpoint check established technical reachability, but the resulting new Yahoo files were removed. No further Yahoo requests were made. No FRED or ETF data were published.

Existing files in `backend/data/history/` were not modified. Consequently there is no new ETF coverage, no new trading-calendar or OHLC validation, no split-adjustment comparison, and no overlap-difference result to report. The additional ETF candidates (EFA, EEM, DIA, MDY, LQD, IEF, SHY, UUP, DBC, SLV, KRE, SMH, XBI, RSP, VNQ, XOP, XRT, ITB) remain uncollected. Obtain a source that permits automated personal research retrieval, or written provider permission, before adding these histories.

## FRED series inventory

All rows below use public `fredgraph.csv` downloads. `Daily next session` means use the observation only at the beginning of the next US trading session. Weekly/monthly lags are deliberately conservative and do not reconstruct historical publication timestamps.

| Series | Range | Rows | Point-in-time lag rule |
| --- | --- | ---: | --- |
| DGS10 | 1962-01-02–2026-12-22 | 16,228 | Daily, next US trading session |
| DGS2 | 1976-06-01–2026-12-22 | 12,636 | Daily, next US trading session |
| DGS3MO | 1981-09-01–2026-12-22 | 11,326 | Daily, next US trading session |
| T10Y2Y | 1976-06-01–2026-12-23 | 12,637 | Daily, next US trading session |
| T10Y3M | 1982-01-04–2026-12-23 | 11,246 | Daily, next US trading session |
| BAMLH0A0HYM2 | 2023-12-26–2026-12-22 | 785 | Daily, next US trading session |
| BAMLC0A0CM | 2023-12-26–2026-12-22 | 784 | Daily, next US trading session |
| DTWEXBGS | 2006-01-02–2026-12-18 | 5,255 | Daily, one business-day lag |
| DCOILWTICO | 1986-01-02–2026-12-22 | 9,571 | Daily, one business-day lag |
| VIXCLS | 1990-01-02–2026-12-22 | 9,344 | Daily, next US trading session |
| NFCI | 1971-01-08–2026-12-18 | 2,920 | Weekly, one-week conservative lag |
| ICSA | 1967-01-07–2026-12-12 | 3,128 | Weekly initial claims, one-week conservative lag |
| CPIAUCSL | 1947-01-01–2026-11-01 | 958 | Monthly, one-month conservative lag; vintage caveat |
| UNRATE | 1948-01-01–2026-11-01 | 946 | Monthly, one-month conservative lag; vintage caveat |
| FEDFUNDS | 1954-07-01–2026-11-01 | 869 | Monthly, one-month conservative lag; vintage caveat |
| DFII10 | 2003-01-02–2026-12-22 | 5,997 | Daily, next US trading session |
| DEXUSEU | 1999-01-04–2026-12-18 | 7,012 | Daily, one business-day lag |
| M2SL | 1959-01-01–2026-11-01 | 815 | Monthly, one-month conservative lag; vintage caveat |
| INDPRO | 1919-01-01–2026-11-01 | 1,295 | Monthly, one-month conservative lag; vintage caveat |
| RSAFS | 1992-01-01–2026-11-01 | 419 | Monthly, one-month conservative lag; vintage caveat |

The raw/normalized manifest is authoritative if a later refresh returns changed coverage. `fredgraph.csv` supplies latest available observations, not point-in-time ALFRED vintages. The monthly one-month lag reduces release lookahead but does not eliminate revision leakage. Use ALFRED vintage data before relying on revised macro values in historical model evaluation. The corporate-spread series are sparse in this download (start 2023-12-26); do not backfill them with later information.

## Validation

- `backend/scripts/validate_market_extended.sh`: all 20 normalized series have strictly increasing unique dates, parseable numeric values, and no malformed rows. Counts/ranges are printed by the command.
- `backend/tests/market_extended_normalizer_test.sh`: passed; checks normalized OHLC output and rejection of duplicate dates using the C++20 normalizer.
- Market OHLCV checks (calendar completeness, split sanity, and comparison against existing bars) are not applicable because no new OHLCV files were retained. They must be run when an authorized source is available.
- Retrieval was serial and limited to one request at a time. FRED request failures are recorded as `FAILED` in the manifest; none occurred in the completed 20-series inventory.

## Reproduction

```sh
cd /Users/supernova/Documents/Arrakis
backend/scripts/fetch_market_extended.sh
backend/scripts/validate_market_extended.sh
backend/tests/market_extended_normalizer_test.sh
```

The C++ normalizer is compiled on demand to `backend/build/market_extended_normalize` and accepts a tab-separated Yahoo chart projection (`date, open, high, low, close, adjusted close, volume`). It emits distinct split-adjusted OHLC and distribution-adjusted close fields. It is retained and fixture-tested for use only after a permitted provider/source is established; the acquisition script does not call Yahoo.

## Licensing and limits

FRED is a delivery service whose series may include third-party material. FRED instructs users to inspect each series' copyright/source note and obtain permission from the original owner for sharing copyrighted series. This extension is for local personal research; do not redistribute raw data or make public claims from a series without checking its source-specific terms. See [FRED legal notices](https://fred.stlouisfed.org/legal/) and [FRED terms](https://fred.stlouisfed.org/legal/terms/). Yahoo Finance states its displayed information must not be redistributed, and automated collection is restricted without prior permission; see [Yahoo Finance provider and redistribution notice](https://help.yahoo.com/kb/account/SLN2310.html) and [Yahoo Terms of Service](https://legal.yahoo.com/us/en/yahoo/terms/otos/index.html).

No paid services, credentials, publication, model training, or changes to current market history were used. FRED latest-vintage revisions, conservative lag approximations, sparse credit-spread coverage, and the uncompleted ETF history extension remain limitations. No predictive performance claim is made.
