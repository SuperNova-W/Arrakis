# Aggregation checkpoint API integration — 2026-12-05

**Command:** `cmake --build backend/build/v2-verify --target arrakis_aggregation_checkpoint_api_test --parallel 4 && ctest --test-dir backend/build/v2-verify --output-on-failure --no-tests=error -R '^arrakis_aggregation_checkpoint_api_integration$'`

**Result:** PASS, 1/1 CTest integration. The integration script created its uniquely named `arrakis-checkpoint-*` Compose project, applied V018, ran the C++ PostgreSQL API test, and removed only that project. The API test verified five persisted input offsets (0–4), including an `exact_duplicate` at offset 2. A replay of offset 0 with a conflicting `late_side_output` disposition threw at the prior-offset CAS; all five rows remained and offset 0 remained `admitted_to_bar`.

**Review:** Both admission `ON CONFLICT DO UPDATE` sites in `backend/libs/database/src/postgres.cpp` are reached only after the checkpoint compare-and-set within the same transaction. The replay attempt therefore rolls back before either upsert. No PostgreSQL fix was indicated; a regression assertion was added at [aggregation_checkpoint_api_test.cpp](/Users/supernova/Documents/Arrakis/backend/tests/aggregation_checkpoint_api_test.cpp:151).

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory. The unrelated `headroom-testbed-control-plane`, `headroom-testbed-worker`, and `headroom-testbed-worker2` kind containers were left untouched. No provider or cloud connections were used.
