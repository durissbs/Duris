#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT/tests/async/disposable_schema.sh"
if mysql --help 2>&1 | grep -- '--ssl-mode' >/dev/null; then MYSQL_SSL=(--ssl-mode=PREFERRED); else MYSQL_SSL=(--skip-ssl); fi
MYSQL=(mysql "${MYSQL_SSL[@]}" -h "$DB_HOST" -P "${DB_PORT:-3306}" -u "$DB_USER" -N -B)
"${MYSQL[@]}" "$DB_NAME" < "$ROOT/migrations/epic_ledger_balance.sql"
DB_NAME="$DB_NAME" "$ROOT/migrations/verify_epic_ledger_schema.sh"
EPIC_TEST_DB_NAME="$DB_NAME"
export EPIC_TEST_DB_NAME
mkdir -p "$ROOT/bin/tests"
read -r -a MYSQL_CFLAGS <<< "$(mysql_config --cflags)"
read -r -a MYSQL_LIBS <<< "$(mysql_config --libs)"
g++ -std=c++20 -ffunction-sections -fdata-sections -Wall -Wextra -Wpedantic -Werror -pthread -Isrc \
    "${MYSQL_CFLAGS[@]}" tests/async/epic_transaction_mysql_harness.cpp tests/async/harness_stubs.cpp \
    src/persistence/critical_command.c src/world/epic_command.c src/economy/currency_command.c \
    src/item/item_transfer_command.c src/item/item_transfer_repository.c src/item/item_claim_repository.c src/persistence/persistence_observability.c src/item/item_claim.c src/persistence/dupe_log.c src/economy/auction_command.c \
    src/sql/item_extra_descr_codec.c tests/async/item_extra_descr_codec_sql_escape_stub.cpp \
    src/economy/auction_repository.c src/combat/combat_outcome_command.c src/combat/combat_outcome_repository.c src/combat/frag_cap.c src/combat/frag_cap_repository.c src/combat/frag_cap_config.c \
    src/guild/artifact_guild_command.c src/guild/artifact_guild_repository.c \
    src/economy/boon_reward_command.c src/economy/boon_reward_repository.c \
    src/world/zone_touch_command.c src/world/zone_touch_repository.c \
    src/account/session_audit_command.c src/account/session_audit_repository.c \
    src/player/player_snapshot_codec.c src/player/player_snapshot_repository.c src/world/bartender_settlement.c \
    src/economy/collector_command.c src/economy/collector_codec.c \
    src/economy/collector_policy.c src/economy/collector_repository.c \
    src/economy/divine_trade.c src/economy/divine_trade_command.c src/economy/divine_trade_repository.c \
    src/persistence/critical_command_repository.c \
    "${MYSQL_LIBS[@]}" -lcrypto -Wl,--gc-sections -o "$ROOT/bin/tests/epic_transaction_mysql_harness"
"$ROOT/bin/tests/epic_transaction_mysql_harness"
printf 'epic award, spend, duplicate, ledger across a save, and baseline checks passed\n'
