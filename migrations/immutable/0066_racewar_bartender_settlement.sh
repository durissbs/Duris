#!/usr/bin/env bash
set -euo pipefail
: "${DB_HOST:?}" "${DB_USER:?}" "${DB_PASSWD:?}" "${DB_NAME:?}"
export MYSQL_PWD="$DB_PASSWD"
# Keep verification on the same trust boundary as migration_runner.MysqlExecutor.
# Production target confirmation/backup authorization belongs to the runner.
fail_connection() { echo "FAILED: bartender settlement verifier $1" >&2; exit 1; }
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
AND table_name IN ('bartender_epic_day','bartender_epic_receipt','racewar_assist_override');")
[[ "$tables" == 3 ]] || { echo 'FAILED: bartender table engine/collation' >&2; exit 1; }
columns=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.columns
WHERE table_schema=DATABASE() AND is_nullable='NO' AND (
(table_name='bartender_epic_day' AND (
(column_name='account_name' AND data_type='varchar' AND character_maximum_length=50) OR
(column_name='account_created_at' AND data_type='bigint' AND column_type NOT LIKE '%unsigned') OR
(column_name='utc_day' AND data_type='int' AND column_type LIKE '%unsigned') OR
(column_name='credited' AND data_type='tinyint' AND column_type LIKE '%unsigned'))) OR
(table_name='bartender_epic_receipt' AND (
(column_name='pid' AND data_type='int' AND column_type LIKE '%unsigned') OR
(column_name IN ('quest_started','account_created_at','occurred_at') AND data_type='bigint'
 AND column_type NOT LIKE '%unsigned') OR
(column_name='quest_target' AND data_type='int' AND column_type NOT LIKE '%unsigned') OR
(column_name='operation_id' AND data_type='binary' AND character_maximum_length=16) OR
(column_name='account_name' AND data_type='varchar' AND character_maximum_length=50) OR
(column_name='utc_day' AND data_type='int' AND column_type LIKE '%unsigned') OR
(column_name='signed_tier' AND data_type='tinyint' AND column_type NOT LIKE '%unsigned') OR
(column_name IN ('accepted_level','completion_level') AND data_type='smallint' AND column_type LIKE '%unsigned') OR
(column_name='amount' AND data_type='int' AND column_type LIKE '%unsigned') OR
(column_name IN ('epic_revision','previous_revision') AND data_type='bigint' AND column_type LIKE '%unsigned') OR
(column_name='created_at' AND data_type='timestamp' AND datetime_precision=6))));")
[[ "$columns" == 19 ]] || { echo 'FAILED: bartender column contract' >&2; exit 1; }
indexes=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.statistics WHERE table_schema=DATABASE()
AND ((table_name='bartender_epic_day' AND index_name='PRIMARY' AND non_unique=0 AND
((column_name='account_name' AND seq_in_index=1) OR (column_name='account_created_at' AND seq_in_index=2)
OR (column_name='utc_day' AND seq_in_index=3)))
OR (table_name='bartender_epic_receipt' AND ((index_name='PRIMARY' AND non_unique=0 AND
((column_name='pid' AND seq_in_index=1) OR (column_name='quest_started' AND seq_in_index=2)
OR (column_name='quest_target' AND seq_in_index=3)))
OR (index_name='uq_bartender_receipt_operation' AND non_unique=0 AND column_name='operation_id' AND seq_in_index=1)
OR (index_name='idx_bartender_receipt_delivery' AND ((column_name='pid' AND seq_in_index=1)
OR (column_name='amount' AND seq_in_index=2) OR (column_name='epic_revision' AND seq_in_index=3)))
OR (index_name='idx_bartender_receipt_account_day' AND ((column_name='account_name' AND seq_in_index=1)
OR (column_name='account_created_at' AND seq_in_index=2) OR (column_name='utc_day' AND seq_in_index=3))))));")
[[ "$indexes" == 13 ]] || { echo 'FAILED: bartender index contract' >&2; exit 1; }
assist=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.columns WHERE table_schema=DATABASE()
AND table_name='zone_touch_outcome_participant' AND column_name='assist_bonus' AND data_type='int'
AND column_type LIKE '%unsigned' AND is_nullable='NO' AND column_default IN ('0','''0''');")
[[ "$assist" == 1 ]] || { echo 'FAILED: zone touch assist_bonus column' >&2; exit 1; }
override=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.columns WHERE table_schema=DATABASE()
AND table_name='racewar_assist_override' AND is_nullable='NO' AND (
(column_name='id' AND data_type='tinyint' AND column_type LIKE '%unsigned') OR
(column_name='season_epoch' AND data_type='bigint' AND column_type LIKE '%unsigned') OR
(column_name='tier' AND data_type='tinyint' AND column_type NOT LIKE '%unsigned') OR
(column_name='set_by' AND data_type='varchar' AND character_maximum_length=50) OR
(column_name='set_at' AND data_type='timestamp' AND datetime_precision=6));")
[[ "$override" == 5 ]] || { echo 'FAILED: racewar_assist_override columns' >&2; exit 1; }
override_key=$("${MYSQL[@]}" -e "SELECT COUNT(*) FROM information_schema.statistics WHERE table_schema=DATABASE()
AND table_name='racewar_assist_override' AND index_name='PRIMARY' AND column_name='id' AND seq_in_index=1;")
[[ "$override_key" == 1 ]] || { echo 'FAILED: racewar_assist_override key' >&2; exit 1; }
echo 'Bartender settlement schema verified'
