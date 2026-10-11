# CISO review: VixArena production isolation

**Date:** 2026-10-11

## Threat model

- Top threat: **information disclosure / elevation of privilege** — the public
  process currently runs as the interactive `micu` identity and can read other
  mode-`0600` project credentials below that home, although
  `NoNewPrivileges=true` prevents it from using the owner's sudo path directly.
  Likelihood: medium; impact: critical at host scope.
- Second: **tampering / supply chain** — production executes a binary in a
  user-writable build directory. Likelihood: medium; impact: high.
- Third: **spoofing / denial of service** — the HTTPS origin currently answers
  direct non-Cloudflare traffic, bypassing edge policy and concentrating
  resource abuse on the host. Likelihood: high; impact: medium.

The planned controls use a distinct non-login UID, a root-owned immutable
release, a localhost-only service network policy, separate database roles and a
fail-closed Cloudflare origin boundary.

## Blast radius

- VixArena currently contains `0` persisted matches and `0` persisted player
  rows; display names, IP-derived rate keys, chat and reconnect tokens are
  otherwise transient. Nginx IP logs remain personal data.
- Worst case before isolation: disclosure of credentials readable by `micu`
  could extend compromise to unrelated applications and vendors on the VPS.
- Planning-only FAIR range: a 10–25% annualized event probability multiplied by
  an estimated EUR 5,000–20,000 response/recovery impact gives an indicative
  EUR 500–5,000 annual loss exposure. This is not an actuarial estimate.

## Detection

- Target MTTD: 15 minutes for service failure, release-integrity failure,
  unexpected direct-origin success or repeated rate-limit abuse.
- Current MTTD: unbounded; journald and access logs are evidence, not alerting.
- Required follow-up: add an independent scheduled integrity/health rule with a
  working owner notification path and test a synthetic failure. This remains a
  P1 gate and must not be represented as complete by this isolation rollout.

## Response

- Incident runbook: [incident-response.md](incident-response.md).
- Technical tabletop: the compromise/containment/rollback path was walked
  through on 2026-10-11; an owner-participated notification tabletop remains
  outstanding.
- A root-only database/config/unit/vhost snapshot and a restore-tested dump are
  required immediately before production mutation.

## Regulatory

- GDPR may apply to IP logs and player-selected identifiers. If a personal-data
  breach is likely to risk individuals' rights and freedoms, the supervisory
  authority notification window is 72 hours where feasible under
  [GDPR Article 33](https://eur-lex.europa.eu/eli/reg/2016/679/oj).
- Preserve evidence and document the risk assessment even when notification is
  determined unnecessary.

## Vendors and supply chain

- Runtime path: Cloudflare and the local PostgreSQL service.
- Build/update path: GitHub, npm registry and Ubuntu packages.
- Browser telemetry: the current edge CSP permits the configured analytics
  origin and Cloudflare Insights.
- No new vendor is introduced. DPA/subprocessor and vendor-review evidence was
  not found in this repository and remains an owner/compliance gate.

## Verdict

**MITIGATE THEN SHIP.** The isolation rollout materially reduces an existing
host-wide P0 exposure and may proceed only with the pre-change snapshot,
verified restore, atomic rollback and post-cutover probes described above.
Independent alerting, the owner notification tabletop and vendor documentation
remain open P1 governance controls.
