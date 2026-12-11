/****************************************************************************
 *
 *  File: bartender_settlement.c                                Part of Duris
 *  Usage: Phase 3 bartender fixed epic award, settled in the quest save
 *
 *  Additions since 2025 by the Duris maintainers are public domain
 *    (Unlicense, see LICENSE)
 *
 *  See docs/operations/RACEWAR_BARTENDER_SETTLEMENT.md. The receipt and its
 *  ledger row join the player save transaction that inserts the quest history.
 *  As everywhere else the balance is memory's: this records the change and
 *  issues a revision that memory applies once, above the save's watermark.
 *
 ****************************************************************************/

#include "world/bartender_settlement.h"

#include "persistence/critical_command.h"
#include "world/epic_command.h"

#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <limits>
#include <optional>
#include <vector>

namespace
{
using row_values = std::vector<std::optional<std::string>>;

struct sql_session
{
	MYSQL *connection;
	unsigned int *error;

	bool fail(unsigned int code)
	{
		*error = code ? code : EIO;
		return false;
	}

	bool execute(const std::string &sql)
	{
		if (mysql_real_query(connection, sql.data(), sql.size()) == 0)
			return true;
		return fail(mysql_errno(connection));
	}

	// At most one row; *found is false when there is none.
	bool one(const std::string &sql, row_values *row, bool *found)
	{
		*found = false;
		if (!execute(sql))
			return false;
		MYSQL_RES *result = mysql_store_result(connection);
		if (!result)
			return fail(mysql_errno(connection));
		const unsigned int fields = mysql_num_fields(result);
		if (MYSQL_ROW values = mysql_fetch_row(result))
		{
			*found = true;
			row->clear();
			for (unsigned int i = 0; i < fields; ++i)
				row->push_back(values[i] ? std::optional<std::string>(values[i]) :
							   std::nullopt);
		}
		mysql_free_result(result);
		return true;
	}

	std::string quote(const std::string &value)
	{
		std::string escaped(value.size() * 2 + 1, '\0');
		escaped.resize(mysql_real_escape_string(connection, escaped.data(), value.data(),
							value.size()));
		return "'" + escaped + "'";
	}
};

std::string hex(const uint8_t *bytes, size_t size)
{
	static const char digits[] = "0123456789ABCDEF";
	std::string text;
	for (size_t i = 0; i < size; ++i)
	{
		text.push_back(digits[bytes[i] >> 4]);
		text.push_back(digits[bytes[i] & 15]);
	}
	return text;
}

// The completion's durable identity: one operation per (pid, quest instance, target).
critical_operation_id completion_operation(const bartender_settlement_input &input)
{
	std::array<uint8_t, 4 + 4 + 8 + 4> key = {};
	const uint32_t domain = 0x42544e44; // "BTND"
	const uint32_t target = static_cast<uint32_t>(input.quest_target);
	const uint64_t started = static_cast<uint64_t>(input.quest_started);
	for (int i = 0; i < 4; ++i)
	{
		key[i] = static_cast<uint8_t>(domain >> (24 - 8 * i));
		key[4 + i] = static_cast<uint8_t>(input.pid >> (24 - 8 * i));
		key[16 + i] = static_cast<uint8_t>(target >> (24 - 8 * i));
	}
	for (int i = 0; i < 8; ++i)
		key[8 + i] = static_cast<uint8_t>(started >> (56 - 8 * i));
	std::array<uint8_t, SHA256_DIGEST_LENGTH> digest = {};
	SHA256(key.data(), key.size(), digest.data());
	critical_operation_id operation = {};
	std::copy_n(digest.begin(), operation.bytes.size(), operation.bytes.begin());
	return operation;
}

bool parse_u64(const std::optional<std::string> &text, uint64_t *value)
{
	if (!text || text->empty() || (*text)[0] == '-')
		return false;
	char *end = nullptr;
	errno = 0;
	*value = strtoull(text->c_str(), &end, 10);
	return !errno && end && !*end;
}

bool parse_i64(const std::optional<std::string> &text, int64_t *value)
{
	if (!text || text->empty())
		return false;
	char *end = nullptr;
	errno = 0;
	*value = strtoll(text->c_str(), &end, 10);
	return !errno && end && !*end;
}
} // namespace

