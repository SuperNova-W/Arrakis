# Kafka stream delivery and recovery

Historical v1 path description (last checked 2026-11-08). Current opt-in hybrid behavior and 2026-12-04 evidence are summarized below and in `../../handoff/ARRAKIS_V2_HANDOFF.md`. Neither path supports a global exactly-once claim.

## Event flow and ordering

`market-ingestion` publishes serialized trade events to `market.raw.trades`, keyed by symbol.
The topic is created with six partitions in the local Compose stack, so a symbol stays ordered
within its assigned partition. Kafka producer configuration uses `acks=all`, idempotent producer
mode, retries, and Zstandard compression. Producer idempotence covers retries from one producer
session; it does not deduplicate a producer restarted after a successful write whose acknowledgement
was lost. The local producer queue is bounded at 50,000 messages and 262,144 KiB. On `QUEUE_FULL`,
`publish` polls delivery callbacks and retries the same record for up to 30 seconds by default; after
that it throws instead of silently dropping the record. Queue size can be tuned with
`ARRAKIS_KAFKA_PRODUCER_MAX_MESSAGES` and `ARRAKIS_KAFKA_PRODUCER_MAX_KBYTES`, while the finite
queue-full wait accepts 1–300,000 ms through `ARRAKIS_KAFKA_PRODUCER_QUEUE_FULL_TIMEOUT_MS`.
Services with Kafka input offsets leave that work uncommitted for replay. Finnhub's live WebSocket
does not provide an equivalent durable source
offset, so a process failure at ingestion still depends on provider reconnection and any later
historical backfill. Metrics expose producer queue-full retries for ingestion, feature publication,
bar publication, and dead-letter publication so short queue pressure is visible before the retry
deadline is exhausted. A synchronous enqueue error or asynchronous delivery failure stops the
ingestion run so the WebSocket reconnect loop can re-establish the source connection instead of
continuing past a trade that Kafka did not acknowledge. Finnhub still has no durable source offset;
provider reconnection and historical backfill remain necessary to repair an outage gap.

`bar-aggregator` consumes with its own consumer group and manual offset commits. It holds offsets
for trades that contribute to an unfinished one-minute bar. At the symbol-specific event-time
watermark it persists completed one-minute and derived five-minute bars, constituent raw trade IDs,
and serialized output records in one PostgreSQL transaction. A durable outbox publishes them to
`market.bars.1m` and `market.bars.5m`; the service marks outbox rows published after Kafka flush,
then releases source offsets. Offset commits are synchronous; the consumer checks both the overall
broker result and the partition result before advancing its in-memory commit frontier. If a partition
is no longer assigned or the group generation changes, the commit is deferred and that frontier stays
unadvanced for a retry or replay. PostgreSQL uniqueness makes replayed bar inserts harmless. Database retries are bounded;
after four failed attempts the service stops with the contributing source offsets uncommitted.
The aggregator loads its allowed-symbol set from the same `config/etf_universe.json` used by
ingestion and dead-letters other symbols before advancing their source offsets. Its exact trade-ID
cache is per symbol and event-time bounded. The default maximum is 1,000,000 cached IDs; when it is
full, the service stops before adding the new ID or committing past that input. At startup it restores
the most recent persisted IDs within each symbol's configured 15-minute event-time horizon. The
database query is capped at the same configured capacity and startup fails closed if recovery would
exceed it. Unfinalized bars are rebuilt from Kafka replay because their source offsets are not yet
committed. Unit regressions verify cache restoration, cross-symbol pruning, late-trade cache use, and
fail-closed capacity behavior.

`feature-engine` consumes five-minute bars with a separate group. It holds source offsets while
timestamp-alignment buckets are pending. Complete buckets produce feature events; expired buckets
produce an error event. The output is flushed before source bars are marked processed in PostgreSQL
and the held offsets are released. On startup it restores a bounded five-minute history from
PostgreSQL and loads processed IDs from the 30-day event-time retention window, up to the configured
200,000-ID capacity. The database prunes older markers hourly and has an event-time index for that
cleanup. A separate in-flight ID cache is capped at 100,000 IDs and retains entries for the
120-minute deduplication window; pruning follows the highest observed event time so reordering does
not pin old entries. Unknown symbols and conflicting bars for a symbol/time are rejected before
they can add unbounded alignment records. If either ID cache reaches its bound, the process stops
before publishing or committing the affected work so Kafka can replay it after the bound or input
condition is corrected. A crash between output flush and the PostgreSQL marker transaction can
republish the same deterministic feature event on replay; downstream consumers must tolerate
duplicates.

