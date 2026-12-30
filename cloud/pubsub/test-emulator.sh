#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: PUBSUB_EMULATOR_HOST=127.0.0.1:8085 $0 /path/to/arrakis-pubsub-producer" >&2
  exit 2
fi
producer="$1"
host="${PUBSUB_EMULATOR_HOST:-}"
[[ -x "$producer" ]] || { echo "Producer binary is missing or not executable." >&2; exit 2; }
[[ "$host" =~ ^(127\.0\.0\.1|localhost):([0-9]{1,5})$ ]] || {
  echo "This test only accepts a loopback Pub/Sub emulator; it never targets Cloud Pub/Sub." >&2
  exit 2
}
port="${BASH_REMATCH[2]}"
(( 10#$port >= 1 && 10#$port <= 65535 )) || { echo "Invalid emulator port." >&2; exit 2; }

base="http://127.0.0.1:$port"
project="arrakis-test-project"
topic="adapter-test-$$"
subscription="adapter-test-ordered-$$"
tmp="$(mktemp -d)"
cleanup() {
  curl -fsS -X DELETE "$base/v1/projects/$project/subscriptions/$subscription" >/dev/null 2>&1 || true
  curl -fsS -X DELETE "$base/v1/projects/$project/topics/$topic" >/dev/null 2>&1 || true
  rm -rf "$tmp"
}
trap cleanup EXIT

if env -u PUBSUB_EMULATOR_HOST "$producer" "$project" "$topic" us-west1 1 5 \
    </dev/null >"$tmp/no-emulator.log" 2>&1; then
  echo "Producer accepted a managed publish configuration without emulator opt-in." >&2; exit 1
fi
rg -q 'managed publishing is disabled' "$tmp/no-emulator.log"
if PUBSUB_EMULATOR_HOST='127.0.0.1:8085@external.example' \
    "$producer" "$project" "$topic" us-west1 1 5 </dev/null >"$tmp/invalid-emulator.log" 2>&1; then
  echo "Producer accepted a non-loopback emulator address." >&2; exit 1
fi
rg -q 'managed publishing is disabled' "$tmp/invalid-emulator.log"

curl -fsS "$base/" >/dev/null
curl -fsS -X PUT "$base/v1/projects/$project/topics/$topic" \
  -H 'Content-Type: application/json' \
  -d "{\"name\":\"projects/$project/topics/$topic\"}" >/dev/null
curl -fsS -X PUT "$base/v1/projects/$project/subscriptions/$subscription" \
  -H 'Content-Type: application/json' \
  -d "{\"name\":\"projects/$project/subscriptions/$subscription\",\"topic\":\"projects/$project/topics/$topic\",\"enableMessageOrdering\":true}" >/dev/null

# Binary frame bodies include a zero byte and 0xff payload byte in the first message.
printf '\000\000\000\020id-1\000XLK\000\012\003foo\000\377\000\000\000\020id-2\000XLK\000second\012\000\000\000\016id-3\000XLF\000third' \
  > "$tmp/frames.bin"
PUBSUB_EMULATOR_HOST="$host" "$producer" "$project" "$topic" us-west1 3 20 \
  < "$tmp/frames.bin" > "$tmp/publish.log"
curl -fsS -X POST "$base/v1/projects/$project/subscriptions/$subscription:pull" \
  -H 'Content-Type: application/json' -d '{"maxMessages":3}' > "$tmp/pull.json"
jq -e '(.receivedMessages|length)==3 and
  ([.receivedMessages[]|select(.message.orderingKey=="XLK")|.message.attributes.arrakis_event_id] == ["id-1","id-2"]) and
  ([.receivedMessages[]|select(.message.orderingKey=="XLF")|.message.attributes.arrakis_event_id] == ["id-3"]) and
  ([.receivedMessages[]|select(.message.attributes.arrakis_event_id=="id-1")|.message.data] == ["CgNmb28A/w=="])' \
  "$tmp/pull.json" >/dev/null

mkfifo "$tmp/idle.fifo"
(sleep 2 > "$tmp/idle.fifo") &
idle_writer=$!
PUBSUB_EMULATOR_HOST="$host" "$producer" "$project" "$topic" us-west1 100 1 \
  < "$tmp/idle.fifo" > "$tmp/idle.log"
wait "$idle_writer"
rg -q 'published_messages=0 .*stopped_by_duration=true' "$tmp/idle.log"

if PUBSUB_EMULATOR_HOST="$host" "$producer" "$project" "$topic" us-west1 2junk 1 </dev/null >/dev/null 2>&1; then
  echo "Producer accepted a numeric argument with trailing junk." >&2; exit 1
fi
if PUBSUB_EMULATOR_HOST="$host" "$producer" "$project" "$topic" us-west1 -1 1 </dev/null >/dev/null 2>&1; then
  echo "Producer accepted a negative numeric argument." >&2; exit 1
fi
printf '\000\020\000\001' > "$tmp/oversized.bin"
if PUBSUB_EMULATOR_HOST="$host" "$producer" "$project" "$topic" us-west1 1 5 \
    < "$tmp/oversized.bin" >/dev/null 2>&1; then
  echo "Producer accepted an oversized input frame." >&2; exit 1
fi
printf '\000\000\000\005xy' > "$tmp/truncated.bin"
if PUBSUB_EMULATOR_HOST="$host" "$producer" "$project" "$topic" us-west1 1 5 \
    < "$tmp/truncated.bin" >/dev/null 2>&1; then
  echo "Producer accepted a truncated input frame." >&2; exit 1
fi

echo "Pub/Sub emulator test passed: ordered per-symbol delivery, exact frame payload, and idle-duration cap."
