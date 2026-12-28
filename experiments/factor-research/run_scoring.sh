#!/usr/bin/env bash
# Scores each family, and all of them together, against the market-only baseline on development data.
# Usage: run_scoring.sh <output_dir> <family>...
set -euo pipefail
cd "$(dirname -- "$0")/../.."
out=${1:?usage: run_scoring.sh <output_dir> <family>...}; shift
bin=backend/build/factor-harness-release/factor_harness
for target in next_close_up fwd5_up next_session_up fwd20_up excess5_up next_var; do
  all=()
  for family in "$@"; do
    all+=(--family "$family")
    [ -s "$out/$family/$target/metrics.json" ] || "$bin" score --target "$target" --out "$out/$family/$target" --family "$family" --threads 4
  done
  [ -s "$out/all/$target/metrics.json" ] || "$bin" score --target "$target" --out "$out/all/$target" "${all[@]}" --threads 4
  echo "done $target $(date +%T)"
done
(cd backend/data/factors && shasum -a 256 baseline/panel_dev.csv baseline/labels.csv $(printf '%s/panel_dev.csv ' "$@")) > "$out/inputs.sha256"
