#!/usr/bin/env bash
set -euo pipefail

if [[ "$(id -u)" -ne 0 ]]; then
  echo "Run this restore drill as root." >&2
  exit 1
fi

DUMP_FILE="${1:-}"
if [[ -z "${DUMP_FILE}" || ! -f "${DUMP_FILE}" ]]; then
  echo "usage: $0 /absolute/path/to/vix_arena.dump" >&2
  exit 1
fi

if [[ -f "${DUMP_FILE}.sha256" ]]; then
  (
    cd "$(dirname "${DUMP_FILE}")"
    sha256sum --check --status "$(basename "${DUMP_FILE}.sha256")"
  )
  echo "backup_checksum=passed"
fi

restore_db="vix_arena_restore_$(date -u +%Y%m%d%H%M%S)"
case "${restore_db}" in
  vix_arena_restore_[0-9]*) ;;
  *) echo "invalid restore database name" >&2; exit 1 ;;
esac

cleanup() {
  runuser -u postgres -- dropdb --if-exists "${restore_db}" >/dev/null 2>&1 || true
}
trap cleanup EXIT

runuser -u postgres -- createdb --template=template0 "${restore_db}"
cat "${DUMP_FILE}" | runuser -u postgres -- pg_restore \
  --exit-on-error --no-owner --no-privileges --dbname "${restore_db}"
runuser -u postgres -- psql -X -v ON_ERROR_STOP=1 --dbname "${restore_db}" -Atc \
  "SELECT 'schema_versions='||count(*) FROM schema_migrations;
   SELECT 'matches='||count(*) FROM vix_matches;
   SELECT 'players='||count(*) FROM vix_match_players;"
echo "backup_restore=passed database=${restore_db}"
