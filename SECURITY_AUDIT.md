# VixArena Security Audit

Current review: [2026-12-29](docs/security-review-2026-12-29.md). Previous review:
[2026-11-29 findings and release verification](docs/security-review-2026-11-29.md).
The sections below retain historical audit evidence; use the current review
for the latest defects, remediation and outstanding controls.

Audit date: 2026-05-19

This is a practical security review of the VixArena application, runtime configuration, and deployment surface. It is not a formal penetration test, but it covers the main externally reachable surfaces and the local production setup.

## Scope

- C++ HTTP server and WebSocket protocol handling
- Browser frontend rendering and service worker behavior
- PostgreSQL persistence access patterns
- Nginx reverse proxy configuration for `vix.micutu.com`
- systemd service hardening
- Secrets and generated artifact hygiene
- Benchmark profile behavior

## Summary

No critical or high-severity application issues were found during this pass.

The project already has the important production controls in place:

- service binds to `127.0.0.1:18080`
- Nginx terminates TLS and proxies HTTP/WebSocket traffic
- WebSocket Origin allowlist is enforced
- missing WebSocket Origin headers are rejected in production
- WebSocket payload size is capped at 4096 bytes
- invalid WebSocket messages are counted and closed after repeated abuse
- HTTP dynamic endpoints and WebSocket messages are rate-limited
- chat, display names, and room codes are sanitized/capped
- SQL access uses parameterized `pqxx::exec_params`
- service runs as dedicated non-login user `vixarena`
- systemd sandboxing is enabled
- production configuration is root-owned outside the checkout
- `/metrics` and `/ready` are restricted by Nginx to localhost

## Findings Fixed In This Pass

### Capped active private rooms

Severity: medium

Room codes come from client-controlled join messages. The server capped players per room and connections per IP, but it did not cap the total number of active rooms. A distributed or proxy-based attacker could create many low-population private rooms and force unbounded growth in room state, bot state, chat history, and per-tick work.

Fix:

- added `MAX_ACTIVE_ROOMS`, defaulting to `128`
- rejected joins that would create a room above the active-room cap
- pruned empty private rooms and their chat history after the last human leaves
- exposed the active-room cap/count in stats and added regression coverage

### Restricted CSP WebSocket destinations

Severity: low

The app CSP used `connect-src 'self' ws: wss:`, which allowed browser code running in the app origin to open WebSocket connections to any host. The application does not load third-party scripts and did not have an obvious XSS path, but broad `connect-src` makes future injection bugs more useful for exfiltration or pivoting.

Fix:

- replaced wildcard WebSocket schemes with same-authority `ws://<host>` and `wss://<host>` sources
- validates the Host authority before reflecting it into the CSP header
- added an audit check to reject the broad `ws:`/`wss:` directive

### Default-denied missing WebSocket Origin

Severity: low

When `ALLOW_MISSING_ORIGIN` was not configured, the server allowed missing WebSocket Origin headers if `PUBLIC_URL` was empty. That is convenient for ad hoc non-browser clients, but it is risky if an operator exposes a default local/dev configuration directly. Browser cross-site WebSocket attempts include an Origin header, yet non-browser clients can omit it.

Fix:

- changed the default for missing Origin headers to deny
- kept `ALLOW_MISSING_ORIGIN=true` as an explicit opt-in for trusted non-browser clients
- updated documentation to describe the safer default

### Hardened Docker runtime privileges

Severity: medium

The Docker image did not declare a non-root user, so the app process ran as root inside the container. A container escape is not implied by that alone, but root in-container increases blast radius for file writes, mounted volumes, and future runtime misconfiguration.

Fix:

- added a dedicated non-root UID/GID `10001` in the Docker image
- switched Docker Compose persistence to a managed `vix-data` volume
- enabled read-only container filesystem, `no-new-privileges`, `cap_drop: ALL`, and a `/tmp` tmpfs in Compose
- added audit checks for these container hardening controls

