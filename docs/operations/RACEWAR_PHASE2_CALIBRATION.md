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
