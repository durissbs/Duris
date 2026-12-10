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
initialization may seed the sustained historical target after 48 verified hours,
including T4 (50% damage, 30% protection, 20% eligible epics). This exception
to ordinary escalation requires an explicit operator command; it is not
automatic and does not override economic eligibility.
Suspend benefits on missing/stale evidence (two-hour age limit), wipe or disable.
Retain a normal tier during short telemetry gaps, without granting benefits.
Reset after 48 unavailable hours (longer than the one-day window, so one
collector gap cannot discard it) or neutral/opposite evidence; require two
consecutive agreeing qualified hours before restoring at most the fresh target.
Population-only grants must independently satisfy their severe evidence gate.
Economic candidate requires both under 40% of ordinary cargo volume and
positive net realized profit, ten independently attributed trading accounts
and at least two port/commodity pairs. This is a diagnostic, not authority:
economic eligibility stays false until production validation and safe settlement.

## Bartender quest progression (approved addition)

A permanent fixed epic reward is available to all eligible mortal characters
from level 30, with a higher payout for the currently assisted faction.
Replace the old level-46+ randomized quest reward, do not add to it.

| Faction's active tier | Epics per completed quest | Daily maximum (8 rewards) |
| --- | ---: | ---: |
| Baseline / T0 | 25 | 200 |
| T1 | 30 | 240 |
| T2 | 35 | 280 |
| T3 | 40 | 320 |
| T4 | 50 | 400 |

- Both accepted quest level and completion level must be at least 30, as with
  the existing two-level eligibility check. No class restriction. Staff/NPCs
  ineligible. The other faction and any non-assisted eligible character
  receive the baseline. Stale, unavailable or disabled adaptive authority
  means baseline, not a stale enhanced payout.
- Eight **epic-rewarding** completions per account per UTC day, shared across
  characters, classes and faction switches. Existing quest acceptance limits,
  target validation, ordinary XP, money and item rewards are unchanged. An
  exhausted cap suppresses only epics, not quest completion. This is a reward
  cap, not a guarantee that eight quests can be accepted on one character.
- Exact fixed credit, bypassing epic-task penalty, errand completion bonus,
  Nexus, witch potion, epic bonus skill, server epic difficulty, faction
  multiplier and Divine/other adaptive multipliers. No double credit or
  task completion side effect. The existing epic reason is quest_award (5);
  retain auditable actual paid amounts separately from the normalized score.
  The public/scored epics domain excludes reason 5 entirely. The Phase 3
  account-hours exclusion only removes standalone quest epic evidence;
  ordinary XP/activity from doing the quest still counts.
- Configure payouts and cap within the agreed ceilings; runtime configuration
  and an independent global bartender release switch (separate from the
  adaptive assistance switch) must be delivered in the same PR.

### Durable settlement requirements

Current `world_quest_prepare_reward` freezes an epic amount in the pending
quest snapshot, `sql_world_quest_finish_async` commits the quest history and
item after-image, and `world_quest_deliver_reward` calls `gain_epic` afterwards.
The latter generates a fresh operation ID and applies the ordinary modifiers.
That is not a safe account-wide cap or exactly-once reward boundary.

Use the existing player-save/quest history transaction to record an immutable
completion receipt and the chosen fixed amount, including a zero-cap outcome.
Key the receipt to the durable quest completion (not the current login or
attempt), bind the account incarnation at admission, serialize reservations
under the authoritative account/day lock, and count across every character.
Never rely on `sql_world_quest_can_do_another` or a game-thread cache: its
history and level bands are per character. The date and selected rate must be
frozen for retry/recovery; never reprice on a later tier or day. Keep the
receipt and the settled epic delta replay-stable. In particular,
`epic_transaction_submit_identified` alone is insufficient: it currently
changes live memory before asynchronously recording the ledger. Use a
checkpointed delivery/atomic balance path with a durable identity and fence
ordinary saves against overwriting it. Publish only the committed after-image;
on crash/reconnect recover the same result, including zero. Do not rerun
ordinary quest XP/items/money when retrying only the epic component.

Existing in-flight legacy rewards must not be reinterpreted as the new fixed
payout. Activation must handle those pending snapshots explicitly. Keep
schema additions guarded, registered and lifecycle/erasure aware. Regression
tests must cover concurrent alts, account switching, midnight crossing,
retry after ambiguous commit, disconnect/copyover, staff, level 29/30,
task penalty and no stacking, disabled/stale tier, cap exhaustion and
ordinary non-epic reward preservation.

## Merge blockers (all in this PR)

- [x] Pure controller and native arithmetic for the revised rate table.
- [x] Read-only verified Phase 2 evidence replay and separate cargo gate preview.
- [x] Immutable MariaDB hourly controller publication, season/lease checks,
  restart recovery and one-time explicit bootstrap using the existing score journal.
- [x] Bartender fixed-payout and account-cap policy, native boundary tests,
  exclusion of quest epic rows from Phase 3 progression evidence.
- [ ] Bartender durable account-day settlement, replay-safe fixed epic credit,
  runtime payout selection/configuration and end-to-end quest tests.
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
hourly records are not rewritten. Normal catch-up is limited to six hours per
publication; explicit bootstrap additionally reads the historical qualification
windows. If the Phase 3 snapshot fails, a fresh observation-only publication
marks Phase 3 unavailable. Runtime consumers must reject missing/unavailable
Phase 3 data on the latest row, never fall back to an older grant. A failed
bootstrap attempt does not authorize a grant. The game does not consume the
recommendation yet; publication alone cannot grant benefits.

Staff preview (read-only credentials; no publication or activation):

    python3 scripts/racewar_phase3_preview.py --hours 168 --bootstrap-preview

The preview reconstructs a proposed tier from the supplied historical interval;
it is not authoritative live state and does not authorize bootstrap.
