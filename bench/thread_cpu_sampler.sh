#!/usr/bin/env bash
set -euo pipefail

pid=${1:?usage: thread_cpu_sampler.sh PID OUTPUT [INTERVAL_SECONDS]}
output=${2:?usage: thread_cpu_sampler.sh PID OUTPUT [INTERVAL_SECONDS]}
interval=${3:-1}
[[ "$pid" =~ ^[1-9][0-9]*$ && "$interval" =~ ^[0-9]+([.][0-9]+)?$ ]] || exit 2
[[ -d "/proc/$pid/task" ]] || { echo "process $pid is not available in /proc" >&2; exit 2; }
ticks_per_second=$(getconf CLK_TCK)
[[ "$ticks_per_second" =~ ^[1-9][0-9]*$ ]] || { echo "invalid CLK_TCK" >&2; exit 2; }
printf 'elapsed_ms\tpid\ttid\tcomm\tdelta_cpu_ms\tcpu_percent\n' > "$output"

declare -A previous_ticks
previous_sample_ns=$(date +%s%N)
start_ns=$previous_sample_ns
while kill -0 "$pid" 2>/dev/null && [[ -d "/proc/$pid/task" ]]; do
  sample_ns=$(date +%s%N)
  elapsed_ms=$(((sample_ns - start_ns) / 1000000))
  interval_ns=$((sample_ns - previous_sample_ns))
  for task in /proc/"$pid"/task/*; do
    [[ -r "$task/stat" && -r "$task/comm" ]] || continue
    tid=${task##*/}
    stat_line=$(<"$task/stat")
    read -r -a stat_fields <<< "${stat_line##*) }"
    ((${#stat_fields[@]} >= 13)) || continue
    total_ticks=$((stat_fields[11] + stat_fields[12]))
    comm=$(<"$task/comm")
    old_ticks=${previous_ticks[$tid]:-$total_ticks}
    delta_ticks=$((total_ticks - old_ticks))
    delta_cpu_ms=$((delta_ticks * 1000 / ticks_per_second))
    cpu_percent=$(awk -v ticks="$delta_ticks" -v hz="$ticks_per_second" \
      -v elapsed_ns="$interval_ns" 'BEGIN { if (elapsed_ns > 0) printf "%.3f", ticks * 100.0 * 1000000000 / hz / elapsed_ns; else print "0.000" }')
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$elapsed_ms" "$pid" "$tid" "$comm" "$delta_cpu_ms" "$cpu_percent" >> "$output"
    previous_ticks[$tid]=$total_ticks
  done
  previous_sample_ns=$sample_ns
  sleep "$interval"
done
