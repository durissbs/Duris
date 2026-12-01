-- Racewar analytics Phase 1: keep each outcome's and epic award's faction and level
-- as they were when it committed, record ship sinkings, cargo trades and hourly XP, and hold
-- the hourly faction score. Observation only: nothing here feeds gameplay.
-- Existing rows get 0 (unknown). Each ALTER adds its columns in one statement,
-- so the guard on its first column makes the step re-runnable; a table that does
-- not exist (partial test schemas) is left alone.
SET @racewar_sql = IF(NOT EXISTS(
    SELECT 1 FROM information_schema.tables
    WHERE table_schema=DATABASE() AND table_name='combat_outcome_participant') OR EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='combat_outcome_participant'
      AND column_name='racewar'),
    'SELECT 1',
    'ALTER TABLE combat_outcome_participant
       ADD COLUMN racewar TINYINT UNSIGNED NOT NULL DEFAULT 0,
       ADD COLUMN level SMALLINT UNSIGNED NOT NULL DEFAULT 0,
       ADD COLUMN epic_base DOUBLE NOT NULL DEFAULT 0');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

SET @racewar_sql = IF(NOT EXISTS(
    SELECT 1 FROM information_schema.tables
    WHERE table_schema=DATABASE() AND table_name='zone_touch_outcome') OR EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='zone_touch_outcome'
      AND column_name='difficulty'),
    'SELECT 1',
    'ALTER TABLE zone_touch_outcome ADD COLUMN difficulty INT NOT NULL DEFAULT 0');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

SET @racewar_sql = IF(NOT EXISTS(
    SELECT 1 FROM information_schema.tables
    WHERE table_schema=DATABASE() AND table_name='zone_touch_outcome_participant') OR EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='zone_touch_outcome_participant'
      AND column_name='racewar'),
    'SELECT 1',
    'ALTER TABLE zone_touch_outcome_participant
       ADD COLUMN racewar TINYINT UNSIGNED NOT NULL DEFAULT 0,
       ADD COLUMN level SMALLINT UNSIGNED NOT NULL DEFAULT 0');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

SET @racewar_sql = IF(NOT EXISTS(
    SELECT 1 FROM information_schema.tables
    WHERE table_schema=DATABASE() AND table_name='session_audit_outcome') OR EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='session_audit_outcome'
      AND column_name='racewar'),
    'SELECT 1',
    'ALTER TABLE session_audit_outcome
       ADD COLUMN racewar TINYINT UNSIGNED NOT NULL DEFAULT 0,
       ADD COLUMN level SMALLINT UNSIGNED NOT NULL DEFAULT 0');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

SET @racewar_sql = IF(NOT EXISTS(
    SELECT 1 FROM information_schema.tables
    WHERE table_schema=DATABASE() AND table_name='epic_ledger') OR EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='epic_ledger'
      AND column_name='racewar'),
    'SELECT 1',
    'ALTER TABLE epic_ledger
       ADD COLUMN racewar TINYINT UNSIGNED NOT NULL DEFAULT 0,
       ADD COLUMN level SMALLINT UNSIGNED NOT NULL DEFAULT 0');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

-- Written beside the sinking, not in a transaction with its rewards.
CREATE TABLE IF NOT EXISTS ship_sink_event (
    id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    occurred_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    ship_id INT NOT NULL,
    ship_class SMALLINT NOT NULL,
    ship_racewar TINYINT UNSIGNED NOT NULL,
    owner_pid INT UNSIGNED NOT NULL DEFAULT 0,
    attacker_ship_id INT NOT NULL DEFAULT -1,
    attacker_class SMALLINT NOT NULL DEFAULT -1,
    attacker_racewar TINYINT UNSIGNED NOT NULL DEFAULT 0,
    attacker_pid INT UNSIGNED NOT NULL DEFAULT 0,
    ship_frags INT NOT NULL DEFAULT 0,
    salvage_copper BIGINT NOT NULL DEFAULT 0,
    bounty_copper BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (id),
    KEY idx_ship_sink_occurred (occurred_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- One row per committed cargo or contraband purchase or sale. A sale keeps the
-- load's purchase cost, so profit is amount minus cost basis.
CREATE TABLE IF NOT EXISTS cargo_trade (
    id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    occurred_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    pid INT UNSIGNED NOT NULL,
    racewar TINYINT UNSIGNED NOT NULL,
    level SMALLINT UNSIGNED NOT NULL,
    ship_id INT NOT NULL,
    action TINYINT UNSIGNED NOT NULL,
    goods TINYINT UNSIGNED NOT NULL,
    commodity SMALLINT UNSIGNED NOT NULL,
    port SMALLINT UNSIGNED NOT NULL,
    crates INT NOT NULL,
    amount_copper BIGINT NOT NULL,
    cost_basis_copper BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (id),
    KEY idx_cargo_trade_occurred (occurred_at),
    KEY idx_cargo_trade_pid (pid, occurred_at),
    CONSTRAINT chk_cargo_trade_action CHECK (action IN (1,2)),
    CONSTRAINT chk_cargo_trade_goods CHECK (goods IN (1,2))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- XP each character gained per UTC hour, before and after the game's modifiers.
-- Flushed hourly and at shutdown; a crash loses the unflushed hour.
CREATE TABLE IF NOT EXISTS xp_gain_hour (
    hour_start DATETIME NOT NULL,
    pid INT UNSIGNED NOT NULL,
    racewar TINYINT UNSIGNED NOT NULL,
    gains INT UNSIGNED NOT NULL,
    requested_xp BIGINT NOT NULL,
    applied_xp BIGINT NOT NULL,
    PRIMARY KEY (hour_start, pid, racewar)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- One row per scored UTC hour, written by scripts/racewar_score_job.py. Staff-only.
CREATE TABLE IF NOT EXISTS racewar_score (
    season_epoch BIGINT UNSIGNED NOT NULL,
    hour_start DATETIME NOT NULL,
    policy_revision INT UNSIGNED NOT NULL,
    coverage TINYINT UNSIGNED NOT NULL,
    good_score DECIMAL(9,6) NULL,
    target_tier TINYINT NULL,
    tier TINYINT NOT NULL,
    candidate TINYINT NOT NULL,
    streak SMALLINT UNSIGNED NOT NULL,
    last_transition_hour INT NULL,
    available TINYINT UNSIGNED NOT NULL,
    domains TEXT NOT NULL,
    computed_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    PRIMARY KEY (season_epoch, hour_start)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
