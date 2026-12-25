#!/usr/bin/env bash
# Points the Vercel UI at the homelab's current Cloudflare Tunnel URL and deploys it.
# Run from a logged-in Vercel CLI machine after cloudflared restarts with a new quick-tunnel URL.
# Usage: ARRAKIS_HOMELAB_SSH=user@host publish_tunnel_url.sh [hostname]
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
host=${1:-}
if [ -z "$host" ]; then
    : "${ARRAKIS_HOMELAB_SSH:?set ARRAKIS_HOMELAB_SSH=user@host or pass the hostname}"
    # The edge container shares a network with cloudflared, so ask from there.
    host=$(ssh "$ARRAKIS_HOMELAB_SSH" 'docker exec arrakis-edge-1 wget -qO- http://cloudflared:2000/quicktunnel' |
        sed -n 's/.*"hostname":"\([^"]*\)".*/\1/p')
fi
[[ "$host" =~ ^[A-Za-z0-9.-]+$ ]] || { echo "no valid tunnel hostname found" >&2; exit 1; }
curl -fsS --retry 5 --retry-all-errors -o /dev/null "https://$host/api/v1/etfs"
echo "tunnel is reachable: https://$host"

vc() { npx -y vercel@latest "$@" --scope "${VERCEL_SCOPE:-road-lens}"; }
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
# Deploy committed files only, so local data and secrets cannot be uploaded.
git -C "$root" archive HEAD frontend backend/deploy/news_models backend/models/finbert/manifest.json | tar -x -C "$stage"
cd "$stage"
vc link --yes --project "${VERCEL_PROJECT:-arrakis}" >/dev/null 2>&1
rm -f .env.local
set_env() {
    vc env rm "$1" production --yes >/dev/null 2>&1 || true
    printf '%s' "$2" | vc env add "$1" production >/dev/null
}
set_env VITE_MARKET_API_BASE_URL "https://$host/api/v1"
set_env VITE_MARKET_API_WS_URL "wss://$host/ws/v1/market"
vc deploy --prod --yes
