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
- [x] Bartender durable account-day settlement, replay-safe fixed epic credit,
  runtime payout selection/configuration
  (`RACEWAR_BARTENDER_SETTLEMENT.md`). Gameplay quest journeys remain with the
  end-to-end gate below.
- [x] Staff override and audit, stale runtime refresh. (Production publication
  tests remain with the release gate below.)
- [x] Opt-in Phase 3 publication integrated into the existing hourly scorer.
- [x] Public racewar active benefits, without real-time scores.
- [x] Land combat classification (players, controlled/charmed NPCs, pets,
  reflections, redirects, procs, traps, environmental damage); unknown
  ownership neutral; apply once; no direct PvP changes.
- [x] Additive capped epic bonus on the unmodified eligible base, inside
  prepared award receipts; no replay duplication or nominal-score feedback.
  Audit naval epic paths: do not turn ship PvP rewards into PvE rewards.
- [x] Naval hull/sails/boarding and actual ship control, escort/borrowed/mixed
  crews; no modifier when ownership cannot be proven; no double scaling.
- [x] Ordinary/Divine cargo and repair purchase discounts, exact cost basis.
  Inert until the scorer sets economic eligibility (see below).
- [x] Runtime property configuration, kill switch, separate naval/land
  values, staff commands and audit. (Retention evaluation remains.)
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
bootstrap attempt does not authorize a grant. Publication alone cannot grant
benefits: the game also needs the switches below.

Staff preview (read-only credentials; no publication or activation):

    python3 scripts/racewar_phase3_preview.py --hours 168 --bootstrap-preview

The preview reconstructs a proposed tier from the supplied historical interval;
it is not authoritative live state and does not authorize bootstrap.

## Optional automatic first publication

For an unattended cutover, install the opt-in `phase3-auto.conf` drop-in for
`duris-racewar-score.service` and reload the user service manager. This uses
the existing hourly timer and the existing scorer database account. Leave
`RACEWAR_SCORE_PHASE3` unset in the primary scorer environment. The activation
environment named in the drop-in is created only after the first qualified
Phase 3 publication commits.

Before the cutover, an owner can enable the game switches and hot-reload
properties while no live Phase 3 grant or staff override exists. Missing
authority continues to grant no adaptive assistance. The automatic check
replays the exact next settled hour and its preceding 47 observations using
the existing controller and coverage checks. A verified sustained
progression target can initialize directly at its qualified tier, including
Tier 4. The verified population-only path remains capped at Tier 3. An
unqualified hour records only the observation score and leaves bootstrap
unused. If automatic readiness evaluation fails, the scorer attempts a fresh,
guarded observation-only publication and reports failure without activating
Phase 3. Readiness-only checks never publish observations.

The publication carries a durable automatic-bootstrap marker. If the process
stops after committing that decision, the next run recovers the activation
environment from that marker without repeating bootstrap. Subsequent hourly
runs use ordinary Phase 3 publishing and its unavailable fallback.

For read-only verification, run `racewar_phase3_auto.py --readiness-only
--activation-env PATH` with the scorer environment. Inspect the hourly log
for progression and population-only streaks. To remove automatic activation,
remove the opt-in drop-in and reload the user service manager. Use the game
master switch for immediate revocation.

## Owner-approved historical Tier 3 transition

The historical exception is off by default. It uses three non-overlapping
24-hour windows from the active season. Each must show complete collector
coverage, at least ten attributable accounts across both factions, and zero
ambiguity. The same faction must have less than 35% of account-hours across
the combined 72 hours and in at least two individual windows, including the
most recent window. Its share may reach 40% in one older window. Requiring the
most recent window to qualify avoids consuming the one-time grant when the
unchanged continuation gate is already false. The combined share uses the sum
of account-hours across the three windows, so busier windows carry more weight.
There is no per-faction activity or stone minimum. An old login without an incarnation can
be attributed only if a later immutable login proves exactly one incarnation
that already existed at that old login. Historical stone rewards are excluded
from this decision. The normal scorer and its thresholds are unchanged.

With the existing hourly auto-bootstrap drop-in installed, set
`RACEWAR_SCORE_PHASE3_HISTORICAL_TIER3=1` in the primary scorer environment
only after owner approval and after the running game is verified to contain
the transition reader. Do not pre-create the activation environment. The
next eligible unpublished hour can use this exception if there is no prior
Phase 3 controller and no current normal authority. No eligible hour leaves
the one-time bootstrap unused. A valid ordinary decision takes precedence.

