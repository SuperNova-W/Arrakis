#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
image="${ARRAKIS_PROFILE_IMAGE:-arrakis-linux-profile:2026-12-03}"
out="${1:-$root/bench/results/linux-profile-$(date -u +%Y%m%dT%H%M%SZ)}"
[[ ! -e "$out" ]] || { echo "refusing to overwrite existing profile output path: $out" >&2; exit 2; }
mkdir -p "$out"
docker build -f "$root/bench/linux/Dockerfile" -t "$image" "$root" >"$out/docker-build.log" 2>&1
{
  echo "docker_client=$(docker version --format '{{.Client.Version}}')"
  echo "docker_server=$(docker version --format '{{.Server.Version}}')"
  docker ps --no-trunc --format 'ambient_container={{.Names}} status={{.Status}} image={{.Image}}'
  docker stats --no-stream --format 'ambient_stats={{.Name}} cpu={{.CPUPerc}} memory={{.MemUsage}}'
  docker info --format 'docker_vm_os={{.OperatingSystem}} docker_vm_arch={{.Architecture}} docker_vm_cpus={{.NCPU}} docker_vm_memory_bytes={{.MemTotal}}'
  echo "container_caps=PERFMON,SYS_PTRACE; seccomp=unconfined; no sysctl changes"
  echo "container_cpu_limit=4"
  echo "container_memory_limit=4g"
  cat "$root/bench/linux/FLAMEGRAPH_COMMIT"
} >"$out/host-environment.txt"
set +e
docker run --rm --cpus=4 --memory=4g --cap-add=PERFMON --cap-add=SYS_PTRACE \
  --security-opt seccomp=unconfined -v "$root:/src:ro" -v "$out:/out" "$image" \
  bash /src/bench/linux/profile_entrypoint.sh >"$out/container.log" 2>&1
rc=$?
set -e
echo "docker_run_exit=$rc" >>"$out/host-environment.txt"
rm -f "$out/HOST_SHA256SUMS"
shasum -a 256 "$out"/* >"$out/HOST_SHA256SUMS" || true
cat "$out/host-environment.txt"
cat "$out/perf-status.txt" 2>/dev/null || true
cat "$out/perf-stat.stderr" "$out/perf-record.stderr" 2>/dev/null || true
echo "artifact_dir=$out"
exit "$rc"
