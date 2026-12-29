#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${ROOT_DIR}"

"${ROOT_DIR}/scripts/check.sh"
"${ROOT_DIR}/scripts/security_audit.sh"
node "${ROOT_DIR}/scripts/security_regression.mjs"
node "${ROOT_DIR}/scripts/gameplay_regression.mjs"
node "${ROOT_DIR}/scripts/features_regression.mjs"
npm run --silent test:unit
npm audit --audit-level=low
"${ROOT_DIR}/scripts/benchmark_tooling_check.sh"
SKIP_BUILD=true "${ROOT_DIR}/scripts/e2e.sh"
SKIP_BUILD=true "${ROOT_DIR}/scripts/load_check.sh"

echo "ci ok"
