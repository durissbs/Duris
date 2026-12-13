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

Phase 3 scores **75% verified stone progression and 25% active account-hours**
over the same witnessed hours. The weaker faction's weighted share sets the
target: neutral at 45% or above, Tier 1 from 40%, Tier 2 from 35%, Tier 3 from
25%, and Tier 4 below 25%. There is no additional faction population-share gate.

Use the longest trailing window within the current season and the attested
collector history, up to 168 hours and at least 72 hours. The collector must
verify 95% of elapsed time and 94% of complete hours, with no gap over one
hour and an attested window end. Both metrics exclude every partially
covered hour. Require at least ten reconciled competitive stone touches and
ten attributable accounts, with no unresolved account-hour attribution.

Use normalized stone values if all qualifying touches have them. If any
qualifying touch has a legacy payout without a normalized value, recompute
the whole window on one actual-payout basis. Verify the committed parent,
participants, exact child ledger identity and award, faction, level, zone and
reason. Subtract receipt-backed assistance additions. Other epic sources
never contribute to progression.

The first qualified nonzero decision can initialize directly at the computed
tier. The witnessed historical window supplies the evidence for that first
decision. Subsequent changes use 24-hour escalation, 48-hour recovery, at most
one step per day and reversal through neutral. Missing or stale authority
suspends benefits. Keep the two-hour lease, 48-hour unavailable reset, and
two agreeing observations for recovery. Economic eligibility stays false.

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

## Scorer rollout and first publication

Install the updated restricted views from `deploy/sql/racewar_scorer_views.sql`
using the existing view definer and existing scorer grants. The revised stone
view exposes the verified legacy layout and separate assistance bonus. There
are no new game tables, raw grants, native protocol changes or game reboot.
Save the previous view definition and scorer commit before installation.

The optional `phase3-auto.conf` drop-in uses the existing hourly timer. With
`RACEWAR_SCORE_PHASE3` unset in the primary environment, it evaluates the next
unpublished settled hour. Run the same entry point with `--readiness-only`
and its normal `--activation-env` argument to preview that next hour without
publishing. Record the verified hours, touch count, score and proposed tier.
An already-scored hour is immutable. Let the next eligible hour publish.

The first qualified decision commits before the activation environment is
written. An interrupted activation recovers from the durable publication marker.
Unqualified hours publish observations and leave the one-time initialization
unused. Readiness errors attempt a fresh guarded observation-only publication,
then report the failure. Subsequent hourly runs use the same progression policy
and ordinary transition safeguards. Keep the script's existing decision format
and native-compatible controller revision when changing scoring evidence.

The prior population-only historical Tier 3 launch has been retired.
Existing historical authority continues to be checked and expires under its
original lease. The progression scorer publishes normal controller decisions
directly and does not create a separate historical grant.

For a compatible scorer rollback, restore the saved view and scorer revision.
Use the game's master switch for immediate revocation if required. Preserve
the journal and activation environment across rollbacks. Do not consume a
second initialization in the same season.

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

Verify the restricted evidence, owner approval, the first committed score and
the live player command using the scorer rollout above.
## Still open before release

- Production publication tests, retention evaluation, gameplay/MariaDB
  end-to-end journeys (including bartender quests on a running server), adversarial review, green CI and production Phase 2
  evidence validation.
