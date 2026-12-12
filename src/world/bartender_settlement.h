/****************************************************************************
 *
 *  File: bartender_settlement.h                                Part of Duris
 *  Usage: Phase 3 bartender fixed epic award, settled in the quest save
 *
 *  Additions since 2025 by the Duris maintainers are public domain
 *    (Unlicense, see LICENSE)
 *
 ****************************************************************************/

#ifndef BARTENDER_SETTLEMENT_H
#define BARTENDER_SETTLEMENT_H

#include <mysql/mysql.h>

#include <cstdint>
#include <string>

// The frozen request, admitted on the game thread when the quest completed.
struct bartender_settlement_input
{
	uint32_t pid = 0;
	int32_t quest_target = 0;
	int64_t quest_started = 0;
	int64_t occurred_at = 0;
	std::string account_name;
	int32_t amount = 0; // the fixed award for this completion if the cap allows it
	int32_t cap = 0;
	int32_t signed_tier = 0;
	int32_t accepted_level = 0;
	int32_t completion_level = 0;
	uint8_t racewar = 0;
};

struct bartender_settlement_result
{
	uint32_t amount = 0; // what was paid; zero when capped or unlinked
	bool linked = false; // the admitted account still owns the character
	uint64_t epic_revision = 0;
	uint64_t previous = 0;
};

// Runs inside the save transaction that inserts the quest's history row, and only
// when that row was absent: the receipt commits or rolls back with it. Locks the
// account-day row, applies the cap, writes the receipt and, when it pays, one
// quest_award ledger row whose revision is a prepared recipient delivery.
bool bartender_settle(MYSQL *connection, const bartender_settlement_input &input,
		      bartender_settlement_result *result, unsigned int *error);

// The newest prepared-delivery revision among bartender receipts below `below`;
// zero when there is none. Every prepared-delivery chain lookup includes it,
// because the ledger reason alone (quest_award) does not mark these rows.
bool bartender_latest_delivery(MYSQL *connection, uint32_t pid, uint64_t below, uint64_t *revision,
			       unsigned int *error);

#endif
