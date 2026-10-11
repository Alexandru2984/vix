# VixArena incident response

## Trigger and severity

Treat any of these as an incident: an unexpected release-manifest mismatch,
direct-origin HTTPS returning success, a process outside the `vixarena` identity
binding port `18080`, database DDL available to the runtime role, unexplained
service restarts, or evidence that a credential was read or transmitted.

Escalate to host-critical severity if another project's secret, the interactive
owner account or a provider credential may be involved. Do not delete logs,
releases, dumps, quarantined files or process evidence during containment.

## Containment

1. Record UTC time, service/release identity, active connections and the last
   warning/error journal entries in a new root-only incident directory.
2. If exploitation is active, stop `vix-arena.service` and return a static
   maintenance response at the edge. Preserve the current state directory and
   take a database dump before changing data.
3. Revoke the compromised database/provider credential; do not merely replace a
   local file containing the same value.
4. If only the candidate release is suspect, atomically restore the preceding
   `/opt/vix-arena/releases/...` symlink and restart. Database migrations are
   forward-only, so use the verified dump when schema/data rollback is required.

## Investigation

- Verify `.release-manifest.sha256`, root ownership and non-writability of every
  deployed file.
- Review Nginx access/error logs, Cloudflare security events, the service
  journal and PostgreSQL connection/role/ACL state over the incident window.
- Determine whether IP addresses or player-selected identifiers were exposed,
  and whether the process could cross the service namespace into another
  project.
- Build a credential inventory from names/metadata only; never paste secret
  values into tickets, chat, commits or incident notes.

## Recovery

1. Deploy a reviewed immutable commit, run migrations with the owner role and
   reapply runtime ACLs.
2. Confirm the runtime role can select/insert but not update, delete or DDL,
   backup can read but not write, and the legacy role has no VixArena access.
3. Restore-test the newest backup, compare safe counts, verify loopback/public
   health, direct-origin `403`, private metrics `403`, WebSocket origin checks,
   clean shutdown and a warning-free journal.
4. Rotate every credential whose confidentiality cannot be proven and monitor
   through at least one normal backup cycle.

## Notification and lessons learned

The owner is incident commander until a named delegate exists. Start the GDPR
Article 33 assessment immediately; the authority clock is 72 hours where the
notification condition is met. Record decisions, affected data, scope and time.
Within seven days, complete a blameless review, add a regression/detection rule
for the root cause and run a synthetic alert plus restore/tabletop exercise.
