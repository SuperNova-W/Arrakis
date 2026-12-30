#!/usr/bin/env bash
# Builds the committed frontend against a public API address and deploys it to Vercel.
# Run from a machine logged in to the Vercel CLI, after a frontend change or a new address.
# Usage: publish_site.sh <host>[/path]      e.g. publish_site.sh myserver.example.ts.net/arrakis
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
base=${1:?usage: publish_site.sh <host>[/path]}
[[ "$base" =~ ^[A-Za-z0-9.-]+(/[A-Za-z0-9._-]+)*$ ]] || { echo "give the address without https:// or a trailing slash" >&2; exit 1; }
curl -fsS --retry 5 --retry-all-errors -o /dev/null "https://$base/api/v1/etfs"
curl -fsS --retry 5 --retry-all-errors -o /dev/null "https://$base/api/v1/prices/quote/SPY"
echo "API is reachable: https://$base"

vc() { npx -y vercel@latest "$@" --scope "${VERCEL_SCOPE:-road-lens}"; }
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
# Deploy committed files only, so local data and secrets cannot be uploaded.
git -C "$root" archive HEAD frontend backend/deploy/news_models backend/models/finbert/manifest.json | tar -x -C "$stage"
cd "$stage"
vc link --yes --project "${VERCEL_PROJECT:-arrakis}" >/dev/null 2>&1
rm -f .env.local
set_env() {
    printf '%s' "$2" | vc env add "$1" production --force >/dev/null
}
set_env VITE_MARKET_API_BASE_URL "https://$base/api/v1"
set_env VITE_MARKET_API_WS_URL "wss://$base/ws/v1/market"
vc deploy --prod --yes
