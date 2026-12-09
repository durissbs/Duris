# Phase 2 calibration and verification gate

The candidate weights (epics 40, population 22, cargo 15, land PvP 15,
naval PvP 8, raw zone clear count 0) are a read-only comparison, not an
activated gameplay policy. The underlying observation scorer keeps its
existing weights. Policy revision 2 excludes epic-bottle transfers from
earnings and active-account evidence, and uses historical login identities
rather than the current character-to-account mapping. Unknown or conflicting
identity makes the population measure incomplete; an account active on both
factions within one hour contributes half an hour to each. Historical account
names are not immutable account IDs.

## Replay

Using the established scorer database environment and a read-only database
account, export an explicit whole-UTC-hour window within the active season:

```sh
python3 scripts/racewar_score_job.py --export-start START --export-end END > window.jsonl
python3 scripts/racewar_calibrate.py --allow-partial < window.jsonl
```

START and END are UTC Unix seconds. The end must precede the writer lag;
a partial deployment hour cannot be reconstructed exactly from hourly XP.
The exporter recomputes the facts with the current source policy, not the
rounded historical score row. It does not update the database. Replays of
different seasons or policy revisions must be run separately. Preserve the
export file: the exporter's individual fact queries are not a single database
snapshot (the readiness report's are) and late facts can change a future replay.

Every exported domain starts with source_health=unknown. A staff reviewer
may set source_health=verified and supply nonempty health_evidence only after
independently checking the entire window for gaps, settled receipts, coverage,
and compatible collector versions. A known gap is source_health=gap. Sample
validity and duration are separate. --allow-partial cannot override unknown
health or missing required domains. The labels original and candidate refer
to weights evaluated on the same corrected input, not the previously
published historic score. The six-day December example remains an arithmetic
fixture, not a verified score after the source-policy changes.

## Remaining merge/activation gates

- XP batches are exactly once by receipt and retained until confirmed;
  collection segments record XP and cargo coverage and every loss as a gap
  (migration 0064, below). Ordinary and Divine receipts use actual credited
  proceeds including bonuses. No historical cost-basis or proceeds values
  have been reconstructed. Coverage comes from the segments, never from
  successful scorer runs or matching totals.
- The camp audit now follows a successful locker departure, but the SQL audit
  is not a complete idempotent logical-session lifecycle. Use complete
  session telemetry only when independently verified; do not infer duration
  or retention from unmatched login/logout records. Activity is attributed
  to account incarnations (name and creation time, migration 0064).
- Actual earned epic deltas include legitimate gameplay modifiers and PvP
  awards. They are useful progression observations, not a faction-neutral
  capability measure. Before assistance can use the score, capture the
  configured base stone payout at touch time (not the modified epic_value),
  version the durable fact, split incentive and PvP reward components, and
  replay normalized and actual reward scenarios. Raw zone counts remain
  diagnostic. Never let an assistance multiplier itself certify recovery.

Do not mark Phase 2 complete or activate Phase 3 on this PR alone. No
production schema, historical rows, or gameplay settings are changed.

## Configured stone payout comparison

After the staged writer is explicitly enabled, new stone awards carry the configured epic value per intended group member
and the configured intended group size in version 5 of the existing immutable
zone command and committed receipt. The reward calculation, actual award
amount, player ledger and legacy receipt readers remain unchanged. The
nominal zone value is base times intended group size, a single amount per
committed touch, allocated proportionally between eligible factions. It is
not a second score category and is not an estimate of actual credited epics.

Use a staff-authorized read-only account with SELECT on the relevant zone,
receipt, epic ledger, season and session tables (do not grant raw receipt
access to the public reporting account). With the same RACEWAR_SCORE_DB_
environment convention, run:

```sh
python3 scripts/racewar_stone_values.py --start START --end END
```

The script exports only aggregate zone values and counts, not full receipts
or account identities. Reason codes 1 and 23 are stone awards, 2, 3 and 22
are PvP awards, and 9 is a transfer excluded from earned totals. The paired report verifies each eligible recipient against the deterministic
child ledger identity, receipt PID, amount, faction, level and reason. Both
nominal and paired committed amounts use the same recorded-touch cohort.
Known third factions retain their own nominal share; unknown identities or
missing awards prevent a comparison percentage. Separate all-source committed
amounts include non-recorded stones and other rewards and must not be compared
as if they were paired. A single SQL statement reads the paired and aggregate
facts from the same snapshot. Committed ledger awards are not proof that a
historical ordinary award reached a saved player balance. It has no independent collection-health attestation and
does not qualify or drive assistance. Old receipts and unknown configurations
remain unknown; no historical base payout is guessed. A window with missing
metadata or attribution withholds the nominal comparison percentage, while
showing known subtotals. The existing hourly scorer is unchanged.

The next steps are to validate a full observation window of new receipts,
compare normalized versus actual progression, and implement durable cargo/XP
coverage and complete session identity/closure. No migration, gameplay
modifier, or production change is included in this follow-up.

The v5 writer is disabled by default. Follow the staged rollout in
[epic stone recovery](../guides/epic-stone-recovery.md) before enabling
`racewar.stoneValues.writeV5=1`. No production switch is authorized by this PR.

## Phase 2 readiness follow-up

Run the staff-only read-only report after the reader-first deployment and
explicit v5 writer activation:

```sh
python3 scripts/racewar_phase2_readiness.py --start START --end END
```

For independent XP telemetry diagnostics, optionally supply both
`--telemetry-environment ID --telemetry-season ID` using the actual production
telemetry scope, not the racewar season epoch by assumption. Read-only staff
credentials need SELECT on the existing receipt and telemetry tables. No
account names, character IDs or receipt blobs are output. A paired v5 touch
confirms observed new-format data, not the live configuration switch or
coverage. Confirm the property and recovery binary independently.

The report uses outcome-based account-hours (existing immutable login audit
mapping), deduplicates alts, splits shared account-hours, excludes mixed-at-anchor
accounts from side-specific retention (later switches remain in the original cohort), and gives day 1/3/7 exact return
numerators and mature denominators using complete UTC days. This does not
measure churn, continuous playtime, or stable account identity. A 30-day
window allows a mature 7-day cohort; the scoring window is one day.
Unknown collector coverage prevents certification of retention.

The proposed progression policy is **75% nominal configured stone reward,
25% outcome-active account-hours**, with raw zone count, paid epic bonuses,
combat and economic receipts separate. This intentionally avoids raising a
faction's recovery score merely by increasing its reward multiplier.
Shipping remains a separate economic-assistance dimension; gross proceeds
are not a bonus-neutral capability measure. Both required domains need at
least ten observations (paired touches and distinct accounts respectively),
a full one-day window, complete attribution and independent source-health
verification. The existing signed tier thresholds remain: weaker share
45% or more balanced; below 45/40/35/25% tiers 1/2/3/4. Escalate after 24
consecutive valid hourly recommendations; de-escalate after 48; at most
one tier per day, recover through neutral before switching sides.
The pure replay helper exercises the existing hysteresis, but the CLI
always leaves coverage unverified and cannot recommend an active tier.
The live scorer and gameplay remain unchanged.

### Remaining durable collector implementation

The readiness checks compare independently committed Divine sale receipts
with the gross cargo facts and, when explicitly scoped, XP observations and
gap records from the established telemetry stream. The cargo totals have incompatible timestamps and cannot identify a missing
operation; no mismatch flag is emitted. Telemetry gaps use overlapping bounds
and XP observations are grouped by observation status. Matching totals are not
proof. Window boundaries and producer scope can differ.

Migration 0064 implements the durability gate:

- **XP, exactly once.** Each XP batch gets a fixed ID. Its `xp_batch_receipt`
  row commits in the same transaction as its totals. A batch stays in memory
  until its commit is confirmed and is retried under the same ID; a retry of a
  batch that did commit is refused by the receipt (duplicate key) and counts
  nothing. Copyover is cancelled, with the server left running, while any XP or
  cargo fact lacks a confirmed outcome.
- **Collection segments.** `racewar_collector_run` records each uninterrupted
  segment of collection. Its `confirmed_through` advances each minute to the
  oldest XP or cargo fact still in memory, and every fact transaction also
  records its segment, so a committed fact always has one. A lost fact (queue
  capacity, an unconfirmed cargo write) taints the segment; the next pulse ends
  it without advancing its confirmed time and opens the next one in the same
  transaction. A clean copyover or shutdown ends it with everything confirmed.
  Boot ends any segment a crashed process left open, at the new boot time.
  A Divine trade awaiting completion holds `confirmed_through` at its
  admission time and prevents a clean end. An XP batch whose write rolled back
  is a recorded gap; one whose connection was lost is retried under its ID. A
  copyover that fails after the clean end records the next segment at once.
  The scorer reads source health before the facts it vouches for.
- **Source health.** A window's XP and cargo coverage is `verified` only when
  every segment overlapping it confirmed all its facts through the window's end
  (or its own clean end), `gap` otherwise, and `unknown` before collection began.
  Combat, zone and epic facts commit in the same critical transaction as their
  gameplay and are verified by construction; ship sinkings have no witness and
  stay unknown. The hourly scorer (policy revision 5), the export and the
  readiness report all use this, and only verified domains count toward a score.
  A server that never reached the database at all is indistinguishable from
  downtime; it can record no gameplay either, since logins need the database.
- **Account incarnation.** Each login audit records the account's creation time
  in its own transaction. Activity is attributed to (account name, creation
  time), so a deleted and recreated account is a different player. Audits
  written before 0064, or erased, have no creation time and are unknown, never
  guessed; windows that depend on them do not qualify.
- **Replay.** `racewar_phase2_readiness.py --replay-hours N` replays the
  shadow candidate (policy 6) hour by hour over the last N hours, reading every
  window from the same snapshot, with each window's own source health and the
  consecutive-hour tier hysteresis.

Ordinary shipping still records its analytics row after settlement rather
than in the settlement transaction; a lost row is a recorded gap, not a silent
loss. Historical cost basis and proceeds are not reconstructed.

## Consolidated Phase 2 deployment gate

PRs #79 and #80 are incorporated into the same release branch. Do not
deploy them separately. Phase 2 is **not complete** until every gate below
has evidence on the same release commit.

- [ ] Verify the deployed binary supports zone receipt v5 and turn on
  `racewar.stoneValues.writeV5=1` under the documented rollback boundary.
- [ ] Complete transactional cargo and XP observation (code complete in
  this branch, including migration 0064; verify in production): v4 Divine cargo
  commands include per-slot audit amounts and actor faction/level at admission;
  these rows commit alongside the settlement, with the existing inbox
  operation identity preventing duplicate replay. Old commands and outbox
  result version 3 remain readable. After the compatible reader is deployed,
  activate `racewar.cargo.writeV4=1`. Do not downgrade to an older command
  reader once v4 commands are admitted. XP batches are exactly once by
  receipt; ordinary cargo and any lost fact are covered by collection
  segments, so a loss is a recorded gap.
- [ ] Account incarnation (code complete, migration 0064): login audits
  carry the account's creation time; verify new audits fill it in production.
  Accounts cannot be renamed in game. Logical session duration is not used.
- [ ] Collector coverage from durable segments and explicit gaps (code
  complete, migration 0064): confirm production windows report `verified`
  after deployment and `gap` across a deliberate fault.
- [ ] Replay and validate normalized progression, separate economic/combat
  signals and tier hysteresis against verified production windows. The
  proposed 75/25 progression policy is not a final approved live policy.
- [ ] Pass all required CI checks, disposable database fault journeys,
  compatibility/rollback and end-to-end tests before merge. Confirm
  production deployment and one post-deployment validation exercise before
  advancing to Phase 3.

Schema migration fingerprints must be measured against the supported
database engines through the existing compatibility contract, not guessed
or bypassed. Keep unfinished implementation on this branch. No production
migration, reboot or assistance activation is authorized by this draft.

Revision 5 of the hourly observer scores the trailing day (revisions 1-4
used seven days) and counts a domain only when its sources are verified
(see above). Earlier rows are not rewritten. The normalized candidate uses
shadow policy 6. After deployment, scores qualify once a full day has been
collected with verified sources and post-0064 logins.

Ordinary and legacy (v3) Divine cargo rows now carry the actor's faction,
level and event time captured when the trade happens, so a delayed retry
cannot attribute it to a later faction, level or deleted player (0 means
unknown). Copyover drains the cargo queue after the critical command and
outbox drains and is cancelled, with the server left running, while any
queued row lacks a confirmed outcome. Shutdown cannot wait: rows published
after its final writer drain are logged as `unconfirmed_at_drain` gaps. The
readiness report reads season, scope and every evidence query from one
REPEATABLE READ snapshot. A process crash still loses facts that were only in
memory; the collection segment it leaves open marks that time as a gap.
