#!/usr/bin/env bash
set -euo pipefail

APP_URL="${APP_URL:-http://127.0.0.1:18080}"
PUBLIC_URL="${PUBLIC_URL:-https://vix.micutu.com}"
ORIGIN_IP="${ORIGIN_IP:-185.254.97.77}"

body="$(curl -fsS --max-time 8 "${APP_URL}/health")"
grep -q '"status":"ok"' <<<"${body}"
ready="$(curl -fsS --max-time 8 "${APP_URL}/ready")"
grep -q '"ready":true' <<<"${ready}"
public_body="$(curl -fsS --max-time 12 "${PUBLIC_URL}/health")"
grep -q '"status":"ok"' <<<"${public_body}"

domain="${PUBLIC_URL#https://}"
domain="${domain%%/*}"
direct_status="$(curl -sS -o /dev/null -w '%{http_code}' --max-time 8 \
  --resolve "${domain}:443:${ORIGIN_IP}" "https://${domain}/")"
[[ "${direct_status}" == "403" ]]

private_metrics="$(curl -sS -o /dev/null -w '%{http_code}' --max-time 8 "${PUBLIC_URL}/metrics")"
[[ "${private_metrics}" == "403" ]]

echo "production_smoke=passed public=200 direct_origin=403 metrics=403"
