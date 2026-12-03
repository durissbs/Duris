#include "economy/boon_reward_command.h"
#include "persistence/critical_command_repository.h"
#include "world/zone_touch_command.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mysql.h>
#include <string>

namespace
{
constexpr uint32_t PID = 2147000311U;
constexpr uint32_t PARTICIPANT_PID = 2147000312U;
constexpr int ZONE = 2147000313;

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
	execute(db, "DELETE FROM critical_outbox WHERE operation_id IN (SELECT operation_id FROM "
		    "boon_reward_outcome WHERE pid=" +
			    std::to_string(PID) +
			    ") OR operation_id IN "
			    "(SELECT operation_id FROM zone_touch_outcome WHERE zone_number=" +
			    std::to_string(ZONE) + ")");
	execute(db, "DELETE FROM zone_touch_outcome_participant WHERE pid IN (" +
			    std::to_string(PID) + "," + std::to_string(PARTICIPANT_PID) + ")");
	execute(db, "DELETE FROM zone_touch_outcome WHERE zone_number=" + std::to_string(ZONE));
	execute(db,
		"DELETE FROM boon_reward_outcome_entry WHERE operation_id IN (SELECT operation_id "
		"FROM boon_reward_outcome WHERE pid=" +
			std::to_string(PID) + ")");
	execute(db, "DELETE FROM boon_reward_outcome WHERE pid=" + std::to_string(PID));
	execute(db, "DELETE FROM critical_operation_inbox WHERE created_at>=@boon_zone_started "
		    "AND command_type IN (11,12)");
	execute(db, "DELETE FROM zone_touches WHERE zone_number=" + std::to_string(ZONE));
	execute(db, "DELETE FROM zones WHERE number=" + std::to_string(ZONE));
	execute(db, "DELETE FROM player_data WHERE pid=" + std::to_string(PARTICIPANT_PID));
	execute(db, "DELETE FROM boons_progress WHERE pid=" + std::to_string(PID));
	execute(db, "DELETE FROM boons_shop WHERE pid=" + std::to_string(PID));
	execute(db, "DELETE FROM boons WHERE author='transaction-harness'");
}
} // namespace

