# Non-fatal PvP encounter capture (draft)

The producer collects accepted opposing-player HP damage, merges overlapping participants while active, and closes after 60 seconds without observed damage. A participant death suppresses non-fatal publication. The asynchronous SQL writer stores metadata separately from pkill tables; no reward, frag, or scoring changes.

The website must enforce a minimum 30-minute cutoff after closed_at on every public path. Only metadata is stored in this first slice. No raw POV, equipment, private communications or account identifiers are exported.

Before marking ready: verify damage/hostility coverage (zero-damage, control, pet ownership, ranged and ongoing combat), death ordering, overflow and restart handling, migration lifecycle/pwipe/rename/erasure integration, writer failure recovery, full C++/SQL CI, and paired website end-to-end release boundary. Link fatal kill records and implement privacy-gated encounter-scoped POV in follow-up changes before declaring full scope complete.
