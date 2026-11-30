# Adaptive racewar analytics — Phase 1

Status: proposed implementation contract; no runtime telemetry is implemented by this document.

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
Provisional weighted shares: land PvP 30%, zones 25%, active population 20%, naval 15%, progression 10%. Economy/equipment and retention are diagnostic initially. Specify within-category aggregation, difficulty versioning and repeat-event caps before activation. Do not count naval kills or cargo earnings twice. Compute each share from eligible base metrics; unavailable/zero-total categories are unknown, not losses. Report coverage; suppress tier recommendations when evidence is insufficient. Configurable weights must be nonnegative and sum to 100; reject invalid configurations atomically. Maintain config revisions and score history. Recompute hourly for 24h, 7d (primary), 14d, 30d and season-to-date windows. Use unrounded scores for thresholds.

Illustrative weaker-side thresholds: >=45 balanced; [40,45) tier 1; [35,40) tier 2; [25,35) tier 3; <25 tier 4. Require 24h sustained deterioration, 48h sustained recovery, at most one tier transition per day; define reset on missing samples and neutral transition before switching beneficiary. Persist recommendation state across reboot. These are recommendations only, not gameplay inputs.

## Reporting and operations
Staff-only detailed diagnostics including domain shares, coverage, score revision, tier history and cohort measures. Public balance command may expose delayed aggregate faction score and explicitly hypothetical assistance tier only, never live population, zone location, individual participation or small-cell timezone information. Staff controls for collection and scoring, independent of all gameplay. No production migration or deployment without owner permission. Prefer bounded asynchronous ingestion or existing durable event receipts; quantify lag/drops, avoid blocking gameplay, and document recovery and retention policy. Observe 14 days minimum, preferably 30, before Phase 2 decisions.

## Implementation gates (all pending)
- Audit existing MariaDB schemas, event receipts, zone completion definitions, ship/cargo lifecycle, account activity, and reward hooks; document source mapping and unavailable metrics.
- Add additive migration, durable idempotent ingestion, aggregation and season handling for every domain above.
- Implement configurable scoring, historical replay, coverage and recommendation hysteresis.
- Implement staff reporting and privacy-safe public command; document operations and rollback.
- Test duplicate/replayed awards, reconnects, idle time, cross-faction changes, mixed groups, repeated opponents, ship losses, cargo accounting, transfers, empty data, boundary timestamps, reboot, migration rerun, season reset, failure/backpressure, invalid configuration, tier transitions and no gameplay change.
- Run changed-line formatting, build, focused regression and persistence journeys per AGENTS.md; verify required checks on exact head. No merge until runtime implementation and review are complete.
