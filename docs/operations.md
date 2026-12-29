# Production operations

Production runs from an immutable, root-owned release below
`/opt/vix-arena/releases`. The `current` symlink is switched atomically only
after the candidate has passed database migration. Never point the service at
the deploy user's checkout or make a release writable by `vixarena`.

## Identities and configuration

- `vixarena`: non-login web and migration process identity;
- `vixarena-backup`: non-login backup identity;
- `vix_arena_migrate`: database and relation owner, present only in
  `/etc/vix-arena/migrate.env`;
- `vix_arena_app`: non-owner `SELECT`/`INSERT` runtime role in
  `/etc/vix-arena/app.env`; it can only read `schema_migrations`;
- `vix_arena_backup`: read-only role in `/etc/vix-arena/backup.env`.

All three environment files are `root:root` mode `0600`. The web configuration
must set `DATA_DIR=/var/lib/vix-arena` and `RUN_DATABASE_MIGRATIONS=false`.
Only the migrate configuration is used with `vix-arena --migrate-only`.

If PostgreSQL is unavailable at runtime startup, `/health` remains live while
`/ready` returns 503. With `RUN_DATABASE_MIGRATIONS=false`, a background worker
retries the read-only schema check every five seconds and enables persistence
when the database returns. Pending matches use the existing bounded queue.
Migration failures never trigger automatic DDL retries in the runtime worker.
Test this behavior without changing the production database with
`sudo ./scripts/test_postgres_recovery.sh`; it creates and removes its own
scratch database and starts a separate loopback process.

## Deploy and rollback

Run `scripts/deploy_vps.sh` from a clean `main` worktree. The script builds and
tests the commit, creates a root-owned release, runs the instance migration
unit, reapplies the runtime/read-only ACL policy from the candidate release,
switches `current`, restarts and runs production smoke checks. If a post-switch
check fails, it restores the previous symlink and service. Database migrations
are forward-only, so take and restore-test a backup first.

Manual rollback to a known release:

```bash
sudo ln -s /opt/vix-arena/releases/RELEASE /opt/vix-arena/.rollback-current
sudo mv -Tf /opt/vix-arena/.rollback-current /opt/vix-arena/current
sudo systemctl restart vix-arena.service
./scripts/smoke_production.sh
```

## Backup verification

The daily timer runs under the read-only database identity. Verify a selected
dump without touching production. Dumps and their checksum files are mode
`0600` and retained for 30 days by default:

```bash
sudo /opt/vix-arena/current/scripts/verify_postgres_backup.sh \
  /var/backups/vix-arena/vix_arena_TIMESTAMP.dump
```

The verifier restores into a uniquely named scratch database, checks safe row
counts and drops the scratch database on exit.

## Game settings

`ROUND_SECONDS` (180), `INTERMISSION_SECONDS` (12), `MAX_ROOMS_PER_IP` (4) and
`UNJOINED_TIMEOUT_SECONDS` (60) have safe defaults and need no entry in
`/etc/vix-arena/app.env`.

Migration `003_mode_map.sql` adds the columns `mode` and `map` with defaults to
`vix_matches` and an index for the daily and weekly leaderboard. The previous
release keeps working with the migrated schema, so rolling back the binary does
not need a database change.

`WEEKLY_EVENT` selects the special rule of a round: `auto` (default) plays one on
Saturday and Sunday, UTC, and rotates between `ice`, `gold` and `turbo` every
week; `off` disables it and an event name forces that event. A change takes
effect after a restart.

## Reserved names and challenges

Migration `004_names_scores.sql` adds the tables `vix_names` and `vix_scores`. It
only creates new objects, so the previous release keeps working with the migrated
schema and a rollback of the binary needs no database change.

Both tables are read once when the server starts and written through afterwards.
If the database does not answer at start, players can join, but names are not
protected, reservations are refused and daily attempts do not count until the
connection is back. Without `DATABASE_URL` the same records live in the state
file under `DATA_DIR`.

The runtime role cannot delete rows. To release a reserved name, run
`DELETE FROM vix_names WHERE name = '...'` with the migration role and restart the
service. Player codes cannot be recovered: only their digests are stored.

## Caching

Pages link to scripts and styles under `/v/VERSION/`, where `VERSION` is a hash
of their contents computed when the server starts. These responses may be cached
for a year; pages are always revalidated. A deploy therefore needs no cache purge.
An unknown version returns the current file with `no-cache`, so a page opened
before a deploy keeps working.
