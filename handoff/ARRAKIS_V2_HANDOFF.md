# Arrakis v2 continuation handoff — 2026-12-04

## Resume contract

Workspace: /Users/supernova/Documents/Arrakis. This is saved work in progress, not a completed release. The user requested this checkpoint and handoff; do not restart experiments until asked to resume. Source changes and evidence are on disk. No commit, reset, stash, history rewrite, publication, live capture, or cloud deployment was performed for this handoff.

The user explicitly wants GPT Luna subagents to perform the heavy implementation. Root coordinates, reviews, and independently verifies. Reuse existing workers if available; otherwise spawn GPT-6 Luna with fork_turns=none and explicit context. Do not silently switch models if Luna is unavailable. Workers briefly hit a usage limit earlier; the user requested restarting them, and they subsequently completed additional work. Check current availability rather than assuming that old error persists.

Read AGENTS.md, this file, DECISIONS.md, README.md, the original build request beside this file, and the linked evidence. AGENT_CONTEXT.md and parts of docs/arrakis-v2-scope.md are historical/stale; do not treat their missing-work statements as newer than the artifacts summarized here. Preserve the large pre-existing dirty/untracked tree. All changes are shared between agents; assign file ownership explicitly.

## Accepted choices and constraints

- D001: heuristic watermark direction. Numeric production operating point is NOT selected.
- D002: dedicated late-data side output; immutable primary outputs, no retractions.
- D003: user corrected exact TTL to Bloom/cuckoo to reduce RAM. No valid-event loss budget was authorized. Production Bloom mode is a bounded RAM hint replacing the optional exact RAM cache, backed by exact PostgreSQL ID/digest verification for every delivery. Filter-only suppression is diagnostic only.
- D004: hybrid Kafka transactions plus checkpointed IDs.
- D005: PostgreSQL checkpoint transactions.
- D006: per-record coherent checkpoint baseline. Do not describe this as one physical fsync per record.
- Live Finnhub capture stays OFF. Do not connect even if local credentials exist. Account limits/permissions are unverified; keep keys out of chat and logs.
- Linux profiling and logical three-node work should use Docker. Shared-host containers are not physical homelab/HA evidence.
- No cloud spend or managed deployment is authorized. Optional local/emulator/dry-run code is allowed. Never send trades.
- Final news model is frozen FinBERT plus XGBoost only; no Logistic Regression classifier/artifacts for that path. Existing bounded fold-local Platt score calibration is recorded as calibration, with its limitations, not a separate production classifier.
- Numeric SLOs, optimization/tuning winners, public LICENSE, publishing, history cleanup, and cloud execution remain user decision gates. Do not invent choices or measurements.

## Actual architecture

Market: C++ Finnhub/fixture ingestion -> bounded durable spool -> symbol-keyed Kafka raw trades -> event-time 1m/hierarchical 5m aggregation -> PostgreSQL state/results/outbox -> Kafka bars -> incremental feature engine -> market.features.

Research: articles -> point-in-time filtering/canonical content -> frozen FinBERT ONNX probabilities/embeddings -> daily news features joined with PostgreSQL daily/intraday market rows and holdings -> XGBoost -> PostgreSQL/Kafka signals -> API/frontend. The model does NOT directly consume incremental market.features. Do not draw that false edge or invent complete raw-tick-to-model lineage.

## Implemented core

- Canonical captured occurrence identity is session:record:frame:trade, distinct from legacy content hash and unique economic exchange trades. Same ID with changed semantic digest fails closed. Source provider and load-source provenance are separate.
- Original source monotonic receive time/domain survive spool and replay. Heuristic policy uses this recorded clock, never consumer wall time or crash downtime. Exact duplicates are removed before policy observation. Domain rebase preserves max/watermark and clears idle anchors; missing clock invalidates that symbol's idle observation. Policy is partition-local.
- Candidate watermark advances occur before admitting the current trade, so idle-resumed old trades can correctly become late. All affected symbol/candidate states are checkpointed atomically with the record and outputs.
- Hybrid is opt-in: ARRAKIS_BAR_AGGREGATION_MODE=hybrid, explicit ARRAKIS_STREAM_INCARNATION and ARRAKIS_STREAM_INITIAL_OFFSET. Legacy is still default. Bloom/heuristic parameters are explicit; fixture choices are not production selections.
- V014 adds semantic digests/late intent. V015-V017 implement exact occurrence ledger, partition owner fencing/epochs, prior-offset compare-and-swap, active trade state, exact bar constituents, receive provenance, output links and durable watermark candidate JSON. Stable Kafka transactional IDs fence old producers; read_committed hides aborted outputs. PostgreSQL and Kafka are NOT one atomic transaction.
- Recovery checks retained Kafka bounds and offsets, initializes absent group offsets explicitly, restores ordered active state and incomplete 5m constituents, reconciles committed Kafka outputs and PostgreSQL outbox marks. Semantic config/topology fingerprints fail closed.
- Test-only bounded pauses: before_aggregation_checkpoint_commit; after_aggregation_checkpoint_commit_before_kafka_tx; after_kafka_transaction_commit_before_pg_mark. They are compile-time test gated. Inject actual SIGKILL, not just _Exit, for process-fault claims.
- Bloom mode removes the growing optional exact RAM map, retains necessary active constituent IDs, checks durable exact storage every time, enforces a total allocation budget, and reports owned cache storage rather than claiming RSS savings.
- News enrichment now has readiness/metrics, graceful record-boundary stop/flush, per-day publication lower bounds, canonical persisted article metadata, inference on canonical text, changed-story rejection, and bounded repeatable-read recovery preflight. Identical-content syndication retains canonical publication time; live and recovered aggregation use the same metadata.
- Correctness counters cover finalized-bar internal invariants: count vs membership, unique/nonempty IDs, receive bounds. They DO NOT measure all expected primary contributions. Effective PostgreSQL durability/timeout settings are logged; safety gauge is not an end-to-end exactness proof.

