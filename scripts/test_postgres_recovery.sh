#!/usr/bin/env bash
set -euo pipefail

[[ "$(id -u)" == 0 ]] || { echo "run as root for the isolated PostgreSQL drill" >&2; exit 1; }
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build}"
[[ "${BUILD_DIR}" == /* ]] || BUILD_DIR="${ROOT_DIR}/${BUILD_DIR}"
scratch_db="vix_recovery_$(date -u +%Y%m%d%H%M%S)_$$"
scratch_dir="$(mktemp -d /tmp/vix-recovery.XXXXXXXX)"
port="$("${ROOT_DIR}/scripts/find_free_port.sh" 18380)"
server_pid=""
cleanup() {
  if [[ -n "${server_pid}" ]]; then
    kill "${server_pid}" 2>/dev/null || true
    wait "${server_pid}" 2>/dev/null || true
  fi
  runuser -u postgres -- dropdb --if-exists "${scratch_db}" >/dev/null 2>&1 || true
  rm -rf "${scratch_dir}"
}
trap cleanup EXIT
chmod 0755 "${scratch_dir}"
install -m 0755 "${BUILD_DIR}/vix-arena" "${scratch_dir}/vix-arena"
install -d -m 0755 "${scratch_dir}/public"
install -d -o postgres -g postgres -m 0700 "${scratch_dir}/data"
(
  cd "${scratch_dir}"
  exec runuser -u postgres -- env \
    APP_HOST=127.0.0.1 APP_PORT="${port}" DATA_DIR="${scratch_dir}/data" \
    DATABASE_URL="host=/var/run/postgresql dbname=${scratch_db} user=postgres connect_timeout=2" \
    RUN_DATABASE_MIGRATIONS=false ./vix-arena
) >"${scratch_dir}/server.log" 2>&1 &
server_pid=$!
for _ in {1..80}; do
  if curl -fsS "http://127.0.0.1:${port}/health" >/dev/null 2>&1; then break; fi
  sleep 0.1
done
before="$(curl -sS -o /dev/null -w '%{http_code}' "http://127.0.0.1:${port}/ready")"
[[ "${before}" == 503 ]] || { echo "expected degraded readiness before database exists" >&2; exit 1; }
runuser -u postgres -- createdb --template=template0 "${scratch_db}"
for migration in "${ROOT_DIR}/migrations/"*.sql; do
  runuser -u postgres -- psql -X -q -v ON_ERROR_STOP=1 -d "${scratch_db}" < "${migration}" >/dev/null
  name="$(basename "${migration}")"
  schema_version="$((10#${name%%_*}))"
  runuser -u postgres -- psql -X -q -v ON_ERROR_STOP=1 -d "${scratch_db}" -c \
    "INSERT INTO schema_migrations(version, name) VALUES (${schema_version}, '${name}');" >/dev/null
done
for _ in {1..100}; do
  if curl -fsS "http://127.0.0.1:${port}/ready" >"${scratch_dir}/ready.json" 2>/dev/null; then break; fi
  sleep 0.1
done
python3 - "${scratch_dir}/ready.json" "${schema_version}" <<'PY'
import json,sys
s=json.load(open(sys.argv[1]))
assert s['ready'] and s['persistence']['postgresEnabled']
assert s['persistence']['postgresSchemaVersion'] == int(sys.argv[2])
assert s['persistence']['postgresLastError'] == ''
PY
echo "postgres_recovery=passed initial_ready=503 recovered_ready=200 schema=${schema_version}"
