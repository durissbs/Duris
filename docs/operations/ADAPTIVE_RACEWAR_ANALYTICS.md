# Adaptive racewar analytics — Phase 1

Status: implementation contract plus the pure scoring policy in `scripts/racewar_scoring.py` (tests: `tests/async/test_racewar_scoring.py`). Nothing calls it yet: no telemetry, storage, scheduler or reporting is implemented, and nothing may be enabled or deployed until the gates below are met.

## Phase 1 as built

Phase 1 implements the trimmed scope in
[ADAPTIVE_RACEWAR_SOURCE_AUDIT.md](ADAPTIVE_RACEWAR_SOURCE_AUDIT.md#proposed-phase-1-scope-814-hours).
Nothing below changes gameplay.

- **Facts.** Migration `0063_racewar_analytics_facts` stores faction and level on
  combat participants, zone-touch participants, logins/logouts and epic awards, base
  epics on
  combat participants and difficulty on zone touches, each as committed. Combat
  takes them from the outcome; zone touches, logins and other epic awards read the
  character's saved row inside the same transaction. New tables: `ship_sink_event` and `cargo_trade`
  (queued beside the event, not transactional, so a crash can drop a row),
  `xp_gain_hour` (flushed hourly and at shutdown/copyover; a crash loses the
  unflushed hour) and `racewar_score`.
- **Scoring.** `scripts/racewar_score_job.py` runs hourly
  (`deploy/systemd/duris-racewar-score.{service,timer}`) and scores each completed UTC
  hour over the trailing day with `scripts/racewar_scoring.py`. Weights, revised
  after community discussion: zone clears 25, epics earned 25, active players 20, land
  PvP 15, ship PvP 8, cargo 7. Epics count awards only (not purchases, refunds or staff
  adjustments). Active players are account-hours in which an account gained XP,
  touched a stone, took part in a kill, traded cargo or earned epics, so idling does
  not count. Major artifacts held by each side are recorded beside the score as a
  cross-check and not scored. XP stays recorded in `xp_gain_hour` for Phase 2.
- **Simplifications against the contract below.** Repeat caps use character pairs,
  not account pairs; active accounts use the current account of each character;
  the artifact cross-check is the holding at scoring time; "complete" means the window starts
  after collection began, with the 10-sample and 80%-weight rules guarding sparse
  data; there is no separate outbox, checkpoint or replay worker, because the source
  rows are already immutable and deduplicated.
- **Staff view.** `world racewar` (trusted staff) shows the latest hour: score,
  coverage, hypothetical tier, progress toward the next tier and each domain.
- **Public view.** `racewar` (every player, help topic RACEWAR) shows the score for the
  hour ending at midnight UTC yesterday: the one-day overall share, and for each area
  only "Good ahead" (share at least 55%), "Evil ahead" (45% or less), "even" or "not
  enough data". It updates once a day and runs a day behind, so it gives no live
  intelligence; it shows no tiers, counts or samples. This replaces the contract's
  staff-only rule for Phase 1 by owner decision.

### Enabling

1. Apply migrations through `0064` and deploy the server built from this change.
2. Before deploying the scorer, install `deploy/sql/racewar_scorer_views.sql` in
   the target database as a stable database administrator/definer with SELECT on
   the underlying tables. Re-run the script when its view definitions change.
   Create a scoring account with read access to the facts and write access to scores:

   ```sql
   CREATE USER 'duris_racewar'@'127.0.0.1' IDENTIFIED BY '<password>';
   GRANT SELECT ON <db>.combat_outcome TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.combat_outcome_participant TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.zone_touch_outcome TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.zone_touch_outcome_participant TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.session_audit_outcome TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.ship_sink_event TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.cargo_trade TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.xp_gain_hour TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.epic_ledger TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.artifacts TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT (pid, racewar, level) ON <db>.player_data TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT (pid, account_name) ON <db>.account_characters TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.season_reset_state TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.racewar_collector_run TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.racewar_stone_receipt TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.racewar_divine_receipt TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.racewar_telemetry_progression TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT ON <db>.racewar_telemetry_gap TO 'duris_racewar'@'127.0.0.1';
   GRANT SELECT, INSERT ON <db>.racewar_score TO 'duris_racewar'@'127.0.0.1';
   ```

   For an existing installation, pause the hourly scorer, install the views and
   grant access to them first. Deploy the updated scorer before resuming.
   Inspect `SHOW GRANTS FOR 'duris_racewar'@'127.0.0.1'` and revoke any existing
   direct SELECT grants on `critical_operation_inbox` and `telemetry_interval`:
   `REVOKE SELECT ON <db>.critical_operation_inbox FROM 'duris_racewar'@'127.0.0.1';`
   and `REVOKE SELECT ON <db>.telemetry_interval FROM 'duris_racewar'@'127.0.0.1';`
   (run each only if present). Remove any broader inherited or database-wide
   grants that would still expose either table. Verify the scorer can query all
   four views but cannot read either raw table. The views expose only settled
   receipt fields and anonymous progression/gap diagnostics, not raw payloads,
   encounter records or telemetry actor identifiers. Do not use the scorer as
   the view definer. These are operator-managed views, not gameplay migrations.

3. Put `RACEWAR_SCORE_DB_DATABASE`, `RACEWAR_SCORE_DB_USER` and
   `RACEWAR_SCORE_DB_PASSWORD` in `~/.config/duris/racewar-score.env` (mode 0600), then
   install and start the timer as for [login statistics](LOGIN_STATS.md):

   ```sh
   cp ~/duris/deploy/systemd/duris-racewar-score.{service,timer} ~/.config/systemd/user/
   systemctl --user daemon-reload
   systemctl --user enable --now duris-racewar-score.timer
   ```

Scores become available once a full day of verified, faction-tagged data exists. To stop
scoring, disable the timer; collection itself is cheap and has no switch.

Verification: `python3 tests/async/test_racewar_scoring.py`,
`python3 tests/async/test_racewar_score_job.py` and
`tests/async/run_racewar_score_job_mysql.sh` (scores seeded facts on a disposable
MariaDB); the combat, zone-touch and session-audit harnesses in `make test-db` check the
captured factions.

## Objective
Retain players on disadvantaged factions without enforcing equality, penalising the winning faction or altering PvP outcomes. Phase 1 is observation only. No reward, price, mob, ship, combat, frag cap or boon adjustments.

## Data contract
Record authoritative committed gameplay outcomes, not attempted commands. Attribute to canonical account and faction at event time; exclude staff, NPCs and exempt accounts from player population. Preserve season identifier, UTC timestamp, event type, source event identity, faction and relevant quantities. Deduplicate replay using stable source identifiers; do not record secrets, chat, IP addresses or raw command strings. Use existing MariaDB persistence and additive, guarded migrations; audit actual source hooks before integration.

| Domain | Required observations |
| --- | --- |
| Land PvP | Base validated frags, deaths, distinct opponents, repeat-victim concentration |
| PvE/zones | Completion identity, zone difficulty/version, eligible participant accounts, group size, attempts where reliably observable |
| Population | Active non-idle account minutes, unique active accounts, concurrent activity by UTC hour, peak population |
| Progression | Base XP and epic awards before multipliers, level distribution and level changes |
| Naval | Ship ownership/class snapshots, active captains and sailing time, PvP/NPC/environment losses and victories, cargo deliveries, base value and net profit, purchase/repair/replacement costs |
| Economy/equipment | Platinum sources and sinks, merchant and enhancement costs, item acquisition and enhancement events; distinguish transfers from creation |
| Retention | Active cohorts, return after inactivity, login frequency, 7/14/30-day return rates, post-PvP-death return and activity |

Preserve raw or sufficiently granular facts throughout a wipe so alternative weights and thresholds can be replayed. Define active time with explicit idle cutoff, deduplicate concurrent sessions and cap intervals at disconnect/reboot. Mark incomplete intervals and missing telemetry; never equate unknown with zero. Retention cohort denominators and observation censoring must be explicit. Use UTC buckets for timezone patterns, not inferred personal locations.

## Scoring
Provisional weighted shares: zones 25%, epics earned 25%, active population 20%, land PvP 15%, naval PvP 8%, cargo trading 7%. Economy/equipment and retention are diagnostic initially. Specify within-category aggregation, difficulty versioning and repeat-event caps before activation. Do not count naval kills or cargo earnings twice. Compute each share from eligible base metrics; unavailable/zero-total categories are unknown, not losses. Report coverage; suppress tier recommendations when evidence is insufficient. Configurable weights must be nonnegative and sum to 100; reject invalid configurations atomically. Maintain config revisions and score history. Recompute hourly for 24h, 7d (primary), 14d, 30d and season-to-date windows. Use unrounded scores for thresholds.

Illustrative weaker-side thresholds: >=45 balanced; [40,45) tier 1; [35,40) tier 2; [25,35) tier 3; <25 tier 4. Require 24h sustained deterioration, 48h sustained recovery, at most one tier transition per day; define reset on missing samples and neutral transition before switching beneficiary. Persist recommendation state across reboot. These are recommendations only, not gameplay inputs.

## Reporting and operations
Staff-only detailed diagnostics including domain shares, coverage, score revision, tier history and cohort measures. Public balance command reports monitoring status only; exact scores and hypothetical tiers are staff-only in Phase 1. Staff controls for collection and scoring, independent of all gameplay. No production migration or deployment without owner permission. Require the durable ingestion and bounded observational paths defined below; quantify lag/drops, avoid blocking gameplay, and document recovery and retention policy. Observe 14 days minimum, preferably 30, before Phase 2 decisions.

## Implementation gates (all pending)
- Audit existing MariaDB schemas, event receipts, zone completion definitions, ship/cargo lifecycle, account activity, and reward hooks; document source mapping and unavailable metrics.
- Add additive migration, durable idempotent ingestion, aggregation and season handling for every domain above.
- Implement configurable scoring, historical replay, coverage and recommendation hysteresis.
- Implement staff reporting and privacy-safe public command; document operations and rollback.
- Test duplicate/replayed awards, reconnects, idle time, cross-faction changes, mixed groups, repeated opponents, ship losses, cargo accounting, transfers, empty data, boundary timestamps, reboot, migration rerun, season reset, failure/backpressure, invalid configuration, tier transitions and no gameplay change.
- Run changed-line formatting, build, focused regression and persistence journeys per AGENTS.md; verify required checks on exact head. Do not enable collection, scoring or reporting until the runtime implementation and its review are complete.

## Mandatory correctness contract (review findings 2–11)

Finding numbers refer to the adversarial review recorded on [durissbs/Duris#49](https://github.com/durissbs/Duris/pull/49).

### Durable ingestion and source mapping
Reuse the existing critical-command operation IDs and committed receipts (see src/persistence/critical_command.h: combat_outcome, epic, zone, shop_trade, divine_trade, item_transfer and related operations). Verify actual committed payloads and attribution before using them; a command type alone is not proof of a usable metric. For transactional outcomes insert the analytics outbox fact in the same MariaDB transaction, or prove the existing immutable receipt can be replayed with complete facts. Consume with a unique (environment, season, source namespace, operation ID, fact type, participant ordinal) key and commit fact and checkpoint atomically. Conflicting duplicate payloads are errors and invalidate coverage, not silent overwrites. Never advance checkpoint past failed work. Use committed ingestion order, not acceptance timestamp or an auto-increment ID alone as proof that earlier transactions committed. Reconcile receipt counts and backlog. No new synchronous database round trips from gameplay hooks. Nontransactional sources use existing bounded telemetry admission, loss/gap records and producer lifecycle; missing crash tails are unknown. If telemetry fails, gameplay continues and recommendation becomes unavailable, not falsely balanced.

Initial source audit: docs/telemetry/ACTIVITY.md and SESSION_STATE.md describe existing typed classifier, monotonic counters, gap handling and copyover semantics; verify runtime wiring, persistence and actual availability before adding another collector. src/world/zone_story_quest_feature.c counts eligible story quests, which must not be treated as evidence of equipment-zone clears without checking semantics. src/ships/ship_combat.c distinguishes sinking and reward settlement from later destruction; use one authoritative settled outcome, not both. src/ships/ship_cargo_transaction.h and ship_shop.c are cargo transaction candidates. Inspect actual ownership, faction, cost basis and commit boundaries. Missing sources remain explicit implementation blockers, not proxy metrics.

### Attribution and raw facts
Persist event-time faction, eligibility and stable non-reused account identity; no retrospective attribution from current character, owner or account state. Account-level activity uses union of eligible non-idle intervals, split at faction, season and UTC boundaries; monotonic duration, UTC labels only. Reuse typed classifier v1: keepalive, automatic combat, following and spam do not extend activity; unknown time is not active. Cap crash intervals at confirmed frontier; preserve gap flags. Bot presence is observed activity, not proof of human engagement. Exclude NPC/staff/exempt actors consistently from scores. Preserve eligible mixed-group participants and allocate exactly one completion across their factions proportionally, using stable encounter/reset identity; record attempts separately. Keep difficulty version and positive configured difficulty weight at completion, never infer from current area. Ship loss is one settled incident with owner/captain/attacker faction snapshots, cause and ship ID; separate destruction, repair, ownership transfer, cargo sale and cargo delivery. Record actual signed ledger deltas, gross receipts and attributable cost basis separately; net profit unknown if cost basis unavailable. Transfers do not create wealth or equipment. Naval outcomes must not also contribute to land PvP; store provenance and classify once. XP/epic facts preserve base award and final award separately.

### Scoring policy v1 (provisional, observation only)
Use six independently interpretable nonnegative domain measures: validated land frag credit (cap each ordered account pair at 1 credited frag equivalent per UTC day for scoring only); difficulty-weighted unique equipment-zone clears (fractional group credit, cap each zone/faction at one completion equivalent per UTC day for scoring only); active account-hours (hours with a recorded gameplay outcome); naval validated PvP ship-win credit (one incident distributed among eligible victorious factions, cap ordered opposing account pair at one incident equivalent per UTC day; ambiguous attacker identity excluded); gross cargo sale receipts (net trading profit is signed, so it is a diagnostic); epics earned from awards. Store all uncapped raw observations, including XP, cargo and losses, as diagnostics for later policy replay. No signed or mixed-unit values enter this version. Caps are provisional policy parameters, not gameplay restrictions. Within each domain share = faction eligible measure / both factions' total; counterpart = 1 minus share. Zero combined total is unavailable. Require healthy bilateral source coverage across the whole window, no unresolved gaps or backlog, and at least 10 distinct eligible source outcomes combined for each event domain (population: at least 10 combined active accounts). Zero on one side is valid if collection is demonstrably healthy on both. Require at least 80% configured weight available and healthy population domain; otherwise score/recommendation unavailable. Renormalize available weights by their sum; compute exact rational or checked fixed-point values, compare unrounded thresholds, report coverage and missing categories. `scripts/racewar_scoring.py` hard-codes these v1 defaults (weights excepted); making them configurable belongs to the pending scoring gate. Store immutable versioned policy/config and fact cutoff; replay with explicitly selected version and no live state mutation. Revisions reset streaks. These numerical defaults require empirical calibration; do not use them to apply gameplay bonuses.

### Scheduling and failure semantics
Use UTC hour slots, half-open windows [end-duration,end), clipped to season start and explicitly labelled partial. The recommendation requires a full one-day window. Evaluate only completed slots behind verified source watermarks; missing or late facts invalidate affected slots rather than silently changing past published results. Store revisions for corrected historical reports. Live recommendation uses a unique season/policy/hour key and transactional row lock or compare-and-swap for score, streak and recommendation publication. Scheduler and manual refresh share this path; retry of same slot is idempotent. Historical replay is isolated. Require 24 consecutive valid hourly observations for escalation and 48 for recovery; missing slots, policy change or ambiguous evidence reset streaks, not backfill them. One transition per rolling 24h; move only one tier toward target; return through neutral before switching beneficiary, with fresh streak. Unavailable status exposes no current recommendation; persist last valid internal state with timestamp, never advertise stale state. Test exact threshold boundaries and simultaneous refresh/restart.

### Privacy and resource limits
Exact scores, cohorts, activity and diagnostics staff-only in Phase 1, with permission checked at every command, API, GMCP and export boundary. Public command may report monitoring enabled/disabled only (superseded for Phase 1: see "Public view" above); future coarse faction bands require separate privacy review, fixed delayed cadence and small-cell/differencing safeguards. No individual IDs in public logs. Restrict DB/export access and audit staff access. Keep wipe history, define deletion/retention and protected backups; use opaque account keys, not names or personal identifiers in exports. Preserve immutable season identity and restore generation namespace; late old-season facts remain in old season, unknown epochs quarantined. Restore facts/checkpoints/aggregates together or rebuild/reconcile from authoritative receipts before reporting; never reuse identity after restore or account deletion. Season rollover atomic, no old facts in new windows.

Use bounded queues/batches and indexed season/time/domain queries; incremental hourly aggregates, bounded catch-up and one replay worker with cancellable work and read-only snapshot. Define measured capacity and storage budget before enabling; alert on backlog, gaps, disk growth and game-loop latency, degrade reporting rather than discard facts silently. Keep raw wipe facts; do not purge to satisfy a queue limit. Verify slow DB, crash, full queue, long wipe and concurrent replay in load tests.

### Retention cohorts
Freeze account cohorts by first qualifying active day in the baseline window and faction at cohort entry. For N-day return, denominator includes all eligible cohort accounts with a complete N-day observation horizon, including those never returning; censored and incomplete coverage reported separately. Define return as qualifying activity on UTC day N after cohort entry (also report any return within days 1..N separately). Distinguish first-seen, existing and reactivated accounts; use at least 30 days of observable prior history for reactivation after 30 days inactive, otherwise unknown. Report post-death activity and return separately, with fixed follow-up horizon and unique account/death cohort definitions. Report absolute counts, rates, sample sizes and faction switches; no causal claims from uncontrolled pre/post trends.

## Review closure
Findings 2–11 have design-level dispositions above; runtime fixes and evidence remain pending. Finding 1 remains open until every required collector, migration, scoring/reporting integration and regression gate is implemented and verified. Do not close findings merely because the specification describes their fixes.
