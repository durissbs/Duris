// Bartender fixed epic settlement against a migrated, disposable database.
// Each settlement runs in its own transaction, as the player save runs it.
#include "world/bartender_settlement.h"

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

static MYSQL *connect_db()
{
	MYSQL *connection = mysql_init(nullptr);
	unsigned int protocol = MYSQL_PROTOCOL_TCP;
	mysql_options(connection, MYSQL_OPT_PROTOCOL, &protocol);
	if (!mysql_real_connect(connection, getenv("DB_HOST"), getenv("DB_USER"),
				getenv("DB_PASSWD"), getenv("DB_NAME"),
				static_cast<unsigned>(atoi(getenv("DB_PORT"))), nullptr, 0))
	{
		fprintf(stderr, "connect: %s\n", mysql_error(connection));
		exit(2);
	}
	return connection;
}

static void sql(MYSQL *connection, const std::string &query)
{
	if (mysql_real_query(connection, query.data(), query.size()))
	{
		fprintf(stderr, "%s: %s\n", query.c_str(), mysql_error(connection));
		exit(3);
	}
	if (MYSQL_RES *result = mysql_store_result(connection))
		mysql_free_result(result);
}

static std::string scalar(MYSQL *connection, const std::string &query)
{
	if (mysql_real_query(connection, query.data(), query.size()))
	{
		fprintf(stderr, "%s: %s\n", query.c_str(), mysql_error(connection));
		exit(3);
	}
	MYSQL_RES *result = mysql_store_result(connection);
	MYSQL_ROW row = result ? mysql_fetch_row(result) : nullptr;
	std::string value = row && row[0] ? row[0] : "NULL";
	if (result)
		mysql_free_result(result);
	return value;
}

static bartender_settlement_input completion(uint32_t pid, int started, int64_t at,
					     const char *account = "alpha", int amount = 25)
{
	bartender_settlement_input input;
	input.pid = pid;
	input.quest_target = 4000 + started;
	input.quest_started = started;
	input.occurred_at = at;
	input.account_name = account;
	input.amount = amount;
	input.cap = 8;
	input.signed_tier = 0;
	input.accepted_level = 40;
	input.completion_level = 41;
	input.racewar = 1;
	return input;
}

// One save transaction: settle and commit, or roll back on failure.
static bool settle(MYSQL *connection, const bartender_settlement_input &input,
		   bartender_settlement_result *result, unsigned int *error = nullptr)
{
	unsigned int code = 0;
	sql(connection, "START TRANSACTION");
	const bool ok = bartender_settle(connection, input, result, &code);
	sql(connection, ok ? "COMMIT" : "ROLLBACK");
	if (error)
		*error = code;
	return ok;
}