bool bartender_latest_delivery(MYSQL *connection, uint32_t pid, uint64_t below, uint64_t *revision,
			       unsigned int *error)
{
	sql_session sql{ connection, error };
	row_values row;
	bool found = false;
	*revision = 0;
	if (!sql.one("SELECT MAX(epic_revision) FROM bartender_epic_receipt WHERE pid=" +
			     std::to_string(pid) + " AND amount>0 AND epic_revision<" +
			     std::to_string(below),
		     &row, &found))
		return false;
	return !found || !row[0] || parse_u64(row[0], revision) || sql.fail(EILSEQ);
}

bool bartender_settle(MYSQL *connection, const bartender_settlement_input &input,
		      bartender_settlement_result *result, unsigned int *error)
{
	sql_session sql{ connection, error };
	*result = {};
	if (!input.pid || input.quest_target <= 0 || input.occurred_at <= 0 || input.amount <= 0 ||
	    input.cap <= 0)
		return sql.fail(EINVAL);
	const std::string pid = std::to_string(input.pid);
	const int64_t day = input.occurred_at / 86400;
	row_values row;
	bool found = false;

	// The account bound at admission must still own the character. Its creation
	// time is the incarnation: an erased and recreated name starts a new count.
	if (!sql.one("SELECT c.account_name,UNIX_TIMESTAMP(a.created_at) FROM account_characters c "
		     "JOIN accounts a ON a.account_name=c.account_name WHERE c.pid=" +
			     pid + " AND c.deleted_at IS NULL FOR UPDATE",
		     &row, &found))
		return false;
	int64_t incarnation = 0;
	// The account that owns the character now. A completion admitted with no
	// session account (linkdead, a pet's kill) binds to it; one admitted under a
	// different account than the owner pays nothing.
	const bool linked = found && row[0] &&
			    (input.account_name.empty() ||
			     !strcasecmp(row[0]->c_str(), input.account_name.c_str()));
	const std::string account = linked ? *row[0] : input.account_name;
	result->linked = linked;
	if (linked && row[1] && !parse_i64(row[1], &incarnation))
		return sql.fail(EILSEQ);

	const std::string day_key = "account_name=" + sql.quote(account) +
				    " AND account_created_at=" + std::to_string(incarnation) +
				    " AND utc_day=" + std::to_string(day);
	if (linked)
	{
		// The row lock serializes every character of this account.
		uint64_t credited = 0;
		if (!sql.execute("INSERT INTO bartender_epic_day(account_name,account_created_at,"
				 "utc_day,credited) VALUES(" +
				 sql.quote(account) + "," + std::to_string(incarnation) + "," +
				 std::to_string(day) +
				 ",0) ON DUPLICATE KEY UPDATE credited=credited") ||
		    !sql.one("SELECT credited FROM bartender_epic_day WHERE " + day_key +
				     " FOR UPDATE",
			     &row, &found))
			return false;
		if (!found || !parse_u64(row[0], &credited))
			return sql.fail(EILSEQ);
		if (credited < static_cast<uint64_t>(input.cap))
			result->amount = static_cast<uint32_t>(input.amount);
	}

	const critical_operation_id operation = completion_operation(input);
	const std::string operation_hex = hex(operation.bytes.data(), operation.bytes.size());
	if (result->amount)
	{
		// The previous prepared delivery, across every producer of that chain.
		uint64_t latest = 0;
		if (!sql.one("SELECT MAX(epic_revision) FROM epic_ledger WHERE pid=" + pid +
				     " AND reason_type IN (" +
				     std::to_string(static_cast<uint16_t>(
					     epic_reason_type::divine_pvp_award)) +
				     "," +
				     std::to_string(static_cast<uint16_t>(
					     epic_reason_type::divine_zone_award)) +
				     ")",
			     &row, &found))
			return false;
		if (found && row[0] && !parse_u64(row[0], &result->previous))
			return sql.fail(EILSEQ);
		if (!bartender_latest_delivery(connection, input.pid,
					       std::numeric_limits<uint64_t>::max(), &latest,
					       error))
			return false;
		result->previous = std::max(result->previous, latest);

		// Continue the ledger exactly as the combat outcome does.
		int64_t balance = 0;
		uint64_t revision = 0;
		if (!sql.execute("UPDATE bartender_epic_day SET credited=credited+1 WHERE " +
				 day_key) ||
		    !sql.execute(
			    "INSERT IGNORE INTO epic_balance_baseline(pid,opening_balance,"
			    "opening_revision) SELECT pid,epics,epic_revision FROM player_data "
			    "WHERE pid=" +
			    pid) ||
		    !sql.one("SELECT epics,epic_revision FROM player_data WHERE pid=" + pid +
				     " FOR UPDATE",
			     &row, &found))
			return false;
		if (!found || !parse_i64(row[0], &balance) || !parse_u64(row[1], &revision))
			return sql.fail(EILSEQ);
		if (!sql.one("SELECT balance_after FROM epic_ledger WHERE pid=" + pid +
				     " AND epic_revision=" + std::to_string(revision),
			     &row, &found))
			return false;
		if (found && !parse_i64(row[0], &balance))
			return sql.fail(EILSEQ);
		if (balance > std::numeric_limits<int64_t>::max() - result->amount ||
		    revision == std::numeric_limits<uint64_t>::max() || result->previous > revision)
			return sql.fail(ERANGE);
		balance += result->amount;
		result->epic_revision = revision + 1;

		std::array<uint8_t, SHA256_DIGEST_LENGTH> digest = {};
		SHA256(operation.bytes.data(), operation.bytes.size(), digest.data());
		const std::string digest_hex = hex(digest.data(), digest.size());
		const std::string next = std::to_string(result->epic_revision);
		if (!sql.execute(
			    "INSERT INTO critical_operation_inbox(operation_id,command_hash,"
			    "keys_hash,command_type,schema_version,payload_version,status,"
			    "result_code,durable_revision,result_payload,committed_at,"
			    "expected_outbox_events) VALUES(UNHEX('" +
			    operation_hex + "'),UNHEX('" + digest_hex + "'),UNHEX('" + digest_hex +
			    "')," +
			    std::to_string(static_cast<uint16_t>(critical_command_type::epic)) +
			    ",1,1,1,0," + next + ",'',CURRENT_TIMESTAMP(6),0)") ||
		    !sql.execute("UPDATE player_data SET epic_revision=" + next + " WHERE pid=" +
				 pid + " AND epic_revision=" + std::to_string(revision)))
			return false;
		if (mysql_affected_rows(connection) != 1)
			return sql.fail(EAGAIN);
		if (!sql.execute(
			    "INSERT INTO epic_ledger(operation_id,pid,delta,balance_after,epic_revision,"
			    "reason_type,reason_id,source_site,racewar,level) VALUES(UNHEX('" +
			    operation_hex + "')," + pid + "," + std::to_string(result->amount) +
			    "," + std::to_string(balance) + "," + next + "," +
			    std::to_string(static_cast<uint16_t>(epic_reason_type::quest_award)) +
			    "," + std::to_string(input.quest_target) + "," +
			    std::to_string(static_cast<uint16_t>(critical_source_site::command)) +
			    "," + std::to_string(input.racewar) + "," +
			    std::to_string(input.completion_level) + ")"))
			return false;
	}

	// Always written, including a zero outcome: the completion's immutable record.
	return sql.execute(
		"INSERT INTO bartender_epic_receipt(pid,quest_started,quest_target,operation_id,"
		"account_name,account_created_at,utc_day,signed_tier,accepted_level,"
		"completion_level,amount,epic_revision,previous_revision,occurred_at) VALUES(" +
		pid + "," + std::to_string(input.quest_started) + "," +
		std::to_string(input.quest_target) + ",UNHEX('" + operation_hex + "')," +
		sql.quote(account) + "," + std::to_string(incarnation) + "," + std::to_string(day) +
		"," + std::to_string(input.signed_tier) + "," +
		std::to_string(input.accepted_level) + "," +
		std::to_string(input.completion_level) + "," + std::to_string(result->amount) +
		"," + std::to_string(result->epic_revision) + "," +
		std::to_string(result->previous) + "," + std::to_string(input.occurred_at) + ")");
}
