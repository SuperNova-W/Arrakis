# Macro and liquidity factor family

Builds 53 features into `backend/data/factors/macro_liquidity/panel_dev.csv` and `panel_later.csv`:
49 market-wide features on the `*` row of each session and 4 per-ETF features on each ETF row. Nothing is scored
here. The dictionary and manifest sit beside the panels. Raw data and derived panels are git-ignored.

Run `download.sh` (resumable), then `build.sh <repo_root> <data_dir>`. `build.sh` compiles `main.cpp` from its own
directory. `<repo_root>` supplies only `backend/data/history` and `backend/config`; `<data_dir>/raw` supplies the raw files.
The binary runs `--self-test` through ctest with ASan and UBSan.

## Publication rules

A value dated *d* is visible from the first session the rule allows. Sessions come from `backend/data/history/SPY.csv`,
capped at 2026-07-27 (the sealed period is never written or read as a return).

| Source | Rule (first usable session) |
|---|---|
| Treasury nominal and real curves | session after the curve date |
| TGA (Fiscal Data) | record date d, published next business day; usable from the session after that |
| Reverse repo (NY Fed) | same day as the operation |
| SOFR (NY Fed) | next session |
| H.4.1 (WALCL, WRESBAL) | Thursday after the Wednesday date; Friday if Thursday is a holiday |
| BAA10Y, T10YIE, T5YIE, DCOILWTICO | session after the date |
| DTWEXBGS, DEXUSEU, DHHNGSP | fifth session after the date |
| ALFRED vintage V | first session on or after V (so a value visible at V is used on V) |
| Auction result | max(record_date, auction_date), which is the issue date in every row |
| ETF close | its own session; beta uses sessions up to t-1 |

Every series is an as-of series: the latest value visible at the session, carried forward. Standardization uses only
earlier values (trailing windows, excluding the current value).

## Net liquidity arithmetic

Net liquidity = WALCL − TGA − reverse repo, all in millions of dollars. FRED WALCL and the Fiscal Data TGA are already in
millions. The NY Fed file is in dollars, so it is divided by 1,000,000.

Checked by hand against raw files:

- 2024-06-28: WALCL 7,231,163 (dated 2024-06-26, usable 06-27), TGA 744,206 (record 2024-06-26, usable 06-28),
  reverse repo $664,570,000,000 = 664,570. Net = 7,231,163 − 744,206 − 664,570 = **5,822,387**. The builder printed 5,822,387.
- 2019-09-18 (minimum of the panel): WALCL 3,769,673 (dated 09-11), TGA 298,755 (record 09-16), reverse repo
  $18,910,000,000 = 18,910. Net = 3,452,008. The panel has 3,452,008.

## Features

| Subfamily | Features | Vintage status |
|---|---|---|
| H.4.1 balance sheet | `walcl_*`, `wresbal_*` | revised (latest-vintage download, Fed revises weekly data) |
| Net liquidity | `net_liquidity_*` | revised (uses WALCL) |
| Funding and TGA | `tga_*`, `rrp_chg5`, `sofr_*` | real_time (daily operations, not revised) |
| Treasury curves | `nominal_*`, `real_10y_*` | real_time (market prices) |
| Breakevens | `breakeven_*` | real_time (market-implied) |
| Credit and dollar | `baa_spread_*`, `dtwexbgs_chg21` | revised (FRED derived or index series, not verified unrevised) |
| Exchange rate, oil, gas | `dexuseu_chg21`, `oil_*`, `henry_hub_chg21`, `oil_gas_spread_level` | real_time (market prices) |
| Macro releases | `macro_release_surprise`, `macro_revision` | real_time (ALFRED first-release vintages) |
| Auctions | `auction_bid_cover_dev`, `auction_indirect_share_dev` | real_time (results as published) |
| ETF interactions | `beta_rate`, `beta_oil`, `beta_rate_x_shock`, `beta_oil_x_shock` | real_time |

Eleven features are `revised` and cannot be selected. `dictionary.tsv` gives each feature's publication rule,
prior direction (fixed before scoring) and rationale.

