# Adaptive racewar analytics — Phase 1 source audit

Status: audit of `master` at `7b0c68a`, done for the first implementation gate in
[ADAPTIVE_RACEWAR_ANALYTICS.md](ADAPTIVE_RACEWAR_ANALYTICS.md). The weights below were
revised after community discussion; see its "Phase 1 as built". Nothing here changes
gameplay or schema.

## Delivery plan this audit serves

- **Phase 1 — monitoring and scoring.** Record faction performance, compute the score
  and the hypothetical assistance tier, staff-only. No gameplay effect. Observe 7–14 days.
- **Phase 2 — progression and economic assistance.** XP, epic, enhancement and merchant
  benefits with automatic adjustment.
- **Phase 3 — adaptive PvE difficulty.** Controlled mob scaling, exploit protection and
  combat testing.

Phase 1 must therefore also keep the base (pre-multiplier) XP and epic awards and the
economy costs that Phase 2 will adjust, and enough zone/PvE detail for Phase 3.

## Summary

The game already commits most outcomes through the critical-command path into
immutable MariaDB rows keyed by `operation_id`, so replay and deduplication are
solved for those domains. The recurring gap is **faction at event time**: participant
rows store `pid` but not `racewar`. The only faction on record is the *current* one in
`account_characters.racewar`, which `do_sideswap` (`src/account/wiz_sideswap.c`)
rewrites without leaving an event row.

| Domain | Weight | Source today | Event-time faction | Verdict |
| --- | --- | --- | --- | --- |
| Land PvP | 30% | `combat_outcome`, `combat_outcome_participant`, `combat_frag_ledger` | In command payload, **not stored** | Ready after one column |
| Zones | 25% | `zone_touch_outcome`, `zone_touch_outcome_participant` | **Not in payload** | Needs payload field and column; stone zones only |
| Population | 20% | `session_audit_outcome` (login/logout) | **Not stored** | Online time only; idle time not in MariaDB |
| Naval PvP | 8% | Text log (`LOG_SHIP`) and current `ships` row | Ship `race` (current) | **No event record — must be added** |
| Cargo | 7% | Generic `wallet_spend` for purchases; none for sales | **None** | **No trade record — must be added** |
| Progression | 10% | `epic_ledger` (final award, `reason_type`) | **Not stored** | Final epics ready; base epics not stored |
| Economy | diagnostic | `currency_ledger`, `auction_ledger`, `collector_ledger`, `item_ownership_ledger` | `currency_ledger` has none | Partial; merchant and enhancement not distinct |
| Retention | diagnostic | `session_audit_outcome` | Via `account_characters` (current) | Ready for cohorts and return rates |

## Domain detail

### Land PvP

- `combat_outcome_payload` (`src/combat/combat_outcome_command.h`) carries, per
  participant: `pid`, `role` (killer, killer group, victim, victim group), `level`,
  `racewar`, `frag_delta`, `epic_delta`, `epic_base`, `account_name`, plus `room_vnum` and
  `killer_allies`.
- `combat_outcome_repository.c` writes `combat_outcome` and
  `combat_outcome_participant` (and `combat_frag_ledger`, `epic_ledger`) in the same
  transaction as the frag/epic update (the critical-command transaction in
  `critical_command_repository.c`). The participant row keeps role, deltas and
  revisions but drops `racewar` and `epic_base`; `level` survives only in the legacy
  `pkill_info` row written alongside it.
- The critical inbox keeps only the encoded *result* (`result_payload`), which has no
  faction, so the request payload cannot be recovered later.
- **Fix:** additive migration adding `racewar` and `level` (and `epic_base` for Phase 2)
  to `combat_outcome_participant`, written by the existing insert from values already in
  the payload. Same transaction, no new
  round trip. Precedent: `0040_combat_outcome_allies` added a column to this path.
- Distinct opponents and repeat-victim concentration follow from killer/victim `pid`
  pairs in these rows.

### Zones / PvE

- Stone touches (`epic_stone` → `zone_touch_payload`, `src/world/epic.c`) commit
  `zone_touch_outcome` (zone number, toucher, `boot_time` as reset identity, group size,
  epic value) and one `zone_touch_outcome_participant` row per participant (`pid`, epic
  value). The payload carries participant PIDs only, no faction or level.
- `zones.difficulty`, `epic_level` and `suggested_group_size` exist but only as current
  values; there is no difficulty version at touch time.
- Only zones with an epic stone produce a record. Attempts and wipes are not recorded.
- `src/world/zone_story_quest_feature.c` counts story-quest eligibility, not clears;
  do not use it as a zone-clear signal.
- **Fix:** add participant faction and level to `zone_touch_payload` (bump
  `ZONE_TOUCH_PAYLOAD_VERSION`, keep decoding version 2), store them on
  `zone_touch_outcome_participant`, and add a `difficulty` snapshot to
  `zone_touch_outcome`, all in the existing transaction. Treat
  `(zone_number, boot_time)` as the encounter identity for one completion per reset.

### Population

- `session_audit_outcome` holds login (1) and logout (2) events per `pid` with
  `occurred_at`; `account_characters` maps `pid` to account. This gives online
  intervals and unique active accounts per hour.
- A crash or reboot leaves a login without a logout; intervals must be capped at the
  next boot or login.
- Idle-aware activity exists in telemetry (`src/telemetry/telemetry_activity.c`,
  classifier v1 in `docs/telemetry/ACTIVITY.md`) and is wired to the runtime, but it is
  sent only to PostHog (`docs/telemetry/TRANSPORT.md`; the SQL repository is not linked
  into the server). Its `faction_id` dimension is never assigned, so it is always 0.
