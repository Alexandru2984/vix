# VixArena

VixArena is a real-time 2D multiplayer arena deployed at `https://vix.micutu.com`. The backend is a C++20 Boost.Beast HTTP/WebSocket server with an authoritative in-memory game loop, bots, abilities, chat, objectives, and a browser canvas frontend.

The production service binds to `127.0.0.1` and is exposed through Nginx and Cloudflare. Operational endpoints such as `/ready` and `/metrics` are intended for localhost/Nginx-local access in production.

The HTTP rate limiter has a bounded table of 4,096 client identities and refuses
new identities while that table is full; idle entries expire after ten minutes.
`MAX_CONNECTIONS` caps accepted WebSocket connections across all addresses
(default 2,048, configurable from 1 to 65,536). The per-IP cap still applies.
Display-name and chat limits are byte budgets; Unicode characters are preserved
whole, and control/bidirectional formatting characters are removed.

## Player experience

- Responsive lobby with room invitations, live room discovery and leaderboard preview.
- Keyboard/touch play guide, fullscreen and a spectator camera that can follow
  the leader or cycle through players.
- Device-local personal best, points gained, completed rounds, wins and six
  achievements. Round IDs prevent duplicate milestones after resync/reload.
  These are personal milestones, not authenticated server rankings.
- Explicit leave releases the player immediately; transient disconnects retain
  the existing reconnect grace. Reconnect bearer tokens use tab-scoped session
  storage; preferences and personal progress use local storage with a fallback.
- Bounded offline asset cache and a connection-recovery page. Live APIs and
  arbitrary asset query strings are never cached.

The current delivery plan is [docs/PRODUCT_PLAN.md](docs/PRODUCT_PLAN.md).
The latest audit is [docs/security-review-2026-11-29.md](docs/security-review-2026-11-29.md).

## Validation and CI

Use Node.js 24 (`.node-version`) and `npm ci`. `npm test` runs the isolated
build/unit/smoke, security regression, browser-storage, dependency audit,
benchmark-tooling, browser and local load checks. Raw browser/load commands
default to test ports 18180/18280 instead of the production port.

For a focused browser check, use
`SKIP_BUILD=true ./scripts/e2e.sh e2e/seo.spec.ts --project=desktop` after building.
GitHub workflows pin actions by immutable commit, use Node 24, and also run the
isolated PostgreSQL startup-recovery drill. Dependabot covers npm and actions.

## Quick Start

```bash
git clone <repo-url> vix
cd vix
./scripts/check.sh
```

`scripts/check.sh` builds the project, runs the CTest suite, starts a temporary local server on a free localhost port, and verifies `/health`, `/api/state`, `/api/stats`, `/api/leaderboard`, `/api/matches`, `/metrics`, `/`, `/docs`, `/stats`, security headers, and WebSocket Origin rejection.

To build only:

```bash
./scripts/build.sh
```

The build script uses Ninja when available and falls back to Unix Makefiles. If an old CMake cache was configured with a generator that is not available on the machine, the script reconfigures the build directory.
By default, `libpqxx` is linked from the distribution's static archive while
`libpq` and the remaining system libraries stay dynamic. This avoids a known
clean-shutdown allocator mismatch in the Ubuntu `libpqxx 7.10` shared library.
Set `VIX_STATIC_LIBPQXX=OFF` only after a clean database-backed shutdown test on
the target platform.

## Run Locally

```bash
./scripts/build.sh
APP_HOST=127.0.0.1 APP_PORT=18080 ./build/vix-arena
```

Then open:

```text
http://127.0.0.1:18080
```

## Docker

```bash
docker compose up --build
```

Then open:

```text
http://127.0.0.1:18080
```

The container binds to `0.0.0.0` internally and publishes port `18080` by default. Override the host port with:

```bash
APP_PORT=18082 docker compose up --build
```

