#!/usr/bin/env bash
set -euo pipefail
script=${1:?latency harness path required}
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
"$script" --dry-run > "$tmp"
grep -q 'offered_trade_events=39600; offered_sector_etf_trade_events=24200' "$tmp"
grep -q 'windowing: first 30 seconds of offered load reported as cold start' "$tmp"
grep -q 'runtime estimate: 220 seconds scheduled load' "$tmp"
if ARRAKIS_LATENCY_FRAMES=100 "$script" --dry-run > "$tmp" 2>&1; then
    echo 'latency harness accepted fewer than 20000 offered events' >&2
    exit 1
fi
grep -q 'at least 20000 offered trade events' "$tmp"
echo 'PASS: Docker latency harness dry-run sample floor and open-loop schedule metadata'
