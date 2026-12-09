-- Racewar analytics Phase 2: durable collection evidence. Observation only.
-- * session_audit_outcome.account_created_at: the account's creation time, read in the
--   audit's own transaction, so an account deleted and recreated under the same name
--   is a different incarnation. Existing rows stay NULL (identity unknown).
-- * xp_batch_receipt: one row per committed XP batch, inserted in the batch's
--   transaction, so a resubmitted batch is refused instead of counted twice.
-- * racewar_collector_run: one row per uninterrupted collection segment of a server
--   process. confirmed_through is the time before which every XP and cargo fact the
--   segment produced has committed; ended_at closes the segment.
-- Guarded and re-runnable; a table that does not exist (partial test schemas) is left alone.
SET @racewar_sql = IF(NOT EXISTS(
    SELECT 1 FROM information_schema.tables
    WHERE table_schema=DATABASE() AND table_name='session_audit_outcome') OR EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='session_audit_outcome'
      AND column_name='account_created_at'),
    'SELECT 1',
    'ALTER TABLE session_audit_outcome ADD COLUMN account_created_at TIMESTAMP NULL DEFAULT NULL');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

CREATE TABLE IF NOT EXISTS xp_batch_receipt (
    batch_id BINARY(16) NOT NULL,
    run_id BINARY(16) NOT NULL,
    entries SMALLINT UNSIGNED NOT NULL,
    committed_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    PRIMARY KEY (batch_id),
    KEY idx_xp_batch_receipt_run (run_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS racewar_collector_run (
    run_id BINARY(16) NOT NULL,
    started_at TIMESTAMP(6) NOT NULL,
    confirmed_through TIMESTAMP(6) NOT NULL,
    ended_at TIMESTAMP(6) NULL DEFAULT NULL,
    PRIMARY KEY (run_id),
    KEY idx_racewar_collector_run_time (started_at, ended_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
