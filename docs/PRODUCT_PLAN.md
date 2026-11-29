# VixArena product and security plan

Updated: 2026-11-29. This is a delivery plan, not a claim that every backlog
item has shipped. Commit each completed stage using the repository owner's
existing identity; push once after final validation.

## Delivery status — 2026-11-29

Stages 1–5 shipped: confirmed security defects fixed, PostgreSQL startup recovery
verified, guided play/progression/spectator navigation delivered, responsive
browser coverage passed, and SEO/CI gates added. The P2/P3 capabilities below
remain a prioritized backlog, not shipped functionality.

Validation: 22 C++ unit cases, 2 browser-storage tests, 54 passing full-suite
browser cases (9 device-specific skips), 6 additional SEO cases, 3 spectator
camera cases, real HTTP/WebSocket security regressions, a 16-client isolated
load test and PostgreSQL recovery/backup restore drills. The final notice/cache
adjustment has a separate focused browser regression check.

Production release and residual security controls are recorded in
[security-review-2026-11-29.md](security-review-2026-11-29.md).

## Delivery stages

1. **Audit and establish evidence.** Review HTTP/WebSocket boundaries, Unicode,
   connection accounting, persistence, browser storage, reverse proxies, runtime
   identity, backups and dependency advisories. Separate confirmed defects from
   unverified operational gaps. Use isolated local servers for hostile inputs.
2. **Repair security and reliability.** Fix exhausted HTTP token buckets, bound
   rate-limit state, preserve valid UTF-8, make connection registration and
   teardown idempotent, enforce a global connection budget, and verify room
   lifecycle behavior. Add regression checks for actual exploit paths.
3. **Deliver a stronger play experience.** Improve the lobby and room selection,
   add an accessible first-play guide, persistent personal bests and achievements,
   in-session progress, a clear way to leave a match, fullscreen controls, and
   resilient browser preferences. Local progress must be explicitly device-local,
   never presented as authenticated server rankings.
4. **Polish responsive and accessible behavior.** Check narrow phones, landscape,
   keyboard navigation, focus restoration, reduced motion, chat and touch controls.
   Preserve the existing arena and visual identity.
5. **Finish with SEO and CI.** Add crawlable product metadata and discovery files,
   run browser/accessibility/security/protocol checks, audit dependencies and
   verify CI configuration. Record exact results and outstanding risks.
6. **Release.** Take and restore-test a backup before production changes, retain
   atomic rollback, verify the new release on localhost and the public domain,
   then push the completed commit series once. Never expose secrets in output.

## Prioritized product backlog

| Priority | Capability | Delivery requirement |
| --- | --- | --- |
| P0 | Reliable gameplay and abuse controls | Regression-tested protocol boundaries; bounded memory |
| P1 | Guided first match | Keyboard and touch instructions, dismissible guide |
| P1 | Device-local progression | Best score, collected points, rounds and unlockable achievements |
| P1 | Match navigation | Leave/rejoin, share room, fullscreen, clear connection state |
| P1 | Mobile usability | No horizontal overflow or overlapping essential controls |
| P1 | Operational detection | Independent health/integrity checks with an owner-chosen alert destination |
| P2 | Friend parties | Invite codes with an explicit privacy model; do not call discoverable rooms private |
| P2 | Game modes | Timed orb rush, zone control and weekly challenges with server rules |
| P2 | Fair identities and ranked seasons | Authentication, name ownership, anti-abuse and data retention design first |
| P2 | Cosmetics | Accessible color choices, trails and badges without gameplay advantage |
| P2 | Replay/highlights | Bounded server events, explicit retention, downloadable summaries |
| P2 | Moderation | Mute, report, server-enforced spam limits and an actual operator workflow |
| P3 | Internationalization | Romanian and English strings, language preference |
| P3 | PWA expansion | Deliberate offline practice mode, install/update UX, no cached live API data |
| P3 | Growth | Crawlable landing content, social previews, privacy-respecting engagement measurement |

## Acceptance and limitations

- Never stress-test the live VPS or unrelated tenants. Keep test servers on loopback
  with temporary data directories and an empty database URL.
- Do not add payment, account or email infrastructure without a concrete product
  requirement and appropriate secret/data boundaries.
- Repository checks based on text matching are guardrails, not proof of security.
- Passing tests does not imply zero vulnerabilities. Document residual risks and
  distinguish shipped features, production deployment and future work.
