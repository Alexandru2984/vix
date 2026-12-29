# VixArena product plan

Updated: 2026-12-29.

## Delivered

- Three modes with permanent public rooms, four courts, voting between rounds.
- Combos, golden star, double-points finish, three power-ups, emotes, analog and gamepad input.
- Client rewritten as modules with prediction and interpolation; new visual identity.
- English and Romanian from one source; phone layouts for portrait and landscape.
- Levels, unlockable patterns, achievements, daily challenges and streaks in the browser.
- Daily, weekly and all-time leaderboard; results that can be shared as an image.
- Private rooms with unguessable codes and invite links.
- Security review with fixes and regression tests, sanitizer builds, parallel CI.

## Next, in order of expected value

| Capability | What it needs first |
| --- | --- |
| Reserved names and seasons | A decision about accounts: sign-in method, data retention, deletion. Until then the leaderboard groups by name. |
| Reporting players | Someone who reads the reports. Muting works without it. |
| Weekly theme, such as one court with special rules | A server-side calendar; the mode list already allows it. |
| Replays of the last round | A bounded recording of snapshots and a decision on how long to keep it. |
| Privacy-friendly visit statistics | The owner's choice of tool; nothing is measured in the client today. |
| More languages | A dictionary next to `scripts/pages.ro.json` and `public/js/ro.js`. |

## Rules

- Do not load-test production; use loopback servers with temporary data.
- Personal progress is never presented as a server ranking.
- No accounts, payments or email without a concrete need and a data plan.
- Text checks are guardrails, not proof of security.
