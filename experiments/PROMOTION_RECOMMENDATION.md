# Model promotion recommendation — 2026-12-24

## Recommendation

**Promote no candidate. Keep the deployed experimental models unchanged.** None of the
evaluated alternatives has reproducible evidence that justifies replacing them, and the existing
deployed models remain experimental rather than validated recommendations.

## Evidence

- The selected 81-feature next-close classifier had development AUC 0.5181 with an unadjusted
  fold-bootstrap lift interval [0.0077, 0.0374], but its exposed 2023 AUC was 0.5107 and its
  costed long/flat Sharpe was -0.892 versus 1.362 for equal-weight intraday. H001 is spent.
- The pooled 11-sector classifier scored development AUC 0.4851 versus base rate 0.4948 and
  exposed 2023 AUC 0.4986. H002 is spent.
- H006's full-coverage news models averaged per-sector AUC 0.503257, balanced accuracy 0.501284,
  log loss 0.692221 and Brier 0.249526. Full coverage beat capped AUC in 6/11 sectors, but every
  paired month-block AUC CI included zero. Costed long/flat strategy results were weak. The one
  2023 comparison is spent; it does not support a model promotion.
- H007's market/context 5-session ranker and H009's volatility-scaled 5-session ranker both
  failed their pre-registered development gates. H009 had rank IC -0.021658 (95% CI
  [-0.068343, 0.026000]), top-three excess versus equal weight -0.000181 ([-0.001636, 0.001204]),
  and net Sharpe 0.174 (block CI [-0.913, 1.311]) versus equal-weight Sharpe 0.420. Neither
  opened 2023.
- H008 closed before training because its required input schema was unavailable. It supplies no
  promotion evidence.

## Requirements before reconsidering promotion

Any future candidate must be registered before its final holdout look, pass chronological
development gates with multiplicity disclosed, include point-in-time feature provenance, and
beat equal-weight, momentum and moving-average strategies after costs with uncertainty intervals
that support the claimed improvement. A failed or inconclusive 2023 evaluation remains spent and
cannot be used to select a replacement.

Detailed metrics and reproductions are in
[`LEADERBOARD.md`](LEADERBOARD.md), [`HOLDOUT_LEDGER.md`](HOLDOUT_LEDGER.md), and
[`docs/operations/evidence/2026-12-24-h006-h009-results.md`](../docs/operations/evidence/2026-12-24-h006-h009-results.md).