### Removed build toolchain from Docker runtime

Severity: low

The Dockerfile built and ran the application in the same image layer, leaving compilers, CMake, headers, and build tools available at runtime. Those tools are not needed by the service and increase post-compromise utility inside the container.

Fix:

- converted Dockerfile to a multi-stage build
- kept CMake, compiler, headers, and tests in the build stage only
- copied only the app binary, public assets, migrations, and required runtime libraries into the runtime stage

### Excluded env backups from Docker build context

Severity: medium

`.dockerignore` excluded `.env` but not `.env.*`. Local benchmark backup files matched `.env.benchmark-backup-*`, so they were ignored by Git but still eligible to be sent to the Docker daemon and copied into the build stage by `COPY . .`.

Fix:

- added `.env.*` to `.dockerignore`
- excluded local data, `node_modules`, Playwright results, test results, and benchmark results from the Docker context
- added audit checks for sensitive Docker context excludes

### Bounded JSON fallback persistence

Severity: medium

The JSON fallback state file was parsed without a size check, and the fallback leaderboard could grow with every unique display name. A corrupted or oversized local state file could make startup expensive, and long-running public abuse could grow JSON persistence unnecessarily.

Fix:

- ignore fallback state files larger than 1 MiB
- cap loaded and saved fallback leaderboard entries at 500
- prune the in-memory fallback leaderboard after round recording
- added unit coverage for oversized state and leaderboard caps

### Validated benchmark source IP before SSH

Severity: medium

`benchmark_one_step.sh` passed `SOURCE_IP` into a remote SSH command before local validation. The remote `benchmark_profile.sh` validates the value, but shell parsing happens first, so a malicious local `SOURCE_IP` value could alter the remote command.

Fix:

- validate `SOURCE_IP` locally before usage
- reject values outside IPv4/IPv6 address characters before any SSH command is built
- added an audit check for the local validation guard

### Removed inline style allowance from CSP

Severity: low

The CSP still allowed inline styles because the docs page contained a small `<style>` block. Inline style is much lower risk than inline script, but removing it makes the policy easier to reason about and prevents future style-injection regressions.

Fix:

- moved docs page styles into `public/styles.css`
- changed CSP to `style-src 'self'`
- added audit checks that reject `<style>` blocks in HTML pages and `'unsafe-inline'` in CSP

### Validated forwarded client IP headers

Severity: medium

The app trusted forwarded client IP headers from loopback reverse-proxy connections, but accepted any non-empty string as the client key. If a proxy passed through a user-controlled forwarded header, an attacker could rotate arbitrary values and bypass per-client HTTP/WebSocket rate limiting.

Fix:

- parse forwarded header values as IP literals before trusting them
- ignore malformed forwarded values instead of using them as rate-limit keys
- normalize accepted forwarded addresses through Boost.Asio address parsing
- added an audit check for forwarded-address validation

### Bounded PostgreSQL migration reads

Severity: low

PostgreSQL migrations are local repo files, but the migration runner read each SQL file fully into memory without a size cap. A bad deployment artifact or accidental large file under `migrations/` could make startup unexpectedly expensive.

Fix:

- cap each migration file at 256 KiB
- cap migration discovery at 128 files
- fail persistence startup cleanly when those defensive bounds are exceeded
- added audit checks for migration bounds

### Bounded HTTP parser input

Severity: medium

The HTTP server only needs small `GET`, `HEAD`, and WebSocket upgrade requests, but the Beast request parser was used without explicit project-level header and body limits. Library defaults reduce risk, but explicit bounds make oversized requests predictable and auditable.

Fix:

- cap HTTP request bodies at 8 KiB before routing
- cap HTTP request headers at 16 KiB before routing
- keep oversized or malformed requests out of application handlers
- added audit checks for parser body and header bounds

### Bounded static file responses

Severity: low

