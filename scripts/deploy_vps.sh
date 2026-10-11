#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="${VIX_DEPLOY_DIR:-/home/micu/vix}"
BRANCH="${VIX_DEPLOY_BRANCH:-main}"
SERVICE="${VIX_SERVICE:-vix-arena.service}"
RUN_CI="${VIX_RUN_CI_ON_DEPLOY:-true}"
LOCK_FILE="${VIX_DEPLOY_LOCK:-/tmp/vix-arena-deploy.lock}"
RELEASE_ROOT="${VIX_RELEASE_ROOT:-/opt/vix-arena}"

cd "${ROOT_DIR}"

if [[ ! "${BRANCH}" =~ ^[A-Za-z0-9._/-]+$ || "${BRANCH}" == *".."* || "${BRANCH}" == /* ]]; then
  echo "invalid deploy branch: ${BRANCH}" >&2
  exit 1
fi

exec 9>"${LOCK_FILE}"
if ! flock -n 9; then
  echo "deploy already running; lock: ${LOCK_FILE}" >&2
  exit 1
fi

require_cmd() {
  if ! command -v "$1" >/dev/null 2>&1; then
    echo "missing required command: $1" >&2
    exit 1
  fi
}

for command in git cmake curl sudo systemctl nginx ss sha256sum psql; do
  require_cmd "${command}"
done

if ! sudo -n true >/dev/null 2>&1; then
  echo "passwordless sudo is required for the controlled release switch" >&2
  exit 1
fi

if [[ -n "$(git status --porcelain)" ]]; then
  echo "refusing deploy: working tree has uncommitted or untracked changes" >&2
  git status --short >&2
  exit 1
fi

current_branch="$(git branch --show-current)"
if [[ "${current_branch}" != "${BRANCH}" ]]; then
  echo "refusing deploy from branch ${current_branch}; expected ${BRANCH}" >&2
  exit 1
fi

echo "deploy: fetching origin/${BRANCH}"
git fetch --prune origin "${BRANCH}"
git pull --ff-only origin "${BRANCH}"

if [[ "${RUN_CI}" == "true" ]]; then
  echo "deploy: running full VPS CI"
  npm ci
  ./scripts/ci.sh
else
  echo "deploy: building and running the unit/smoke gate"
  ./scripts/check.sh
  ./scripts/security_audit.sh
  npm audit --audit-level=low
fi

binary="${ROOT_DIR}/build/vix-arena"
if [[ ! -x "${binary}" ]]; then
  echo "missing deploy binary: ${binary}" >&2
  exit 1
fi
if ldd "${binary}" | grep -q 'libpqxx'; then
  echo "refusing dynamically linked libpqxx build" >&2
  exit 1
fi

release_sha="$(git rev-parse --verify 'HEAD^{commit}')"
release_id="${release_sha:0:12}-$(date -u +%Y%m%dT%H%M%SZ)"
if [[ ! "${release_id}" =~ ^[0-9a-f]{12}-[0-9]{8}T[0-9]{6}Z$ ]]; then
  echo "invalid release identifier" >&2
  exit 1
fi
release="${RELEASE_ROOT}/releases/${release_id}"
previous="$(readlink -f "${RELEASE_ROOT}/current" 2>/dev/null || true)"
switched=false
deploy_ok=false

rollback() {
  if [[ "${deploy_ok}" == "true" || "${switched}" != "true" || -z "${previous}" || ! -d "${previous}" ]]; then
    return
  fi
  echo "deploy failed after release switch; restoring ${previous}" >&2
  sudo ln -s "${previous}" "${RELEASE_ROOT}/.rollback-${release_id}"
  sudo mv -Tf "${RELEASE_ROOT}/.rollback-${release_id}" "${RELEASE_ROOT}/current"
  sudo systemctl restart "${SERVICE}" || true
}
trap rollback EXIT

sudo test ! -e "${release}"
sudo install -d -o root -g root -m 0755 "${RELEASE_ROOT}" "${RELEASE_ROOT}/releases" "${release}"
sudo install -o root -g root -m 0755 "${binary}" "${release}/vix-arena"
sudo cp -a "${ROOT_DIR}/public" "${ROOT_DIR}/migrations" "${release}/"
sudo install -d -o root -g root -m 0755 "${release}/deploy"
sudo cp -a "${ROOT_DIR}/deploy/postgres" "${release}/deploy/"
sudo install -d -o root -g root -m 0755 "${release}/scripts"
sudo install -o root -g root -m 0755 \
  "${ROOT_DIR}/scripts/backup_postgres.sh" \
  "${ROOT_DIR}/scripts/verify_postgres_backup.sh" \
  "${ROOT_DIR}/scripts/smoke_production.sh" \
  "${release}/scripts/"
sudo chown -R root:root "${release}"
sudo find "${release}" -type d -exec chmod 0755 {} +
sudo find "${release}" -type f -exec chmod 0644 {} +
sudo chmod 0755 "${release}/vix-arena" "${release}/scripts/"*.sh
sudo bash -c 'cd "$1" && find . -type f ! -name .release-manifest.sha256 -print0 | sort -z | xargs -0 sha256sum > .release-manifest.sha256' -- "${release}"
sudo chmod 0444 "${release}/.release-manifest.sha256"

echo "deploy: migrating database with owner role"
sudo systemctl reset-failed "vix-arena-migrate@${release_id}.service" >/dev/null 2>&1 || true
sudo systemctl start "vix-arena-migrate@${release_id}.service"
sudo -u postgres psql -X -v ON_ERROR_STOP=1 -d vix_arena \
  -v database_name=vix_arena \
  -v migration_role=vix_arena_migrate \
  -v runtime_role=vix_arena_app \
  -v backup_role=vix_arena_backup \
  -f "${release}/deploy/postgres/runtime-privileges.sql"

sudo ln -s "${release}" "${RELEASE_ROOT}/.next-${release_id}"
sudo mv -Tf "${RELEASE_ROOT}/.next-${release_id}" "${RELEASE_ROOT}/current"
switched=true

echo "deploy: validating nginx and restarting ${SERVICE}"
sudo nginx -t
sudo systemctl daemon-reload
sudo systemctl restart "${SERVICE}"

for _ in {1..80}; do
  if curl -fsS "http://127.0.0.1:18080/ready" >/dev/null 2>&1; then
    break
  fi
  sleep 0.25
done

./scripts/smoke_production.sh
sudo systemctl --no-pager --plain status "${SERVICE}" | sed -n '1,16p'
deploy_ok=true
echo "release=${release_id} status=healthy"
