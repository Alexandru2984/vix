# VixArena

VixArena is a free multiplayer browser game with three-minute rounds, playable at [vix.micutu.com](https://vix.micutu.com). Players collect balls, dash into rivals to steal points and fight for a zone or a crown. The server is written in C++20 on Boost.Beast and simulates everything; the client is plain JavaScript on a canvas, without a build step.

## The game

- **Modes:** Rush (free for all with a moving zone), Crown (hold the crown for points) and Teams (Coral against Sky). Each has a permanent public room.
- **Courts:** four maps. Players vote for the next one between rounds.
- **Moves:** dash, shield and magnet, plus speed, double-points and freeze power-ups, combos, a golden star and a double-points finish.
- **Daily challenge:** one court per day, the same for everybody, against bots. The first round counts for the board of the day, the rest is practice.
- **Beat my score:** every finished round can be sent as a link that opens the same court with the score to beat.
- **Reserved names:** a name can be kept with a secret player code that stays in the browser. There are no accounts.
- **Friends:** private rooms with an unguessable code and a share link, chat, emotes and spectating.
- **Progress:** levels, unlockable patterns, twelve achievements and three goals a day. All of it stays in the player's browser and is separate from the server leaderboard.
- **Bots** fill quiet rooms up to four players. They are marked in the standings and never enter the leaderboard.
- **Everywhere:** keyboard, touch, gamepad; portrait and landscape phones; English and Romanian; installable as an app.

## Repository

| Path | Contents |
| --- | --- |
| `src/` | Server. `GameServer.cpp` handles sessions and messages, `GameSimulation.cpp` the rules, `GameBots.cpp` the bots, `GameChallenges.cpp` the daily challenge, shared scores and reserved names, `GameSnapshots.cpp` state for clients, `GameHistory.cpp`, `Records.cpp` and `Persistence.cpp` what is remembered, `main.cpp` HTTP and configuration. |
| `public/js/` | Client modules. `match.js` predicts and interpolates, `render.js` draws, `hud.js`, `lobby.js` and `daily.js` own the interface, `player.js` the player code, `progress.js` the personal profile. |
| `public/ro.html` | Generated from `public/index.html` and `scripts/pages.ro.json` by `node scripts/build_pages.mjs`. |
| `migrations/` | Forward-only PostgreSQL migrations. |
| `tests/`, `e2e/`, `scripts/*_regression.mjs` | Unit, browser and live protocol tests. |
| `docs/` | [Protocol](docs/protocol.md), [operations](docs/operations.md), [incident response](docs/incident-response.md), [security review](docs/security-review-2026-12-29.md), [plan](docs/PRODUCT_PLAN.md). |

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

Use Node.js 24 (`.node-version`).

```bash
npm ci
npx playwright install chromium
npm test
```

`npm test` runs everything below in sequence. Each part also works alone; the tests start their own servers on loopback ports with temporary data.

| Command | Covers |
| --- | --- |
| `./scripts/check.sh` | Build, C++ unit tests, HTTP endpoints and headers |
| `npm run test:unit` | Client logic, translations, page metadata, referenced files |
| `npm run test:security` | Connection limits, rate limiting, Unicode, response headers |
| `node scripts/gameplay_regression.mjs` | Real rounds of every mode through the protocol; `TEST_DATABASE_URL` adds a disposable PostgreSQL database |
| `SKIP_BUILD=true ./scripts/e2e.sh` | Playwright on desktop, portrait and landscape, with axe accessibility checks; accepts Playwright arguments |
| `SKIP_BUILD=true ./scripts/load_check.sh` | Short local WebSocket load |
| `./scripts/security_audit.sh` | Guardrails for configuration and source |

For sanitizer builds pass `-DVIX_SANITIZE=address,undefined` or `-DVIX_SANITIZE=thread` to CMake and point `BUILD_DIR` at the result.

## CI

- `CI` runs the server checks, client checks, three browser projects, two sanitizer builds and the container image in parallel. The job `Build, test, smoke, audit` passes only when all of them did and is required for `main`.
- `CodeQL` analyses the C++ code, the JavaScript code and the workflows.
- `Deploy VPS` is started by hand. It repeats the checks, then runs `scripts/deploy_vps.sh` on the server; see [docs/operations.md](docs/operations.md). It needs the secrets `VPS_HOST`, `VPS_USER`, `VPS_PORT`, `VPS_SSH_KEY` and `VPS_KNOWN_HOSTS`.
- Dependabot updates npm packages, actions and the container base weekly. Actions are pinned by commit.

## Environment

The app reads `.env` from the project root. Environment variables override `.env` values.
For startup safety, `.env` is capped at 64 KiB, 512 lines, and 4 KiB per line.

```bash
APP_HOST=127.0.0.1
APP_PORT=18080
PUBLIC_URL=https://vix.micutu.com
ALLOWED_ORIGINS=https://vix.micutu.com,http://127.0.0.1:18080,http://localhost:18080
ALLOW_MISSING_ORIGIN=false
DATA_DIR=./data
DATABASE_URL=postgresql:///vix_arena
RUN_DATABASE_MIGRATIONS=true
ROUND_SECONDS=180
INTERMISSION_SECONDS=12
WEEKLY_EVENT=auto
RESUME_GRACE_SECONDS=45
MAX_PLAYERS_PER_ROOM=64
MAX_ACTIVE_ROOMS=128
MAX_CONNECTIONS=2048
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
The `MAX_*`, `UNJOINED_TIMEOUT_SECONDS`, `WS_MESSAGE_*` and `HTTP_RATE_LIMIT_*` values are safety limits. An IPv6 /64 network counts as one address. Private rooms are capped globally by `MAX_ACTIVE_ROOMS` and per address by `MAX_ROOMS_PER_IP`, and disappear after the last player leaves. Sockets that never join a room are closed after `UNJOINED_TIMEOUT_SECONDS`. `BENCHMARK_SOURCE_IPS` is a comma-separated allowlist of trusted benchmark IPs that receive the higher `BENCHMARK_*` limits while normal visitors keep the production defaults.

Production uses `DATA_DIR=/var/lib/vix-arena`; see
[docs/operations.md](docs/operations.md) for identities, releases, backups and
rollback.

Benchmark profile for a load generator at `203.0.113.10` (a documentation address; use your own):

```bash
BENCHMARK_SOURCE_IPS=203.0.113.10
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
scripts/benchmark_profile.sh enable 203.0.113.10
scripts/benchmark_profile.sh status
scripts/benchmark_profile.sh disable

# From the benchmark VPS, run the whole flow in one command if it can SSH to the Vix VPS:
SOURCE_IP=203.0.113.10 ORIGIN_SSH=micu@<origin-ip> TARGET=https://vix.micutu.com scripts/benchmark_one_step.sh

# The same flow with a local performance gate:
SOURCE_IP=203.0.113.10 \
ORIGIN_SSH=micu@<origin-ip> \
TARGET=https://vix.micutu.com \
RUN_BENCHMARK_GATE=true \
BENCH_GATE_MIN_HTTP_RPS=8000 \
BENCH_GATE_MIN_WS_CLIENTS=200 \
BENCH_GATE_MAX_WS_P95_MS=300 \
scripts/benchmark_one_step.sh

# One-step extreme profile:
SOURCE_IP=203.0.113.10 \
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
scripts/benchmark_profile.sh enable 203.0.113.10

# Then run this from the benchmark VPS:
TARGET=https://vix.micutu.com \
ORIGIN_IP=<origin-ip> \
DURATION_SECONDS=90 \
WRK_SPIKE_CONNECTIONS=600 \
WS_SHARDED_CLIENTS=500 \
WS_SHARDED_ROOMS=10 \
scripts/benchmark_extreme.sh
```

See [BENCHMARK.md](BENCHMARK.md) for measured HTTP/WebSocket results, interpretation notes, and the current CV-ready benchmark wording. See [SECURITY_AUDIT.md](SECURITY_AUDIT.md) for the security reviews.

## Architecture

```text
Browser
  | HTTPS + WSS
Cloudflare
  |
Nginx
  | localhost proxy
vix-arena C++ server
  |-- HTTP: pages, JSON API, health, readiness, metrics
  |-- WebSocket: /ws
  |-- authoritative game loop
  |-- in-memory players, bots, pickups, rounds, chat history
  |-- PostgreSQL persistence for completed matches and leaderboard aggregation
  |-- JSON fallback state file when DATABASE_URL is not configured or DB is unavailable
```

## API

- `GET /health`: service status, player counts, uptime.
- `GET /ready`: readiness, including PostgreSQL and schema version. Localhost only in production.
- `GET /api/state`: live state of the public room; add `?room=CODE` for a room whose code you know.
- `GET /api/stats`: runtime counters, optionally scoped with `?room=CODE`.
- `GET /api/rooms`: public rooms with mode and player counts. Private rooms appear only as a total.
- `GET /api/leaderboard`: players by wins, best score and total score. `period` is `day`, `week` or `all`; `room` limits it to one room.
- `GET /api/matches`: recent rounds. Codes of private rooms are removed unless the request names the room.
- `GET /metrics`: Prometheus metrics. Localhost only in production.

The WebSocket protocol at `/ws` is described in [docs/protocol.md](docs/protocol.md).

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

Pending `migrations/*.sql` files run on startup when `DATABASE_URL` is set, unless `RUN_DATABASE_MIGRATIONS=false`. Production applies them separately before switching releases. Applied versions are tracked in `schema_migrations`.

## Security Notes

- The production app binds only to localhost.
- Nginx handles the public TLS endpoint.
- Nginx restricts `/ready` and `/metrics` to localhost access and hides duplicated upstream security headers.
- WebSocket browser Origins are checked against `ALLOWED_ORIGINS` and `PUBLIC_URL`.
- Missing WebSocket Origin headers are rejected in production.
- WebSocket connections are capped per remote address before entering the arena.
- WebSocket messages use a per-connection token bucket to reduce spam bursts.
- Repeated invalid WebSocket protocol messages close the connection.
- Joins and chat have their own token bucket per connection, names are unique within a room, and vocabularies such as skins, emotes and maps are closed lists.
- HTTP request headers and bodies are bounded before routing.
- Static file responses are size-capped before file reads.
- Dynamic HTTP endpoints use a lightweight per-client token bucket rate limit.
- Per-client WebSocket outboxes are capped to avoid unbounded memory growth.
- Danger-zone damage is computed server-side and shield immunity is enforced server-side.
- The app handles `SIGTERM`/`SIGINT` for graceful shutdown under a hardened systemd unit with no Linux capabilities, `NoNewPrivileges`, `ProtectSystem=strict`, namespace restrictions, syscall filtering, hidden process visibility, and write access limited to its data directory.
- HTTP responses include baseline security headers: CSP, `X-Content-Type-Options`, `X-Frame-Options`, `Referrer-Policy`, and `Permissions-Policy`.
- Display names and chat messages are length-limited and cleaned of control characters.
- WebSocket payload size is capped before JSON parsing.
- Public room discovery does not leak invite-by-link room codes.
- Invalid JSON and unknown message types are rejected.
- Chat and input messages are throttled per connection.
- Player movement, ability cooldowns, pickups, and scoring are server-authoritative.
- No shell execution, user file paths, direct user database access, or arbitrary code execution is exposed.
- Database writes are parameterized through libpqxx and happen from a bounded background queue at round end, not on every tick.

## Limitations

- A private room is protected by its code only; anyone who has the code can enter.
- There are no accounts. Names are not reserved, so the leaderboard groups results by name.
- State lives in one process. Horizontal scaling would need shared state.
- Snapshots are JSON, not a binary format.