The Docker image uses a multi-stage build so the runtime layer contains the app binary, static assets, migrations, and required shared libraries without the compiler toolchain. It runs the app as non-root UID/GID `10001`. The compose profile uses a named `vix-data` volume for `/app/data`, drops Linux capabilities, prevents privilege escalation, and runs the container filesystem read-only except for the data volume and `/tmp`.

## CMake Presets

```bash
cmake --preset release
cmake --build --preset release
```

Available presets:

- `release`: Unix Makefiles, `build/`
- `debug`: Unix Makefiles, `build-debug/`
- `ninja-release`: Ninja, `build-ninja/`

## Tests

```bash
./scripts/check.sh
```

For the full local CI gate:

```bash
npm ci
npx playwright install chromium
./scripts/ci.sh
```

Browser and load checks can also be run independently:

```bash
./scripts/e2e.sh
./scripts/load_check.sh
```

For the C++ unit suite only:

```bash
./scripts/build.sh
ctest --test-dir build --output-on-failure
```

The current unit tests cover text validation, world bounds/collision/spawn behavior, protocol serialization, bad WebSocket payload handling, join flow, chat broadcast, rate limiting, and bot cleanup when the last human leaves.

## CI

GitHub Actions workflows live in `.github/workflows/`.

- `CI`: installs system dependencies and Node dependencies, builds Release with Ninja, runs CTest, starts temporary localhost servers, verifies HTTP endpoints, metrics, security headers, WebSocket Origin handling, benchmark report/gate tooling, browser E2E, responsive/mobile layout, accessibility, PWA metadata/service-worker behavior, and a short WebSocket load smoke test.
- `CodeQL`: builds the C++ application and runs GitHub CodeQL analysis on pushes, pull requests, weekly schedule, and manual dispatch.
- `Deploy VPS`: manual production deploy. It runs CI in GitHub, SSHes into the VPS, pulls the selected branch with `git pull --ff-only`, optionally runs full CI again on the VPS, validates Nginx, restarts `vix-arena.service`, verifies local HTTP/API health, confirms localhost-only binding, and checks WSS through local Nginx.

Dependabot is configured for weekly GitHub Actions updates in `.github/dependabot.yml`.

### Manual VPS Deploy Workflow

Add these repository secrets before using `Deploy VPS`:

- `VPS_HOST`: SSH hostname or IP for the VPS.
- `VPS_USER`: SSH user, normally `micu`.
- `VPS_PORT`: SSH port, normally `22`.
- `VPS_SSH_KEY`: private SSH key allowed to log in as `micu`.
- `VPS_KNOWN_HOSTS`: output of `ssh-keyscan -p <port> <host>` for strict host checking.

The VPS-side deploy script is `scripts/deploy_vps.sh`. It refuses a dirty worktree, does not commit or push code, and keeps a previous binary backup so it can restore the old service if post-restart checks fail.

## Environment

The app reads `.env` from the project root. Environment variables override `.env` values.
For startup safety, `.env` is capped at 64 KiB, 512 lines, and 4 KiB per line.

```bash
APP_HOST=127.0.0.1
APP_PORT=18080
WS_HOST=127.0.0.1
WS_PORT=18081
PUBLIC_URL=https://vix.micutu.com
ALLOWED_ORIGINS=https://vix.micutu.com,http://127.0.0.1:18080,http://localhost:18080
ALLOW_MISSING_ORIGIN=false
DATA_DIR=./data
DATABASE_URL=postgresql:///vix_arena
RUN_DATABASE_MIGRATIONS=true
MAX_PLAYERS_PER_ROOM=64
MAX_ACTIVE_ROOMS=128
MAX_CONNECTIONS_PER_IP=16
MAX_ROOMS_PER_IP=4
UNJOINED_TIMEOUT_SECONDS=60
WS_MESSAGE_BURST=36
WS_MESSAGE_REFILL_PER_SECOND=14
MAX_INVALID_MESSAGES_PER_CONNECTION=5
HTTP_RATE_LIMIT_BURST=180
HTTP_RATE_LIMIT_REFILL_PER_SECOND=12
BENCHMARK_SOURCE_IPS=
BENCHMARK_MAX_PLAYERS_PER_ROOM=256
BENCHMARK_MAX_CONNECTIONS_PER_IP=128
BENCHMARK_WS_MESSAGE_BURST=120
BENCHMARK_WS_MESSAGE_REFILL_PER_SECOND=60
BENCHMARK_HTTP_RATE_LIMIT_BURST=5000
BENCHMARK_HTTP_RATE_LIMIT_REFILL_PER_SECOND=1000
```

