#!/usr/bin/env bash
set -euo pipefail
: "${DB_HOST:?}" "${DB_USER:?}" "${DB_PASSWD:?}" "${DB_NAME:?}"
export MYSQL_PWD="$DB_PASSWD"
# Keep verification on the same trust boundary as migration_runner.MysqlExecutor.
# Production target confirmation/backup authorization belongs to the runner.
fail_connection() { echo "FAILED: PvP encounter verifier $1" >&2; exit 1; }
environment="${ENVIRONMENT:-}"
environment="${environment,,}"
local_host=0
case "$DB_HOST" in 127.0.0.1|localhost|::1) local_host=1 ;; esac
if [[ "$environment" != production ]]; then
    case "$environment" in local|development|dev|test) ;; *) fail_connection "requires an explicit migration environment" ;; esac
    [[ "$local_host" == 1 ]] || fail_connection "non-production target must be loopback"
    [[ ! "${DB_NAME,,}" =~ (^|[_-])prod(uction)?($|[_-]) ]] || fail_connection "non-production target cannot name a production database"
fi
if [[ -n "${DB_SOCKET:-}" ]]; then
    [[ "$environment" != production && "$local_host" == 1 ]] || fail_connection "socket requires a local non-production target"
    [[ "$DB_SOCKET" == /* ]] || fail_connection "DB_SOCKET must be an absolute path"
    MYSQL_CONNECTION=(--protocol=socket "--socket=$DB_SOCKET")
else
    MYSQL_CONNECTION=(--protocol=tcp -h "$DB_HOST" -P "${DB_PORT:-3306}")
    if [[ "$local_host" != 1 ]]; then
        [[ "${DB_TLS:-}" == TRUE && -f "${DB_SSL_CA:-}" ]] || fail_connection "remote target requires TLS and a regular CA file"
        mysql_help=$(mysql --help) || fail_connection "cannot inspect database client TLS capabilities"
        [[ "$mysql_help" == *--ssl-ca* ]] || fail_connection "database client cannot configure a remote CA file"
        if [[ "$mysql_help" == *--ssl-mode* ]]; then
            MYSQL_CONNECTION+=(--ssl-mode=VERIFY_IDENTITY "--ssl-ca=$DB_SSL_CA")
        elif [[ "$mysql_help" == *--ssl-verify-server-cert* ]]; then
            MYSQL_CONNECTION+=("--ssl-ca=$DB_SSL_CA" --ssl-verify-server-cert)
        else
            fail_connection "database client cannot verify remote server identity"
        fi
    fi
fi
MYSQL=(mysql "${MYSQL_CONNECTION[@]}" -u "$DB_USER" -N -B "$DB_NAME")
tables=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.tables
WHERE table_schema=DATABASE() AND engine='InnoDB' AND table_collation='utf8mb4_unicode_ci'
AND table_name IN ('pvp_encounter','pvp_encounter_participant');")
[[ "$tables" == 2 ]] || { echo 'FAILED: PvP encounter table engine/collation' >&2; exit 1; }
columns=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.columns
WHERE table_schema=DATABASE() AND is_nullable='NO' AND (
(table_name='pvp_encounter' AND (
(column_name='id' AND data_type='binary' AND character_maximum_length=16) OR
(column_name='season_epoch' AND data_type='bigint' AND column_type LIKE '%unsigned') OR
(column_name IN ('started_at','closed_at','committed_at') AND data_type='datetime' AND datetime_precision=6) OR
(column_name='duration_seconds' AND data_type='int' AND column_type LIKE '%unsigned') OR
(column_name='room_vnum' AND data_type='int' AND column_type NOT LIKE '%unsigned') OR
(column_name='room_name' AND data_type='varchar' AND character_maximum_length=128) OR
(column_name='fatal' AND data_type='tinyint' AND column_type LIKE '%unsigned') OR
(column_name='participant_count' AND data_type='smallint' AND column_type LIKE '%unsigned'))) OR
(table_name='pvp_encounter_participant' AND (
(column_name='encounter_id' AND data_type='binary' AND character_maximum_length=16) OR
(column_name='pid' AND data_type='int' AND column_type LIKE '%unsigned') OR
(column_name='side' AND data_type='tinyint' AND column_type LIKE '%unsigned') OR
(column_name='level' AND data_type='smallint' AND column_type LIKE '%unsigned'))));")
[[ "$columns" == 14 ]] || { echo 'FAILED: PvP encounter column contract' >&2; exit 1; }
indexes=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.statistics WHERE table_schema=DATABASE()
AND ((table_name='pvp_encounter' AND ((index_name='PRIMARY' AND column_name='id' AND seq_in_index=1 AND non_unique=0)
OR (index_name='idx_pvp_encounter_closed' AND ((column_name='season_epoch' AND seq_in_index=1)
OR (column_name='closed_at' AND seq_in_index=2) OR (column_name='id' AND seq_in_index=3)))))
OR (table_name='pvp_encounter_participant' AND ((index_name='PRIMARY' AND non_unique=0 AND
((column_name='encounter_id' AND seq_in_index=1) OR (column_name='pid' AND seq_in_index=2)))
OR (index_name='idx_pvp_encounter_pid' AND ((column_name='pid' AND seq_in_index=1)
OR (column_name='encounter_id' AND seq_in_index=2))))));")
[[ "$indexes" == 8 ]] || { echo 'FAILED: PvP encounter index contract' >&2; exit 1; }
foreign_key=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.referential_constraints
WHERE constraint_schema=DATABASE() AND table_name='pvp_encounter_participant'
AND referenced_table_name='pvp_encounter' AND delete_rule='CASCADE'
AND constraint_name='fk_pvp_encounter_participant';")
[[ "$foreign_key" == 1 ]] || { echo 'FAILED: PvP encounter cascade contract' >&2; exit 1; }
echo 'PvP encounter schema verified'
