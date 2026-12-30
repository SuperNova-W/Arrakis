#!/usr/bin/env bash
set -euo pipefail
out=/out
mkdir -p "$out"
build=/opt/arrakis-build
gen="$build/arrakis-generate-synthetic"
runner="$build/arrakis-streaming-experiments"
input=/tmp/perf-workload.jsonl
"$gen" "$input" 100000 16 100 20261203 900000 50 >"$out/generator.json"
sha256sum "$input" >"$out/input.sha256"
{
  echo "execution_mode=container_linux_profile"
  echo "container_kernel=$(uname -srvm)"
  echo "container_arch=$(uname -m)"
  echo "docker_vm_visible_cpu_count=$(nproc)"
  echo "cgroup_cpu_quota=$(cat /sys/fs/cgroup/cpu.max 2>/dev/null || echo unavailable)"
  echo "docker_vm_visible_mem_total_kb=$(awk '/MemTotal/ {print $2}' /proc/meminfo)"
  echo "cgroup_memory_max_bytes=$(cat /sys/fs/cgroup/memory.max 2>/dev/null || echo unavailable)"
  echo "perf_event_paranoid=$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null || echo unavailable)"
  cmake --version | head -1
  c++ --version | head -1
  openssl version
  /usr/lib/linux-tools/6.8.0-151-generic/perf --version
  git -C /opt/FlameGraph rev-parse HEAD
} >"$out/environment.txt"
perf=/usr/lib/linux-tools/6.8.0-151-generic/perf
set +e
"$perf" stat -x, -o "$out/perf-stat.csv" -e cpu-clock,task-clock,context-switches \
  "$runner" --input "$input" --source synthetic --replay-factor 1 --output /tmp/perf-result.jsonl \
  --mode oracle --dedup-ttl-ms 900000 --bloom-bits-per-event 12 --bloom-fpr-queries 10000 \
  2>"$out/perf-stat.stderr"
stat_rc=$?
"$perf" record -o "$out/perf.data" -g --call-graph dwarf -e cpu-clock -- \
  "$runner" --input "$input" --source synthetic --replay-factor 1 --output /tmp/perf-profile-result.jsonl \
  --mode oracle --dedup-ttl-ms 900000 --bloom-bits-per-event 12 --bloom-fpr-queries 10000 \
  2>"$out/perf-record.stderr"
record_rc=$?
set -e
echo "perf_stat_exit=$stat_rc" >"$out/perf-status.txt"
echo "perf_record_exit=$record_rc" >>"$out/perf-status.txt"
if [[ "$record_rc" -eq 0 ]]; then
  "$perf" report --stdio --percent-limit 1 -i "$out/perf.data" >"$out/perf-report.txt" 2>"$out/perf-report.stderr"
  "$perf" script -i "$out/perf.data" >"$out/perf.script"
  /opt/FlameGraph/stackcollapse-perf.pl "$out/perf.script" >"$out/perf.folded"
  /opt/FlameGraph/flamegraph.pl --title "Arrakis C++ offline trace profile (cpu-clock)" "$out/perf.folded" >"$out/flamegraph.svg"
  rm -f "$out/perf.script"
  gzip -9 "$out/perf.data"
fi
rm -f "$out/SHA256SUMS"
sha256sum "$out"/* >"$out/SHA256SUMS" || true
rm -f "$input"
if [[ "$stat_rc" -ne 0 || "$record_rc" -ne 0 ]]; then exit 3; fi
