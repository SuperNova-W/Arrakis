# Pooled sector XGBoost walk-forward evidence

## Setup

Implemented `arrakis-train-pooled-xgboost` in C++20. It reads the 11 checked-in sector CSVs with the unchanged `target_next_close_up` label and 36 numeric features, then appends an 11-column sector one-hot identifier. No cross-sectional normalization is applied. Each month from January 2021 through December 2023 is held out once; the model for that month trains on all earlier rows across the 11 sectors. This produced 36 expanding-window folds and 8,272 held-out sector-day rows. XGBoost used 50 rounds, depth 3, eta 0.05, seed 42 and one thread. No early stopping, threshold tuning, or fold-specific preprocessing was used.

The fold-local base-rate baseline predicts the positive fraction in that fold's training rows. The always-up baseline assigns probability 1.0. The existing per-sector JSON models were trained through 2022, so their predictions are only compared on the identical 2,739 2023 rows. The pooled model and base-rate results are also reported on those exact 2023 rows.

## Pooled results

Metrics are aggregated over all prediction rows. Calibration columns are Brier score and 10-bin expected calibration error (ECE10); threshold is 0.5 for balanced accuracy.

| Evaluation rows | Model | ROC AUC | Balanced accuracy | Log loss | Brier | ECE10 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 2021–2023, 8,272 | Pooled | 0.4851 | 0.4988 | 0.6972 | 0.2519 | 0.0330 |
| 2021–2023, 8,272 | Fold-local base rate | 0.4948 | 0.5000 | 0.6930 | 0.2499 | 0.0194 |
| 2021–2023, 8,272 | Always up | 0.5000 | 0.5000 | 7.6869 | 0.4769 | 0.4769 |
| 2023, 2,739 | Pooled | 0.4986 | 0.4985 | 0.6918 | 0.2493 | 0.0092 |
| 2023, 2,739 | Fold-local base rate | 0.4574 | 0.5000 | 0.6913 | 0.2491 | 0.0005 |
| 2023, 2,739 | Always up | 0.5000 | 0.5000 | 7.5324 | 0.4673 | 0.4673 |
| 2023, 2,739 | Existing per-sector models | 0.5094 | 0.5025 | 0.6927 | 0.2498 | 0.0238 |

The broader pooled model did not beat the base-rate baseline on the full 2021–2023 evaluation. On 2023 rows, the existing per-sector models had slightly higher ROC AUC than the pooled model. These results do not support a predictive-edge claim.

## Per-sector ROC AUC

| Sector | Pooled 2021–2023 | Pooled 2023 | Existing model 2023 |
| --- | ---: | ---: | ---: |
| XLB | 0.4649 | 0.4823 | 0.4711 |
| XLC | 0.4965 | 0.5003 | 0.4654 |
| XLE | 0.4705 | 0.5379 | 0.4922 |
| XLF | 0.4849 | 0.4756 | 0.4968 |
| XLI | 0.4773 | 0.4972 | 0.5047 |
| XLK | 0.4683 | 0.5136 | 0.4942 |
| XLP | 0.5163 | 0.4967 | 0.5417 |
| XLRE | 0.5033 | 0.5240 | 0.5014 |
| XLU | 0.4739 | 0.4797 | 0.4850 |
| XLV | 0.5093 | 0.5268 | 0.5068 |
| XLY | 0.4815 | 0.4787 | 0.5004 |

Full per-sector metrics and predictions are in `backend/artifacts/pooled-sector-2026-12-23-final-release/metrics.csv` and `heldout_predictions.csv`. `config.json` records all fold date boundaries, feature order, hyperparameters and SHA-256 hashes for the 11 input datasets. Prediction rows before 2023 have `NA` in the existing-model column because those fixed artifacts would be temporally ineligible.

## Reproduction

From the repository root, use a new output directory because the runner refuses to overwrite artifacts:

```sh
ARRAKIS_BUILD_DIR=backend/build/pooled-sector \
ARRAKIS_POOLED_ARTIFACT_DIR=backend/artifacts/pooled-sector-reproduction-NEW \
backend/scripts/train_pooled_sector_model.sh
```

The test command used was:

```sh
cmake -S backend -B backend/build/pooled-sector -DARRAKIS_BUILD_XGBOOST_TRAINER=ON -DBUILD_TESTING=ON
cmake --build backend/build/pooled-sector --target arrakis_pooled_sector_dataset_tests -j2
ctest --test-dir backend/build/pooled-sector -R arrakis_pooled_sector_dataset_tests --output-on-failure
```

The GoogleTest passed. Initial exploratory output directories contain `INVALID_RUN.txt` markers and must not be used as evidence.

## Limitations

- Existing sector CSVs share date coverage and schema, but the source provenance and licensed-input reproduction conditions remain those of the pre-existing data. Dataset checksums are recorded; this experiment did not independently re-validate source licenses or upstream article point-in-time provenance.
- There is no cross-sectional normalization or calibration fitting. ECE10 and Brier are descriptive test metrics, not evidence of calibrated confidence.
- The fixed 50-round setup is not early-stopped. Results are research-only and do not assess net trading returns or transaction costs.
- The existing-model comparison only covers 2023 because the stored model artifacts cannot provide leakage-safe 2021–2022 predictions.
- Historical artifact directory `pooled-sector-2026-12-23-final-release` is the valid final run. Neighboring exploratory directories were marked invalid after evaluation-code corrections.
