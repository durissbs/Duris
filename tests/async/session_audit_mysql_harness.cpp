#include "persistence/critical_command_repository.h"
#include "account/session_audit_command.h"

#include <cassert>
#include <cstdlib>
#include <iostream>
#include <mysql.h>
#include <string>

namespace
{
constexpr uint32_t PID = 2147000411U;

void execute(MYSQL *db, const std::string &sql)
{
	if (mysql_real_query(db, sql.data(), sql.size()) != 0)
	{
		std::cerr << mysql_error(db) << "\nSQL: " << sql << '\n';
		std::abort();
	}
}

uint64_t scalar(MYSQL *db, const std::string &sql)
{
	execute(db, sql);
	MYSQL_RES *result = mysql_store_result(db);
	assert(result);
	MYSQL_ROW row = mysql_fetch_row(result);
	assert(row && row[0]);
	const uint64_t value = strtoull(row[0], nullptr, 10);
	mysql_free_result(result);
	return value;
}

void cleanup(MYSQL *db)
{
	execute(db, "DELETE FROM session_audit_outcome WHERE pid=" + std::to_string(PID));
	execute(db, "DELETE FROM player_data WHERE pid=" + std::to_string(PID));
	execute(db, "DELETE FROM critical_operation_inbox WHERE created_at>=@audit_started "
		    "AND command_type=13");
}
} // namespace

int main()
{
	MYSQL *db = mysql_init(nullptr);
	assert(db);
	const char *port_text = getenv("DB_PORT");
	const unsigned int port = port_text ? static_cast<unsigned int>(atoi(port_text)) : 3306;
	assert(mysql_real_connect(db, getenv("DB_HOST"), getenv("DB_USER"), getenv("DB_PASSWD"),
				  getenv("DB_NAME"), port, nullptr, 0));
	execute(db, "SET @audit_started=CURRENT_TIMESTAMP(6)");
	cleanup(db);
	execute(db, "INSERT INTO player_data(pid,name,racewar,level) VALUES(" +
			    std::to_string(PID) + ",'AuditPlayer',2,30)");
	execute(db, "DELETE FROM accounts WHERE account_name='alice'");
	execute(db,
		"INSERT INTO accounts(account_name,created_at) VALUES('alice','2023-01-02 03:04:05')");
	critical_operation_id operation = {};
	assert(critical_operation_id_generate(&operation));
	critical_command command = {};
	assert(session_audit_command_build(&command, operation,
					   { PID, session_audit_event::login, 1700000000, "alice",
					     false }));
	command.accepted_at_usec = 1;
	const critical_apply_result applied = critical_command_repository_apply(db, command);
	assert(applied.outcome == critical_apply_outcome::applied);
	assert(scalar(db,
		      "SELECT COUNT(*) FROM session_audit_outcome WHERE pid=" + std::to_string(PID) +
			      " AND event_type=1 AND account_name='alice' AND is_staff=0 AND racewar=2 AND level=30"
			      " AND account_created_at='2023-01-02 03:04:05'") == 1);
	// A recreated account is a new incarnation; the committed audit keeps the old one.
	execute(db,
		"UPDATE accounts SET created_at='2024-01-01 00:00:00' WHERE account_name='alice'");
	assert(scalar(db, "SELECT COUNT(*) FROM session_audit_outcome WHERE pid=" +
				  std::to_string(PID) +
				  " AND account_created_at='2023-01-02 03:04:05'") == 1);
	assert(critical_command_repository_apply(db, command).outcome ==
	       critical_apply_outcome::already_applied);
	assert(scalar(db, "SELECT COUNT(*) FROM session_audit_outcome WHERE pid=" +
				  std::to_string(PID)) == 1);
	// Keep these isolated fixtures for the exporter test which follows this harness.
	for (const auto &payload : { session_audit_payload{ PID + 1, session_audit_event::login,
							    1700000001, "Alice", false },
				     session_audit_payload{ PID + 2, session_audit_event::login,
							    1700000002, "bob", false },
				     session_audit_payload{ PID + 3, session_audit_event::login,
							    1700000003, "staff", true },
				     session_audit_payload{ PID + 4, session_audit_event::logout,
							    1700000004, "logout", false },
				     session_audit_payload{ PID + 5, session_audit_event::login,
							    1700100000, "today", false } })
	{
		assert(critical_operation_id_generate(&operation));
		assert(session_audit_command_build(&command, operation, payload));
		command.accepted_at_usec = 1;
		assert(critical_command_repository_apply(db, command).outcome ==
		       critical_apply_outcome::applied);
	}
	assert(critical_operation_id_generate(&operation));
	assert(session_audit_command_build(&command, operation,
					   { PID + 6, session_audit_event::login, 1700000005 }));
	command.payload_version = 1;
	command.payload.resize(13);
	command.accepted_at_usec = 1;
	assert(critical_command_repository_apply(db, command).outcome ==
	       critical_apply_outcome::applied);
	assert(critical_command_repository_apply(db, command).outcome ==
	       critical_apply_outcome::already_applied);
	assert(scalar(db,
		      "SELECT COUNT(*) FROM session_audit_outcome WHERE pid=" +
			      std::to_string(PID + 6) +
			      " AND account_name IS NULL AND is_staff IS NULL AND racewar=0 AND level=0"
			      " AND account_created_at IS NULL") == 1);
	assert(scalar(db,
		      "SELECT COUNT(*) FROM critical_operation_inbox i JOIN session_audit_outcome s "
		      "ON s.operation_id=i.operation_id WHERE i.expected_outbox_events IS NULL OR i.expected_outbox_events<>0") ==
	       0);
	// The exporter test which follows creates its own row for this character.
	execute(db, "DELETE FROM player_data WHERE pid=" + std::to_string(PID));
	mysql_close(db);
	std::cout << "typed session audit apply and replay passed\n";
}