- **Decision needed:** Phase 1 either counts online minutes from `session_audit_outcome`
  (cheap, includes idle time) or persists the telemetry activity totals to MariaDB with
  faction set (accurate, larger change). Recommended for Phase 1: online minutes, with
  faction added to `session_audit_payload` (PID only today) and its row, and idle-aware
  time deferred.

### Naval

- `sink_ship()` (`src/ships/ship_combat.c`) settles salvage, bounty and ship frags,
  then logs `"%s's ship sunk by %s."` to `LOG_SHIP` and `statuslog`. No database event
  is written; `queue_ship_save()` only rewrites the current `ships` row
  (`src/sql/sql_player.c`: owner, class, `frags`, `race`, `money`, …).
- Ordinary cargo purchases (`buy_cargo`, `buy_contra` in `src/ships/ship_shop.c`) are
  charged through the currency ledger as a generic `wallet_spend`; sales
  (`sell_cargo_slot`, `sell_contra_slot`) add money with `ADD_MONEY` and leave no
  record. Only trades under an active divine cargo boon use the `divine_trade`
  critical command, which keeps after-images only. Each hold slot remembers what its
  load cost (`val1`), so a sale's exact profit is known when it happens.
- Ship PvP epics appear in `epic_ledger` as `ship_pvp_award`.
- **Fix:** add a `ship_sink_event` row (ship id, owner pid and faction, attacker ship,
  owner pid and faction, NPC flag, frags, salvage, bounty) queued with the existing async
  SQL path at `sink_ship()`. This path is not transactional with the reward; record
  losses as a known gap. Until it exists, naval can use `ship_pvp_award` epic counts as a
  proxy or be marked unavailable (the scorer renormalises the remaining 85%).

### Progression

- `epic_ledger` records every epic change with `reason_type` (`epic_reason_type` in
  `src/world/epic_command.h`: zone, PvP, ship PvP, elite mob, quest, random zone, …) in
  the transaction that changes the balance. It stores the final delta only.
- Base PvP epics exist as `epic_base` in the combat payload and result but are not in a
  table (see Land PvP fix).
- XP: telemetry progression facts (`docs/telemetry/PROGRESSION.md`) hold
  `requested_xp`, `computed_xp` and `applied_xp`, but go to PostHog only, without
  faction. Nothing in MariaDB records XP gains.
- **For Phase 1:** score final epic awards from earning reasons, joined to faction.
  **For Phase 2:** base XP and base epics must be persisted before multipliers are
  introduced.

### Economy / equipment (diagnostic)

- `currency_ledger` records every wallet/bank change with `reason_type`
  (ATM, auction, ship insurance, boon reward, collector purchase, …) and after-balances.
  It has no faction column and no distinct merchant-trade or enhancement reasons.
- `auction_ledger`, `collector_ledger` and `item_ownership_ledger` cover auctions,
  collector purchases and item custody (transfers versus creation).
- **For Phase 2:** merchant and enhancement costs need their own reasons or rows.

### Retention (diagnostic)

- `session_audit_outcome` plus `account_characters` support first-seen cohorts,
  7/14/30-day return and login frequency, without new collection.
- Post-PvP-death return joins victim rows in `combat_outcome_participant` to later
  logins.

## Cross-cutting findings

- **Faction attribution.** Store `racewar` on each new or extended row. Until then,
  analysis must use current faction and exclude characters that were sideswapped.
  Consider writing a sideswap event when `do_sideswap` runs.
- **Staff exclusion.** Immortals are level `MINLVLIMMORTAL` (57) and above
  (`src/core/config.h`). Zone and session rows do not store level, and combat level is
  only in `pkill_info`; the snapshot columns above fix that.
- **Ordering.** Outcome rows reference `critical_operation_inbox`, which has
  `committed_at`; use it, not `created_at` alone, for watermarks.
- **Runner.** `scripts/login_stats_export.py` with `deploy/systemd/duris-login-stats.*`
  is the precedent for a read-only scheduled job. An hourly scorer can follow it:
  read the ledgers, call `scripts/racewar_scoring.py`, write a staff-only score table.

## Proposed Phase 1 scope (8–14 hours)

1. One additive migration: `racewar` and `level` on `combat_outcome_participant`,
   `zone_touch_outcome_participant` and `session_audit_outcome`; `epic_base` on
   `combat_outcome_participant`; `difficulty` on `zone_touch_outcome`. Combat already has
   the values; zone touch and session audit need a payload version bump.
2. `ship_sink_event` table and an async insert in `sink_ship()`; a `cargo_trade` row (buy or
   sale, faction, ship, cargo type, quantity, amount, cost basis) queued at each settled
   trade, scored as gross sale receipts with net profit as a diagnostic.
3. XP gains (requested and applied) persisted per player for Phase 2.
4. Hourly scorer job (read-only queries plus a `racewar_score` history table), using the
   existing pure policy.
5. Staff command to show the latest score, domain coverage and hypothetical tier; public
   output limited to "monitoring on/off".
6. Focused tests: migration rerun, repository writes with faction, scorer against a
   disposable MariaDB.

Deferred beyond this scope (listed in the contract, not needed to observe for 7–14 days):
idle-aware activity in MariaDB, merchant/enhancement
reasons, outbox/checkpoint machinery, coarse public bands, load testing.
