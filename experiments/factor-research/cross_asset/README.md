# Cross-asset factor family

Standalone C++20 builder for daily ETF OHLCV features. It emits 69 trailing features grouped as
`overnight_intraday`, `residual`, `breadth_dispersion`, `lead_lag`, `style_risk`, `variance`, and
`volume`. Every symbol is joined to SPY sessions by ISO session date. XLC rows and breadth membership
are absent until XLC has a valid bar. Features use information through the session close only; beta
fits in residual and lead/lag terms end no later than the observation being described.

Run `experiments/factor-research/cross_asset/build.sh <repo_root> <data_dir>` to build panels and the
feature dictionary, manifest, and `data_quality.tsv`. The CMake test target rebuilds the standard
panels and runs hand-computed formula checks, XLC inception checks, and prefix equality checks at
2017-06-30, 2018-07-31, and 2020-03-31. Sanitizers are enabled by default.

This family is descriptive feature construction only; it does not join targets or score features
against returns. Local history may contain adjusted-price discontinuities; `data_quality.tsv` records
large moves and missing SPY-session bars for review.
