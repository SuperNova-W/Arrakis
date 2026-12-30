# H006 full-coverage news comparison protocol — 2026-12-24

This protocol update was recorded while uncapped FinBERT inference was active, before the full and
capped model panels or any 2023 model predictions were generated. H006 remains one holdout decision:
compare the already registered capped and uncapped coverage pipelines on the same 2023 rows. Do not
choose a winner, change features, thresholds or hyperparameters, or promote a model from this look.

## Fixed inputs and model

- Build both panels with the same C++ full-sector builder, normalized corpus, sector market rows,
  target, feature order, and date joins. The full panel uses the uncapped cache. The capped panel
  uses the frozen deterministic evenly spaced per-sector cache.
- Train one XGBoost model per sector and panel with the same `combined` feature subset, train end
  2020-12-31, validation end 2022-12-31, test end 2023-12-31, seed 42, maximum 75 rounds, and
  validation-only early stopping (patience 20). No 2023 labels participate in fitting or selection.
- Verify identical held-out dates and labels for each full/capped sector pair before scoring.
- Compute the constant-probability baseline from that panel's own 2019–2020 training-label
  prevalence. At threshold 0.5, its ROC AUC and balanced accuracy are both 0.5. Report model ROC
  AUC, balanced accuracy, log loss and Brier, plus baseline log loss and Brier.
- For each sector, pair full/capped test predictions by date and label. Report full-minus-capped
  deltas for AUC, balanced accuracy, log loss and Brier with 10,000 paired resamples of the twelve
  2023 calendar-month blocks (seeds 20261224–20261227, respectively). These are month-block
  holdout intervals, not fold-bootstrap intervals. Report every ETF and do not multiplicity-adjust;
  disclose the eleven sector comparisons.
- Run the existing C++ cost-aware single-sector backtest on each prediction file with raw
  probabilities, fixed threshold 0.5, one-session execution delay, intraday close liquidation,
  and the existing 1/2/2 bp fee/spread/slippage defaults. Record Sharpe, Sortino, CAGR, maximum
  drawdown, turnover, hit rate and profit factor with buy-and-hold, momentum-20 and MA20/50
  baselines. The label is next-close direction while executed strategy return is next-open to
  next-close; interpret these as separate predictive and strategy outcomes.

## Output and interpretation

Outputs are under `backend/artifacts/finbert-full-run-20261224T021753Z/comparison/`, including
panel/model manifests, paired prediction summaries, per-model strategy reports and checksums.
Classification metrics and cost-aware strategy metrics will be reported for all 11 sectors. News
availability remains date-only with unverified publication timestamps; it is not evidence of
verified publication-time availability. H006 evaluates a coverage ablation and does not establish
that either model is promotable.
