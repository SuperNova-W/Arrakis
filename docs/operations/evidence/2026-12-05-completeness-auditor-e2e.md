# Aggregation completeness auditor E2E — 2026-12-05

**Command:** `cmake --build backend/build/v2-verify --target aggregation-completeness-auditor --parallel 4`; then a uniquely named local Compose PostgreSQL/V018 stack was seeded and queried with `backend/build/v2-verify/aggregation-completeness-auditor experiments/results/2026-12-05-completeness-auditor-v1/expected-occurrences.txt auditor-e2e-20261205 auditor-e2e-group market.auditor.expected 0 1`.

**Result:** PASS for the expected negative audit. The manifest has `auditor-present` and deliberately absent `auditor-missing`; PostgreSQL has the primary disposition and an `exact_duplicate` at a second offset for `auditor-present`. The CLI returned exit 2 and JSON with `complete:false`, 3 reported rows, and exactly `auditor-missing` in `missing_expected`.

**Artifacts:** [audit.json](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-completeness-auditor-v1/audit.json), [expected-occurrences.txt](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-completeness-auditor-v1/expected-occurrences.txt), and [result.txt](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-completeness-auditor-v1/result.txt). Only the run-owned Compose project and volumes were removed.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind cluster containers `headroom-testbed-control-plane`, `headroom-testbed-worker`, and `headroom-testbed-worker2` remained untouched. No provider or cloud connections were used.