Macro surprise: for each series, observation *o* has first-release value FR(o), from the earliest vintage containing it.
The change Δ(o) = FR(o) − FR(previous observation) is standardized against the previous 12 changes (at least 6). An event
becomes usable on the later of the two first-appearance vintages. The feature is the mean standardized surprise of the most
recent release day across the eight series. Macro revision: for each vintage, the mean of (value − FR)/|FR| over
observations first published before it. The feature averages the latest vintage at or before the session across the same series.

Interactions: beta is the OLS slope of ETF daily return on the 10-year change (or WTI change) over the 126 sessions up to t-1,
with at least 60 pairs. The shock is the change in the latest known value (value known at t minus value known at t-1).
Its product with beta is the feature.

## Row counts and missingness

- `panel_dev.csv`: 30,285 rows (1,619 `*` rows, 28,666 ETF rows; XLC 1,143 rows from 2018-06-19). Sessions 2016-07-28 to 2022-12-30.
- `panel_later.csv`: 16,967 rows, 2023-01-03 to 2026-07-27.
- Market-wide columns are blank on every ETF row by design (the scorer fills them from `*`). That is why the check reports
  about 95% missing for them.
- Other blanks are warmup: 21 sessions for 21-session changes, 63 for z-scores, 126 for betas and interactions, and about 6
  months for auction deviations. `sofr_*` starts 2018-04-02, the first SOFR observation. XLC starts 2018-06-19.
- No column is constant in the development panel. The check fails on any constant or empty column, so this was enforced.

## Downloads

- Treasury curves (2015–2026), TGA (2 pages, 10,198 rows through 2026-12-23), auctions (4,414 results), FRED series, NY Fed
  reverse repo and SOFR.
- ALFRED: 1,144 monthly vintage files for PAYEMS, UNRATE, CPIAUCSL, CPILFESL, RSAFS, INDPRO (monthly, 2015-01 to 2026-11)
  and ICSA, NFCI (sampled on the 28th). Downloaded in the tmux run. No request failed: `raw/download_errors.txt` is empty.
- WTREGEN and DFII10 were downloaded but are not used. The Treasury curve provides the real 10-year yield, and the TGA
  comes from the daily Fiscal Data file.

## Limits

- ALFRED vintages are monthly, so a first-release date is the month-end on or after the release, a conservative lag. Earliest
  observations (before 2015-01-31) have no earlier vintage, so their first-release value is the 2015 vintage value.
- `auction_supply_next5` (announced supply) was dropped. In the auction file, record_date equals issue_date in all 4,414 rows.
  The prefix rule cuts the file by record_date, so an issue announced earlier could not be seen before it settled.
- Standardized features have extreme values when the trailing variance is small (for example `sofr_z21` reaches 72 in 2018).
  Nothing is winsorized here; the scorer should decide.
- Vintage statuses are judgments from the source type, not verified against the source's revision history.

## Changes from the first version

- Panel rewritten as one as-of pass. Treasury curves and FRED daily series had been usable on the same session, and
  vintages used a strict "before" test; both now follow the rules above.
- TGA: the 2022 onward closing balance is in `open_today_bal` (the `close_today_bal` field is null on those rows). The old reader
  skipped those rows, so the last valid value was carried forward for years (2024-06-28 showed 578,473 instead of 744,206). The reader now uses the right field, and a fail-closed check
  stops the build if a daily feed is unchanged for more than 10 sessions.
- TGA download was truncated at 10,000 rows. It is now paginated.
- Reverse repo and SOFR CSV files are made by `download.sh` with jq; the builder reads CSV only.
- Auction results are usable from max(record_date, auction_date). The old code used the announcement date.
- Market-wide rows use `*`. The old code repeated them on every ETF row, which was ambiguous for the scorer.
- The panel is written to temporary files and renamed at the end, so a killed run cannot leave a truncated panel.
- `build.sh` compiles from its own directory.

## Tests

`ctest` runs `macro_liquidity_factor --self-test` with ASan and UBSan. It covers the release lag of each source (value invisible one
session early), the Thursday holiday, vintage choice, the TGA label rule, unit conversion for net liquidity, the as-of prefix
invariant, and one hand-computed value for each subfamily: change, z-score, macro surprise, auction deviation, beta slope,
beta times shock, vintage revision, curve slope.

## Validation

```sh
experiments/factor-research/check_family.sh macro_liquidity
experiments/factor-research/check_prefix.sh macro_liquidity
```
