# VixArena protocol

Protocol version `2`: JSON messages over a WebSocket at `/ws`. The browser `Origin` must be on the server's allowlist. A message may be at most 4096 bytes.

Clients must ignore unknown fields and unknown message types. Fields are only added within a version, so the first clients still work.

## Joining

```json
{"type":"join","name":"Ana","room":"public","mode":"rush","color":3,"skin":"ring",
 "protocolVersion":2,"supports":["snapshot_delta"]}
```

| Field | Meaning |
| --- | --- |
| `name` | At most 18 bytes of UTF-8. Control, bidirectional and invisible characters are removed. A name already used in the room gets a suffix. |
| `room` | `a-z 0-9 _ -`, at most 24 characters; default `public`. The rooms `public`, `public-crown` and `public-teams` always exist. Any other code opens a private room. |
| `mode` | `rush`, `crown` or `teams`. Only the player who opens a private room decides it. |
| `color`, `skin` | Index into the ten player colours and one of `plain ring split stripes star bolt fox target`. Colours already taken in the room are replaced; teams use the team colour. |
| `spectate` | `true` to watch without playing. |
| `key` | Player code, see [Player codes](#player-codes). Optional. |
| `challenge` | `daily` or the id of a shared score. Opens a run instead of a room, see [Runs](#runs). |
| `resume` | Token from an earlier `welcome`, see below. |
| `supports` | `["snapshot_delta"]` enables deltas. |

The answer is `welcome`:

```json
{"type":"welcome","protocolVersion":2,"serverTimeMs":1798536439311,"id":"p-1","room":"public","mode":"rush",
 "resumeToken":"99ba...","features":["snapshot_delta"],
 "maps":[{"id":"center","name":"Center Court","width":2000,"height":1200,"obstacles":[{"x":420,"y":260,"w":240,"h":80}]}],
 "world":{"id":"center","...":"the current map"},
 "rules":{"playerRadius":18,"speed":235,"boostMultiplier":1.55,"frostMultiplier":0.55,"crownMultiplier":0.92,
          "magnetRadius":210,"dashDistance":170,"dashCooldownMs":2600,"shieldCooldownMs":10000,"magnetCooldownMs":12000,
          "iceGrip":2.4,"turboDashCooldownMs":1300}}
```

`rules` holds what a client needs to predict its own movement. On ice (`round.event` is `ice`) the velocity approaches the wanted one by the share `1 - exp(-iceGrip * dt)`, players carry `vx` and `vy`, and walls stop them. During `turbo` the dash cooldown is `turboDashCooldownMs`. A refused join is answered with `error`: `arena full`, `too many active rooms`, `too many rooms from your network`, `too many spectators`, `joining too fast`, `name reserved` or `challenge not found`.

### Resuming

When a connection drops, the player disappears from the court but keeps the place and score for `RESUME_GRACE_SECONDS` (45). A `join` for the same room with `resume` set to the token takes the player over again and is answered with `"resumed":true`. The token is a secret for that one player; the reference client keeps it in tab storage.

### Spectators

A spectator's `welcome` carries `"spectator":true` and no `id` or `resumeToken`. Spectators receive everything players do; their input, abilities, emotes, votes and chat are ignored. An ordinary `join` on the same connection turns a spectator into a player.

### Player codes

A client may identify its player with a random code: twenty characters of Crockford's base 32 (`0-9 A-Z` without `I L O U`), a hundred bits. Dashes, spaces and case are ignored. The server keeps only the SHA-256 digest of a code, and only for reserved names and results of the daily challenge.

```json
{"type":"reserve_name","name":"Ana","key":"7KQ2M-9XPDT-VHC4N-R8WB3"}
```

This works before joining as well. The answer is `{"type":"name_reserved","name":"Ana"}` or one of the errors `name reserved` (by somebody else), `name cannot be reserved`, `too many reserved names` and `reservations unavailable`. From then on a join with this name needs the code. Names that differ only in case, spaces, punctuation or look-alike letters count as the same. A code holds at most three names.

### Runs

A run is a room for one person and three bots on a court that is the same for everybody: map, mode, balls, power-ups, hazards, bots and starting places follow from a seed. Bots play on the middle level and weekend rules do not apply. Nobody can enter or watch a run.

`"challenge":"daily"` opens the challenge of the current day (UTC). The first round of a player code counts for the day's board, all others are practice; leaving early ends the attempt with the points made so far. `"challenge":"<id>"` opens the court of a shared score.

`round.run` describes the run: `official` tells whether this round counts, `day` is set for daily challenges, and `target` holds `name` and `score` of the result to beat. `results.run` adds `id`, `rank` and `players` after an official round.

## Client messages

```json
{"type":"input","ax":0.5,"ay":-1,"seq":42}
{"type":"ability","ability":"dash"}
{"type":"emote","emote":"gg"}
{"type":"vote","map":"harbor"}
{"type":"chat","message":"salut"}
{"type":"ping","t":1710000000000}
{"type":"resync"}
{"type":"share"}
{"type":"replay"}
{"type":"leave"}
```

- `input`: a direction with an analog length of at most 1. It stays in force until the next one. The older form with `up`, `down`, `left` and `right` booleans is still accepted. `seq` returns as `inputSeq` in snapshots.
- `ability`: `dash`, `shield` or `magnet`.
- `emote`: `hi`, `gg`, `nice`, `oops`, `help` or `catch`; one per second.
- `vote`: a map from `round.votes`, during the intermission. The last vote counts.
- `chat`: at most 220 bytes, one per 800 ms, with a shared budget per address.
- `share`: during the intermission, publishes the own result under an id that others can challenge. Answered with `{"type":"shared","id":"brphn6wabg"}`; the link is `/?challenge=<id>` and works for 30 days.
- `replay`: ends the intermission of a run at once.
- `leave`: frees the place at once and is answered with `left`. The connection stays open for another `join`.

Connections that never join are closed after `UNJOINED_TIMEOUT_SECONDS`, and repeated invalid messages close the connection.

## State

The first state is always a full `snapshot`:

```json
{"type":"snapshot","full":true,"protocolVersion":2,"snapshotId":21,"baseSnapshotId":null,"tick":23,
 "serverTimeMs":1798536440339,"serverTime":"2026-12-29T09:27:20Z","room":"public",
 "players":[{"id":"p-1","name":"Ana","x":1813.3,"y":1158.3,"color":"#ff5a4e","skin":"ring","score":0,"bot":false,
             "inputSeq":0,"abilities":{"dashCooldownMs":2167},"quest":{"name":"Orb Run","progress":0,"goal":3,"reward":20}}],
 "orbs":[{"id":"o-1","x":1788,"y":284.2,"value":15,"color":"#ffffff"}],
 "powerups":[{"id":"u-1","kind":"frost","x":669.9,"y":626.9,"durationSeconds":3,"color":"#8fe9ff"}],
 "hazards":[{"id":"h-1","x":192.3,"y":989.2,"radius":46,"penaltyPerSecond":3,"color":"#ff5c8a"}],
 "controlZone":{"x":1000,"y":600,"radius":150,"pointsPerSecond":2},
 "crown":null,"results":null,
 "round":{"id":"397e...","number":1,"mode":"rush","map":"center","phase":"active","secondsRemaining":172,
          "durationSeconds":180,"intermissionSeconds":12,"lastWinner":{"id":"","name":"No winner yet","score":0}},
 "events":[{"id":1,"type":"join","actorId":"p-1","actor":"Ana","text":"Ana joined the arena","timestamp":"2026-12-29T09:27:19Z"}]}
```

- Players: `team` (0 or 1) in Teams, `combo` while one is running, and the remaining milliseconds of effects in `boostMs`, `doubleMs`, `slowMs` and `abilities`. Fields for effects that are not running are left out. Bots carry their `style`: `collector`, `thief`, `guardian` or `hunter`.
- `powerups[].kind`: `speed`, `double` or `frost`. The golden star is an orb with `"golden":true`.
- `controlZone` is `null` in Crown; `crown` is `null` in the other modes and otherwise `{"holder":"p-1"}` or, while it lies on the court, `{"holder":null,"x":1000,"y":600}`.
- `round.id` is unique and stable across reconnects. `round.botLevel` (0 to 2) is the strength of the bots, which follows the best human in the room. `round.event` is the weekend rule, if any: `ice`, `gold` or `turbo`. `round.frenzy` marks the double-points finish, `round.teams` holds both team scores, `round.votes` the vote count per map during the intermission.
- `results` is set during the intermission: `standings` with one row per player (`score`, `orbs`, `steals`, `zone`, `crown`, `winner`) and `awards` with the keys `collector`, `thief`, `crown` and `zone`.
- `events[].type`: `join`, `rejoin`, `bump`, `crown`, `crown_steal`, `golden`, `golden_taken`, `zone_move`, `frenzy`, `quest`, `powerup`, `hazard`, `bots_up`, `bots_down`, `round_start`, `round_end`. `actor`, `actorId`, `target` and `value` let clients build their own text; `text` is an English fallback.

### Deltas

With `snapshot_delta` negotiated, later states arrive as deltas whenever that is smaller:

```json
{"type":"snapshot_delta","full":false,"snapshotId":22,"baseSnapshotId":21,"tick":24,"serverTimeMs":1798536440389,
 "players":[],"removedPlayers":[],"orbs":[],"removedOrbs":[],"powerups":[],"removedPowerups":[],
 "hazards":[],"removedHazards":[],"events":[],"removedEvents":[]}
```

Lists contain complete replacements of new or changed objects and the ids of removed ones. `controlZone`, `crown`, `round` and `results` are present only when they changed; `null` is a value.

If `baseSnapshotId` is not the last state the client applied, the client discards the delta and sends `resync`. The server then sends a full snapshot.

## Other server messages

```json
{"type":"chat","from":"Ana","message":"salut","timestamp":"2026-12-29T09:27:19Z"}
{"type":"chat_history","messages":[]}
{"type":"ability","id":"p-1","ability":"dash"}
{"type":"emote","id":"p-1","emote":"gg"}
{"type":"player_joined","id":"p-1","name":"Ana"}
{"type":"player_left","id":"p-1"}
{"type":"pong","t":1710000000000}
{"type":"left"}
{"type":"error","message":"chat rate limit"}
{"type":"server_shutdown","message":"Server is restarting - reconnecting shortly"}
```

Two HTTP endpoints belong to runs: `GET /api/daily` returns today's challenge with its board (add `score=<id>` for the place of one result), and `GET /api/challenge?id=<id>` returns the score behind a link or `404`.

After `server_shutdown` the connection closes. Clients reconnect with their normal backoff.
