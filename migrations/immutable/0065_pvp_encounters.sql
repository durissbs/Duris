-- Closed non-fatal PvP encounters; independent of frag and reward authority.
CREATE TABLE IF NOT EXISTS pvp_encounter (
    id BINARY(16) NOT NULL,
    closed_at DATETIME(6) NOT NULL,
    duration_seconds INT UNSIGNED NOT NULL,
    room_vnum INT NOT NULL,
    room_name VARCHAR(128) NOT NULL,
    participants JSON NOT NULL,
    PRIMARY KEY (id),
    KEY idx_pvp_encounter_closed (closed_at, id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
