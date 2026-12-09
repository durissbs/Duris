# Phase 3 adaptive faction assistance

Single consolidated release. This draft is not deployable until all release
gates below are met. Default disabled; no production migration or activation
without explicit owner permission.

## Approved rates

| Benefit | T1 | T2 | T3 | T4 |
| --- | ---: | ---: | ---: | ---: |
| Land and naval PvE damage | 5% | 15% | 30% | 50% |
| Land and naval PvE protection | 5% | 10% | 20% | 30% |
| Direct XP bonus | 0% | 0% | 0% | 0% |
| Zone / eligible NPC naval epics | 0% | 5% | 10% | 20% |
| Cargo purchase discount | 0% | 10% | 15% | 25% |
| Ship repair discount | 0% | 10% | 20% | 30% |

No XP hook: combat efficiency already accelerates experience. The reduced
epic bonus addresses access to higher-value content, not just kill speed.
No PvP changes. Native NPC stats are unchanged. No bonus to redemption,
player-ship PvP, salvage, bounty or transfers. Land/naval configurable separately.

Use Phase 2's normalized 24-hour score, 75% nominal configured stone value and
25% unique active account-hours. Thresholds: neutral >=45%, tier 1 >=40%,
tier 2 >=35%, tier 3 >=25%, tier 4 below 25%. Require verified complete
windows; normal escalation 24h, recovery 48h, one step/day, reverse through
neutral. Severe population (<30% over 48 consecutive qualified observations)
can accelerate to tier 3, respecting transition cooldown, only when the
progression target has remained at least tier 3 or the stone sample is verified
but sparse. The latter is explicitly population-only and capped at tier 3;
no substitute progression score or economic grant. One explicit
initialization may seed the sustained historical target after 48 verified hours.
Suspend benefits on missing/stale evidence (two-hour age limit), wipe or disable.
Invalid/skipped hours reset the effective tier; do not resurrect stale grants.
Economic candidate requires both under 40% of ordinary cargo volume and
positive net realized profit, ten independently attributed trading accounts
and at least two port/commodity pairs. This is a diagnostic, not authority:
economic eligibility stays false until production validation and safe settlement.

## Merge blockers (all in this PR)

- [x] Pure controller and native arithmetic for the revised rate table.
- [x] Read-only verified Phase 2 evidence replay and separate cargo gate preview.
- [x] Immutable MariaDB hourly controller publication, season/lease checks,
  restart recovery and one-time explicit bootstrap using the existing score journal.
- [ ] Staff override and audit, stale runtime refresh, production publication tests.
- [x] Opt-in Phase 3 publication integrated into the existing hourly scorer.
- [ ] Public racewar active benefits, without real-time scores.
- [ ] Land combat classification (players, controlled/charmed NPCs, pets,
  reflections, redirects, procs, traps, environmental damage); unknown
  ownership neutral; apply once; no direct PvP changes.
- [ ] Additive capped epic bonus on the unmodified eligible base, inside
  prepared award receipts; no replay duplication or nominal-score feedback.
  Audit naval epic paths: do not turn ship PvP rewards into PvE rewards.
- [ ] Naval hull/sails/boarding and actual ship control, escort/borrowed/mixed
  crews; no modifier when ownership cannot be proven; no double scaling.
- [ ] Ordinary/Divine cargo and repair purchase/settlement receipts, exact
  discounts and cost basis, no ownership-transfer or resale exploit.
- [ ] Runtime property configuration, kill switch, separate naval/land
  values, staff commands and audit, retention evaluation.
- [ ] End-to-end native/gameplay/MariaDB tests, adversarial review, green CI
  on exact head, and production Phase 2 evidence validation.

The controller journal is opt-in through RACEWAR_SCORE_PHASE3=1 in the existing
staff scorer environment, or --phase3. Explicit first-publication bootstrap uses
--phase3-bootstrap; it is consumed by the first durable decision. Existing
hourly records are not rewritten. The game does not consume the recommendation
yet; publication alone cannot grant benefits.

Staff preview (read-only credentials; no publication or activation):

    python3 scripts/racewar_phase3_preview.py --hours 168 --bootstrap-preview

The preview reconstructs a proposed tier from the supplied historical interval;
it is not authoritative live state and does not authorize bootstrap.