Static assets are repo-controlled and currently small, but the file server read matching files fully into memory before responding. A bad artifact or accidental large file under `public/` could make static requests consume unnecessary memory.

Fix:

- cap static file reads at 2 MiB
- return `413 Payload Too Large` before reading oversized assets into memory
- added an audit check for the static file size guard

### Bounded `.env` parsing

Severity: low

The `.env` file is local operator configuration, but the startup parser accepted unbounded file and line sizes. A bad local artifact could make startup parse more data than intended before falling back to runtime defaults or environment overrides.

Fix:

- cap `.env` files at 64 KiB
- cap `.env` parsing at 512 lines and 4 KiB per line
- fail startup clearly for oversized `.env` input
- added audit checks for `.env` parser bounds

### Removed frontend `innerHTML` usage

Severity: low

The main client had one `innerHTML` assignment for the round-complete banner. The player name was escaped before insertion, so this was not an obvious exploitable XSS. Still, keeping user-controlled values away from HTML string construction is safer and easier to audit.

Fix:

- replaced the `innerHTML` assignment with DOM node construction and `textContent`
- added a security audit check that rejects `innerHTML` in app client scripts

### Hardened static file serving against symlink escape

Severity: low

The HTTP server already rejected suspicious paths such as `..`, `%`, backslashes, and double-slash targets. This protected normal path traversal attempts. However, static file serving did not canonicalize the final filesystem path, so a bad symlink inside `public/` could have pointed outside the static root if such a symlink was ever introduced by an operator or deployment mistake.

Fix:

- added canonical path containment validation before reading static files
- verified that a temporary `public/` symlink to `.env` returns `400` instead of serving content
- added a security audit check for the static root containment helper

## Verified Controls

### WebSocket protocol

- invalid JSON returns an error and increments protocol violation counters
- oversized WebSocket payloads are rejected before parsing
- unknown message types are rejected
- repeated invalid messages close the connection
- per-connection token bucket throttles message spam
- per-IP connection caps are enforced
- benchmark allowlist limits are separate from production defaults
- Origin checks reject bad or missing origins in production

### HTTP/API

- only `GET` and `HEAD` are accepted
- target URI length is capped
- parser header and body sizes are capped before request routing
- static file response size is capped before file reads
- dynamic endpoints are rate-limited
- room query filters are sanitized
- path traversal probes against `.env` return `400` or `404`
- security headers are applied by both app and Nginx

### Persistence

- user-controlled query values use parameterized PostgreSQL queries
- leaderboard and match limits are clamped
- persistence failures do not crash the app; JSON fallback remains available
- migration files are local repo files, not user-controlled input

### Frontend

- chat, leaderboard, events, player names, and match data render through `textContent`
- service worker does not cache `/ws`, `/api/`, `/health`, `/ready`, or `/metrics`
- CSP blocks third-party scripts and framing
- localStorage contains only non-secret UX preferences/name/room

### Deployment/runtime

- live process listens only on `127.0.0.1:18080`
- Nginx has WebSocket upgrade headers and long WS timeouts
- Nginx restricts `/metrics` and `/ready` to localhost
- Nginx uses HSTS and security headers
- Cloudflare real IP configuration exists globally
- systemd hardening exposure score: `1.3 OK`
- no Git commit/push automation is performed by the app scripts

## Checks Run

```bash
./scripts/security_audit.sh
npm audit --omit=dev
./scripts/build.sh && ctest --test-dir build --output-on-failure
./scripts/check.sh
./scripts/e2e.sh
```

Additional targeted checks:

```bash
# Static path traversal probes
curl http://127.0.0.1:18080/../../.env
curl http://127.0.0.1:18080/%2e%2e/%2e%2e/.env
curl http://127.0.0.1:18080//etc/passwd
curl http://127.0.0.1:18080/.env

# WebSocket Origin rejection
curl -H 'Connection: Upgrade' \
  -H 'Upgrade: websocket' \
  -H 'Sec-WebSocket-Version: 13' \
  -H 'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==' \
  -H 'Origin: https://evil.example' \
  http://127.0.0.1:18080/ws
```