`APP_PORT` serves both HTTP and WebSocket traffic. The WebSocket endpoint is `/ws`.
`ALLOWED_ORIGINS` is a comma-separated browser Origin allowlist for WebSocket upgrades. Missing Origin headers are rejected by default with `ALLOW_MISSING_ORIGIN=false`; set it to `true` only for trusted non-browser clients that cannot send an Origin header.
`DATA_DIR` stores the JSON fallback leaderboard and match history in `vix-arena-state.json`.
`DATABASE_URL` enables PostgreSQL persistence for completed rounds, match participants, leaderboard reads, and match history reads. If PostgreSQL is missing or unavailable, the app logs the error and keeps serving from the JSON fallback instead of failing startup.
Production runs `vix-arena --migrate-only` with the database-owner credential
before starting the service, then sets `RUN_DATABASE_MIGRATIONS=false` for the
non-owner runtime role. With automatic migrations disabled, startup verifies
the existing schema before enabling PostgreSQL persistence.
The `MAX_CONNECTIONS_PER_IP`, `MAX_ACTIVE_ROOMS`, `WS_MESSAGE_*`, `MAX_INVALID_MESSAGES_PER_CONNECTION`, and `HTTP_RATE_LIMIT_*` values are runtime safety limits. Private rooms are capped globally by `MAX_ACTIVE_ROOMS` and empty private rooms are pruned after the last player leaves. `BENCHMARK_SOURCE_IPS` is a comma-separated allowlist of trusted benchmark IPs that receive the higher `BENCHMARK_*` limits while normal visitors keep the production defaults.

Production uses `DATA_DIR=/var/lib/vix-arena`; see
[docs/operations.md](docs/operations.md) for identities, releases, backups and
rollback.

Benchmark profile for source IP `81.181.166.237`:

```bash
BENCHMARK_SOURCE_IPS=81.181.166.237
BENCHMARK_MAX_PLAYERS_PER_ROOM=256
BENCHMARK_MAX_CONNECTIONS_PER_IP=128
BENCHMARK_WS_MESSAGE_BURST=120
BENCHMARK_WS_MESSAGE_REFILL_PER_SECOND=60
BENCHMARK_HTTP_RATE_LIMIT_BURST=5000
BENCHMARK_HTTP_RATE_LIMIT_REFILL_PER_SECOND=1000
```

For repeatable benchmarks:

