#!/usr/bin/env bash
# Rescores one family with its dates shifted in random 63-session blocks, once per seed.
# Usage: run_placebos.sh <output_dir> <family> <target> <seeds>
set -euo pipefail
cd "$(dirname -- "$0")/../.."
out=${1:?output dir}; family=${2:?family}; target=${3:?target}; seeds=${4:?seed count}
bin=backend/build/factor-harness-release/factor_harness
for seed in $(seq 1 "$seeds"); do
  dir="$out/placebo/$family/$target/$seed"
  [ -s "$dir/metrics.json" ] || "$bin" score --target "$target" --out "$dir" --family "$family" --placebo "$seed" --threads 4
done
