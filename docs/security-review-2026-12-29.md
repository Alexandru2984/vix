# VixArena security review

Date: 2026-12-29. Base revision: `ab0db19`. Scope: this repository, probes of the
previous release and of the fixed build on isolated loopback servers, and
read-only requests to the public site. No load or hostile input was sent to
production. Other applications on the host were not examined.

## Confirmed defects

Every item was reproduced against the previous build and retested on the fixed one.

| Severity | Finding | Fix |
| --- | --- | --- |
| High (availability) | A disconnected player kept its place for the whole reconnect grace period. One client that joined and dropped in a loop could fill a room and lock everybody out. | Disconnected players give way when a room is full, and joins have a token bucket per connection. |
| High (availability) | One address could open all private rooms with short-lived connections; abandoned rooms counted until the grace period ended. | `MAX_ROOMS_PER_IP` limits rooms per address. Rooms without connected people are evicted first. |
| Medium | Limits per address used the full IPv6 address. One /64 network, the usual allocation of a single customer, had practically unlimited connections. | IPv6 limits apply per /64. |
| Medium | Two players could use the same name, and invisible characters made names look identical or empty. | Names are unique within a room and must contain visible characters. |
| Medium (privacy) | `/api/matches` returned the codes of private rooms. The code is the only protection of such a room. | Codes are removed unless the request names the room. |
| Medium | Reconnecting reset the chat cooldown. | Chat has an additional budget per address. |
| Medium (reliability) | An exception in a network handler ended its worker thread, and enough of them stopped the server. | Workers log the error and continue. |
| Medium | Every leaderboard and history request ran an aggregate query, without a statement timeout. | Results are cached for five seconds; `statement_timeout` and a connection timeout are set. |
| Low | Sockets that never joined stayed open without limit. | They are closed after `UNJOINED_TIMEOUT_SECONDS`. |
| Low | Compression state used about 139 KiB of memory per connection. | Smaller windows; about 53 KiB measured. |
| Low | Idle tabs added a database row every round. | Only rounds that somebody played are stored, and only for the people who played. |

Three functional defects were found on the way and fixed: clients using deltas
never received events, spectators could not recover from a lost delta, and a delta
could overtake the first snapshot of a join, which cost an extra resync.

The text checks in `scripts/security_audit.sh` accepted missing files as clean.
They now fail, and cover inline handlers, inline styles and dynamic HTML or code
in the whole client.

## Verified controls

- Regression tests for the items above run in CI: unit tests, `security_regression.mjs`
  and `gameplay_regression.mjs`.
- The unit and live protocol tests also run under AddressSanitizer with
  UndefinedBehaviorSanitizer, and under ThreadSanitizer.
- Release builds use stack protection, checked standard library access and full RELRO.
- All text from other players reaches the page through `textContent`; a browser test sends markup through the chat.
- The application's CSP allows scripts, styles, fonts and connections from its own origin only, without inline code.
- New protocol fields are matched against closed lists and never echoed.
- `npm audit` reports no known advisories for the development dependencies. The client has no runtime dependencies.

## Remaining risks

- Names are not accounts. Anybody can play under a name from the leaderboard.
- A distributed attacker with many networks can still use up the global connection and room limits. That needs protection at the edge.
- The simulation prevents impossible moves, but not a program that plays well.
- System libraries (Boost, OpenSSL, libpq) are updated by the operating system and are not covered by `npm audit` or Dependabot.
- Private room codes appear in links. Whoever receives a link can enter.
