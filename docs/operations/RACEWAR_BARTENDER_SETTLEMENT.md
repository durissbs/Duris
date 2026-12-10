# Bartender fixed epic payout: durable settlement design

Status: **proposal, awaiting owner approval.** Implements the "Bartender quest
progression" section of `RACEWAR_PHASE3_ASSISTANCE.md`. Nothing here is built yet.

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
| `bartender` | true |
| `accepted_level` | `quest_level` (level band the quest was accepted at) |
| `completion_level` | `GET_LEVEL(ch)` |
| `side` | `GET_RACEWAR(ch)` |
| `signed_tier` | `racewar_assistance_signed_tier()`; 0 when assistance is off, stale or unavailable |
| `utc_day` | `occurred_at / 86400` (already frozen) |
| `account_name` | the session's account |

Staff (`IS_TRUSTED`) and NPCs never get a request. The snapshot codec gets a new
wire version for these fields; older snapshots decode with `bartender=false`.

Nothing is priced on the game thread except the frozen inputs. Retries and
recovery reuse the frozen request, so a later tier or day never reprices it.

## Settlement (in `apply_world_quest_history`, same transaction)

Only when the quest history row is **absent** (a matching row means this exact
completion already committed, and so did its receipt):

1. **Bind the account.** `SELECT a.account_name, a.created_at FROM
   account_characters c JOIN accounts a USING (account_name) WHERE c.pid=? AND
   c.deleted_at IS NULL FOR UPDATE`. If it does not match the frozen account
   name, the award is 0 (receipt still written). `created_at` is stored as the
   account incarnation, so an erased and recreated account name starts clean.
2. **Lock the account-day.** `INSERT INTO bartender_epic_day (account_name,
   account_created_at, utc_day, credited) VALUES (…, 0) ON DUPLICATE KEY UPDATE
   credited=credited`, then `SELECT credited … FOR UPDATE`. This row lock
   serializes every character of the account, on any connection.
3. **Price it.** `amount = racewar_assistance::bartender_award(accepted_level,
   completion_level, side, signed_tier, credited)`, with per-tier payouts and
   the cap read from properties, each clamped to the approved ceilings
   (25/30/35/40/50, cap 8).
4. **Write the receipt** (always, including 0):
   `bartender_epic_receipt(pid, quest_started, quest_target)` primary key, plus
   account, incarnation, `utc_day`, `signed_tier`, levels, `amount`,
   `epic_revision`, `previous`, `created_at`.
5. **If amount > 0:** `credited = credited + 1`; append one `epic_ledger` row
   through the same steps as `execute_epic_state` (baseline, `epic_revision`
   advance, `balance_after` from the ledger tail) with a new reason
   `bartender_award` (24) and an operation ID derived from (pid,
   quest_started, quest_target). Record `previous` = the latest prepared
   delivery revision for the pid, found across Divine PvP, Divine zone and
   bartender rows.

The player row's `epics` column is not touched here: as everywhere else, the
balance is memory's and the save writes it.

## Delivery (game thread) and recovery (login)

- After the save commits, the existing `committed` callback reads the receipt
  by its key and, if `amount > 0`, hands a `divine_epic_delivery` of a new
  `quest` kind to `divine_boon_delivery_completed`. `apply` adds exactly the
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
- The scorer already excludes the new reason: `SCORED_EPICS` and
  `EARNED_EPICS` are allowlists that do not contain 24. Quest XP and activity
  still count toward account-hours.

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

Disposable-MariaDB repository tests and native policy tests for:

- two alts of one account completing concurrently: exactly 8 paid, then 0;
- account switching and a recreated account name (incarnation);
- a quest finishing just before and just after UTC midnight;
- retry after an ambiguous commit, with no double receipt or ledger row;
- a disconnect or copyover between commit and delivery (recovered at login);
- staff, level 29/30 on either side, and an outstanding epic task (no
  penalty, no stacking);
- assistance disabled or stale (baseline 25), and the cap exhausted (quest
  completes, 0 epics);
- legacy pending reward is paid by the old path;
- XP, money and items are unchanged.

## Decisions needed

1. Approve settling in the quest-history save transaction and the existing
   watermark, instead of a new critical command type.
2. A character with no live `account_characters` mapping (legacy data) gets a
   **0** receipt and a log line, rather than a baseline payout.
3. The new reason type `bartender_award` (24), rather than reusing
   `quest_award` (5): legacy reason-5 rows are not prepared deliveries, and the
   watermark chain must be able to tell them apart.
