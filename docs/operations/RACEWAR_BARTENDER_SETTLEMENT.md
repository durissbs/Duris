# Bartender fixed epic payout: durable settlement design

Status: **approved 2026-12-11** (same-transaction settlement, zero for unlinked
characters, reuse `quest_award`). Implements the "Bartender quest
progression" section of `RACEWAR_PHASE3_ASSISTANCE.md`.

## Summary

Settle the fixed bartender epic award **inside the save transaction that already
commits the quest history** (`apply_world_quest_history`), and credit it through
the **existing prepared-delivery watermark** (`divine_boon_delivery_seq`) that
Divine PvP and Divine zone awards already use. No new critical command type,
no new outbox, no second transaction.

Why this shape:

- The quest completion is already an immutable, replay-checked record written
  with the player's after-image (`find_world_quest_history` matches an
  ambiguous commit exactly). The award receipt joins that same transaction, so
  the quest and its award commit or fail together.
- The watermark path already gives exactly-once crediting of epics that the
  database decided but memory has not yet seen: the ledger row carries a
  sequence (its `epic_revision`), memory applies it only when the sequence is
  above the saved watermark, the save writes balance and watermark together,
  and login recovers any receipt above the watermark. That is the "checkpointed
  delivery with a durable identity, fenced against ordinary saves" the spec
  asks for, and Divine PvP and zone awards already depend on it.

## Admission (game thread, at completion)

When `racewar.bartender.enabled` is 1 and the completion is new (not a retry of
a legacy pending reward), `world_quest_prepare_reward` sets the legacy
`reward.epic` to 0 and freezes a **bartender request** into
`player_pending_world_quest`:

| Field | Value |
| --- | --- |
| `amount` | `bartender_award(quest_level, GET_LEVEL, side, signed tier, 0)` with the per-tier payouts from properties, clamped to the approved ceilings; 0 means no request |
| `cap` | `racewar.bartender.dailyCap`, clamped to 1..8 |
| `signed_tier`, `accepted_level`, `completion_level` | audit only |
| `quest_started` | the quest instance, part of the receipt key |
| `account_name` | the session's account |

The signed tier is `racewar_assistance_signed_tier()`: 0 when assistance is off,
stale or unavailable, which pays the baseline. Staff (`IS_TRUSTED`) and NPCs never
get a request. The pending quest is a transaction input the save pipeline
replays unchanged on an ambiguous commit, so `occurred_at` (the UTC day) and the
amount never change between attempts.

## Settlement (in `apply_world_quest_history`, same transaction)

Only when the quest history row is **absent** (a matching row means this exact
completion already committed, and so did its receipt):