Malformed trades, trades later than the finalized watermark, and malformed or invalid feature bars
are sent to `dead-letter.events` or `market.feature.errors` with the original bytes and Kafka source
coordinates. Parseable feature-bar errors also include the source bar ID, symbol, and event time; for
malformed Protobuf bytes, the error envelope still preserves the raw payload and Kafka coordinates.
A malformed input is committed only after its error event has been flushed. The local
market API consumer also disables automatic commits and retries broker reconnection with bounded
exponential backoff. It holds the current five-minute bars behind the commit frontier, so active
aggregation buffers are reconstructed from retained raw-topic replay after a restart. Completed
live bars remain in the API's in-memory store and are not durably restored there; the separate
bar-aggregator persists its market bars to PostgreSQL.

The production event schemas are Protocol Buffers package `market.events.v1`. Compatibility
fixtures in `tests/proto_compatibility_test.cpp` check that old and current readers exchange the
trade event, daily news features, and research signal messages while ignoring additive fields.
These are wire-level fixtures; there is no Schema Registry policy or exhaustive compatibility
checker for every possible schema change.

## Delivery guarantee and limits

The implemented boundary is **at least once**. Bar rows, recent raw trade IDs, and serialized
outputs enter PostgreSQL atomically. Pending outbox rows are replayed before the aggregator consumes
raw input after restart. A crash after Kafka flush but before the outbox row is marked published can
still duplicate an output record; downstream consumers must remain idempotent. Kafka source offsets
are committed synchronously only after their durability boundary succeeds, but source offsets are
not atomically committed with PostgreSQL or Kafka, and this system is not exactly once.

The local broker is a single node with replication factor one. The canonical `market.raw.trades`
topic is configured for 72-hour retention and the integration test reads that topic setting back
from Kafka before replaying the retained fixture. The replay fixture spans 90 event-time minutes;
it does not wait 72 hours to prove record survival at the retention boundary. This configuration
and replay check do not demonstrate broker redundancy or production durability. Consumers use a
10-second group session timeout with a 3-second heartbeat. librdkafka owns group assignment.
`auto.offset.reset=error` prevents a committed offset removed by topic retention from silently
resetting to the earliest remaining record. When a new group has no committed offset, the wrapper
queries the group coordinator and seeks that assigned partition to the beginning explicitly. If a
committed offset lies below the broker's low watermark or beyond its high watermark, the consumer
stops with the retained range in its fatal diagnostic; an operator must restore missing input or
choose a deliberate recovery point. The commit/rebalance integration prepares a stale committed
offset with Kafka's delete-records API and asserts fail-closed behavior, in addition to exercising
earliest initialization for a new group. It now also configures an isolated topic for 5-second
retention with 1-second segment rolling and retention checks, then verifies that Kafka's time-based
segment deletion advances the log start beyond an existing committed offset. The fixture and its
Compose override validate, but neither retention case has run against the current Docker image-store
failure. A producer recovery probe also caps the queue at one message, stops the isolated broker,
requires an observed queue-full retry on the next publish, restarts Kafka, and checks both records
arrive once in order. Its broker-backed run is blocked by the same image-store failure. Actual
72-hour record survival remains unverified. librdkafka transient transport, resolver,
all-brokers-down, and rebalance-in-progress errors do not terminate the process and are
counted in `kafka_consumer_transient_errors_total`. The aggregator and feature-engine
export an estimated consumer lag every five seconds using committed offsets and librdkafka's cached
high watermarks. The metrics include sampled and assigned partition counts; partitions without
both offsets are excluded, so this estimate can be partial. It is unavailable until a usable
assignment and offsets exist. This is not a broker-side consumer-group lag query. Rebalance fencing
is exercised by the market replay fixture: it verifies the wrapper defers commits for revoked
partitions and acknowledges commits for currently owned partitions. The aggregator and feature
engine expose `kafka_offset_commit_deferrals_total` alongside Prometheus processing-duration
histograms with finite buckets from 1ms through 10 minutes; these measure per-record handler time
after poll, not end-to-end source-to-output latency. Market-bar Protobuf events now carry additive
minimum and maximum raw trade reception timestamps, and FeatureEvent propagates those bounds across
its aligned input bars.
The feature engine records `feature_source_first_receive_to_checkpoint_seconds` and
`feature_source_last_receive_to_checkpoint_seconds` after the feature Kafka flush and PostgreSQL
processed-bar marker commit. If warmup prevents a FeatureEvent from being generated, the histogram
still covers the input bar's durable feature-engine processing checkpoint, without a feature-output
flush. This boundary includes bar maturation, alignment, feature calculation, any output flush, and
the database marker, but excludes model inference, API delivery, and source offset commit. Samples
without a receive timestamp, with a future timestamp, or older than one hour are
excluded and counted by `feature_source_latency_unavailable_total` or
`feature_source_latency_out_of_window_total`. These stage-specific histograms support a future full
path benchmark; they do not establish the resume's end-to-end latency claim. Prometheus rules now
warn on any observed producer queue-full retry in a five-minute window. PostgreSQL and Kafka are
separate durability domains; the bar aggregator uses a PostgreSQL transactional outbox followed by
at-least-once Kafka delivery.