int main()
{
	MYSQL *db = mysql_init(nullptr);
	assert(db);
	const char *port_text = getenv("DB_PORT");
	const unsigned int port = port_text ? static_cast<unsigned int>(atoi(port_text)) : 3306;
	assert(mysql_real_connect(db, getenv("DB_HOST"), getenv("DB_USER"), getenv("DB_PASSWD"),
				  getenv("DB_NAME"), port, getenv("DB_SOCKET"), 0));
	execute(db, "SET @boon_zone_started=CURRENT_TIMESTAMP(6)");
	cleanup(db);
	uint64_t boon_id = 0;
	for (size_t index = 0; index < BOON_REWARD_MAX_RESULTS; ++index)
	{
		execute(db,
			"INSERT INTO boons(time,duration,racewar,type,opt,criteria,bonus,author,active) "
			"VALUES(0,0,0,10,2,55,7,'transaction-harness',1)");
		boon_id = mysql_insert_id(db);
	}
	boon_reward_payload boon = { PID, 1, 55, ZONE, 2, 55, 0, 0, 0 };
	critical_operation_id boon_operation = {};
	assert(critical_operation_id_generate(&boon_operation));
	critical_command boon_command = {};
	assert(boon_reward_command_build(&boon_command, boon_operation, boon));
	boon_command.accepted_at_usec = 1;
	const critical_apply_result boon_applied =
		critical_command_repository_apply(db, boon_command);
	assert(boon_applied.outcome == critical_apply_outcome::applied);
	assert(scalar(db, "SELECT counter=-1 FROM boons_progress WHERE pid=" + std::to_string(PID) +
				  " AND boonid=" + std::to_string(boon_id)) == 1);
	assert(scalar(db, "SELECT points FROM boons_shop WHERE pid=" + std::to_string(PID)) ==
	       7 * BOON_REWARD_MAX_RESULTS);
	const auto boon_replayed = critical_command_repository_apply(db, boon_command);
	assert(boon_replayed.outcome == critical_apply_outcome::already_applied);
	assert(boon_applied.result_size == BOON_REWARD_RESULT_BYTES);
	assert(boon_replayed.result_size == boon_applied.result_size);
	assert(std::equal(boon_applied.result_payload.begin(),
			  boon_applied.result_payload.begin() + boon_applied.result_size,
			  boon_replayed.result_payload.begin()));
	boon_reward_result decoded_boon = {};
	assert(boon_reward_command_decode_result(boon_replayed.result_payload.data(),
						 boon_replayed.result_size, &decoded_boon));
	assert(decoded_boon.pid == PID && decoded_boon.entry_count == BOON_REWARD_MAX_RESULTS);
	const auto &last_entry = decoded_boon.entries.back();
	assert(last_entry.boon_id == boon_id && last_entry.counter == -1 && last_entry.bonus == 7 &&
	       (last_entry.flags & BOON_RESULT_COMPLETED));
	assert(scalar(db,
		      "SELECT OCTET_LENGTH(result_payload) FROM critical_operation_inbox "
		      "WHERE operation_id IN (SELECT operation_id FROM boon_reward_outcome WHERE pid=" +
			      std::to_string(PID) + ")") == BOON_REWARD_RESULT_BYTES);
	assert(scalar(db, "SELECT points FROM boons_shop WHERE pid=" + std::to_string(PID)) ==
	       7 * BOON_REWARD_MAX_RESULTS);

	execute(db, "INSERT INTO zones(number,name,epic_type,alignment,difficulty) VALUES(" +
			    std::to_string(ZONE) + ",'transaction harness',1,0,3)");
	// Only the second participant has a saved row; the toucher's snapshot stays unknown.
	execute(db, "INSERT INTO player_data(pid,name,racewar,level) VALUES(" +
			    std::to_string(PARTICIPANT_PID) + ",'ZoneParticipant',2,44)");
	zone_touch_payload zone = {};
	zone.zone_number = ZONE;
	zone.toucher_pid = PID;
	zone.boot_time = 1000;
	zone.touched_at = 1100;
	zone.group_size = 2;
	zone.participant_pids[0] = PID;
	zone.participant_pids[1] = PARTICIPANT_PID;
	zone.epic_value = 9;
	zone.alignment_delta = 1;
	zone.reset_requested = 1;
	critical_operation_id zone_operation = {};
	assert(critical_operation_id_generate(&zone_operation));
	critical_command zone_command = {};
	assert(zone_touch_command_build(&zone_command, zone_operation, zone));
	zone_command.accepted_at_usec = 2;
	assert(critical_command_repository_apply(db, zone_command).outcome ==
	       critical_apply_outcome::applied);
	assert(scalar(db, "SELECT alignment FROM zones WHERE number=" + std::to_string(ZONE)) == 1);
	assert(scalar(db, "SELECT COUNT(*) FROM zone_touches WHERE zone_number=" +
				  std::to_string(ZONE)) == 1);
	assert(scalar(db, "SELECT COUNT(*) FROM zone_touch_outcome_participant WHERE "
			  "operation_id IN (SELECT operation_id FROM zone_touch_outcome WHERE "
			  "zone_number=" +
				  std::to_string(ZONE) + ")") == 2);
	assert(scalar(db, "SELECT difficulty FROM zone_touch_outcome WHERE zone_number=" +
				  std::to_string(ZONE)) == 3);
	assert(scalar(db,
		      "SELECT racewar*100+level FROM zone_touch_outcome_participant WHERE pid=" +
			      std::to_string(PARTICIPANT_PID)) == 244);
	assert(scalar(db, "SELECT racewar+level FROM zone_touch_outcome_participant WHERE pid=" +
				  std::to_string(PID)) == 0);
	assert(critical_command_repository_apply(db, zone_command).outcome ==
	       critical_apply_outcome::already_applied);
	assert(scalar(db, "SELECT COUNT(*) FROM zone_touches WHERE zone_number=" +
				  std::to_string(ZONE)) == 1);
	assert(scalar(db,
		      "SELECT COUNT(*) FROM critical_operation_inbox WHERE command_type IN (11,12) "
		      "AND result_code=0 AND (expected_outbox_events IS NULL OR expected_outbox_events<>1)") ==
	       0);
	// An accepted zero-match operation keeps its answer without delivery work.
	boon.option = 0;
	boon.zone_number = 100;
	assert(critical_operation_id_generate(&boon_operation));
	assert(boon_reward_command_build(&boon_command, boon_operation, boon));
	boon_command.accepted_at_usec = 3;
	const auto zero_match = critical_command_repository_apply(db, boon_command);
	assert(zero_match.outcome == critical_apply_outcome::applied);
	assert(boon_reward_command_decode_result(zero_match.result_payload.data(),
						 zero_match.result_size, &decoded_boon));
	assert(decoded_boon.entry_count == 0);
	assert(zero_match.result_size == BOON_REWARD_EMPTY_RESULT_BYTES);
	char zero_operation_hex[33];
	assert(critical_operation_id_to_hex(boon_operation, zero_operation_hex,
					    sizeof(zero_operation_hex)));
	assert(scalar(db, "SELECT COUNT(*) FROM critical_operation_inbox WHERE command_type=11 "
			  "AND expected_outbox_events=0") == 1);
	assert(scalar(db, "SELECT COUNT(*) FROM critical_outbox WHERE operation_id=UNHEX('" +
				  std::string(zero_operation_hex) + "')") == 0);
	// A lost COMMIT response must replay that empty answer, even after activation.
	execute(db, "UPDATE boons SET opt=0,criteria=100 WHERE author='transaction-harness'");
	const auto zero_replayed = critical_command_repository_apply(db, boon_command);
	assert(zero_replayed.outcome == critical_apply_outcome::already_applied);
	assert(zero_replayed.result_size == zero_match.result_size);
	assert(std::equal(zero_match.result_payload.begin(),
			  zero_match.result_payload.begin() + zero_match.result_size,
			  zero_replayed.result_payload.begin()));
	// Existing 2,080-byte empty receipts must replay their original bytes too.
	execute(db, "UPDATE critical_operation_inbox SET result_payload=CONCAT("
		    "SUBSTR(result_payload,1,6),UNHEX('0000'),REPEAT(CHAR(0),2072)),"
		    "expected_outbox_events=NULL WHERE operation_id=UNHEX('" +
			    std::string(zero_operation_hex) + "')");
	const auto legacy_replayed = critical_command_repository_apply(db, boon_command);
	assert(legacy_replayed.outcome == critical_apply_outcome::already_applied);
	assert(legacy_replayed.result_size == BOON_REWARD_RESULT_BYTES);
	assert(boon_reward_command_decode_result(legacy_replayed.result_payload.data(),
						 legacy_replayed.result_size, &decoded_boon));
	assert(decoded_boon.entry_count == 0);
	assert(scalar(db, "SELECT expected_outbox_events IS NULL FROM critical_operation_inbox "
			  "WHERE operation_id=UNHEX('" +
				  std::string(zero_operation_hex) + "')") == 1);

	execute(db, "UPDATE boons SET active=0 WHERE author='transaction-harness'");
	execute(db, "UPDATE boons_shop SET points=0 WHERE pid=" + std::to_string(PID));
	execute(db, "INSERT INTO boons(time,duration,racewar,type,opt,criteria,criteria2,bonus,"
		    "author,active,pid) VALUES(0,-1,1,10,3,2,700,3,'transaction-harness',1,99)");
	boon_id = mysql_insert_id(db);
	boon = { PID, 1, 55, ZONE, 3, 1, 700, 9, 1 };
	const auto apply_boon = [&]()
	{
		assert(critical_operation_id_generate(&boon_operation));
		assert(boon_reward_command_build(&boon_command, boon_operation, boon));
		boon_command.accepted_at_usec = 4;
		const auto applied = critical_command_repository_apply(db, boon_command);
		assert(applied.outcome == critical_apply_outcome::applied);
		assert(boon_reward_command_decode_result(applied.result_payload.data(),
							 applied.result_size, &decoded_boon));
		return applied;
	};
	apply_boon();
	assert(decoded_boon.entry_count == 0); // Wrong target.
	execute(db, "UPDATE boons SET pid=" + std::to_string(PID) +
			    " WHERE id=" + std::to_string(boon_id));
	boon.racewar = 2;
	apply_boon();
	assert(decoded_boon.entry_count == 0); // Wrong side.
	boon.racewar = 1;
	boon.victim_flags = 0;
	apply_boon();
	assert(decoded_boon.entry_count == 0); // Ineligible pet.
	boon.victim_flags = 1;
	boon.victim_vnum = 701;
	apply_boon();
	assert(decoded_boon.entry_count == 0); // Wrong mob.
	boon.victim_vnum = 700;
	apply_boon();
	assert(decoded_boon.entry_count == 1 && decoded_boon.entries[0].counter == 1);
	assert(decoded_boon.entries[0].flags == BOON_RESULT_PROGRESS);
	assert(critical_command_repository_apply(db, boon_command).outcome ==
	       critical_apply_outcome::already_applied);
	apply_boon();
	assert(decoded_boon.entries[0].counter == -1 &&
	       (decoded_boon.entries[0].flags & BOON_RESULT_COMPLETED));
	assert(scalar(db, "SELECT points FROM boons_shop WHERE pid=" + std::to_string(PID)) == 3);
	assert(scalar(db, "SELECT active FROM boons WHERE id=" + std::to_string(boon_id)) == 0);
	apply_boon();
	assert(decoded_boon.entry_count == 0); // Personal completion deactivates the boon.
	execute(db, "UPDATE boons SET active=1,rpt=1 WHERE id=" + std::to_string(boon_id));
	execute(db, "UPDATE boons_progress SET counter=0 WHERE boonid=" + std::to_string(boon_id));
	apply_boon();
	assert(decoded_boon.entries[0].counter == 1);
	apply_boon();
	assert(decoded_boon.entries[0].counter == 0 &&
	       (decoded_boon.entries[0].flags & BOON_RESULT_COMPLETED));
	assert(scalar(db, "SELECT points FROM boons_shop WHERE pid=" + std::to_string(PID)) == 6);

	boon.option = 0;
	const auto start = std::chrono::steady_clock::now();
	for (int i = 0; i < 100; ++i)
		assert(apply_boon().result_size == BOON_REWARD_EMPTY_RESULT_BYTES);
	const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
				     std::chrono::steady_clock::now() - start)
				     .count();
	std::cout << "zero-match: 100 accepted receipts, result bytes 2080 -> 8, "
		     "outbox inserts 1 -> 0, mean transaction us="
		  << elapsed / 100 << '\n';
	cleanup(db);
	mysql_close(db);
	std::cout << "boon reward and immutable group zone-touch apply/replay passed\n";
}
