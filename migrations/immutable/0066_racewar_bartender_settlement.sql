-- Phase 3 bartender fixed epic payout: account-day cap and per-completion receipts.
-- Written only inside the player save transaction that commits the quest history.

-- One row per account incarnation and UTC day. Its row lock serializes every
-- character of the account; credited counts epic-paying completions only.
CREATE TABLE IF NOT EXISTS bartender_epic_day (
    account_name VARCHAR(50) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL,
    account_created_at BIGINT NOT NULL,
    utc_day INT UNSIGNED NOT NULL,
    credited TINYINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (account_name, account_created_at, utc_day)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- One immutable receipt per durable quest completion, including zero outcomes.
-- A positive amount is a prepared recipient delivery: its ledger row
-- (reason quest_award) is credited to memory once, above the save's watermark.
CREATE TABLE IF NOT EXISTS bartender_epic_receipt (
    pid INT UNSIGNED NOT NULL,
    quest_started BIGINT NOT NULL,
    quest_target INT NOT NULL,
    operation_id BINARY(16) NOT NULL,
    account_name VARCHAR(50) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL,
    account_created_at BIGINT NOT NULL,
    utc_day INT UNSIGNED NOT NULL,
    signed_tier TINYINT NOT NULL,
    accepted_level SMALLINT UNSIGNED NOT NULL,
    completion_level SMALLINT UNSIGNED NOT NULL,
    amount INT UNSIGNED NOT NULL,
    epic_revision BIGINT UNSIGNED NOT NULL DEFAULT 0,
    previous_revision BIGINT UNSIGNED NOT NULL DEFAULT 0,
    occurred_at BIGINT NOT NULL,
    created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    PRIMARY KEY (pid, quest_started, quest_target),
    UNIQUE KEY uq_bartender_receipt_operation (operation_id),
    KEY idx_bartender_receipt_delivery (pid, amount, epic_revision),
    KEY idx_bartender_receipt_account_day (account_name, account_created_at, utc_day)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- The Phase 3 assistance included in each participant's stone award, so the racewar
-- scorer can count earned epics without the assistance it granted.
SET @racewar_sql = IF(EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='zone_touch_outcome_participant'
      AND column_name='assist_bonus'),
    'SELECT 1',
    'ALTER TABLE zone_touch_outcome_participant
       ADD COLUMN assist_bonus INT UNSIGNED NOT NULL DEFAULT 0');
PREPARE racewar_stmt FROM @racewar_sql;
EXECUTE racewar_stmt;
DEALLOCATE PREPARE racewar_stmt;

-- The staff override of the published assistance tier: at most one row, bound to
-- the season it was set in, so it survives copyover and reboot.
CREATE TABLE IF NOT EXISTS racewar_assist_override (
    id TINYINT UNSIGNED NOT NULL,
    season_epoch BIGINT UNSIGNED NOT NULL,
    tier TINYINT NOT NULL,
    set_by VARCHAR(50) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL,
    set_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    PRIMARY KEY (id),
    CONSTRAINT chk_racewar_assist_override_row CHECK (id = 1),
    CONSTRAINT chk_racewar_assist_override_tier CHECK (tier BETWEEN -4 AND 4)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