The first committed decision records activation and expiry in the database
statement that publishes it. The 72-hour limit is measured from that moment.
Each hourly decision still expires after two hours, and the native reader
enforces the absolute limit even if the publishing service becomes unavailable.
During the transition the scorer checks the latest verified 24-hour population
window. Missing or ambiguous evidence suspends the grant. A verified window
that no longer qualifies for the same faction, or a qualified normal decision,
ends the transition permanently. An interrupted publisher can recover the
one-time decision and its original expiry from the journal. A controller row
that drops the historical record (including a rollback to an older scorer) or
changes policy revision permanently retires historical authority. Explicit
observation-only failure rows may suspend it without resetting its expiry. The transition
cannot authorize cargo or repair discounts.

The release uses the existing `racewar_score.domains` JSON and scorer
permissions. It requires no schema migration or new grants. Verify that the
running database has migration 0066 and the documented Phase 3 grants.

### Production handoff

1. Build with `PERSISTENCE_BACKEND=mariadb BUILD_PROFILE=production` from the
   approved release commit. Prepare recovery of the current binary and the
   normal game properties. Leave the historical environment flag absent.
2. Obtain explicit owner authorization for the cutover. Follow the normal
   deployment guide for installation and the single scheduled reboot. Verify
   the new running binary, a fresh collector segment, and the enabled master
   switch with no staff override before setting the historical flag.
3. Check the latest three settled population windows with
   `racewar_phase3_history.bootstrap_history` inside a read-only scorer
   snapshot. Then enable the flag and let the existing timer publish. Check
   the first Phase 3 row for its committed tier and timestamps, the live game
   for the matching faction and benefits, and the next hourly publication.
4. For immediate revocation, disable the game master switch. Remove the
   historical flag to disarm an unused launch. After activation, do not delete
   the journal or activation environment to attempt a second bootstrap.

## Runtime (game server)

`src/world/racewar_assistance.c` reads the latest `racewar_score` row of the
running season once a minute, malformed or not (a bad latest row revokes rather
than letting an older row speak). It grants nothing unless that row carries a
Phase 3 controller state of the current revision and season that is
`available`, and only from the end of its hour for two hours. A failed read
keeps the last decision, which still expires on that clock.

Properties, all default `0` (off):

| Property | Effect |
| --- | --- |
| `racewar.assist.enabled` | Global kill switch for every benefit below. |
| `racewar.assist.land` | PvE damage/protection outside ship rooms. |
| `racewar.assist.naval` | Ship hull/sail damage against NPC ships, and boarding fights in ship rooms. |
| `racewar.assist.epics` | Epic stone bonus, frozen in the prepared zone touch receipt. |
| `racewar.assist.cargo` | Cargo purchase discount (also needs economic eligibility). |
| `racewar.assist.repair` | Ship repair discount (also needs economic eligibility). |
| `racewar.bartender.enabled` | Fixed bartender epics replace the old 46+ random quest epics. Independent of `racewar.assist.enabled`, which only decides whether a tier above baseline is paid. |
| `racewar.bartender.epics.t0`..`t4` | Per-tier payout, clamped to 1..25/30/35/40/50. |
| `racewar.bartender.dailyCap` | Epic-paying completions per account per UTC day, clamped to 1..8. |

Combat scales once per delivered hit (`raw_damage`), only between a mortal and a
natural NPC. Staff, pets, charmed or switched NPCs, NPCs following a player and
trap casters count as unknown and are unchanged. So do guards, protectors and every
NPC in a hometown: fighting a faction's defenders is racewar, not PvE. A player ship counts only while
its owner is aboard and every other mortal aboard is on the owner's side; ram
recoil and other attacker-less damage is unchanged. The only NPC-ship epic payout
(Cyric's Revenge via the ship-PvP frag path) receives no bonus.

The epic stone bonus is computed on the eligible base after the mandatory
modifiers (task penalty, faction epic modifier, difficulty dial) and is stored per
participant (`zone_touch_outcome_participant.assist_bonus`, zone touch payload v6).
The scorer subtracts it from earned epics, so assistance never raises the assisted
side's score.

Cargo and repair discounts additionally require `economic_eligible` on the
published row, which the scorer keeps false; population-only grants and staff
overrides never discount. The discounted cargo price is the slot's cost basis.

Staff: `world racewar` shows the live state, switches and published score.
`world racewar override <-4..4|clear>` (Greater God and above) replaces the
published tier until cleared or the season resets. It is stored in
`racewar_assist_override`, reloaded every minute and at boot (so it survives
copyover), wizlogged and written to the wizcmds log. Players: `racewar` lists the benefits in force.

Activation order (owner permission required for production): validate Phase 2
evidence, set `RACEWAR_SCORE_PHASE3=1` on the scorer, review the preview, decide
on `--phase3-bootstrap`, confirm `world racewar`, then turn on
`racewar.assist.enabled` and the individual switches.

## Still open before release

- Production publication tests, retention evaluation, gameplay/MariaDB
  end-to-end journeys (including bartender quests on a running server), adversarial review, green CI and production Phase 2
  evidence validation.
