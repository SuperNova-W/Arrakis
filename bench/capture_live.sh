#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SMOKE=0
DURATION=3600
while (($#)); do
  case "$1" in
    --smoke) SMOKE=1; DURATION=60; shift ;;
    --duration) [[ $# -ge 2 ]] || { echo "--duration requires seconds" >&2; exit 2; }; DURATION="$2"; shift 2 ;;
    -h|--help) echo "Usage: $0 [--smoke] [--duration 1..3600]"; exit 0 ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
done
[[ "$DURATION" =~ ^[0-9]+$ ]] && ((DURATION >= 1 && DURATION <= 3600)) || {
  echo "duration must be 1..3600 seconds" >&2; exit 2;
}
if ((SMOKE == 1 && DURATION > 60)); then
  echo "--smoke is capped at 60 seconds" >&2; exit 2
fi

command -v jq >/dev/null || { echo "jq is required" >&2; exit 2; }
ENV_FILE="$ROOT/backend/.env"
[[ -r "$ENV_FILE" ]] || { echo "backend/.env is required" >&2; exit 2; }
# Read only the key assignment; never source the complete .env file or put the key in argv.
FINNHUB_API_KEY="$(awk -F= '$1 == "FINNHUB_API_KEY" { sub(/^[^=]*=/, ""); gsub(/^\047|\047$|^\042|\042$/, ""); value=$0 } END { print value }' "$ENV_FILE")"
[[ -n "$FINNHUB_API_KEY" ]] || { echo "FINNHUB_API_KEY is empty in backend/.env" >&2; exit 2; }
export FINNHUB_API_KEY

BIN="$ROOT/backend/build/v2-verify/market-ingestion"
UNIVERSE="$ROOT/backend/config/etf_universe.json"
[[ -x "$BIN" && -r "$UNIVERSE" ]] || { echo "Build market-ingestion and provide backend/config/etf_universe.json first" >&2; exit 2; }
SYMBOLS="$(jq -r '[.sector_etfs[].symbol, .context_etfs[].symbol] | unique | .[:50] | join(",")' "$UNIVERSE")"
SYMBOL_COUNT="$(jq -r '[.sector_etfs[].symbol, .context_etfs[].symbol] | unique | .[:50] | length' "$UNIVERSE")"
[[ "$SYMBOL_COUNT" -gt 0 ]] || { echo "configured universe is empty" >&2; exit 2; }

if ((SMOKE == 0)); then
  DOW="$(TZ=America/New_York date +%u)"
  HHMM="$(TZ=America/New_York date +%H%M)"
  if ((DOW > 5)) || [[ "$HHMM" < 0930 || "$HHMM" > 1600 ]]; then
    echo "refusing live capture outside 09:30–16:00 America/New_York on weekdays (use --smoke only for a bounded connectivity check)" >&2
    exit 2
  fi
  CURRENT_HOUR=$((10#$HHMM / 100))
  CURRENT_MINUTE=$((10#$HHMM % 100))
  CLOSE_REMAINING=$(( (16 - CURRENT_HOUR) * 3600 - CURRENT_MINUTE * 60 ))
  ((DURATION <= CLOSE_REMAINING)) || { echo "duration would extend past the 16:00 ET close" >&2; exit 2; }
fi

RUN_DATE="$(TZ=America/New_York date +%F)"
PARENT="$ROOT/data/captures/$RUN_DATE"
mkdir -p "$PARENT"
OUT="$(mktemp -d "$PARENT/session.XXXXXX")"
chmod 700 "$OUT"
START_ISO="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
START_EPOCH="$(date +%s)"
COMMIT="$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo unknown)"
RECORDER_VERSION="capture-format-v1 / Arrakis market-ingestion"
ATTEMPTS='[]'
ATTEMPT=0
RETRIES=0
TOTAL_RECORDS=0
TOTAL_BYTES=0
MAX_TOTAL_BYTES=268435456
MAX_SEGMENT_BYTES=67108864
BACKOFFS=(5 10 20)

while :; do
  NOW="$(date +%s)"
  ELAPSED=$((NOW - START_EPOCH))
  REMAINING=$((DURATION - ELAPSED))
  ((REMAINING > 0)) || break
  BYTES_REMAINING=$((MAX_TOTAL_BYTES - TOTAL_BYTES))
  ((BYTES_REMAINING >= 1024)) || break
  SEGMENT_LIMIT=$((BYTES_REMAINING < MAX_SEGMENT_BYTES ? BYTES_REMAINING : MAX_SEGMENT_BYTES))
  SEGMENT="$(printf '%s/segment-%02d.arrcap' "$OUT" "$ATTEMPT")"
  LOG="$(mktemp "$OUT/attempt.XXXXXX")"
  set +e
  (cd "$ROOT/backend" && "$BIN" --symbols "$SYMBOLS" --capture "$SEGMENT" --capture-max-records 5000000 \
    --capture-max-bytes "$SEGMENT_LIMIT" --capture-max-seconds "$REMAINING" \
    --capture-idle-seconds "$((REMAINING < 120 ? REMAINING : 120))") >"$LOG" 2>&1
  RC=$?
  set -e
  SAFE_LOG="$(sed -E 's/(token=)[^&[:space:]"}]*/\1[REDACTED]/g' "$LOG")"
  printf '%s\n' "$SAFE_LOG"
  RECORDS="$(printf '%s\n' "$SAFE_LOG" | sed -nE 's/.*records=([0-9]+).*/\1/p' | tail -n 1)"
  STOP_REASON="$(printf '%s\n' "$SAFE_LOG" | sed -nE 's/.*stop_reason=([^ ]+).*/\1/p' | tail -n 1)"
  [[ "$RECORDS" =~ ^[0-9]+$ ]] || RECORDS=0
  HASH=""
  CAPTURE_BYTES=0
  if [[ -f "$SEGMENT" ]]; then
    HASH="$(shasum -a 256 "$SEGMENT" | awk '{print $1}')"
    CAPTURE_BYTES="$(wc -c < "$SEGMENT" | tr -d '[:space:]')"
  fi
  ATTEMPTS="$(jq -cn --argjson old "$ATTEMPTS" --arg file "$(basename "$SEGMENT")" \
    --argjson frames "$RECORDS" --argjson bytes "$CAPTURE_BYTES" --arg sha256 "$HASH" --argjson exit_code "$RC" \
    '$old + [{file:$file,frame_count:$frames,bytes:$bytes,sha256:$sha256,exit_code:$exit_code}]')"
  TOTAL_RECORDS=$((TOTAL_RECORDS + RECORDS))
  TOTAL_BYTES=$((TOTAL_BYTES + CAPTURE_BYTES))
  rm -f "$LOG"
  ATTEMPT=$((ATTEMPT + 1))
  if ((RC == 0 && RECORDS > 0)) && [[ "$STOP_REASON" == duration_limit || "$STOP_REASON" == record_limit ]]; then break; fi
  if ((SMOKE == 1)); then break; fi
  if ((ATTEMPT > 3)); then break; fi
  BACKOFF="${BACKOFFS[$RETRIES]}"
  RETRIES=$((RETRIES + 1))
  NOW="$(date +%s)"
  ((NOW - START_EPOCH + BACKOFF < DURATION)) || break
  echo "capture connection ended without recorded frames; retrying once after ${BACKOFF}s backoff (attempt ${ATTEMPT}/4)"
  sleep "$BACKOFF"
done

STOP_ISO="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
STOP_EPOCH="$(date +%s)"
SYMBOLS_JSON="$(jq -cn --arg s "$SYMBOLS" '$s | split(",")')"
jq -n --arg started_at "$START_ISO" --arg stopped_at "$STOP_ISO" \
  --arg recorder_version "$RECORDER_VERSION" --arg commit "$COMMIT" \
  --arg mode "$([[ $SMOKE == 1 ]] && echo smoke || echo market-hours)" \
  --argjson duration_limit_seconds "$DURATION" --argjson elapsed_seconds "$((STOP_EPOCH - START_EPOCH))" \
  --argjson symbols "$SYMBOLS_JSON" --argjson attempts "$ATTEMPTS" --argjson total_frames "$TOTAL_RECORDS" \
  --argjson total_bytes "$TOTAL_BYTES" --argjson byte_limit "$MAX_TOTAL_BYTES" \
  '{schema_version:1,mode:$mode,started_at_utc:$started_at,stopped_at_utc:$stopped_at,
    duration_limit_seconds:$duration_limit_seconds,elapsed_seconds:$elapsed_seconds,
    recorder_version:$recorder_version,git_commit:$commit,symbols:$symbols,
    symbol_count:($symbols|length),frames_received:$total_frames,bytes_written:$total_bytes,
    total_byte_limit:$byte_limit,attempts:$attempts,
    timestamps:{wall_clock:"Unix nanoseconds UTC",monotonic:"std::steady_clock nanoseconds; host-local clock domain"},
    data_handling:"private local research; do not redistribute"}' > "$OUT/manifest.json"
chmod 600 "$OUT"/* 2>/dev/null || true
echo "manifest=$OUT/manifest.json frames=$TOTAL_RECORDS"
