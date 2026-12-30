# Factor study, round 2

Rules, faults fixed from round 1, and the amendment: [PROTOCOL.md](../PROTOCOL.md#round-2-written-2026-12-27-before-any-round-2-score).
All scores: [results.tsv](results.tsv). Summary: [docs/research.md](../../../docs/research.md).

| File | Role |
|---|---|
| `src/data.*` | Loads returns, yields and ex-dates; splices proxies to ETFs; stops at 2022-12-30 |
| `src/features.*` | 59 inputs known by 17:00 New York, and next-session labels |
| `src/model.*` | Yearly walk-forward XGBoost, base rate, and the ex-dividend correction |
| `src/evaluate.*` | Log loss with month bootstrap, AUC inside each asset and year |
| `src/tests.cpp` | Unit tests, lookahead test at six dates, label check, planted-signal and noise controls |
| `extract_exdates.sh` | Ex-dates and amounts from State Street's public distribution workbook |

```sh
cmake -S experiments/factor-research/round2 -B backend/build/factor-round2 -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build backend/build/factor-round2 -j8 && backend/build/factor-round2/round2_tests   # about 3 minutes
backend/build/factor-round2/factor_round2 stage1 OUT                 # about 10 minutes
backend/build/factor-round2/factor_round2 dividends OUT
backend/build/factor-round2/factor_round2 stage2 OUT ex_dividend
```

Raw inputs go in `backend/data/factors/round2/raw/` (git-ignored): FRED `DGS2 DGS10 DGS20 BAA10Y VIXCLS NASDAQ100
DCOILWTICO`, the two daily Fama-French files, and `spdr_exdates.csv`. Private research use; do not redistribute.

Rebalancing signals follow Harvey, Mazzoleni and Melone, "The Unintended Consequences of Rebalancing"
([paper](https://www.edhec.edu/sites/default/files/2026-03/Scientific%20paper.%20ssrn-5122748.pdf)), Appendix B. Over
1997–2022 ours has annualized mean 0.49, SD 0.078, autocorrelation 0.60 and skew -0.97; the paper reports 0.49, 0.08, 0.61
and -0.98 through March 2023.
