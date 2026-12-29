# VixArena product plan

Updated: 2026-12-29.

## Delivered

- Three modes with permanent public rooms, four courts, voting between rounds.
- Combos, golden star, double-points finish, three power-ups, emotes, analog and gamepad input.
- Client rewritten as modules with prediction and interpolation; new visual identity.
- English and Romanian from one source; phone layouts for portrait and landscape.
- Levels, unlockable patterns, achievements, daily goals and streaks in the browser.
- Bots with four styles that adapt to the players in the room.
- Weekend events: ice, gold and turbo take turns.
- Reserved names with a player code instead of an account.
- A daily challenge with its own board, and links that challenge a friend to beat a score.
- Daily, weekly and all-time leaderboard; results that can be shared with an image.
- Private rooms with unguessable codes and invite links.
- Security review with fixes and regression tests, sanitizer builds, parallel CI.

## Next, in order of expected value

| Capability | What it needs first |
| --- | --- |
| Seasons on the main leaderboard | Results that carry the player code, so that a season belongs to a player and not to a name. |
| Releasing abandoned names | A rule for when a name counts as abandoned. Today the operator deletes it by hand. |
| Reporting players | Someone who reads the reports. Muting works without it. |
| Replays of the last round | A bounded recording of snapshots and a decision on how long to keep it. |
| Privacy-friendly visit statistics | The owner's choice of tool; nothing is measured in the client today. |
| More languages | A dictionary next to `scripts/pages.ro.json` and `public/js/ro.js`. |

## Rules

- Do not load-test production; use loopback servers with temporary data.
- Personal progress is never presented as a server ranking.
- No accounts, payments or email without a concrete need and a data plan.
- Text checks are guardrails, not proof of security.