```bash
# On the Vix VPS, enable/disable the temporary allowlist profile:
scripts/benchmark_profile.sh enable 81.181.166.237
scripts/benchmark_profile.sh status
scripts/benchmark_profile.sh disable

# From the benchmark VPS, run the whole flow in one command if it can SSH to the Vix VPS:
SOURCE_IP=81.181.166.237 ORIGIN_SSH=micu@<origin-ip> TARGET=https://vix.micutu.com scripts/benchmark_one_step.sh

# The same flow with a local performance gate:
SOURCE_IP=81.181.166.237 \
ORIGIN_SSH=micu@<origin-ip> \
TARGET=https://vix.micutu.com \
RUN_BENCHMARK_GATE=true \
BENCH_GATE_MIN_HTTP_RPS=8000 \
BENCH_GATE_MIN_WS_CLIENTS=200 \
BENCH_GATE_MAX_WS_P95_MS=300 \
scripts/benchmark_one_step.sh

# One-step extreme profile:
SOURCE_IP=81.181.166.237 \
ORIGIN_SSH=micu@<origin-ip> \
TARGET=https://vix.micutu.com \
BENCHMARK_SUITE=extreme \
RUN_BENCHMARK_GATE=true \
BENCH_GATE_MIN_HTTP_RPS=12000 \
BENCH_GATE_MIN_WS_CLIENTS=500 \
BENCH_GATE_MAX_WS_P95_MS=350 \
scripts/benchmark_one_step.sh

# Or run just the local load suite from the benchmark VPS:
TARGET=https://vix.micutu.com DURATION_SECONDS=60 WS_CLIENTS_HIGH=200 WS_ROOMS_HIGH=4 scripts/benchmark_suite.sh

# Heavier stress profile. Run this enable command on the Vix VPS first:
BENCHMARK_MAX_CONNECTIONS_PER_IP=1024 \
BENCHMARK_MAX_PLAYERS_PER_ROOM=512 \
BENCHMARK_WS_MESSAGE_BURST=1200 \
BENCHMARK_WS_MESSAGE_REFILL_PER_SECOND=600 \
BENCHMARK_HTTP_RATE_LIMIT_BURST=50000 \
BENCHMARK_HTTP_RATE_LIMIT_REFILL_PER_SECOND=30000 \
scripts/benchmark_profile.sh enable 81.181.166.237

# Then run this from the benchmark VPS:
TARGET=https://vix.micutu.com \
ORIGIN_IP=<origin-ip> \
DURATION_SECONDS=90 \
WRK_SPIKE_CONNECTIONS=600 \
WS_SHARDED_CLIENTS=500 \
WS_SHARDED_ROOMS=10 \
scripts/benchmark_extreme.sh
```

See [BENCHMARK.md](BENCHMARK.md) for measured HTTP/WebSocket results, interpretation notes, and the current CV-ready benchmark wording. See [SECURITY_AUDIT.md](SECURITY_AUDIT.md) for the latest practical security review.

## Features

- Server-authoritative movement, bounds, obstacles, scoring, pickups, powerups, hazards, and abilities.
- 20 ticks/sec authoritative game loop.
- WebSocket protocol for join, input, abilities, chat, ping/pong, snapshots, resync, spectating, and session resume.
- Full and delta snapshots (`snapshot_delta`) with per-client baseline negotiation and optional `permessage-deflate` compression.
- Session resume: dropped players stay detached within a grace period and reclaim their slot and score with a bearer resume token.
- Spectator mode: join read-only to watch a room live; the client camera trails the current leader.
- Dash-to-bump combat: dashing into a rival knocks them back and steals points, with brief post-bump protection.
- Bots fill the arena for solo play when humans are connected.
- Contested control zone, danger zones, Orb Run mini quest, leaderboard, lobby leaderboard preview, round summary overlay, minimap, event feed, room browser, objective markers, and score feedback.
- Responsive browser frontend with canvas rendering, interpolation, keyboard controls, touch joystick, chat, click-to-mute, settings drawer, HUD, FPS/snapshot-rate indicators, and connection metrics.
- Reduced-effects mode for lower-motion or lower-power clients.
- Server-shutdown notice so clients show a restart banner instead of churning reconnects.
- PWA metadata, app icons, and a conservative service worker for static assets without caching live API/WebSocket traffic.
- PostgreSQL-backed leaderboard and recent match history, with JSON-on-disk fallback.
- Public stats page for runtime counters, leaderboard, and recent matches.
- HTTP endpoints for health, public state, runtime stats, leaderboard, match history, docs, and static frontend files.
- Prometheus-style `/metrics` endpoint with connection, message, tick-duration, gameplay, and rejection counters.

## Stack

- C++20
- Boost.Beast / Boost.Asio
- nlohmann/json
- PostgreSQL
- libpqxx
- CMake
- Browser canvas frontend
- Playwright browser E2E, accessibility, responsive, PWA, and WebSocket load checks
- systemd service
- Nginx reverse proxy
- Certbot TLS
- Cloudflare in front of the VPS

