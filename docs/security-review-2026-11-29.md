# VixArena security review

Date: 2026-11-29. Scope: this checkout, its production service, PostgreSQL
privilege metadata, VixArena's Nginx vhost, public HTTP probes and isolated local
protocol tests. Other tenants on the VPS were not audited or modified.

## Confirmed defects

| Severity | Finding | Evidence / remediation |
| --- | --- | --- |
| High (availability) | Byte truncation can split UTF-8 in names/chat | A 17-byte ASCII prefix followed by an emoji produced `type_error.316` during JSON serialization. Preserve complete Unicode scalars, reject malformed sequences and strip bidi controls. |
| Medium | Empty HTTP buckets reset their burst | The previous `tokens <= 0` initialization also applied to exhausted buckets. Initialize only on insertion; use deterministic exhaustion/refill regression tests. |
| Medium | HTTP client table has no hard size bound | Idle cleanup does not bound active unique identities. Cap at 4,096, deny new identities at capacity, and sweep idle entries at most once per minute. |
| Medium | Refused/failed WebSocket teardown decrements another client's IP count | `onClose` previously changed IP counts even without registration. Require registered membership and make registration/teardown idempotent. |
| Medium | No aggregate WebSocket budget | Per-IP limits alone do not bound distributed connections. Add `MAX_CONNECTIONS` (default 2,048), including pre-join accepted connections. |
| High (reliability) | Production PostgreSQL disabled after startup race | `/ready` returned 503 although `/health` returned 200. The November 27 startup journal records PostgreSQL connection refused; initialization never recovered. Runtime recovery is required before release. |

The Unicode issue can break snapshots and HTTP serialization; this review does
not claim code execution. Nginx rate limits reduce exposure but do not repair
application accounting defects.

## Verified deployment controls

- Production executes a root-owned immutable release as `vixarena` and listens
  on `127.0.0.1:18080`; systemd reports exposure score `1.3 OK`.
- App/migration environment files are `root:root 0600`; state is owned by
  `vixarena` with directory mode `0700`. No credential values were collected.
- The runtime database role has no superuser, role/database creation or schema
  creation privileges. Safe count queries found zero match/player rows.
- The daily backup timer is active. A timer alone does not prove restorability;
  perform a fresh isolated restore before the release.
- Public health returns 200. The configured vhost restricts `/ready` and
  `/metrics`, overwrites forwarding headers and gates direct-origin traffic.
- `npm audit` reports zero known advisories across production and development
  dependencies at review time. This does not cover Ubuntu/C++ packages.
- Parameterized SQL, static-root containment, explicit HTTP/WS size limits,
  DOM text rendering and connection strands were found in code.

## Threat model and blast radius

Highest practical risks are denial of service, record/identity abuse in an
unauthenticated game, and unavailable persistence. Runtime compromise should
remain within the service identity and database SELECT/INSERT privileges;
kernel, root and other privileged local actors remain outside that boundary.
Player names, game records, transient room chat and IP logs are in scope.
Names are not authenticated identities; room codes are bearer invitations,
not access control. Global statistics/history are public by design.

No defensible financial loss estimate or historical affected-user count is
available; neither is invented here.

## Detection and response

The target detection interval remains 15 minutes; actual alert delivery and
current MTTD are unverified. The existing incident runbook is
[incident-response.md](incident-response.md). The observed degraded readiness
shows why public health and logs alone are insufficient. An independent
readiness/integrity monitor needs an owner-selected destination and a tested
synthetic alert. No external messages were sent during this review.

## Vendors and governance

Existing providers: Cloudflare, GitHub, npm and Ubuntu package distribution;
local PostgreSQL stores match records. No new vendor is introduced. Vendor
agreements, log-retention policy, notification contacts and an owner-led
incident tabletop are unverified. GDPR applicability/notification decisions
require the operator's assessment; this review makes no compliance claim.

## Validation and residual work

Regression tests cover Unicode boundaries, exact token exhaustion, fractional
refill, table saturation/expiry, duplicate opens/closes and global/IP limits.
`scripts/security_regression.mjs` uses a separate loopback server and temporary
data, never production, for actual HTTP/WebSocket abuse cases.

Remaining risks: independent alert delivery, public operational metadata,
unowned player names, invite-code disclosure, authenticated moderation, durable
retry of failed database writes, OS supply-chain patch status and operator
governance. Do not describe this as a penetration test or a guarantee of zero
vulnerabilities.

References: [JSON strict UTF-8 behavior](https://nlohmann.github.io/json/api/basic_json/error_handler_t/)
and [Boost.Beast strand requirements](https://www.boost.org/latest/libs/beast/doc/html/beast/using_websocket.html).

Verdict: **mitigate then ship**, with regression gates, restored persistence,
restore-tested backup, atomic rollback and post-release public probes.

## Release verification — 2026-11-29

- The six confirmed application/reliability findings above were remedied.
  Browser reconnect tokens moved to tab-scoped storage, preference failures
  fall back to memory, and the service-worker cache now accepts an exact finite
  asset list with a real offline recovery page.
- First verified release: `693c88538b20-20261129T131114Z`. Runtime readiness is
  now 200 with PostgreSQL enabled, schema version 2 and no persistence error.
  The subsequent UI notice/cache correction uses the same backend.
- Fresh pre-release snapshot:
  `/var/backups/vix-arena/pre-release-20261129T130851Z`. A new read-only dump
  passed checksum verification and a scratch restore (two schema versions,
  zero match/player rows); the scratch database was removed.
- Localhost and public health passed; direct-origin HTTPS and public metrics
  returned 403. Release manifest verification passed; service hardening remains
  `1.3 OK`; no warning-level service journal entries followed the release.
- A real browser on the public domain passed join, progression dialog and
  explicit leave on desktop, plus the mobile guide, with zero uncaught page
  errors. Desktop, phone, landscape and 320px browser checks ran separately on
  isolated local servers. Automated contrast checks cover the new dialogs;
  pre-existing core-page checks still exclude the color-contrast rule.
- GitHub CI definitions now pin action commits, select Node 24, audit npm,
  exercise real abuse regressions and run the scratch PostgreSQL recovery
  drill. Local checks passed; a GitHub-hosted run is a separate verification.

Residual priorities remain independent owner-directed alert delivery,
authenticated identities/moderation, failed-write durability, public operational
metadata and the governance/OS-package evidence described above. This release
does not close those controls or claim a fully audited VPS.
