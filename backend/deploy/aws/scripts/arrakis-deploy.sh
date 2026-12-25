#!/usr/bin/env bash
set -euo pipefail

source /etc/arrakis-deploy.env
image_tag=${1:?Usage: arrakis-deploy <40-char-commit-sha>-<run-attempt>}
if [[ ! "$image_tag" =~ ^[0-9a-f]{40}-[0-9]+$ ]]; then
  echo "Deployment tag must be a commit SHA followed by a run number." >&2
  exit 2
fi
commit=${image_tag%%-*}
old_tag=$(cat "$ARRAKIS_STACK_DIRECTORY/.image-tag" 2>/dev/null || true)
old_commit=${old_tag%%-*}

write_compose_env() {
  local tag=$1
  local secret_json
  secret_json=$(aws secretsmanager get-secret-value \
    --region "$ARRAKIS_AWS_REGION" \
    --secret-id "$ARRAKIS_RUNTIME_SECRET_ARN" \
    --query SecretString --output text)
  printf '%s' "$secret_json" | jq -e '
    type == "object" and
    (.POSTGRES_PASSWORD | type == "string" and length >= 16) and
    (.FINNHUB_API_KEY | type == "string" and length > 0)
  ' >/dev/null
  {
    printf 'ARRAKIS_AWS_REGION=%s\n' "$ARRAKIS_AWS_REGION"
    printf 'ARRAKIS_LOG_GROUP=%s\n' "$ARRAKIS_LOG_GROUP"
    printf 'ARRAKIS_BACKEND_IMAGE=%s/%s:%s\n' "$ARRAKIS_AWS_ACCOUNT_ID.dkr.ecr.$ARRAKIS_AWS_REGION.amazonaws.com" "$ARRAKIS_BACKEND_REPOSITORY" "$tag"
    printf 'ARRAKIS_FRONTEND_IMAGE=%s/%s:%s\n' "$ARRAKIS_AWS_ACCOUNT_ID.dkr.ecr.$ARRAKIS_AWS_REGION.amazonaws.com" "$ARRAKIS_FRONTEND_REPOSITORY" "$tag"
    printf 'CORS_ALLOWED_ORIGINS=%s\n' "$ARRAKIS_RUNTIME_ORIGIN"
    printf '%s' "$secret_json" | jq -r '
      to_entries
      | map(select(.key | IN(
          "POSTGRES_DB", "POSTGRES_USER", "POSTGRES_PASSWORD", "FINNHUB_API_KEY",
          "NEWS_POLL_INTERVAL_SECONDS", "NEWS_POLL_LOOKBACK_DAYS", "ARRAKIS_NEWS_MODEL_ENABLED",
          "ARRAKIS_MARKET_MODEL_ENABLED", "SUPABASE_URL", "SUPABASE_ANON_KEY",
          "TWELVE_DATA_API_KEY", "GRAFANA_ADMIN_PASSWORD"
        )))
      | .[] | "\(.key)=\(.value | tostring | @json)"
    '
  } > "$ARRAKIS_COMPOSE_DIRECTORY/.env.new"
  chmod 0600 "$ARRAKIS_COMPOSE_DIRECTORY/.env.new"
  mv "$ARRAKIS_COMPOSE_DIRECTORY/.env.new" "$ARRAKIS_COMPOSE_DIRECTORY/.env"
}

compose_files=(
  -f "$ARRAKIS_COMPOSE_DIRECTORY/docker-compose.yml"
  -f "$ARRAKIS_COMPOSE_DIRECTORY/docker-compose.aws.yml"
)

rollback() {
  local status=$?
  if (( status != 0 )) && [[ -n "$old_tag" ]]; then
    echo "Deployment failed; restoring $old_tag." >&2
    git -C "$ARRAKIS_STACK_DIRECTORY" checkout --detach "$old_commit" || true
    write_compose_env "$old_tag" || true
    docker compose --project-directory "$ARRAKIS_COMPOSE_DIRECTORY" "${compose_files[@]}" pull || true
    docker compose --project-directory "$ARRAKIS_COMPOSE_DIRECTORY" "${compose_files[@]}" up -d --no-build || true
  fi
  exit "$status"
}
trap rollback EXIT

if [[ ! -d "$ARRAKIS_STACK_DIRECTORY/.git" ]]; then
  git clone --filter=blob:none "$ARRAKIS_GIT_REMOTE" "$ARRAKIS_STACK_DIRECTORY"
fi
git -C "$ARRAKIS_STACK_DIRECTORY" fetch --depth=1 origin "$commit"
git -C "$ARRAKIS_STACK_DIRECTORY" checkout --detach FETCH_HEAD

aws ecr get-login-password --region "$ARRAKIS_AWS_REGION" \
  | docker login --username AWS --password-stdin "$ARRAKIS_AWS_ACCOUNT_ID.dkr.ecr.$ARRAKIS_AWS_REGION.amazonaws.com"
write_compose_env "$image_tag"
docker compose --project-directory "$ARRAKIS_COMPOSE_DIRECTORY" "${compose_files[@]}" pull
docker compose --project-directory "$ARRAKIS_COMPOSE_DIRECTORY" "${compose_files[@]}" up -d --no-build --remove-orphans

healthy=0
for attempt in $(seq 1 60); do
  if curl --fail --silent http://127.0.0.1:8080/health >/dev/null \
    && curl --fail --silent http://127.0.0.1:3000/ >/dev/null; then
    healthy=1
    break
  fi
  sleep 5
done
if (( healthy != 1 )); then
  echo "Market API or frontend did not pass the deployment smoke check." >&2
  exit 1
fi

printf '%s\n' "$image_tag" > "$ARRAKIS_STACK_DIRECTORY/.image-tag.new"
mv "$ARRAKIS_STACK_DIRECTORY/.image-tag.new" "$ARRAKIS_STACK_DIRECTORY/.image-tag"
trap - EXIT
echo "Arrakis deployment $image_tag passed local API and UI health checks."
