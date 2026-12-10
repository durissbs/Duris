-- Closed PvP metadata, isolated from kill rewards and scoped to the reset epoch.
CREATE TABLE IF NOT EXISTS pvp_encounter (
    id BINARY(16) NOT NULL,
    season_epoch BIGINT UNSIGNED NOT NULL,
    started_at DATETIME(6) NOT NULL,
    closed_at DATETIME(6) NOT NULL,
    committed_at DATETIME(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
    duration_seconds INT UNSIGNED NOT NULL,
    room_vnum INT NOT NULL,
    room_name VARCHAR(128) NOT NULL,
    fatal TINYINT UNSIGNED NOT NULL,
    participant_count SMALLINT UNSIGNED NOT NULL,
    PRIMARY KEY (id),
    KEY idx_pvp_encounter_closed (season_epoch, closed_at, id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS pvp_encounter_participant (
    encounter_id BINARY(16) NOT NULL,
    pid INT UNSIGNED NOT NULL,
    side TINYINT UNSIGNED NOT NULL,
    level SMALLINT UNSIGNED NOT NULL,
    PRIMARY KEY (encounter_id, pid),
    KEY idx_pvp_encounter_pid (pid, encounter_id),
    CONSTRAINT fk_pvp_encounter_participant FOREIGN KEY (encounter_id)
        REFERENCES pvp_encounter(id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