Key files: backend/src/market_stream.cpp, backend/src/kafka.cpp, backend/services/bar_aggregator/, backend/libs/database/src/postgres.cpp, backend/include/arrakis/streaming/{dedup_filter,watermark}.hpp, backend/src/news_enricher.cpp, backend/src/news_prediction_service.cpp, backend/include/arrakis/observability/stage_trace.hpp, backend/migrations/V014-V017, backend/tests/, bench/, experiments/, beam_oracle/.

## Verified evidence to preserve

1. Recovery matrix: bench/experiment_hybrid_fault_matrix.md and experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1 (3 trials), -10-v1 (10 trials), -broker-restart-v5 (1 trial). All 14 matrix process-fault trials exited 137 and passed PostgreSQL, C++ bar/checkpoint, read_committed bar and exact late-payload audits. Includes all three commit boundaries and one active-consumer Kafka restart with duplicate replay. This is NOT thousands of trials or a packet-level network partition test. The 10-trial batch took 265 seconds; 1,000 sequential trials were estimated at about 7.4 hours and were NOT run. Earlier bounded experiments remain separate artifacts, not additional trials silently added to this matrix denominator.
2. Beam: actual Java Beam 2.78.0, JDK21, DirectRunner/PAssert; 1m and hierarchical finalized-1m-to-5m oracle, ties, unequal floating-volume order, finite watermark semantics, late and duplicate fixtures. Production C++ aggregation is independently compared. Beam is an oracle, NOT a Dataflow-compatible production source. Script: beam_oracle/run_differential.sh.
3. Ingestion ACK boundary: docs/operations/evidence/2026-12-04-ingestion-ack-boundary.md. Final passing artifact is bench/results/2026-12-04-ingestion-ack-boundary/arrakis-ack-boundary.sZdeB6A8/. SIGKILL after acknowledged Kafka flush/before spool ACK caused 18 pending IDs to replay with byte-identical protobuf payloads: 36 physical records, 18 unique IDs; downstream target bars/constituents/volume checked. Earlier relative-universe-path and overly aggressive idle-timeout harness failures were corrected and preserved. Do NOT report the older failed CTest as the final result.
4. Full ARM64 container smoke: docs/operations/evidence/2026-12-04-container-image-smoke.md and bench/results/2026-12-04-container-image-smoke/. Backend/frontend images built; synthetic ingestion/hybrid bars, 18 aligned bars/checkpoints, FinBERT, XGBoost, PostgreSQL signal/citation, API and frontend proxy verified. Images: backend e59e8238c5663bca812f9cccab6d04022e37dbb8b8224b483725dfbf237bc044; frontend 607a474683c1c42aa3886033f911c58183ee6ca6b6531d320b0d8f865c8159de. ARM64 only; no x86/production/cloud claim.
5. Tracing: explicit many-parent causal edges, exclusive bounded JSONL, actual CLOCK_MONOTONIC plus Linux boot/time-namespace proof. Reporter tests support verified same-domain cross-process spans and reject unknown/incompatible clocks. The actual container smoke services had DIFFERENT time namespaces, so cross-container durations were excluded. Full end-to-end latency remains UNMEASURED. Frozen synthetic policy clocks are never actual processing-time clocks. Incremental trigger edges do not claim every rolling-history dependency.
6. Capture/replay: shared C++ opaque frame container/reader/pacer and bounded recorder. Trusted TLS loopback CLI passed valid+malformed frame capture while Kafka unavailable. No real provider calls. Original occurrence coordinates, immutable source clocks and absolute replay schedule are preserved.
7. Model v3: backend/artifacts/v2-xlk-next-close/2026-12-03-v3/ (ignored/private, KEEP locally). 1,257 next-close labels independently verified; 36 monthly folds and 752 OOS rows in 2021-2023. Saved boosters/calibration/predictions reloaded and matched exactly. Raw accuracy .505319/AUC .484049/logloss .702136; calibrated accuracy .488032/AUC .485586/logloss .761276. Distinct costed next-open-to-close strategy Sharpe -.503981, total return -.222843. Negative/inconclusive. No promoted calibrated confidence or profitability claim. Publication timestamps unverified; market/news data ends 2023, holdings starts 2019; cached FinBERT features reused, not fully regenerated.
8. Exact FinBERT bootstrap: backend/scripts/bootstrap_finbert_assets.sh, docs/operations/evidence/2026-12-04-finbert-bootstrap.md. Public base revision 5459c7bf307c4948a2c697ba7a4cd94e13fa04b4. Base SHA 4a8d58ba2f8d74c7fca30fdb49fbbe367b64760104b64e8623e896a007229a6e; pooled c7f8304257b2a587d9d9b348410b3809cc9403da909cc0331a63294426e4205a; vocab 07eced375cec144d27c900241f3e339478dec958f92fddbc551f295c992038a3. C++ pooled derivation independently reproduced exact hash. Model card declares CC-BY-NC-SA-4.0; do not assume Apache or grant redistribution rights.
9. Synthetic transport: bench/results/2026-12-03-summary.md. Three scheduled synthetic Kafka runs ~99.3-99.8K/s, p99 ~8.9-24.2ms; not complete pipeline capacity. Aspirational 340K+/42ms remain unsupported. Offline lateness/Bloom plots are simulations, not paced full-path latency.
10. Linux offline-component perf/flamegraph: bench/results/linux-profile-20261203/. Shared Docker VM, 4 CPU/4GiB quota; sample loss and environment recorded. Does not profile/establish the full production path. Initial CLI logical scale sweep is INVALID; native bench/kafka_scale replacement exists but completed valid scale evidence remains open. Before running a large sweep, review jq result predicates/field names and bounded cleanup/assignment/count logic.
11. Pub/Sub: docs/operations/evidence/2026-12-04-pubsub-sdk-build.md plus log/checksums; cloud/pubsub/build-local.sh. google-cloud-cpp3.14.2 + OTel1.24.0 WITH_STL=ON/C++17 build and loopback emulator tests passed. Binary ARM64 Mach-O at /tmp/arrakis-pubsub-sdk-v3.14.2/adapter-build/arrakis-pubsub-producer; temporary paths may disappear. It accepts already serialized records, not canonical live Finnhub ingestion. Linux adapter compatibility, managed Pub/Sub, and Dataflow remain unverified/unimplemented as applicable. Managed publishing disabled; loopback host guard/cost guard tested; no cloud resources/spend.
12. Docs: README.md, INTERVIEW.md, docs/operations/runbook.md, actual Phase3 late-reclassification postmortem, and docs/report/arrakis-streaming-technical-report.{md,pdf}. Final PDF is 10 pages and worker inspected ALL pages after final render. Re-render/reinspect after any content edit. No public CI-green claim; workflows are wired but GitHub runs not observed.

