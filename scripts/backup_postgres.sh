#!/usr/bin/env bash
set -euo pipefail

: "${PGHOST:?PGHOST is required}"
: "${PGPORT:?PGPORT is required}"
: "${PGDATABASE:?PGDATABASE is required}"
: "${PGUSER:?PGUSER is required}"
: "${PGPASSWORD:?PGPASSWORD is required}"

BACKUP_DIR="${VIX_BACKUP_DIR:-/var/backups/vix-arena}"
RETENTION_DAYS="${VIX_BACKUP_RETENTION_DAYS:-30}"
if [[ ! "${RETENTION_DAYS}" =~ ^[1-9][0-9]{0,2}$ ]]; then
  echo "VIX_BACKUP_RETENTION_DAYS must be between 1 and 999" >&2
  exit 1
fi
timestamp="$(date -u +%Y%m%dT%H%M%SZ)"
final="${BACKUP_DIR}/vix_arena_${timestamp}.dump"
temporary="$(mktemp "${BACKUP_DIR}/.vix_arena_${timestamp}.XXXXXX")"
checksum="${final}.sha256"
checksum_temporary="${checksum}.tmp"

cleanup() {
  if [[ -f "${temporary}" ]]; then
    rm -f -- "${temporary}"
  fi
  if [[ -f "${checksum_temporary}" ]]; then
    rm -f -- "${checksum_temporary}"
  fi
}
trap cleanup EXIT

umask 077
pg_dump --format=custom --no-owner --no-acl --file "${temporary}" "${PGDATABASE}"
pg_restore --list "${temporary}" >/dev/null
chmod 0600 "${temporary}"
mv -- "${temporary}" "${final}"
(
  cd "${BACKUP_DIR}"
  sha256sum "$(basename "${final}")" >"$(basename "${checksum_temporary}")"
)
chmod 0600 "${checksum_temporary}"
mv -- "${checksum_temporary}" "${checksum}"
find "${BACKUP_DIR}" -maxdepth 1 -type f \
  \( -name 'vix_arena_*.dump' -o -name 'vix_arena_*.dump.sha256' \) \
  -mtime "+${RETENTION_DAYS}" -delete
sha256sum "${final}"
