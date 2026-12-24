# Apache Beam DirectRunner oracle

This is an actual Apache Beam Java SDK pipeline, pinned to 2.78.0, run on DirectRunner. It is a
reference for the production C++ BarAggregator and does not replace it. The SDK version and
DirectRunner dependency follow Apache Beam's official downloads page:
https://beam.apache.org/get-started/downloads/

Use JDK 21 and Maven. On the recorded environment JDK 26's in-process javac failed with a
compiler-internal NullPointerException; Maven with JDK 21 successfully built and ran the oracle.

    JAVA_HOME=/path/to/jdk-21 mvn -f beam_oracle/pom.xml -DskipTests package
    JAVA_HOME=/path/to/jdk-21 beam_oracle/run_differential.sh

The script requires the standalone C++ experiment binary from experiments/CMakeLists.txt, jq,
CMake, and Maven. It checks C++ output against hand-calculated fixtures, exercises equal-time OHLC
ties, TTL boundaries and feed-idleness resume behavior, then runs Beam PAssert against the C++
canonical bar rows. The Beam fixtures are synthetic and deterministic. They do not represent
captured-market or injected process-fault results.

Invoke Beam with:

    mvn -f beam_oracle/pom.xml -q compile exec:java -Dexec.args="--input INPUT.jsonl --expected CANONICAL_BARS.jsonl --symbol XLK --watermark-mode heuristic --watermark-lag-ms 5000 --max-bytes 268435456 --max-messages 5000000"

The input is bounded JSONL in original receive order. Trade rows have event_id as a diagnostic
candidate, plus a distinct occurrence_id. Identical payload deliveries with the same occurrence
are skipped; a conflicting occurrence delivery fails. Different occurrences with the same
event_id are retained as separate market events. Progress rows have a symbol and watermark_ms.
Input size and row limits are enforced before constructing the TestStream.

Each invocation isolates one symbol. Beam TestStream has one global watermark, while the C++
aggregator tracks one watermark per symbol. A multi-symbol run therefore consists of independent
one-symbol invocations; do not merge their TestStreams. This matches symbol-local window contents
and progress, while omitting cross-symbol scheduling interactions.

Heuristic mode is a deterministic fixed event-time lag reference: it advances the TestStream after
each trade to the symbol maximum event time seen minus a configured lag. It does not implement
the experiment's opt-in per-symbol receive-gap feed-idleness candidate and is not a selected
production policy. Explicit mode consumes watermark rows exactly where they occur in the input
sequence. Both use Beam FixedWindows of one minute, GroupByKey, the default event-time trigger,
and allowed lateness zero. C++ finalizes when window end <= watermark; Beam's corresponding
window maximum timestamp is end-1ms, so the same boundary is represented.

Feed-idleness mode is a bounded test adapter for fault traces. It consumes all symbols in original order, removes duplicate occurrences before policy observation, rebases per-symbol receive-clock anchors when `source_clock_domain` changes, and uses the saved 500 ms idle timeout and 5 s allowed lateness. It advances the single-symbol TestStream to the XLK candidate watermark, while retaining QQQ events only as clock/progress drivers. The calculated late occurrence set is compared with the saved `read-committed-late.jsonl`; bars are PAssert-compared against recovered read-committed rows after selecting the existing core bar fields. Numeric JSON values use the oracle's 9-decimal, HALF_EVEN normalization. This tests failure-free aggregation semantics against outputs recovered after C++ faults; Beam does not itself inject process kills, broker restarts, or network partitions.

The DirectRunner TestStream API needs an infinity sentinel to terminate the test pipeline. The
oracle caps output to windows eligible at the last finite input watermark; an explicit terminal
progress row is the only input that permits all remaining windows. Thus the sentinel completes
the test source without asserting that still-open C++ windows were finalized.

The aggregate sorts a window's trades by event time, receive monotonic time, then original input
ordinal. That reproduces the C++ aggregator's strict earlier/later comparisons: the first arrival
among equal earliest or latest event timestamps wins open/close. Volume is summed separately in
original receive order to match C++ floating-point accumulation; `volume_rounding.jsonl` exercises
unequal-scale values that differ if summed after event-time sorting. Equal-time receive ties are
resolved by input ordinal. Article IDs and model predictions are outside this oracle.

The DirectRunner pipeline cannot act as a Dataflow source for a cloud run. No cloud resources,
credentials, provider data, or spend are used by this project.

The frozen run command, JDK/Maven/Beam versions, source hashes, canonical outputs and logs are recorded in `experiments/results/2026-12-03-synthetic-beam-diff-final/manifest.txt` and sibling artifacts.
