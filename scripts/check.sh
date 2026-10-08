#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build}"
APP_HOST="${APP_HOST:-127.0.0.1}"
APP_PORT="${APP_PORT:-$("${ROOT_DIR}/scripts/find_free_port.sh" 18080 "${APP_HOST}")}"
PUBLIC_URL="${PUBLIC_URL:-http://${APP_HOST}:${APP_PORT}}"
ALLOWED_ORIGINS="${ALLOWED_ORIGINS:-http://${APP_HOST}:${APP_PORT}}"
ALLOW_MISSING_ORIGIN="${ALLOW_MISSING_ORIGIN:-false}"
DATABASE_URL="${DATABASE_URL:-}"

if [[ "${BUILD_DIR}" != /* ]]; then
  BUILD_DIR="${ROOT_DIR}/${BUILD_DIR}"
fi

"${ROOT_DIR}/scripts/build.sh"

ctest --test-dir "${BUILD_DIR}" --output-on-failure

BINARY="${BUILD_DIR}/vix-arena"
if [[ ! -x "${BINARY}" ]]; then
  echo "missing binary: ${BINARY}" >&2
  exit 1
fi

LOG_FILE="$(mktemp)"
DATA_DIR="$(mktemp -d)"
PID=""
cleanup() {
  if [[ -n "${PID}" ]] && kill -0 "${PID}" >/dev/null 2>&1; then
    kill "${PID}" >/dev/null 2>&1 || true
    wait "${PID}" >/dev/null 2>&1 || true
  fi
  rm -f "${LOG_FILE}"
  rm -rf "${DATA_DIR}"
}
trap cleanup EXIT

(
  cd "${ROOT_DIR}"
  APP_HOST="${APP_HOST}" \
    APP_PORT="${APP_PORT}" \
    PUBLIC_URL="${PUBLIC_URL}" \
    ALLOWED_ORIGINS="${ALLOWED_ORIGINS}" \
    ALLOW_MISSING_ORIGIN="${ALLOW_MISSING_ORIGIN}" \
    DATABASE_URL="${DATABASE_URL}" \
    DATA_DIR="${DATA_DIR}" \
    "${BINARY}"
) >"${LOG_FILE}" 2>&1 &
PID="$!"

for _ in {1..60}; do
  if curl -fsS "http://${APP_HOST}:${APP_PORT}/health" >/dev/null 2>&1; then
    break
  fi
  if ! kill -0 "${PID}" >/dev/null 2>&1; then
    echo "server exited during startup" >&2
    sed -n '1,120p' "${LOG_FILE}" >&2
    exit 1
  fi
  sleep 0.1
done

health_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/health")"
ready_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/ready")"
state_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/api/state")"
stats_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/api/stats")"
rooms_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/api/rooms")"
leaderboard_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/api/leaderboard")"
matches_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/api/matches")"
metrics_body="$(curl -fsS "http://${APP_HOST}:${APP_PORT}/metrics")"
root_headers="$(curl -fsSI "http://${APP_HOST}:${APP_PORT}/")"
docs_headers="$(curl -fsSI "http://${APP_HOST}:${APP_PORT}/docs")"
stats_headers="$(curl -fsSI "http://${APP_HOST}:${APP_PORT}/stats")"

grep -q '"status":"ok"' <<<"${health_body}"
grep -q '"ready":true' <<<"${ready_body}"
grep -q '"service":"vix-arena"' <<<"${state_body}"
grep -q '"tickRateTarget"' <<<"${stats_body}"
grep -q '"rooms"' <<<"${rooms_body}"
grep -q '"entries"' <<<"${leaderboard_body}"
grep -q '"matches"' <<<"${matches_body}"
grep -q "vix_arena_up 1" <<<"${metrics_body}"
grep -q "vix_arena_leaderboard_entries" <<<"${metrics_body}"
grep -q "vix_arena_postgres_enabled" <<<"${metrics_body}"
grep -q "vix_arena_ws_rejected_connections_total" <<<"${metrics_body}"
grep -q "vix_arena_ws_protocol_violations_total" <<<"${metrics_body}"
grep -q "vix_arena_http_responses_total" <<<"${metrics_body}"
grep -q "200 OK" <<<"${root_headers}"
grep -qi "x-content-type-options: nosniff" <<<"${root_headers}"
grep -qi "content-security-policy:" <<<"${root_headers}"
grep -qi "x-frame-options: DENY" <<<"${root_headers}"
grep -q "200 OK" <<<"${docs_headers}"
grep -q "200 OK" <<<"${stats_headers}"
bad_origin_status="$(
  curl -sS -o /dev/null -w "%{http_code}" \
    --max-time 2 \
    -H "Connection: Upgrade" \
    -H "Upgrade: websocket" \
    -H "Sec-WebSocket-Version: 13" \
    -H "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" \
    -H "Origin: https://evil.example" \
    "http://${APP_HOST}:${APP_PORT}/ws"
)"
if [[ "${bad_origin_status}" != "403" ]]; then
  echo "expected bad websocket origin to return 403, got ${bad_origin_status}" >&2
  exit 1
fi

missing_origin_status="$(
  curl -sS -o /dev/null -w "%{http_code}" \
    --max-time 2 \
    -H "Connection: Upgrade" \
    -H "Upgrade: websocket" \
    -H "Sec-WebSocket-Version: 13" \
    -H "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" \
    "http://${APP_HOST}:${APP_PORT}/ws"
)"
if [[ "${ALLOW_MISSING_ORIGIN:-false}" == "false" && "${missing_origin_status}" != "403" ]]; then
  echo "expected missing websocket origin to return 403, got ${missing_origin_status}" >&2
  exit 1
fi

good_origin_status="$(
  curl -sS -o /dev/null -w "%{http_code}" \
    --max-time 2 \
    -H "Connection: Upgrade" \
    -H "Upgrade: websocket" \
    -H "Sec-WebSocket-Version: 13" \
    -H "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" \
    -H "Origin: http://${APP_HOST}:${APP_PORT}" \
    "http://${APP_HOST}:${APP_PORT}/ws" 2>/dev/null || true
)"
if [[ "${good_origin_status}" != "101" ]]; then
  echo "expected allowed websocket origin to return 101, got ${good_origin_status}" >&2
  exit 1
fi

echo "check ok: build + tests + local HTTP/metrics/security smoke tests passed on ${APP_HOST}:${APP_PORT}"