## Remaining work, in priority order after user resumes

1. Reconcile stale status prose in docs/arrakis-v2-scope.md/DECISIONS.md with the newer exact artifacts above. Preserve implementation-vs-evidence distinctions. Review current source and saved test logs before deciding anything needs rerunning.
2. Complete bounded chaos coverage: packet-level network partitions in an owned Docker network (never host networking), reconnect storms, skew/duplicate floods and wider fault positions. The 1,000-trial runner exists, but a long run is NOT authorized merely by this handoff; discuss runtime/resources or use meaningful bounded batches. Keep actual process-trial and property-test counts separate. Never turn 14 into thousands in docs.
3. Finish valid native Docker batching/compression/consumer/partition/skew/backpressure sweeps and production-path profile. User has not chosen optimization/tuning winners. No lock-free/arena/parser rewrite without a measured bottleneck. Coordinate quiet measurement windows; do not stop unrelated user containers.
4. Close real source-to-output trace coverage/compatible-clock measurement gaps. Never sum overlapping percentile summaries, use exchange/host wall clocks without bounds, or compare recorded replay-policy time to real processing time.
5. Real capture/disorder/real-replay experiments remain blocked by the explicit live-off instruction and absent entitlement/permission evidence. Keep recorder ready; do not ask again or connect without a changed user instruction.
6. Numeric SLO and error-budget decisions remain open. Rule generation/fixture tests exist. Runtime internal-bar checks are not primary completeness; a genuine completeness auditor needs durable admission disposition or another explicit expected-input reference.
7. Optional cloud pipeline is incomplete: implement an actual canonical ingestion bridge/Dataflow source only if continuing that optional code scope; managed execution/spend still needs explicit approval. Current DirectRunner TestStream and generic guarded template launcher are not a completed port.
8. Model source-time/licensing/holdings provenance, clean licensed-input reproduction and broader ETF coverage remain limitations. Do not tune the negative result to meet aspirational Sharpe. No need to retrain unchanged v3 just to refresh docs.
9. Formatting/tidy coverage, broader CI execution and final public package/license/history review remain open. Do not rewrite history, publish data/models, create a green badge claim, deploy AWS, or select a license on the user's behalf.

