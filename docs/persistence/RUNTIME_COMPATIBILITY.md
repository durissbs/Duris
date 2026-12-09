# Runtime Database Compatibility

The server refuses to mutate database state or publish gameplay until the configured
database proves the exact migration, schema, and connection contract. This is a
read-only compatibility gate, not an automatic migration mechanism.

Migration 0038 adds `player_data.learned_flight_stops` as an unsigned, non-null
64-bit mask defaulting to zero. It stores discoveries with character status and EXP;
the season reset clears it even though player rows are retained.

## Required installation sequence

For a fresh development database, load the sealed 170-table baseline,
adopt that exact fingerprint, and run the immutable migration head:

```sh
mysql "$DB_NAME" < migrations/bootstrap_multithread_safe.sql
python3 scripts/migration_runner.py adopt --kind fresh_bootstrap
python3 scripts/migration_runner.py run
./migrations/verify_runtime_compatibility.sh
```

The current head is `0064_racewar_durable_observation` (sequence 65), and the contract
describes 207 current tables: the 170-table baseline plus the post-baseline runtime tables created
by immutable migrations. Migration 0029 adds the replay-safe
`critical_operation_inbox.failure_stage` receipt field as `SMALLINT UNSIGNED NOT
NULL DEFAULT 0` immediately after `result_code`; it creates no table. A legacy clone
may already contain that column from the earlier compatibility DDL. The immutable
step is guarded and re-runnable: it verifies the existing shape, preserves all rows,
and records sequence 29 rather than trying to alter the old immutable history.
Migration 0054 widens the critical inbox result column to `VARBINARY(8192)` for
full-group combat results. Its guarded widening preserves prior results; the
runtime metadata fingerprints were measured on MariaDB 10.11 and MySQL 8.0.
Migration 0030 adds the protected `telemetry_quarantine` table used to isolate and
replay record-specific telemetry storage failures without blocking the stream.
Migration 0033 adds `item_owner_audit`, one row each time a save takes an item from
another owner (see [Player Save Pipeline](PLAYER_SAVE_PIPELINE.md#what-a-save-writes)).
It is additive, has no foreign keys, and an existing database must apply it before
the updated binary boots. Migration 0034 drops the death custody, restitution and
economy accounting tables (see [Immutable Migrations](IMMUTABLE_MIGRATIONS.md)), and
migration 0035 gives every account bank the opening baseline boot requires. Migration
0036 widens `log_entries.ip_address` to `VARCHAR(45)` so an IPv6 address is kept whole.
0037 adds nullable account identity and staff-status snapshots to session audit outcomes.
0039 adds `level_cap.level_good` and `level_evil`, the level each side has unlocked
beyond the level open to all.
0040 records killer-side ally counts on combat outcomes. 0041 widens legacy
`pkill_info.log` columns to `MEDIUMTEXT` for 99,999-byte public combat snapshots;
existing rows are preserved and canonical `MEDIUMTEXT` columns need no alteration.
Unexpected `LONGTEXT` columns and other noncanonical metadata are preserved but refused before recording migration
success; their metadata does not match the runtime contract.
Fingerprints are measured on clean `mysql:8.0` and `mariadb:10.11` schemas with
`tests/async/telemetry_rollup_schema_mysql.py --update-contract`; they must not be
copied from a production-derived clone.

0050 adds nullable `critical_operation_inbox.expected_outbox_events` after
`committed_at`, without adding a table or assigning historical zeroes. The writer
commits new expectations with the existing canonical result; replay preserves
historical NULL. The immutable runner must apply/verify sequence 50 before this
writer boots. The exact MariaDB 11.8 online option is
`--online-outbox-expectations`; target/backup/allow-list/history/lock safeguards
remain in force. See [IMMUTABLE_MIGRATIONS.md](IMMUTABLE_MIGRATIONS.md).

0042 widens the ten base stats to signed shorts. 0043 adds
`player_data.last_read_news_hash VARBINARY(64) NOT NULL DEFAULT ''` for the
per-character unread-news marker. Both preserve existing player rows. The news
migration is guarded, verifies the complete column shape and its position after
`learned_flight_stops`, and refuses an incompatible pre-existing column. Apply it
before starting the updated database-backed server; it adds no table.

0044 adds nullable `artifact_domain_state.canonical_item_uid`, a unique UID key,
and default-zero `identity_state` without replacing the existing nullable custody
FK. An unclaimed NPC/ground item can have a physical identity before it has a
custody row. States are 0 unresolved, 1 present, 2 retired and 3 proven absent;
present/retired require a positive UID, while unresolved/absent have NULL. Legacy
rows remain unresolved, with all timer/soul/custody evidence unchanged. Separate
column/index guards permit interrupted DDL replay, and the verifier refuses
incompatible shapes or inconsistent UID/state rather than rewriting evidence.
This storage migration does not itself choose canonical copies or enforce
admission; those runtime changes remain tracked in issue #67's plan.

0045 appends nullable signed `pkill_info.webinfo_at_capture TINYINT DEFAULT NULL`.
NULL preserves unknown historical consent; 0 denies publication; 1 permits the
website to consider the captured equipment/log under its release and saved-toggle
gates. Existing text is preserved, and old writers default to NULL. Deploy the
compatible withholding reader first, then apply this additive migration before
starting the v4 capture producer. Keep the column and reader gate during rollback;
an older binary's exact schema contract will not accept this migration head.

0046 inserts the missing Marduk and Enlil Nexus catalogue rows after checking both
IDs and reserved names for conflicts. Existing matching configuration, alignment
and touch timestamps remain unchanged. Both new rows start neutral with no stat
benefit. The migration adds no table or column, so metadata fingerprints stay the
same; the migration head, apply/verify checksums and history checksum advance.
Apply it before starting the updated SQL-backed binary. See the
[Nexus handoff](https://github.com/durissbs/Duris/blob/76262c0b71da4bf1e835228475930a966fb08310/docs/records/nexus-stones-109-investigation.md) for world/ship
dependencies, operator checks and the separate production acceptance work.

An existing populated database must first be upgraded only on a disposable clone.
Run the legacy convergence, then the immutable runner against the same clone before
running the read-only runtime verifier:

```sh
MIGRATION_ENV_FILE=/path/to/clone.env ./migrations/run_migration.sh
# clone.env is owner-readable, mode 0600, and still targets only the clone.
set -a; . /path/to/clone.env; set +a
python3 scripts/migration_runner.py run
./migrations/verify_runtime_compatibility.sh
```

If the clone already has `failure_stage`, migration 0029 takes its no-op branch and
still records the checksummed migration. If it does not, the migration adds the
column with default zero; existing receipt rows remain present and at stage zero.
Rebuild the native server after the checked-in compatibility header changes (`make -C
src`, or the approved clean production build) and stage that rebuilt binary before
any boot attempt. Never treat a successful SQL migration as proof that an old
binary is compatible.

The legacy upgrade remains guarded and additive; a database left at head
`0029_critical_failure_stage` must not be booted with this contract. An existing database must
first complete the clone sequence above. Never run migration or destructive
verification commands against production.

## Boot gate

`initialize_mysql()` opens the main connection through the shared trusted connection
constructor. Before any lookup write, item UID reservation, pool/worker startup,
recovery replay, listener acceptance, or gameplay publication, it verifies:

- the sealed baseline ID and table-name fingerprint;
- immutable migration ID, sequence, apply/verifier hashes, applied count, and history
  checksum;
- all 198 tables, InnoDB engine, and `utf8mb4_unicode_ci` collation;
- normalized table, column, default, index, and foreign-key metadata against the
  checked-in MySQL 8.0 or MariaDB 10.11 fingerprint;
- `utf8mb4`, UTC, READ COMMITTED, strict SQL modes, ten-second connection/read/write
  deadlines, exact target allow-listing, and verified TLS for remote hosts.

Failures abort boot with stable `COMPAT-E001`, `COMPAT-E002`, or `COMPAT-E003`
reason IDs. Messages identify only expected contract identities and never include
credentials, SQL text, or bound values.

## Race/class publication

The compiled race/class dataset is length-framed and SHA-256 checksummed. If both the
committed dataset state and a fresh checksum of live lookup rows match, boot performs
no lookup writes. Otherwise one InnoDB transaction upserts compiled rows, removes
obsolete IDs, recomputes the live checksum/counts, advances `lookup_dataset_state`
last, and commits. A statement or validation failure rolls back. A failed commit is
treated as ambiguous and also aborts boot with `COMPAT-E007`; the next boot revalidates
both state and live rows, so state cannot claim a version whose rows were not committed.

## Verification

```sh
python3 scripts/validate_runtime_compatibility.py
python3 tests/async/test_runtime_boot_compatibility.py
tests/async/run_lookup_dataset_mysql.sh
tests/async/run_runtime_compatibility_mysql.sh
RUNTIME_DB_IMAGE=mariadb:10.11 tests/async/run_runtime_compatibility_mysql.sh
RUNTIME_DB_IMAGE=mariadb:11.8 tests/async/run_runtime_compatibility_mysql.sh
```

The disposable full-schema tests prove a valid fresh schema and reject migration
history, missing-table, engine, collation, index, and column drift on the supported
variants: MySQL 8.0, MariaDB 10.11 and MariaDB 11.8, whose metadata fingerprint is
10.11's. The standalone verifier is read-only and may be used against an explicitly
configured development clone before starting the server.