The news prediction service separately exports
`news_prediction_daily_feature_to_signal_checkpoint_seconds`, measured from the daily-feature
event's `produced_time_unix_ms` through XGBoost inference, point-in-time citation/theme work,
PostgreSQL signal persistence, and Kafka signal flush. Because the input timestamp is set after
FinBERT and market/news feature assembly, this metric excludes those earlier stages, as well as
market ingestion, API/UI delivery, and input-offset commit. Missing, future, and over-one-hour-old
timestamps are excluded and counted. This closes an inference-to-durable-signal measurement gap,
but does not make the complete streaming system benchmark end to end.

## Current hybrid checkpoint evidence (2026-12-04)

The opt-in `ARRAKIS_BAR_AGGREGATION_MODE=hybrid` path uses explicit stream incarnation/initial offset, PostgreSQL checkpointed occurrence IDs and semantic digests, active trade/bar state, output intent, and Kafka transactions for the Kafka read-process-write boundary. PostgreSQL and Kafka remain separate transactions. The saved matrix has 14 process-fault trials across three artifact groups; each passed the recorded PostgreSQL, C++ bar/checkpoint, read-committed bar and exact late-payload audits. One trial includes an active-consumer broker restart with duplicate replay. This is not a packet-level network-partition test, a thousands-trial result, or a global exactly-once guarantee. See `../../experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1/`, `../../experiments/results/2026-12-04-hybrid-fault-matrix-10-v1/`, `../../experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/`, and `../../handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence item 1).

The hybrid Bloom filter is a bounded RAM hint only; every delivery still reaches exact PostgreSQL ID/digest verification. Filter-only suppression is diagnostic. No valid-event loss budget or production sizing is selected. D003–D006 record the selected direction and remaining decision gates in `../../DECISIONS.md`; see also `../../docs/operations/decision-gates.md`.

## Historical v1 verification record

`tests/market_stream_replay_integration.sh` starts an isolated local Kafka/PostgreSQL stack, feeds
valid trade fixtures for the configured ETF universe, verifies the persisted five-minute bars and
feature processed markers, restarts the feature engine, republishes exact bars, and checks duplicate
accounting. It then stops PostgreSQL during a second bar window, verifies that the aggregator exits
after bounded retries with source offsets replayable, restarts PostgreSQL and both stateful services,
and verifies that bars and feature markers recover. It also submits a malformed event and verifies
dead-letter source metadata. The script is registered as `arrakis_market_stream_replay_integration`
in CTest and skips when Docker is unavailable. The 2026-11-07 local run passed after adding
assertions that the lag estimate becomes available and each service exports a nonempty per-record
handler histogram. The timer excludes Kafka poll wait and does not measure end-to-end latency.

The fixture also sends an out-of-order trade at +58 seconds after a +61-second event, while the
minute bar is still within the configured 5-second lateness allowance; it verifies that the trade
contributes to XLK's persisted OHLCV and trade count. A second +58-second trade after the +310-second
watermark is dead-lettered for every configured symbol, with the original trade and source
coordinates verified. It stops the single-node broker for four seconds while the aggregator and
feature engine remain running. Both services expose a nonzero
`kafka_consumer_transient_errors_total` counter during the outage, remain alive, reconnect in place,
and process 18 additional bars and feature checkpoints after the broker returns. This verifies
in-place reconnect for the tested outage/recovery sequence. The fixture also joins a temporary
second consumer to the aggregator group while the original has unfinished bar offsets held. The
probe consumes some new input from its assigned partitions without committing it, then leaves; the
original aggregator remains alive and the integration verifies all 18 bars and feature checkpoints
for the window. This checks replay after a group member leaves while the aggregator has pending
work. Two build-gated test failpoints then terminate the aggregator after persisting the target
five-minute bars but before publishing them, and after flushing target-bar publication but before
releasing source offsets. The first case verifies that rows and pending output exist in PostgreSQL
while no target feature checkpoint exists, then verifies that startup outbox replay publishes all
18 bars and feature checkpoints. The second verifies restart from uncommitted offsets, restoration
of durable trade IDs, exactly 18 idempotently persisted bars, all 18 feature checkpoints, and no
duplicate-bar accounting increase. These failpoints are compiled
only with `BUILD_TESTING=ON`; the Dockerfile's release builder sets it off. The fixture now also
injects a real PostgreSQL statement error after the first bar insert inside `persist_bars`' transaction.
While the transaction is held open, a separate connection must observe zero rows for the target
one-minute window. After the division-by-zero error, the adapter rolls back; the aggregator's bounded
retry succeeds, the retry metric increases, and the fixture verifies exactly 90 one-minute bars, 18
five-minute bars, and 18 feature checkpoints. A second failpoint terminates the aggregator after its
first bar insert but before transaction commit. The PostgreSQL connection closes with the process;
the fixture verifies zero persisted bars and no feature markers, then restarts the aggregator and
verifies all 90 one-minute bars, 18 five-minute bars, and 18 feature checkpoints after raw-topic
replay. It then pauses the aggregator after PostgreSQL commit but before Kafka publication, stops the
broker, and releases the service. The actual producer flush times out and the aggregator exits
nonzero with the source offsets uncommitted. After Kafka restarts, a fresh aggregator replays the raw
input, persists the same 18 bars, and the feature engine records all 18 checkpoints. A separate case
stops PostgreSQL after the aggregator's first bar insert while the transaction remains open. The
fixture releases the client only after the server is down, requires the bounded database retries to
fail-stop the aggregator, then restarts PostgreSQL and checks that the transaction left no rows before
replaying the raw inputs to all 90 one-minute bars, 18 five-minute bars, and 18 feature checkpoints.
The PostgreSQL adapter sends queries through nonblocking libpq and polls with a 10-second operation
deadline. A timeout or lost connection resets the socket; the configured 5-second connect timeout
bounds that recovery attempt, and closing the old connection rolls back any open transaction. Database
sockets also use TCP keepalive with a 5-second idle, 1-second interval, and three probes.

A network-interruption case detaches PostgreSQL's Compose network endpoint while the server remains
healthy inside its container. The open database operation times out, the aggregator fails after its
bounded retries, and a restarted aggregator replays all 90 one-minute bars, 18 five-minute bars, and
18 feature checkpoints. The fixture compares normalized rows for both bar tables against a clean
ingestion snapshot, including OHLCV, counts, source, and trade-time offsets. The baseline includes
the preceding interval's carry trade so both snapshots exercise the same event-time context. The
The focused replay CTest passed on 2026-11-07 in 223.06 seconds. It covers a configured-universe
allowlist failure, a forced one-entry dedup-cache limit, fail-stop without a persisted partial bar,
and recovery from the same Kafka group after raising the configured cap. It verifies a crash after
bar/outbox persistence leaves pending records, restart drains those records, persisted trade IDs
restore on startup, and publication-before-offset-commit replay does not emit duplicate bars. A
90-event-time-minute cold replay rebuilds the complete bar set and keeps the pruned trade-ID table
below 1,000 rows. It also covers a database
statement failure with transaction rollback/retry, process death inside an open transaction, database server
stop and network-endpoint interruption during an open transaction, broker outage during output
publication, and clean-ingestion parity after replay. A fresh consumer group also rebuilt all bars
from the beginning of the retained raw-topic fixture, spanning 90 event-time minutes and exceeding
the 15-minute deduplication horizon. The test compared all 1,548 persisted bar rows and waited for
the aggregator to decode every valid raw trade. It does not simulate 72 hours of broker residence or
production-sized history. Broader host/firewall packet-loss modes, other durability boundaries, and
physical long-retention replay remain unverified. The tests demonstrate single-node broker and local
PostgreSQL restart behavior, not redundant-broker durability. Those cases remain required before the
stream reliability milestone can be considered complete.

After the processed-ID retention change, the replay fixture was extended to seed a 31-day-old marker
and exercise both feature cache bounds followed by restart replay. The C++ target and all 17 local
non-container CTest entries passed, and the fixture passed shell syntax and Compose configuration
validation. Its latest container run did not reach the assertions: Docker Desktop failed to read a
Kafka image blob from its local containerd content store with an input/output error. The new replay
assertions and Prometheus rule changes therefore still need a healthy Docker/Prometheus validation
run.

The replay fixture now also injects a crash after a dead-letter record has been acknowledged by
Kafka but before its raw-topic offset is committed. On restart, the same malformed source event must
be delivered again, producing a second dead-letter with the same deterministic event ID and source
coordinates. This explicitly exercises the expected at-least-once failure boundary for dead-letter
publication. The test has not yet run against Kafka because of the Docker content-store failure.