## Resume commands (explicitly invoked, not run by the handoff script)

Start with read-only inventory:

    cd /Users/supernova/Documents/Arrakis
    ./handoff/resume-arrakis.sh --status

Native synthetic production/Protobuf/capture/trace/news tests plus Java21 Beam; no Docker/provider:

    make v2-verify V2_PARALLEL=2

This can build/download public build dependencies. Existing native build dirs include backend/build/v2-verify, v2-newshealth, v2-late, v2-asan-core and v2-tsan-core. Respect macOS vs Linux dependency/ABI differences. Reduced ASan uses PROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT=1 to match installed uninstrumented Protobuf runtime; this keeps ASan/UBSan/assertions enabled. Do not remove it or disable checks to conceal ABI failures.

After the user resumes Docker work and Docker is running, selected isolated integrations:

    make v2-integration V2_PARALLEL=2

Fault runner supports 1..1000 trials, unique NEW artifact directory and seed; optional last argument is broker-restart frequency. Begin with a small bounded run, never overwrite evidence:

    ./bench/experiment_hybrid_fault_matrix.sh experiments/results/NEW_RUN_ID 3 2026120400

Review bench/experiment_hybrid_fault_matrix.md and script before selecting a count. Existing fixture identifiers/scopes and canonical bar IDs can conflict across experiments in one database; isolate independent runs appropriately. Kafka log-end offsets are seek boundaries/diagnostics, NOT transactional record counts. Count read_committed records by ID/payload.

Frozen assets (only if missing; verifies/no-overwrite):

    backend/scripts/bootstrap_finbert_assets.sh

Re-evaluation only if needed, new private run ID, existing licensed local inputs required:

    backend/scripts/run_v2_xlk_evaluation.sh NEW_RUN_ID

SDK and local-only emulator commands are in docs/operations/evidence/2026-12-04-pubsub-sdk-build.md. Do not start cloud or provider services with an indiscriminate docker compose up.

## Environment and saved checkpoint

At handoff, no Arrakis experiment/service/build process was observed. The Docker socket was unavailable; this does not prove there are no stopped containers/images. Do not automatically start Docker or clean any project. Prior workers reported owned test stacks and emulator stopped. Re-inventory before the next Docker run. Multiple unrelated user projects existed earlier and must remain untouched.

Git HEAD at checkpoint: a448223b9352fe058f4abdd5c5fc96d58598cabb on master, with roughly 196 top-level git status entries before handoff files. This includes substantial pre-existing work; never attribute the entire diff to the latest turn or reset to HEAD.

The adjacent checkpoint directory contains a tracked binary diff, git inventory, source/evidence archive, checksums, and exclusions. It is a LOCAL continuation backup, not a sanitized public release or a complete backup of ignored datasets/models/build caches/Docker images. Original files remain in place. Keep ignored private inputs and model artifacts in the workspace; restore assets via the hash-pinned bootstrap if needed. No secrets are intentionally copied into this handoff package.

## Suggested Luna ownership when resuming

- luna_v2_implementation: backend domain/adapters/checkpoint/runtime, central CMake/Makefile and focused tests. Do not collide with experiments on frozen binaries.
- luna_experiments_oracle: experiments/, beam_oracle/, fault harnesses/native Kafka auditors, bench/kafka_scale and Linux perf/scale. Maintain exact artifact and trial denominators.
- luna_operations_delivery: docs/report/README/INTERVIEW/runbook, observability configuration, trace reporter, image/Compose packaging and synthetic product verification, local cloud utility scripts. Coordinate shared source edits explicitly.

For all workers: use GPT Luna as requested; read this handoff first; preserve every existing change; state test evidence and limits honestly; do not stop at an offer when authorized feasible implementation remains. The current user asked to SAVE and HAND OFF, so remain idle until they resume.
