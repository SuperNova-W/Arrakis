#!/bin/sh
set -eu

# Read-only continuation entrypoint. No builds, network calls, containers,
# provider access, cleanup, publication, or credential reads are performed.
repo_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ "$#" -eq 0 ]; then
    cat "$repo_root/handoff/RESUME_PROMPT.txt"
    exit 0
fi
if [ "$#" -ne 1 ] || [ "$1" != --status ]; then
    echo "usage: $0 [--status]" >&2
    exit 2
fi
cd "$repo_root"
printf 'Workspace: %s\n' "$repo_root"
printf 'Git branch: '
git branch --show-current
printf 'Git HEAD: '
git rev-parse HEAD
printf '\nWorking tree (preserve all entries):\n'
git status --short
printf '\nWhitespace validation:\n'
git diff --check
printf '\nDocker availability:\n'
if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
    docker ps --format '{{.Names}}\t{{.Status}}'
else
    echo 'Docker is unavailable; nothing was started.'
fi
printf '\nRead: %s/handoff/ARRAKIS_V2_HANDOFF.md\n' "$repo_root"
printf 'Print the continuation prompt: %s/handoff/resume-arrakis.sh\n' "$repo_root"
