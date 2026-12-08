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
export file: the individual fact queries are not a single database snapshot
and late facts can change a future replay.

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

- XP queue admission failures now retain bounded hourly tallies; admitted
  batches and unflushed process memory still need durable idempotent batch
  receipts and recovery/coverage watermarks. Cargo queue rejection is logged,
  and ordinary and Divine receipts use actual credited proceeds including
  bonuses. Divine callback capture is still not transactional with settlement;
  ordinary capture is best effort. No historical cost-basis or proceeds
  values have been reconstructed. Do not attest cargo or XP coverage based
  solely on successful scorer runs.
- The camp audit now follows a successful locker departure, but the SQL audit
  is not a complete idempotent logical-session lifecycle. Use complete
  session telemetry only when independently verified; do not infer duration
  or retention from unmatched login/logout records. Stable account IDs and
  copyover-safe session closure need a durable schema and journey tests.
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