int main()
{
	MYSQL *db = connect_db();
	sql(db, "SET time_zone='+00:00'");
	sql(db,
	    "INSERT INTO accounts(account_name,created_at) VALUES('alpha',FROM_UNIXTIME(1000000))");
	for (int pid : { 11, 12, 13 })
		sql(db, "INSERT INTO player_data(pid,name,account_name,epics) VALUES(" +
				std::to_string(pid) + ",'Char" + std::to_string(pid) +
				"','alpha',100)");
	sql(db, "INSERT INTO account_characters(account_name,pid,char_name) VALUES"
		"('alpha',11,'Char11'),('alpha',12,'Char12')");
	const int64_t day = 20000 * int64_t{ 86400 };

	// Two alts share one cap of eight epic-paying completions a day.
	int paid = 0;
	for (int i = 0; i < 10; ++i)
	{
		bartender_settlement_result result;
		assert(settle(db, completion(i % 2 ? 12 : 11, i + 1, day + 100 + i), &result));
		assert(result.linked);
		assert(result.amount == (i < 8 ? 25u : 0u));
		paid += result.amount ? 1 : 0;
	}
	assert(paid == 8);
	assert(scalar(db, "SELECT credited FROM bartender_epic_day WHERE account_name='alpha' "
			  "AND utc_day=20000") == "8");
	assert(scalar(db, "SELECT COUNT(*) FROM bartender_epic_receipt") == "10");
	assert(scalar(db, "SELECT COUNT(*) FROM bartender_epic_receipt WHERE amount=0") == "2");
	// Each paid receipt is one quest_award ledger row continuing the pid's chain.
	assert(scalar(db, "SELECT COUNT(*) FROM epic_ledger e JOIN bartender_epic_receipt r "
			  "ON r.operation_id=e.operation_id AND r.epic_revision=e.epic_revision "
			  "WHERE e.reason_type=5 AND e.delta=25") == "8");
	assert(scalar(db, "SELECT GROUP_CONCAT(CONCAT(epic_revision,':',previous_revision) "
			  "ORDER BY epic_revision) FROM bartender_epic_receipt WHERE pid=11 AND "
			  "amount>0") == "1:0,2:1,3:2,4:3");
	assert(scalar(db, "SELECT balance_after FROM epic_ledger WHERE pid=11 ORDER BY "
			  "epic_revision DESC LIMIT 1") == "200");
	// The save writes the balance from memory: the column is untouched here.
	assert(scalar(db, "SELECT epics FROM player_data WHERE pid=11") == "100");
	uint64_t latest = 0;
	unsigned int error = 0;
	assert(bartender_latest_delivery(db, 11, 4, &latest, &error) && latest == 3);
	assert(bartender_latest_delivery(db, 13, 99, &latest, &error) && latest == 0);

	// After UTC midnight the count starts again.
	bartender_settlement_result result;
	assert(settle(db, completion(11, 50, day + 86399), &result) && result.amount == 0);
	assert(settle(db, completion(11, 51, day + 86400), &result) && result.amount == 25);

	// The same completion cannot settle twice; the failed save changes nothing.
	const std::string receipts = scalar(db, "SELECT COUNT(*) FROM bartender_epic_receipt");
	assert(!settle(db, completion(11, 51, day + 86400), &result, &error) && error == 1062);
	assert(scalar(db, "SELECT COUNT(*) FROM bartender_epic_receipt") == receipts);
	assert(scalar(db, "SELECT credited FROM bartender_epic_day WHERE utc_day=20001") == "1");

	// No live account mapping, or a different account than admitted: zero, logged.
	assert(settle(db, completion(13, 60, day + 86400 * 2), &result) && !result.linked &&
	       result.amount == 0);
	assert(settle(db, completion(11, 61, day + 86400 * 2, "beta"), &result) && !result.linked &&
	       result.amount == 0);
	assert(scalar(db, "SELECT COUNT(*) FROM bartender_epic_day WHERE utc_day=20002") == "0");
	// Admitted with no session account (linkdead, a pet's kill): binds to the owner.
	assert(settle(db, completion(11, 62, day + 86400 * 2, ""), &result) && result.linked &&
	       result.amount == 25);
	assert(scalar(db, "SELECT CONCAT(account_name,':',credited) FROM bartender_epic_day "
			  "WHERE utc_day=20002") == "alpha:1");
	assert(scalar(db,
		      "SELECT account_name FROM bartender_epic_receipt WHERE quest_started=62") ==
	       "alpha");

	// A recreated account name is a new incarnation with its own count.
	for (int i = 0; i < 8; ++i)
		assert(settle(db, completion(12, 70 + i, day + 86400 * 3), &result) &&
		       result.amount == 25);
	assert(settle(db, completion(12, 78, day + 86400 * 3), &result) && result.amount == 0);
	sql(db, "UPDATE accounts SET created_at=FROM_UNIXTIME(2000000) WHERE account_name='alpha'");
	assert(settle(db, completion(12, 79, day + 86400 * 3), &result) && result.amount == 25);

	// Concurrent saves of two alts serialize on the account-day row.
	const int64_t race_day = day + 86400 * 10;
	std::vector<std::thread> workers;
	std::vector<int> wins(2);
	for (int worker = 0; worker < 2; ++worker)
		workers.emplace_back(
			[&, worker]
			{
				MYSQL *own = connect_db();
				for (int i = 0; i < 6; ++i)
				{
					bartender_settlement_result settled;
					bool ok = false;
					// A deadlock is an ordinary retry for the save pipeline.
					for (int attempt = 0; attempt < 20 && !ok; ++attempt)
						ok = settle(own,
							    completion(worker ? 12 : 11,
								       200 + worker * 10 + i,
								       race_day + i),
							    &settled);
					assert(ok);
					wins[worker] += settled.amount ? 1 : 0;
				}
				mysql_close(own);
			});
	for (auto &worker : workers)
		worker.join();
	assert(wins[0] + wins[1] == 8);
	assert(scalar(db, "SELECT credited FROM bartender_epic_day WHERE utc_day=20010") == "8");
	// Every pid's ledger stays one unbroken revision chain.
	for (int pid : { 11, 12 })
		assert(scalar(db, "SELECT MAX(epic_revision)=COUNT(*) FROM epic_ledger WHERE pid=" +
					  std::to_string(pid)) == "1");

	mysql_close(db);
	puts("PASS: bartender settlement on MariaDB");
	return 0;
}