## Architecture

```text
Browser
  | HTTPS + WSS
Cloudflare
  |
Nginx
  | localhost proxy
vix-arena C++ server
  |-- HTTP routes: /, /stats, /docs, /health, /ready, /api/state, /api/stats, /api/rooms, /api/leaderboard, /api/matches, /metrics
  |-- WebSocket route: /ws
  |-- authoritative game loop
  |-- in-memory players, bots, pickups, rounds, chat history
  |-- PostgreSQL persistence for completed matches and leaderboard aggregation
  |-- JSON fallback state file when DATABASE_URL is not configured or DB is unavailable
```

## WebSocket Protocol

Detailed protocol notes live in [docs/protocol.md](docs/protocol.md).

Client messages:

```json
{"type":"join","name":"Micu","protocolVersion":2,"supports":["snapshot_delta"]}
{"type":"join","name":"Micu","room":"duel-room","protocolVersion":2,"supports":["snapshot_delta"]}
{"type":"input","up":true,"down":false,"left":false,"right":true,"seq":123}
{"type":"ability","ability":"dash"}
{"type":"ability","ability":"shield"}
{"type":"ability","ability":"magnet"}
{"type":"chat","message":"salut"}
{"type":"ping","t":1710000000000}
```

Server messages:

```json
{"type":"welcome","protocolVersion":2,"serverTimeMs":1779035000000,"id":"p-1","room":"duel-room","features":["snapshot_delta"],"world":{"width":2000,"height":1200,"obstacles":[]}}
{"type":"snapshot","protocolVersion":2,"snapshotId":1,"baseSnapshotId":null,"tick":1,"full":true,"serverTimeMs":1779035000050,"players":[],"orbs":[],"powerups":[],"hazards":[{"id":"h-1","x":520,"y":760,"radius":46,"penaltyPerSecond":3,"color":"#ff5c8a"}],"controlZone":{"x":1000,"y":600,"radius":150,"pointsPerSecond":2},"round":{"number":1,"phase":"active","secondsRemaining":180},"events":[]}
{"type":"snapshot_delta","protocolVersion":2,"snapshotId":2,"baseSnapshotId":1,"tick":2,"full":false,"serverTimeMs":1779035000100,"players":[],"removedPlayers":[],"orbs":[],"removedOrbs":[],"powerups":[],"removedPowerups":[],"hazards":[],"removedHazards":[],"events":[],"removedEvents":[]}
{"type":"chat","from":"Micu","message":"salut","timestamp":"2026-05-03T17:00:00Z"}
{"type":"player_joined","id":"p-1","name":"Micu"}
{"type":"player_left","id":"p-1"}
{"type":"pong","t":1710000000000}
```

## API

- `GET /health`: service status, player counts, uptime.
- `GET /ready`: readiness status, including PostgreSQL configuration and schema version. In production Nginx allows this endpoint only from localhost.
- `GET /api/state`: public game state, world metadata, pickups, hazards, round, events. Add `?room=duel-room` when you already know a room code and want that room's live state.
- `GET /api/stats`: operational counters. Add `?room=duel-room` for live player/round counts scoped to a known room while keeping process-level counters visible.
- `GET /api/rooms`: active room summary used by the lobby room browser. Public is listed by code; invite-by-link room codes are hidden and exposed only as aggregate counts.
- `GET /api/leaderboard`: persistent top players sorted by wins, best score, total score, and name. Add `?room=duel-room` for a room-scoped board. Uses PostgreSQL when enabled.
- `GET /api/matches`: recent persisted round results. Add `?room=duel-room` for room-scoped history. Uses PostgreSQL when enabled.
- `GET /metrics`: Prometheus text metrics. In production Nginx allows this endpoint only from localhost.
- `GET /stats`: public stats page with leaderboard and match history.
- `GET /docs`: browser documentation page.
- `GET /`: game frontend.

