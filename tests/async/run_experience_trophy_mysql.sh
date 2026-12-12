#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"
# Only a new disposable database; never source the checkout's .env.
NAME="duris-trophy-$$-$RANDOM"
PASSWORD="trophy-$$-$RANDOM"
IMAGE="${TROPHY_DB_IMAGE:-mariadb:11.4}"
# The harnesses log claims and dupes to logs/log/, a relative path: they run from here,
# not from the checkout, whose logs are the game's.
WORK="$(mktemp -d)"
cleanup() { docker rm -fv -v "$NAME" >/dev/null 2>&1 || true; rm -rf "$WORK"; }
trap cleanup EXIT HUP INT TERM
if [[ "$IMAGE" == mariadb:* ]]; then PASSWORD_ENV=MARIADB_ROOT_PASSWORD; else PASSWORD_ENV=MYSQL_ROOT_PASSWORD; fi
docker run -d --name "$NAME" -p 127.0.0.1::3306 -e "$PASSWORD_ENV=$PASSWORD" "$IMAGE" >/dev/null
mapping="$(docker port "$NAME" 3306/tcp)"
export DB_PORT="${mapping##*:}" DB_PASSWD="$PASSWORD" MYSQL_PWD="$PASSWORD"
export ENVIRONMENT=test DB_HOST=127.0.0.1 DB_USER=root DB_NAME=experience_trophy_test
export GAME_ACCOUNT_NAME=trophy_test_account GAME_ACCOUNT_CHARACTER_NAME=TrophyTest
if mysql --help 2>&1 | grep -- '--ssl-mode' >/dev/null; then MYSQL_SSL=(--ssl-mode=PREFERRED); else MYSQL_SSL=(--skip-ssl); fi
MYSQL=(mysql "${MYSQL_SSL[@]}" --protocol=tcp -h "$DB_HOST" -P "$DB_PORT" -u "$DB_USER")
ready=0
for _ in $(seq 1 90); do
    if "${MYSQL[@]}" -e 'SELECT 1' >/dev/null 2>&1; then ready=1; break; fi
    sleep 1
done
[[ "$ready" == 1 ]]
"${MYSQL[@]}" -e "CREATE DATABASE $DB_NAME CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci"
"${MYSQL[@]}" "$DB_NAME" < migrations/bootstrap_multithread_safe.sql
for migration in migrations/immutable/*.sql; do "${MYSQL[@]}" "$DB_NAME" < "$migration"; done
mkdir -p bin/tests
read -r -a MYSQL_CFLAGS <<< "$(mysql_config --cflags)"
read -r -a MYSQL_LIBS <<< "$(mysql_config --libs)"
g++ -std=c++20 -Wall -Wextra -Wpedantic -Werror -pthread -ffunction-sections -fdata-sections -Isrc \
    "${MYSQL_CFLAGS[@]}" tests/async/experience_trophy_mysql_harness.cpp tests/async/harness_stubs.cpp \
    src/player/player_snapshot_repository.c src/world/bartender_settlement.c src/item/item_claim_repository.c src/item/item_claim.c src/persistence/dupe_log.c src/player/player_load_repository.c src/world/zone_touch_command.c src/guild/artifact_guild_command.c src/world/epic_command.c src/combat/combat_outcome_command.c src/economy/currency_command.c src/persistence/critical_command.c \
    src/player/player_load_topology.c src/player/player_snapshot_codec.c \
    src/economy/collector_policy.c src/economy/collector_codec.c src/economy/collector_command.c \
    src/sql/item_extra_descr_codec.c \
    src/persistence/persistence_observability.c -Wl,--gc-sections "${MYSQL_LIBS[@]}" -lcrypto \
    -o bin/tests/experience_trophy_mysql_harness
(cd "$WORK" && "$ROOT/bin/tests/experience_trophy_mysql_harness")
# Its own file: the currency leg builds the same harness, and the two run side by side.
g++ -std=c++20 -Wall -Wextra -Wpedantic -Werror -pthread -ffunction-sections -fdata-sections -Isrc \
    "${MYSQL_CFLAGS[@]}" tests/async/player_load_repository_mysql_harness.cpp \
    src/player/player_load_repository.c src/world/zone_touch_command.c src/guild/artifact_guild_command.c src/world/epic_command.c src/combat/combat_outcome_command.c src/economy/currency_command.c src/persistence/critical_command.c src/player/player_load_topology.c \
    src/player/player_snapshot_codec.c src/persistence/persistence_observability.c \
    src/persistence/dupe_log.c \
    -Wl,--gc-sections "${MYSQL_LIBS[@]}" -lcrypto -o bin/tests/experience_trophy_player_load_harness
(cd "$WORK" && PLAYER_LOAD_DISPOSABLE_SCHEMA=1 "$ROOT/bin/tests/experience_trophy_player_load_harness")