1. **Bind the account.** `SELECT a.account_name, a.created_at FROM
   account_characters c JOIN accounts a USING (account_name) WHERE c.pid=? AND
   c.deleted_at IS NULL FOR UPDATE`. A completion admitted with no session
   account (linkdead, a pet's final kill) binds to that owner. If a different
   account was admitted, or the character has no live mapping, the award is 0
   (receipt still written, log line). `created_at` is stored as the
   account incarnation, so an erased and recreated account name starts clean.
2. **Lock the account-day.** `INSERT INTO bartender_epic_day (account_name,
   account_created_at, utc_day, credited) VALUES (…, 0) ON DUPLICATE KEY UPDATE
   credited=credited`, then `SELECT credited … FOR UPDATE`. This row lock
   serializes every character of the account, on any connection.
3. **Apply the cap.** The award is the frozen `amount` if `credited < cap`,
   otherwise 0.
4. **Write the receipt** (always, including 0):
   `bartender_epic_receipt(pid, quest_started, quest_target)` primary key, plus
   account, incarnation, `utc_day`, `signed_tier`, levels, the paid `amount`,
   `epic_revision`, `previous`, `created_at`.
5. **If amount > 0:** `credited = credited + 1`; append one `epic_ledger` row
   through the same steps as `execute_epic_state` (baseline, `epic_revision`
   advance, `balance_after` from the ledger tail) with the existing reason
   `quest_award` (5) and an operation ID derived from (pid, quest_started,
   quest_target). Record `previous` = the latest prepared delivery revision
   for the pid, across Divine PvP and Divine zone ledger rows and bartender
   receipts. Legacy reason-5 rows are not prepared deliveries; only the
   receipt table marks a reason-5 row as one, so every prepared-delivery
   lookup (combat, zone, bartender, login) unions the receipts in.

The player row's `epics` column is not touched here: as everywhere else, the
balance is memory's and the save writes it.

## Delivery (game thread) and recovery (login)

- After the save commits, the existing `committed` callback reads every
  committed receipt above the watermark (`world_quest_bartender_recover`) and
  hands each, as a `divine_epic_delivery` of a new `quest` kind, to
  `divine_boon_delivery_completed`. If that read is missed, the next delivery
  that waits on the gap triggers the same recovery once per watermark, so later
  Divine awards are never held back. `apply` adds exactly the
  fixed amount, advances `epic_revision` and the watermark, prints the award,
  and touches nothing else: no errand bonus or penalty, Nexus, witch potion,
  epic bonus skill, difficulty dial, faction multiplier or task side effect.
- If the player is gone or the read fails, nothing is lost: `load_divine_epics`
  gains a third `UNION ALL` branch over `bartender_epic_receipt` with
  `epic_revision > watermark`, and login applies it in sequence order.
- Ordinary quest XP, money and items keep their current paths and are never
  rerun to retry the epic.

## Legacy and switch behavior

- `racewar.bartender.enabled` (default 0) is independent of
  `racewar.assist.enabled`. Off: today's behavior, unchanged.
- In-flight legacy rewards (pending states 2/3/5/6/7 whose frozen
  `quest_shares_left` came from the old 46+ formula) are paid by the old path.
  They carry no bartender request, so they can never be reinterpreted.
- The scorer already treats reason 5 as the spec requires: `SCORED_EPICS`
  excludes it, and the Phase 3 account-hours window drops standalone reason-5
  rows. Quest XP and activity still count toward account-hours.
- Kill quests that crash between the final kill and the history save retry from
  `KILL_HISTORY_PENDING`, which stores the reward values in status. Under the
  switch, a new pending state 8 marks those stored values as a frozen bartender
  amount, so the retry never reprices; state 5 stays legacy.

## Schema (migration 0066, additive, guarded)

- `bartender_epic_day(account_name, account_created_at, utc_day, credited)`,
  PK `(account_name, account_created_at, utc_day)`.
- `bartender_epic_receipt(...)` as above; index `(pid, epic_revision)` for
  login recovery.
- Both registered in `migration_manifest.json`, the runtime compatibility
  manifest and `data_lifecycle_manifest.json` (receipts are erased with the
  character; day rows with the account; retention to be set with the
  owner).

## Tests

- `test_bartender_settlement_mysql.py` (disposable MariaDB, `make test-db`):
  two alts sharing one cap of 8, then 0; UTC midnight; a duplicate completion
  refused with nothing changed; unlinked and mismatched accounts pay 0; a
  recreated account name starts a new count; two concurrent connections
  settle 12 completions and pay exactly 8; the ledger stays one unbroken
  revision chain per pid with the right `previous` links.
- `test_divine_boon_delivery.py`: a bartender delivery chains after Divine
  deliveries, credits exactly its amount once, recovers at login, and a
  malformed one is refused.
- `test_world_quest_xp_feedback.py`: with the switch on, the legacy epic is 0
  and the fixed award is admitted; XP and the old path are otherwise unchanged.
- `test_racewar_assistance_native.py`: levels 29/30, tiers, both factions and
  the cap boundary in `bartender_award`.

Not yet covered: a gameplay journey on a running server (ask and kill quests,
a kill quest retried from state 8, staff, copyover between commit and
delivery).

## Decisions (owner, 2026-12-11)

1. Settle in the quest-history save transaction and the existing watermark.
2. A character with no live `account_characters` mapping gets a **0** receipt
   and a log line.
3. Reuse `quest_award` (5); the receipt table identifies prepared deliveries.