## Observability

`/metrics` returns Prometheus text format:

```bash
curl -fsS http://127.0.0.1:18080/metrics
```

Current metrics include:

- process health and uptime
- current humans, bots, and total connected players
- WebSocket messages and bytes received/sent
- HTTP responses by status class, dynamic HTTP requests, and HTTP rate-limit rejections
- active WebSocket connections, distinct remote addresses, rejected connections, and protocol violations
- full snapshots, delta snapshots, and snapshot bytes sent
- rejected messages, rate-limit rejections, and send failures
- authoritative tick count and recent tick duration p50/p95/p99/max
- accepted chat messages, pickups, quests, rounds, control-zone points, and hazard damage
- persistent leaderboard and match history entry counts
- PostgreSQL configured/enabled status, schema version, queued writes, saved matches, and failed writes

Startup and fatal startup errors are emitted as single-line JSON logs for systemd/journal ingestion.

## Production

Service name:

```bash
vix-arena.service
```

Common commands:

```bash
sudo systemctl status vix-arena.service
sudo journalctl -u vix-arena.service -n 100 --no-pager
sudo systemctl restart vix-arena.service
```

Deploy verification:

```bash
./scripts/deploy_check.sh
```

`deploy_check.sh` requires local health to pass and reports public Cloudflare/routing issues as warnings.

PostgreSQL schema:

```bash
psql "$DATABASE_URL" -f migrations/001_initial.sql
psql "$DATABASE_URL" -c '\dt vix_*'
```

The application also runs pending `migrations/*.sql` files automatically on startup when `DATABASE_URL` is set. Applied versions are tracked in `schema_migrations`.

## Security Notes

- The production app binds only to localhost.
- Nginx handles the public TLS endpoint.
- Nginx restricts `/ready` and `/metrics` to localhost access and hides duplicated upstream security headers.
- WebSocket browser Origins are checked against `ALLOWED_ORIGINS` and `PUBLIC_URL`.
- Missing WebSocket Origin headers are rejected in production.
- WebSocket connections are capped per remote address before entering the arena.
- WebSocket messages use a per-connection token bucket to reduce spam bursts.
- Repeated invalid WebSocket protocol messages close the connection.
- HTTP request headers and bodies are bounded before routing.
- Static file responses are size-capped before file reads.
- Dynamic HTTP endpoints use a lightweight per-client token bucket rate limit.
- Per-client WebSocket outboxes are capped to avoid unbounded memory growth.
- Danger-zone damage is computed server-side and shield immunity is enforced server-side.
- The app handles `SIGTERM`/`SIGINT` for graceful shutdown under a hardened systemd unit with no Linux capabilities, `NoNewPrivileges`, `ProtectSystem=strict`, namespace restrictions, syscall filtering, hidden process visibility, and write access limited to `/home/micu/vix/data`.
- HTTP responses include baseline security headers: CSP, `X-Content-Type-Options`, `X-Frame-Options`, `Referrer-Policy`, and `Permissions-Policy`.
- Display names and chat messages are length-limited and cleaned of control characters.
- WebSocket payload size is capped before JSON parsing.
- Public room discovery does not leak invite-by-link room codes.
- Invalid JSON and unknown message types are rejected.
- Chat and input messages are throttled per connection.
- Player movement, ability cooldowns, pickups, and scoring are server-authoritative.
- No shell execution, user file paths, direct user database access, or arbitrary code execution is exposed.
- Database writes are parameterized through libpqxx and happen from a bounded background queue at round end, not on every tick.

## Current Limitations

- Private rooms are invite-by-link room codes, not password-protected rooms.
- CI is active for build, smoke, security audit, browser E2E, responsive/mobile checks, accessibility, PWA checks, client performance HUD checks, load smoke, and CodeQL.
- PostgreSQL persistence tracks completed rounds and participant stats, not full accounts or long-term player identity.
- No binary protocol yet.
- Horizontal scaling would require external state or pub/sub.