Results:

- `security_audit.sh`: passed
- `npm audit --omit=dev`: 0 vulnerabilities
- C++ unit tests: passed
- local HTTP/metrics/security smoke: passed
- Playwright E2E/accessibility/responsive/PWA: 35 passed, 7 skipped
- temporary static symlink escape check: returned `400`
- bad/missing WebSocket Origin checks: returned `403`

## Residual Risks And Hardening TODOs

- Public `/health`, `/api/state`, `/api/stats`, `/api/rooms`, `/api/leaderboard`, and `/api/matches` are intentionally unauthenticated. They expose sanitized game/runtime metadata only, but they remain scrapeable public endpoints.
- Benchmark profile can significantly relax limits for allowlisted IPs. It should stay disabled except during controlled tests.
- `/api/stats` exposes operational counters. This is useful for the public demo, but a stricter production posture could move detailed stats behind localhost/Nginx-only access and keep a smaller public stats payload.
- CSP still allows inline styles because the current frontend uses
  stylesheet-driven UI plus some browser defaults. The configured
  analytics/Cloudflare origins also remain allowed until the associated
  telemetry is retired.
- There is no authentication model; private rooms are invite-by-link room codes, not access-controlled rooms.
- Independent integrity/health alert delivery has not yet been installed and
  synthetically tested; journald and access logs alone are evidence, not
  detection.

## Production isolation rollout — 2026-10-11

- Commits `0952c32`, `f34c428`, `7b2b06a`, `82d9744`, `cc7fa1a`, `4511c63`
  and `6f81ced` patch the high-severity `ws` advisory, make probes pipefail
  safe, split migration/runtime database behavior, eliminate the Ubuntu
  `libpqxx 7.10` clean-exit double-free, and add immutable deployment,
  least-privilege database, Nginx and incident-response contracts.
- Production runs release `6f81ceddc288-20261011T070453Z` from root-owned
  `/opt/vix-arena/releases`. The dedicated non-login `vixarena` process has
  zero effective capabilities, cannot see the checkout or write its release,
  is restricted to localhost networking and scores `1.3 OK`. A clean restart
  produced no warning-level journal entries.
- `vix_arena_migrate` owns the database and all five table/sequence relations.
  `vix_arena_app` can select and insert game records but cannot update, delete,
  write `schema_migrations` or perform DDL. `vix_arena_backup` can only read.
  The legacy `micu` role has no connect/schema/table access, no memberships, no
  owned database and no longer has PostgreSQL `CREATEDB`; its explicit host
  sudo exception was not changed.
- The public site and WebSocket passed; bad and missing WebSocket origins return
  `403`, public metrics return `403`, direct-origin HTTPS returns `403`, TRACE
  returns `405`, and five consecutive public requests returned `200`. Nginx now
  overwrites forwarding headers and enforces per-client request/connection
  limits behind the fail-closed Cloudflare peer allowlist.
- A read-only backup identity produced a mode-`0600` custom dump and checksum.
  The checksum and isolated restore passed with schema version `2`, zero matches
  and zero player rows; the scratch database was removed. The daily backup
  timer is active.
- Legacy dotenv/benchmark backups, JSON state and binary backups were moved
  without deletion into the root-only rollback directory after the state
  manifest matched `/var/lib/vix-arena` byte-for-byte. Rollback copy:
  `/home/micu/backups/service-migrations/vix-arena-20261011T070040Z`.

## Current Security Posture

VixArena is isolated as a public multiplayer demo behind Cloudflare and Nginx.
The largest remaining practical risks are independent detection/alerting,
provider/governance evidence, abuse/load management and intentionally public
observability, rather than an identified code-execution, SQL-injection, XSS or
cross-project secret path.
