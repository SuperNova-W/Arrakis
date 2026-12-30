# TSLA Hybrid Straddle Pipeline

A small, self-contained **Python research pipeline for `TSLA` only** (paper research, never places real trades).
Built to stay simple and readable—4 files, runs in ~15 seconds.

## What "hybrid" means here
**FinBERT news sentiment + ML (`XGBoost`, `SVR`, `Ridge`)** for `TSLA` ATM straddles (no Logistic Regression), comparing `numbers_only`, `sentiment_only`, `hybrid` (numbers + FinBERT), and a `shuffled_control` luck check on the exact same rows.
Option quotes combine DoltHub (`2021-01-01` to `2023-05-31`) + complete daily Theta Data (`2023-06-01` to `2026-06-30`). Nothing from `2026-07-01` onward is read (sealed final test period).

## Data fixes built in
- **2020-08-31 split:** `split.csv` wrongly lists `TSLA` as `4:1`. Verified against raw close prices (`$2,213.40 -> $498.32`, `+12.6%` day) and overridden to **`5:1`**. `2022-08-25` is confirmed **`3:1`**.
- **Missing Q4 2021 earnings date:** `2022-01-26` (After market close) is missing from `earnings_calendar.csv` and restored from Tesla's investor release.
- **Honest execution:** decide on day `d` close, fill at the **next quoted session** (`<= 4` calendar days later, split-adjusted), buy at the `ask`, sell at the `bid`, `$0.65` commission per leg.

## Files & how to run
Run with the options venv (`backend/data/options/venv/bin/python`):

| File | What it does |
|---|---|
| `01_build_data.py` | Builds `backend/data/options/tsla/{prices,earnings,quotes,straddles}.parquet` (git-ignored) |
| `02_baseline.py` | Step 1 (no ML): plain baseline tables on **2021–2024 dev data only** |
| `03_models.py dev` | Numbers-only walk-forward rules & ML on **2022Q1–2024Q4** (`validate` = one-shot `2025Q1–2026Q2`) |
| `04_hybrid_sentiment.py fnspid` | **Hybrid FinBERT + ML** on public FNSPID news (`D+2` lag, `2022-05`–`2023-12`) |
| `04_hybrid_sentiment.py finnhub` | **Hybrid FinBERT + ML** on private timestamped news (outputs saved only in git-ignored data folder) |

```sh
cd experiments/earnings-straddle/tsla
P=../../../backend/data/options/venv/bin/python
$P 01_build_data.py
$P 02_baseline.py
$P 03_models.py dev
$P 04_hybrid_sentiment.py fnspid
```

*Note: Raw Theta quotes and any Finnhub-derived results stay strictly in git-ignored `backend/data/options/tsla/` and are never committed or published.*
