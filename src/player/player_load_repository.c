/****************************************************************************
 *
 *  File: player_load_repository.c                              Part of Duris
 *  Usage: SQL player load repository: rows, budgets, and results
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#include "player/player_load_repository.h"

#include "persistence/persistence_observability.h"
#include "persistence/dupe_log.h"
#include "player/player_snapshot_codec.h"
#include "combat/combat_outcome_command.h"
#include "world/zone_touch_command.h"
#include "world/epic_command.h"
#include "sql/item_extra_descr_codec.h"
#include "world/vnum.obj.h"
#include "core/structs.h"
#include "item/trophy_state.h"

#include <mysql/mysql.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <strings.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
struct status_column
{
	player_status_field field;
	const char *column;
	bool timestamp;
	bool unsigned_value;
};

constexpr std::array<status_column, PLAYER_STATUS_INTEGER_COUNT> STATUS_COLUMNS = { {
	{ player_status_field::class_primary, "m_class", false, false },
	{ player_status_field::class_secondary, "secondary_class", false, false },
	{ player_status_field::specialization, "spec", false, false },
	{ player_status_field::race, "race", false, false },
	{ player_status_field::racewar, "racewar", false, false },
	{ player_status_field::level, "level", false, false },
	{ player_status_field::sex, "sex", false, false },
	{ player_status_field::weight, "weight", false, false },
	{ player_status_field::height, "height", false, false },
	{ player_status_field::size, "size", false, false },
	{ player_status_field::hometown, "hometown", false, false },
	{ player_status_field::birthplace, "birthplace", false, false },
	{ player_status_field::original_birthplace, "orig_birthplace", false, false },
	{ player_status_field::birth_time, "birth_time", true, false },
	{ player_status_field::played_time, "played_time", false, false },
	{ player_status_field::base_strength, "base_str", false, false },
	{ player_status_field::base_dexterity, "base_dex", false, false },
	{ player_status_field::base_agility, "base_agi", false, false },
	{ player_status_field::base_constitution, "base_con", false, false },
	{ player_status_field::base_power, "base_pow", false, false },
	{ player_status_field::base_intelligence, "base_int", false, false },
	{ player_status_field::base_wisdom, "base_wis", false, false },
	{ player_status_field::base_charisma, "base_cha", false, false },
	{ player_status_field::base_karma, "base_kar", false, false },
	{ player_status_field::base_luck, "base_luk", false, false },
	{ player_status_field::mana, "mana", false, false },
	{ player_status_field::base_mana, "base_mana", false, false },
	{ player_status_field::hit_difference, "hit_diff", false, false },
	{ player_status_field::base_hit, "base_hit", false, false },
	{ player_status_field::vitality, "vitality", false, false },
	{ player_status_field::base_vitality, "base_vitality", false, false },
	{ player_status_field::extra_memorization, "spells_memmed_extra", false, false },
	{ player_status_field::copper, "copper", false, true },
	{ player_status_field::silver, "silver", false, true },
	{ player_status_field::gold, "gold", false, true },
	{ player_status_field::platinum, "platinum", false, true },
	{ player_status_field::experience, "exp", false, false },
	{ player_status_field::epics, "epics", false, false },
	{ player_status_field::epic_skill_points, "epic_skill_points", false, false },
	{ player_status_field::skill_points, "skillpoints", false, false },
	{ player_status_field::spell_bind_used, "spell_bind_used", false, false },
	{ player_status_field::action_flags, "act", false, true },
	{ player_status_field::action_flags_2, "act2", false, true },
	{ player_status_field::action_flags_3, "act3", false, true },
	{ player_status_field::vote, "vote", false, true },
	{ player_status_field::alignment, "alignment", false, false },
	{ player_status_field::prestige, "prestige", false, false },
	{ player_status_field::guild_id, "assoc_id", false, false },
	{ player_status_field::guild_status, "guild_status", false, false },
	{ player_status_field::time_left_guild, "time_left_guild", true, false },
	{ player_status_field::times_left_guild, "nb_left_guild", false, false },
	{ player_status_field::time_unspecialized, "time_unspecced", true, false },
	{ player_status_field::frags, "frags", false, false },
	{ player_status_field::old_frags, "oldfrags", false, false },
	{ player_status_field::deaths, "numb_deaths", false, true },
	{ player_status_field::echo, "echo_toggle", false, false },
	{ player_status_field::prompt, "prompt", false, false },
	{ player_status_field::wizard_invisibility, "wiz_invis", false, true },
	{ player_status_field::wimpy, "wimpy", false, false },
	{ player_status_field::aggressive, "aggressive", false, false },
	{ player_status_field::highest_level, "highest_level", false, false },
	{ player_status_field::screen_length, "screen_length", false, false },
	{ player_status_field::last_ip, "last_ip", false, true },
	{ player_status_field::learned_flight_stops, "learned_flight_stops", false, true },
	{ player_status_field::divine_boon_delivery_seq, "divine_boon_delivery_seq", false, true },
	{ player_status_field::quest_origin_room, "quest_origin_room", false, false },
	{ player_status_field::quest_replacement_due, "quest_replacement_due", false, false },
	{ player_status_field::quest_reward_item_count, "quest_reward_item_count", false, false },
} };

constexpr std::array<const char *, 8> STATUS_STRINGS = {
	"name",	 "short_descr", "long_descr", "description",
	"title", "poof_in",	"poof_out",   "last_read_news_hash",
};

constexpr std::array<const char *, 5> CONDITION_COLUMNS = {
	"condition_0", "condition_1", "condition_2", "condition_3", "condition_4",
};

constexpr std::array<const char *, 14> QUEST_COLUMNS = {
	"quest_active",	  "quest_mob_vnum",    "quest_type",	      "quest_accomplished",
	"quest_started",  "quest_zone_number", "quest_giver",	      "quest_level",
	"quest_receiver", "quest_shares_left", "quest_kill_how_many", "quest_kill_original",
	"quest_map_room", "quest_map_bought",
};

bool retryable(unsigned int error)
{
	return error == 1040 || error == 1205 || error == 1213 || error == 2002 || error == 2003 ||
	       error == 2006 || error == 2013;
}

player_load_outcome failure_outcome(unsigned int error)
{
	return retryable(error) ? player_load_outcome::retryable_failure :
				  player_load_outcome::component_failure;
}

bool within_budget(const player_load_result &result)
{
	// Reserve the final COMMIT in the total query budget.
	return result.metrics.query_count < PLAYER_LOAD_QUERY_MAX &&
	       result.metrics.row_count - result.metrics.fixed_affect_rows <=
		       PLAYER_SNAPSHOT_MAX_ROWS &&
	       result.metrics.fixed_affect_rows <= PLAYER_SNAPSHOT_MAX_OBJECTS * MAX_OBJ_AFFECT &&
	       result.metrics.byte_count <= PLAYER_SNAPSHOT_MAX_BYTES;
}

bool before_deadline(const player_load_request &request)
{
	return persistence_observability_now_usec() <= request.deadline_usec;
}

MYSQL_RES *query(MYSQL *connection, const std::string &sql, player_load_result *result)
{
	if (!connection || !result)
		return nullptr;
	const uint64_t started = persistence_observability_now_usec();
	const int rc = mysql_real_query(connection, sql.data(), sql.size());
	const uint64_t finished = persistence_observability_now_usec();
	persistence_query_record(PERSISTENCE_QUERY_SITE,
				 PERSISTENCE_QUERY_CONTEXT_PLAYER_LOAD_WORKER,
				 persistence_statement_kind_from_sql(sql.c_str()),
				 finished - started, rc == 0, rc ? mysql_errno(connection) : 0,
				 rc ? mysql_sqlstate(connection) : "00000");
	++result->metrics.query_count;
	return rc ? nullptr : mysql_store_result(connection);
}

bool execute(MYSQL *connection, const char *sql, player_load_result *result)
{
	if (!connection || !sql || !result)
		return false;
	const uint64_t started = persistence_observability_now_usec();
	const int rc = mysql_real_query(connection, sql, strlen(sql));
	const uint64_t finished = persistence_observability_now_usec();
	persistence_query_record(PERSISTENCE_QUERY_SITE,
				 PERSISTENCE_QUERY_CONTEXT_PLAYER_LOAD_WORKER,
				 persistence_statement_kind_from_sql(sql), finished - started,
				 rc == 0, rc ? mysql_errno(connection) : 0,
				 rc ? mysql_sqlstate(connection) : "00000");
	++result->metrics.query_count;
	return rc == 0;
}

bool add_result_budget(MYSQL_RES *rows, MYSQL_ROW row, player_load_result *result,
		       bool fixed_affect = false)
{
	if (!rows || !row || !result)
		return false;
	const unsigned int columns = mysql_num_fields(rows);
	const unsigned long *lengths = mysql_fetch_lengths(rows);
	if (!lengths)
		return false;
	++result->metrics.row_count;
	if (fixed_affect)
		++result->metrics.fixed_affect_rows;
	for (unsigned int column = 0; column < columns; ++column)
		result->metrics.byte_count += row[column] ? lengths[column] : 0;
	return within_budget(*result);
}

int64_t signed_value(const char *value)
{
	return value ? strtoll(value, nullptr, 10) : 0;
}

uint64_t unsigned_value(const char *value)
{
	return value ? strtoull(value, nullptr, 10) : 0;
}

bool parse_signed(const char *text, int64_t minimum, int64_t maximum, int64_t *value)
{
	if (!text || !*text || !value)
		return false;
	errno = 0;
	char *end = nullptr;
	const long long parsed = strtoll(text, &end, 10);
	if (errno == ERANGE || end == text || *end || parsed < minimum || parsed > maximum)
		return false;
	*value = parsed;
	return true;
}

bool parse_unsigned(const char *text, uint64_t maximum, uint64_t *value)
{
	if (!text || !*text || !value || *text == '-')
		return false;
	errno = 0;
	char *end = nullptr;
	const unsigned long long parsed = strtoull(text, &end, 10);
	if (errno == ERANGE || end == text || *end || parsed > maximum)
		return false;
	*value = parsed;
	return true;
}

std::string escape(MYSQL *connection, const std::string &value)
{
	std::string escaped(value.size() * 2 + 1, '\0');
	const unsigned long length =
		mysql_real_escape_string(connection, escaped.data(), value.data(), value.size());
	escaped.resize(length);
	return escaped;
}

bool load_status(MYSQL *connection, const player_load_request &request, player_load_result *result)
{
	std::ostringstream sql;
	sql << "SELECT pid,COALESCE(account_name,(SELECT ac.account_name FROM account_characters ac "
	       "WHERE ac.pid=player_data.pid AND ac.deleted_at IS NULL LIMIT 1)),";
	bool first = true;
	auto append = [&](const std::string &column)
	{
		if (!first)
			sql << ',';
		first = false;
		sql << column;
	};
	for (const char *column : STATUS_STRINGS)
		append(column);
	for (const status_column &column : STATUS_COLUMNS)
		append(column.timestamp ? "UNIX_TIMESTAMP(" + std::string(column.column) + ")" :
					  column.column);
	append("last_room");
	append("UNIX_TIMESTAMP(last_save)");
	append("save_revision");
	append("wallet_revision");
	append("epic_revision");
	append("frag_revision");
	for (const char *column : CONDITION_COLUMNS)
		append(column);
	for (const char *column : QUEST_COLUMNS)
		append(column);
	append("output_preferences");
	append("save_intent");
	if (request.pid > 0)
		sql << " FROM player_data WHERE pid=" << request.pid << " LIMIT 1";
	else
		sql << " FROM player_data WHERE LOWER(name)=LOWER('"
		    << escape(connection, request.player_name) << "') LIMIT 1";
	MYSQL_RES *rows = query(connection, sql.str(), result);
	if (!rows)
		return false;
	MYSQL_ROW row = mysql_fetch_row(rows);
	if (!row)
	{
		mysql_free_result(rows);
		result->outcome = player_load_outcome::not_found;
		return false;
	}
	if (!add_result_budget(rows, row, result))
	{
		mysql_free_result(rows);
		result->outcome = player_load_outcome::limit_exceeded;
		return false;
	}
	int column = 0;
	result->pid = static_cast<int32_t>(signed_value(row[column++]));
	result->account_name = row[column] ? row[column] : "";
	++column;
	if (result->pid <= 0 || result->account_name.empty() ||
	    result->account_name.size() > PLAYER_LOAD_ACCOUNT_MAX ||
	    (request.pid > 0 && result->pid != request.pid) ||
	    (!request.account_name.empty() &&
	     strcasecmp(result->account_name.c_str(), request.account_name.c_str())))
	{
		mysql_free_result(rows);
		return false;
	}
	for (size_t index = 0; index < STATUS_STRINGS.size(); ++index)
	{
		const size_t length = row[column] ? mysql_fetch_lengths(rows)[column] : 0;
		if (length > PLAYER_SNAPSHOT_MAX_STRING_BYTES)
		{
			mysql_free_result(rows);
			result->outcome = player_load_outcome::limit_exceeded;
			return false;
		}
		result->snapshot.status_strings.push_back(
			{ static_cast<player_status_string_field>(index),
			  row[column] ? std::string(row[column], length) : "" });
		++column;
	}
	const int status_integer_start = column;
	for (const status_column &spec : STATUS_COLUMNS)
	{
		player_snapshot_integer value = { spec.field, signed_value(row[column]),
						  unsigned_value(row[column]),
						  spec.unsigned_value };
		result->snapshot.status_integers.push_back(value);
		++column;
	}
	result->snapshot.room_vnum = static_cast<int32_t>(signed_value(row[column++]));
	result->saved_at = signed_value(row[column++]);
	if (!row[column])
	{
		mysql_free_result(rows);
		return false;
	}
	result->snapshot.revision = unsigned_value(row[column++]);
	result->domains.wallet_revision = unsigned_value(row[column++]);
	result->snapshot.wallet_revision = result->domains.wallet_revision;
	result->domains.epic_revision = unsigned_value(row[column++]);
	result->domains.frag_revision = unsigned_value(row[column++]);
	for (int32_t &condition : result->snapshot.conditions)
		condition = static_cast<int32_t>(signed_value(row[column++]));
	for (int32_t &quest : result->snapshot.quest_values)
		quest = static_cast<int32_t>(signed_value(row[column++]));
	result->snapshot.output_preferences = row[column] ? row[column] : "";
	++column;
	result->snapshot.save_intent = static_cast<int32_t>(signed_value(row[column]));
	result->domains.wallet = {
		unsigned_value(row[status_integer_start + 32]),
		unsigned_value(row[status_integer_start + 33]),
		unsigned_value(row[status_integer_start + 34]),
		unsigned_value(row[status_integer_start + 35]),
	};
	result->domains.epics = signed_value(row[status_integer_start + 37]);
	result->domains.frags = signed_value(row[status_integer_start + 52]);
	result->domains.old_frags = signed_value(row[status_integer_start + 53]);
	mysql_free_result(rows);
	return true;
}

template <typename Callback> bool load_rows(MYSQL *connection, const std::string &sql,
					    player_load_result *result, Callback callback,
					    const unsigned long **metadata_lengths = nullptr)
{
	MYSQL_RES *rows = query(connection, sql, result);
	if (!rows)
		return false;
	MYSQL_ROW row;
	while ((row = mysql_fetch_row(rows)))
	{
		// Fixed slots are part of the item in the snapshot budget. Keep counting
		// their wire bytes and cap their physical row count separately.
		const bool fixed_affect = metadata_lengths && row[0] && row[0][0] == '0' && row[7];
		if (!add_result_budget(rows, row, result, fixed_affect))
		{
			mysql_free_result(rows);
			result->outcome = player_load_outcome::limit_exceeded;
			return false;
		}
		if (metadata_lengths)
			*metadata_lengths = mysql_fetch_lengths(rows);
		if (!callback(row))
		{
			mysql_free_result(rows);
			return false;
		}
	}
	mysql_free_result(rows);
	return true;
}

bool load_components(MYSQL *connection, const player_load_request &request,
		     player_load_result *result)
{
	(void)request;
	const std::string pid = std::to_string(result->pid);
	auto index_rows = [&](const char *table, const char *columns,
			      std::vector<player_index_value_snapshot> *target, bool auxiliary)
	{
		return load_rows(connection,
				 "SELECT " + std::string(columns) + " FROM " + table +
					 " WHERE pid=" + pid + " ORDER BY 1",
				 result,
				 [&](MYSQL_ROW row)
				 {
					 target->push_back(
						 { static_cast<int32_t>(signed_value(row[0])),
						   signed_value(row[1]),
						   auxiliary ? unsigned_value(row[2]) : 0 });
					 return true;
				 });
	};
	if (!index_rows("player_languages", "tongue_id,proficiency", &result->snapshot.languages,
			false) ||
	    !index_rows("player_intros", "intro_index,intro_pid,UNIX_TIMESTAMP(intro_time)",
			&result->snapshot.introductions, true) ||
	    !index_rows("player_timers", "timer_id,UNIX_TIMESTAMP(timer_value)",
			&result->snapshot.timers, false) ||
	    !index_rows("player_undead_slots", "circle,slots", &result->snapshot.undead_slots,
			false) ||
	    !index_rows("player_forged_items", "forge_index,item_vnum",
			&result->snapshot.forged_items, false))
		return false;
	if (!load_rows(connection,
		       "SELECT cmd_num FROM player_granted_cmds WHERE pid=" + pid + " ORDER BY id",
		       result,
		       [&](MYSQL_ROW row)
		       {
			       result->snapshot.granted_commands.push_back(
				       static_cast<int32_t>(signed_value(row[0])));
			       return true;
		       }) ||
	    !load_rows(connection,
		       "SELECT skill_id,learned,taught FROM player_skills WHERE pid=" + pid +
			       " ORDER BY skill_id",
		       result,
		       [&](MYSQL_ROW row)
		       {
			       result->snapshot.skills.push_back(
				       { static_cast<int32_t>(signed_value(row[0])),
					 static_cast<uint8_t>(unsigned_value(row[1])),
					 static_cast<uint8_t>(unsigned_value(row[2])) });
			       return true;
		       }) ||
	    !load_rows(connection,
		       "SELECT type,duration,flags,modifier,location,level,bitvector1,bitvector2,"
		       "bitvector3,bitvector4,bitvector5,custom_msg_char,custom_msg_room FROM "
		       "player_affects WHERE pid=" +
			       pid + " ORDER BY id",
		       result,
		       [&](MYSQL_ROW row)
		       {
			       player_affect_snapshot affect = {};
			       affect.type = static_cast<int16_t>(signed_value(row[0]));
			       affect.duration = static_cast<int32_t>(signed_value(row[1]));
			       affect.flags = static_cast<uint32_t>(unsigned_value(row[2]));
			       affect.modifier = static_cast<int32_t>(signed_value(row[3]));
			       affect.location = static_cast<uint8_t>(unsigned_value(row[4]));
			       affect.level = static_cast<uint16_t>(unsigned_value(row[5]));
			       for (size_t index = 0; index < affect.bitvectors.size(); ++index)
				       affect.bitvectors[index] = unsigned_value(row[6 + index]);
			       affect.wear_off_character = row[11] ? row[11] : "";
			       affect.wear_off_room = row[12] ? row[12] : "";
			       // An affect whose messages cannot fit is dropped, not the load.
			       if (affect.wear_off_character.size() >
					   PLAYER_SNAPSHOT_MAX_STRING_BYTES ||
				   affect.wear_off_room.size() > PLAYER_SNAPSHOT_MAX_STRING_BYTES)
				       return true;
			       result->snapshot.affects.push_back(std::move(affect));
			       return true;
		       }) ||
	    !load_rows(connection,
		       "SELECT mob_vnum,times_researched,UNIX_TIMESTAMP(last_researched),"
		       "UNIX_TIMESTAMP(last_shapechanged) FROM player_shapechanges WHERE pid=" +
			       pid + " ORDER BY id",
		       result,
		       [&](MYSQL_ROW row)
		       {
			       result->snapshot.shapes.push_back(
				       { static_cast<int32_t>(signed_value(row[0])),
					 static_cast<int32_t>(signed_value(row[1])),
					 signed_value(row[2]), signed_value(row[3]) });
			       return true;
		       }) ||
	    !load_rows(connection,
		       "SELECT zone_number,exp FROM zone_trophy WHERE pid=" + pid +
			       " ORDER BY zone_number LIMIT " +
			       std::to_string(ZONE_TROPHY_MAX_ZONES + 1),
		       result,
		       [&](MYSQL_ROW row)
		       {
			       const int64_t zone = signed_value(row[0]);
			       const int64_t experience = signed_value(row[1]);
			       // A trophy row that cannot be valid is left behind.
			       if (zone <= 0 || zone > std::numeric_limits<int32_t>::max() ||
				   experience < 0 ||
				   experience > std::numeric_limits<int32_t>::max())
				       return true;
			       if (result->snapshot.trophies.size() >= ZONE_TROPHY_MAX_ZONES)
			       {
				       result->outcome = player_load_outcome::limit_exceeded;
				       return false;
			       }
			       result->snapshot.trophies.push_back(
				       { static_cast<int32_t>(zone),
					 static_cast<int32_t>(experience) });
			       return true;
		       }))
		return false;
	return true;
}

bool load_bank(MYSQL *connection, const player_load_request &request, player_load_result *result)
{
	(void)request;
	const std::string sql =
		"SELECT bank_copper,bank_silver,bank_gold,bank_platinum,bank_revision FROM "
		"account_banks WHERE account_name='" +
		escape(connection, result->account_name) + "' AND racewar=" +
		std::to_string(
			[&]
			{
				for (const player_snapshot_integer &entry :
				     result->snapshot.status_integers)
					if (entry.field == player_status_field::racewar)
						return static_cast<int>(entry.signed_value);
				return 0;
			}());
	MYSQL_RES *rows = query(connection, sql, result);
	if (!rows)
		return false;
	MYSQL_ROW row = mysql_fetch_row(rows);
	if (!row)
	{
		mysql_free_result(rows);
		return true;
	}
	if (!add_result_budget(rows, row, result))
	{
		mysql_free_result(rows);
		return false;
	}
	for (size_t index = 0; index < result->domains.bank.size(); ++index)
		result->domains.bank[index] = unsigned_value(row[index]);
	result->domains.bank_revision = unsigned_value(row[4]);
	mysql_free_result(rows);
	return true;
}

// A payload row is either usable, another owner's (skipped, counted and logged), or
// unreadable (skipped and counted). None of them is fatal.
enum class item_row_outcome
{
	accepted,
	// item_current_owner names another owner: a stale or duplicate copy.
	foreign,
	skipped,
	invalid,
};

/**
 * Parse one saved payload row. A load takes the row when item_current_owner has no
 * row for its uid or names this owner, whatever the row's state; any other owner
 * makes it a stale or duplicate copy, which the owner's next save removes.
 */
item_row_outcome parse_item_payload(MYSQL_ROW row, player_load_result *result,
				    player_item_snapshot *item, player_load_item_identity *identity,
				    uint64_t pet_uid = 0)
{
	if (!row || !result || !item || !identity)
		return item_row_outcome::invalid;
	int64_t signed_field = 0;
	uint64_t unsigned_field = 0;
	if (!parse_unsigned(row[0], UINT64_MAX, &identity->database_id) || !identity->database_id ||
	    !parse_signed(row[1], INT32_MIN, INT32_MAX, &signed_field))
		return item_row_outcome::invalid;
	// A legacy payload with neither a UID nor a custody row has no authoritative item
	// identity to materialize. Retain it for explicit recovery, but skip it before
	// validating fields that can only be trusted under custody authority.
	if (!row[29] && !row[31])
		return item_row_outcome::skipped;
	item->vnum = static_cast<int32_t>(signed_field);
	if (!parse_signed(row[2], INT16_MIN, INT16_MAX, &signed_field))
		return item_row_outcome::invalid;
	item->equipment_slot = static_cast<int16_t>(signed_field);
	if (row[3] && !parse_unsigned(row[3], UINT64_MAX, &identity->serialized_parent_id))
		return item_row_outcome::invalid;
	if (!parse_unsigned(row[4], UINT32_MAX, &unsigned_field) || unsigned_field != 1)
		return item_row_outcome::invalid;
	identity->quantity = static_cast<uint32_t>(unsigned_field);
	if (!parse_signed(row[5], INT32_MIN, INT32_MAX, &signed_field))
		return item_row_outcome::invalid;
	item->weight = static_cast<int32_t>(signed_field);
	if (!parse_signed(row[6], INT32_MIN, INT32_MAX, &signed_field))
		return item_row_outcome::invalid;
	item->cost = static_cast<int32_t>(signed_field);
	if (!parse_signed(row[7], INT64_MIN, INT64_MAX, &item->timers[0]) ||
	    !parse_unsigned(row[8], UINT32_MAX, &unsigned_field))
		return item_row_outcome::invalid;
	item->extra_flags = static_cast<uint32_t>(unsigned_field);
	if (row[9])
	{
		if (!parse_unsigned(row[9], UINT32_MAX, &unsigned_field))
			return item_row_outcome::invalid;
		item->wear_flags = static_cast<uint32_t>(unsigned_field);
		identity->override_mask |= PLAYER_LOAD_ITEM_OVERRIDE_WEAR_FLAGS;
	}
	if (row[10])
	{
		if (!parse_signed(row[10], INT8_MIN, INT8_MAX, &signed_field))
			return item_row_outcome::invalid;
		item->type = static_cast<int8_t>(signed_field);
		identity->override_mask |= PLAYER_LOAD_ITEM_OVERRIDE_TYPE;
	}
	for (size_t index = 0; index < item->values.size(); ++index)
	{
		if (!parse_signed(row[11 + index], INT32_MIN, INT32_MAX, &signed_field))
			return item_row_outcome::invalid;
		item->values[index] = static_cast<int32_t>(signed_field);
	}
	constexpr std::array<uint8_t, 4> string_masks = { 1, 4, 2, 8 };
	std::array<std::string *, 4> strings = {
		&item->name,
		&item->short_description,
		&item->description,
		&item->action_description,
	};
	for (size_t index = 0; index < strings.size(); ++index)
		if (row[19 + index])
		{
			if (strlen(row[19 + index]) > PLAYER_SNAPSHOT_MAX_STRING_BYTES)
			{
				result->outcome = player_load_outcome::limit_exceeded;
				return item_row_outcome::invalid;
			}
			*strings[index] = row[19 + index];
			item->string_mask |= string_masks[index];
		}
	constexpr std::array<uint16_t, 5> bitvector_masks = {
		PLAYER_LOAD_ITEM_OVERRIDE_BITVECTOR1, PLAYER_LOAD_ITEM_OVERRIDE_BITVECTOR2,
		PLAYER_LOAD_ITEM_OVERRIDE_BITVECTOR3, PLAYER_LOAD_ITEM_OVERRIDE_BITVECTOR4,
		PLAYER_LOAD_ITEM_OVERRIDE_BITVECTOR5,
	};
	for (size_t index = 0; index < item->bitvectors.size(); ++index)
		if (row[23 + index])
		{
			if (!parse_unsigned(row[23 + index], UINT64_MAX, &item->bitvectors[index]))
				return item_row_outcome::invalid;
			identity->override_mask |= bitvector_masks[index];
		}
	if (row[28])
	{
		if (!parse_signed(row[28], INT8_MIN, INT8_MAX, &signed_field))
			return item_row_outcome::invalid;
		item->material = static_cast<int8_t>(signed_field);
		identity->override_mask |= PLAYER_LOAD_ITEM_OVERRIDE_MATERIAL;
	}
	if (!parse_unsigned(row[29], UINT64_MAX, &item->object_uid) || !item->object_uid ||
	    !parse_signed(row[30], INT16_MIN, INT16_MAX, &signed_field))
		return item_row_outcome::invalid;
	item->condition = static_cast<int16_t>(signed_field);
	// A NULL field is an older payload with no override; zero is an override.
	constexpr uint16_t flag_masks[] = { PLAYER_LOAD_ITEM_OVERRIDE_EXTRA2_FLAGS,
					    PLAYER_LOAD_ITEM_OVERRIDE_ANTI_FLAGS,
					    PLAYER_LOAD_ITEM_OVERRIDE_ANTI2_FLAGS };
	uint32_t *const flags[] = { &item->extra2_flags, &item->anti_flags, &item->anti2_flags };
	for (size_t index = 0; index < std::size(flags); ++index)
		if (row[42 + index])
		{
			if (!parse_unsigned(row[42 + index], UINT32_MAX, &unsigned_field))
				return item_row_outcome::invalid;
			*flags[index] = static_cast<uint32_t>(unsigned_field);
			identity->override_mask |= flag_masks[index];
		}
	if (row[45])
	{
		if (!parse_signed(row[45], INT16_MIN, INT16_MAX, &signed_field))
			return item_row_outcome::invalid;
		item->craftsmanship = static_cast<int16_t>(signed_field);
		identity->override_mask |= PLAYER_LOAD_ITEM_OVERRIDE_CRAFTSMANSHIP;
	}
	if (identity->override_mask & ~PLAYER_LOAD_ITEM_OVERRIDE_ALL)
		return item_row_outcome::invalid;
	const item_owner_identity expected =
		pet_uid ? item_owner_identity{ item_owner_type::pet, pet_uid,
					       static_cast<uint64_t>(result->pid) } :
			  item_owner_identity{ item_owner_type::player,
					       static_cast<uint64_t>(result->pid), 0 };
	identity->item_uid = item->object_uid;
	identity->root_item_uid = item->object_uid;
	identity->parent_item_uid = 0;
	identity->state = item_custody_state::active;
	// No ownership row: nobody has recorded the item, so it is this owner's. The
	// caller places it from the payload once every row is read.
	if (!row[31])
	{
		identity->owner = expected;
		return item_row_outcome::accepted;
	}
	uint64_t owner_type = 0;
	uint64_t root_item_uid = 0;
	uint64_t parent_item_uid = 0;
	if (!parse_unsigned(row[31], UINT64_MAX, &unsigned_field) ||
	    unsigned_field != item->object_uid ||
	    !parse_unsigned(row[32], UINT64_MAX, &root_item_uid) ||
	    (row[33] && !parse_unsigned(row[33], UINT64_MAX, &parent_item_uid)) ||
	    !parse_unsigned(row[34], UINT8_MAX, &owner_type) ||
	    !parse_unsigned(row[35], UINT64_MAX, &identity->owner.id) ||
	    !parse_unsigned(row[36], UINT64_MAX, &identity->owner.context_id))
		return item_row_outcome::invalid;
	identity->owner.type = static_cast<item_owner_type>(owner_type);
	const bool player_owned = identity->owner.type == item_owner_type::player &&
				  identity->owner.id == static_cast<uint64_t>(result->pid) &&
				  identity->owner.context_id == 0;
	const bool pet_owned = pet_uid && identity->owner.type == item_owner_type::pet &&
			       identity->owner.id == pet_uid &&
			       identity->owner.context_id == static_cast<uint64_t>(result->pid);
	if (!player_owned && !pet_owned)
		return item_row_outcome::foreign;
	if (root_item_uid)
		identity->root_item_uid = root_item_uid;
	identity->parent_item_uid = parent_item_uid;
	if (row[37])
		parse_unsigned(row[37], UINT64_MAX, &identity->item_revision);
	if (row[40])
		parse_unsigned(row[40], UINT64_MAX, &identity->owner_revision);
	return item_row_outcome::accepted;
}

// An exact duplicate (keyword, description) carries no information the first row does
// not already carry, and the write side has historically been able to produce them.
bool duplicate_description(const std::vector<player_item_extra_description_snapshot> &descriptions,
			   const char *keyword, const char *description)
{
	const char *text = description ? description : "";
	for (const player_item_extra_description_snapshot &existing : descriptions)
		if (existing.keyword == keyword && existing.description == text)
			return true;
	return false;
}

// Only a kept item's origin can block the load. Read by length: a C string would hide a NUL.
bool loaded_named_origin_is_readable(MYSQL_ROW row, const unsigned long *lengths,
				     player_load_result *result)
{
	if (!row[5] || strcmp(row[5], SQL_ITEM_NAMED_SET_ORIGIN_KEYWORD))
		return true;
	int origin = 0;
	if (sql_decode_named_set_origin(std::string_view(row[5], lengths[5]),
					row[6] ? std::string_view(row[6], lengths[6]) :
						 std::string_view(),
					&origin) == sql_named_set_origin_decode_status::decoded)
		return true;
	result->outcome = player_load_outcome::limit_exceeded;
	return false;
}

bool append_loaded_extra_description(
	std::vector<player_item_extra_description_snapshot> &descriptions, const char *keyword,
	const char *description, player_load_result *result)
{
	if (!keyword)
	{
		result->outcome = player_load_outcome::limit_exceeded;
		return false;
	}

	const bool legacy_raw = sql_item_extra_descr_is_spellbook_marker(keyword);
	const char *normalized_keyword = legacy_raw ? "SPELLBOOK" : keyword;
	const char *normalized_description = legacy_raw ? "[]" : (description ? description : "");
	if (strlen(normalized_keyword) > PLAYER_SNAPSHOT_MAX_STRING_BYTES ||
	    strlen(normalized_description) > PLAYER_SNAPSHOT_MAX_STRING_BYTES)
	{
		result->outcome = player_load_outcome::limit_exceeded;
		return false;
	}
	const bool named_origin = !strcmp(normalized_keyword, SQL_ITEM_NAMED_SET_ORIGIN_KEYWORD);
	if (named_origin)
	{
		int zone = 0;
		if (sql_decode_named_set_origin(normalized_keyword, normalized_description,
						&zone) !=
			    sql_named_set_origin_decode_status::decoded ||
		    std::any_of(descriptions.begin(), descriptions.end(), [](const auto &existing)
				{ return existing.keyword == SQL_ITEM_NAMED_SET_ORIGIN_KEYWORD; }))
		{
			result->outcome = player_load_outcome::limit_exceeded;
			return false;
		}
	}
	if (duplicate_description(descriptions, normalized_keyword, normalized_description))
		return true;
	// Each internal marker has its own slot, outside the visible description limit.
	const bool internal = named_origin ||
			      !strcmp(normalized_keyword, SQL_ITEM_TRAP_STATE_KEYWORD);
	const size_t count =
		std::count_if(descriptions.begin(), descriptions.end(),
			      [internal, normalized_keyword](const auto &existing)
			      {
				      if (internal)
					      return existing.keyword == normalized_keyword;
				      return existing.keyword != SQL_ITEM_TRAP_STATE_KEYWORD &&
					     existing.keyword != SQL_ITEM_NAMED_SET_ORIGIN_KEYWORD;
			      });
	if (count >= (internal ? 1 : PLAYER_LOAD_ITEM_DESCRIPTION_MAX))
	{
		result->outcome = player_load_outcome::limit_exceeded;
		return false;
	}
	try
	{
		descriptions.push_back({ normalized_keyword,
					 normalized_description,
					 normalized_keyword == std::string("SPELLBOOK"),
					 {} });
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}
	return true;
}

// Indexed rows sort before legacy rows. NULL slots use the old compact,
// deduplicated order only if no indexed rows exist for the item.
bool load_item_affect(MYSQL_ROW row, player_item_snapshot &item,
		      player_load_item_identity &identity, int &legacy_count,
		      player_load_result *result)
{
	int64_t location = 0;
	int64_t modifier = 0;
	if (!parse_signed(row[3], 0, UINT8_MAX, &location) ||
	    !parse_signed(row[4], INT8_MIN, INT8_MAX, &modifier))
		return true;
	const std::array<int16_t, 2> affect = { static_cast<int16_t>(location),
						static_cast<int16_t>(modifier) };
	int64_t slot = 0;
	if (row[7])
	{
		if (!parse_signed(row[7], 0, item.affects.size() - 1, &slot))
			return false;
		legacy_count = -1;
	}
	else
	{
		if (legacy_count < 0)
			return true;
		const auto end = item.affects.begin() + legacy_count;
		if (std::find(item.affects.begin(), end, affect) != end)
			return true;
		if (static_cast<size_t>(legacy_count) == item.affects.size())
		{
			result->outcome = player_load_outcome::limit_exceeded;
			return false;
		}
		slot = legacy_count++;
	}
	item.affects[slot] = affect;
	identity.override_mask |= PLAYER_LOAD_ITEM_OVERRIDE_AFFECTS;
	return true;
}

bool load_items(MYSQL *connection, player_load_result *result)
{
	const std::string pid = std::to_string(result->pid);
	std::unordered_map<uint64_t, size_t> item_by_database_id;
	std::unordered_map<uint64_t, size_t> item_by_uid;
	// Rows with no ownership row, placed from the payload once every row is read.
	std::vector<uint64_t> unrecorded;
	std::vector<player_load_source_item> source;
	std::unordered_map<uint64_t, size_t> source_by_uid;
	std::unordered_map<uint64_t, size_t> source_by_id;
	std::unordered_set<uint64_t> retained;
	try
	{
		item_by_database_id.reserve(PLAYER_LOAD_ITEM_MAX);
		item_by_uid.reserve(PLAYER_LOAD_ITEM_MAX);
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}

	const std::string item_sql =
		"SELECT pi.id,pi.vnum,pi.equip_slot,pi.container_id,pi.quantity,pi.weight,"
		"pi.cost,pi.timer,pi.extra_flags,pi.wear_flags,pi.item_type,pi.value0,"
		"pi.value1,pi.value2,pi.value3,pi.value4,pi.value5,pi.value6,pi.value7,"
		"pi.name,pi.short_descr,pi.description,pi.action_descr,pi.bitvector1,"
		"pi.bitvector2,pi.bitvector3,pi.bitvector4,pi.bitvector5,pi.item_material,"
		"pi.obj_uid,pi.item_condition,own.item_uid,own.root_item_uid,"
		"own.parent_item_uid,own.owner_type,own.owner_id,own.owner_context_id,"
		"own.item_revision,own.vnum,own.state,owner_revision.revision,"
		"((own.vnum=3 OR (pi.item_type=20 AND own.vnum=pi.vnum)) AND own.state=2 AND "
		"own.owner_type=8 AND own.owner_id=0 AND own.owner_context_id=0),"
		"pi.extra2_flags,pi.anti_flags,pi.anti2_flags,pi.craftsmanship FROM player_items pi "
		"LEFT JOIN item_current_owner own ON own.item_uid=pi.obj_uid LEFT JOIN "
		"item_owner_revision owner_revision ON owner_revision.owner_type=own.owner_type "
		"AND owner_revision.owner_id=own.owner_id AND "
		"owner_revision.owner_context_id=own.owner_context_id WHERE pi.pid=" +
		pid + " ORDER BY pi.id";
	uint64_t previous_bytes = result->metrics.byte_count;
	if (!load_rows(
		    connection, item_sql, result,
		    [&](MYSQL_ROW row)
		    {
			    player_load_source_item raw;
			    if (!parse_unsigned(row[0], UINT32_MAX, &raw.row_id) || !raw.row_id ||
				(row[3] && !parse_unsigned(row[3], UINT32_MAX, &raw.parent_row_id)))
				    return false;
			    parse_unsigned(row[29], UINT64_MAX, &raw.item_uid);
			    int64_t raw_vnum = 0;
			    uint64_t raw_flags = 0;
			    parse_signed(row[1], INT32_MIN, INT32_MAX, &raw_vnum);
			    raw.vnum = static_cast<int32_t>(raw_vnum);
			    raw.quantity_present =
				    parse_unsigned(row[4], UINT32_MAX, &raw.quantity);
			    raw.extra_flags_present =
				    parse_unsigned(row[8], UINT32_MAX, &raw_flags);
			    raw.extra_flags = static_cast<uint32_t>(raw_flags);
			    raw.custody_found = row[31] != nullptr;
			    if (raw.custody_found)
			    {
				    auto &custody = raw.custody;
				    uint64_t owner_type = 0, state = 0;
				    int64_t vnum = 0;
				    parse_unsigned(row[31], UINT64_MAX, &custody.item_uid);
				    parse_unsigned(row[32], UINT64_MAX, &custody.root_item_uid);
				    parse_unsigned(row[33], UINT64_MAX, &custody.parent_item_uid);
				    parse_unsigned(row[34], UINT8_MAX, &owner_type);
				    parse_unsigned(row[35], UINT64_MAX, &custody.owner.id);
				    parse_unsigned(row[36], UINT64_MAX, &custody.owner.context_id);
				    parse_unsigned(row[37], UINT64_MAX, &custody.item_revision);
				    parse_signed(row[38], INT32_MIN, INT32_MAX, &vnum);
				    parse_unsigned(row[39], UINT8_MAX, &state);
				    raw.custody_owner_revision_found = parse_unsigned(
					    row[40], UINT64_MAX, &custody.owner_revision);
				    custody.owner.type = static_cast<item_owner_type>(owner_type);
				    custody.state = static_cast<item_custody_state>(state);
				    custody.vnum = static_cast<int32_t>(vnum);
			    }
			    raw.bytes = result->metrics.byte_count - previous_bytes;
			    previous_bytes = result->metrics.byte_count;
			    bool duplicate_uid = false;
			    try
			    {
				    source.push_back(raw);
				    source_by_id.emplace(raw.row_id, source.size() - 1);
				    if (raw.item_uid)
				    {
					    const auto [prior, inserted] = source_by_uid.emplace(
						    raw.item_uid, source.size() - 1);
					    duplicate_uid = !inserted;
					    if (duplicate_uid)
					    {
						    source[prior->second].retain = true;
						    source.back().retain = true;
					    }
				    }
			    }
			    catch (const std::bad_alloc &)
			    {
				    result->error_code = ENOMEM;
				    result->outcome = player_load_outcome::retryable_failure;
				    return false;
			    }
			    // A pile an older server's coin transaction spent stays spent. Any
			    // other pile is an ordinary item: the save wrote its amount.
			    if (row[41] && !strcmp(row[41], "1"))
				    return true;
			    if (result->snapshot.items.size() >= PLAYER_LOAD_ITEM_MAX)
			    {
				    result->outcome = player_load_outcome::limit_exceeded;
				    return false;
			    }
			    player_item_snapshot item = {};
			    player_load_item_identity identity = {};
			    const item_row_outcome parsed =
				    parse_item_payload(row, result, &item, &identity);
			    if (parsed == item_row_outcome::invalid &&
				result->outcome == player_load_outcome::limit_exceeded)
				    return false;
			    // Foreign rows are omitted. Unreadable or duplicate rows seed
			    // retention of their complete source root before materialization.
			    const bool duplicate =
				    duplicate_uid ||
				    (parsed == item_row_outcome::accepted &&
				     (item_by_database_id.count(identity.database_id) ||
				      item_by_uid.count(identity.item_uid)));
			    if (parsed != item_row_outcome::accepted || duplicate)
			    {
				    if (parsed != item_row_outcome::foreign)
					    source.back().retain = true;
				    if (parsed == item_row_outcome::foreign)
					    dupe_log_item("load_skipped", item.object_uid,
							  item.vnum,
							  { item_owner_type::player,
							    static_cast<uint64_t>(result->pid), 0 },
							  identity.owner);
				    ++result->stale_item_rows;
				    return true;
			    }
			    try
			    {
				    const size_t index = result->snapshot.items.size();
				    item_by_database_id.emplace(identity.database_id, index);
				    item_by_uid.emplace(identity.item_uid, index);
				    if (!row[31])
					    unrecorded.push_back(identity.database_id);
				    result->snapshot.items.push_back(std::move(item));
				    result->item_identities.push_back(identity);
			    }
			    catch (const std::bad_alloc &)
			    {
				    result->outcome = player_load_outcome::retryable_failure;
				    return false;
			    }
			    return true;
		    }))
		return false;

	const unsigned int retained_error =
		player_load_retain_item_roots(source, &result->snapshot.retained_items);
	if (retained_error)
	{
		result->error_code = retained_error;
		result->outcome = retained_error == ENOMEM ?
					  player_load_outcome::retryable_failure :
				  retained_error == E2BIG ? player_load_outcome::limit_exceeded :
							    player_load_outcome::component_failure;
		return false;
	}
	try
	{
		for (const auto &entry : result->snapshot.retained_items.rows)
			retained.insert(entry.source_row_id);
		std::vector<player_item_snapshot> kept_items;
		std::vector<player_load_item_identity> kept_identities;
		for (size_t index = 0; index < result->snapshot.items.size(); ++index)
			if (!retained.count(result->item_identities[index].database_id))
			{
				kept_items.push_back(std::move(result->snapshot.items[index]));
				kept_identities.push_back(result->item_identities[index]);
			}
		result->snapshot.items = std::move(kept_items);
		result->item_identities = std::move(kept_identities);
		item_by_database_id.clear();
		item_by_uid.clear();
		for (size_t index = 0; index < result->item_identities.size(); ++index)
		{
			item_by_database_id.emplace(result->item_identities[index].database_id,
						    index);
			item_by_uid.emplace(result->item_identities[index].item_uid, index);
		}
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}
	// An item nobody has recorded sits where its payload row puts it.
	for (uint64_t id : unrecorded)
	{
		const auto kept = item_by_database_id.find(id);
		if (kept == item_by_database_id.end())
			continue;
		player_load_item_identity &identity = result->item_identities[kept->second];
		const auto parent = item_by_database_id.find(identity.serialized_parent_id);
		identity.parent_item_uid = parent == item_by_database_id.end() ?
						   0 :
						   result->item_identities[parent->second].item_uid;
	}
	// Otherwise the ownership row's placement stands. A stale player_items.container_id
	// is repaired in the materialized graph instead of locking out the whole character;
	// the next save rewrites the payload with this placement.
	if (!player_load_reconcile_item_topology(&result->snapshot.items, &result->item_identities,
						 &result->promoted_item_rows,
						 &result->repaired_item_rows))
		return false;

	const std::string ownership_summary_sql =
		"SELECT COALESCE(owner_revision.revision,0),COUNT(own.item_uid),"
		"COALESCE(SUM(CASE WHEN own.item_uid IS NOT NULL AND payload.obj_uid IS NULL "
		"THEN 1 ELSE 0 END),0),owner_revision.owner_id IS NOT NULL,"
		"COALESCE(SUM(own.item_uid IS NOT NULL AND payload.obj_uid IS NOT NULL),0) FROM "
		"(SELECT 1) singleton LEFT JOIN "
		"item_owner_revision owner_revision ON owner_revision.owner_type=" +
		std::to_string(static_cast<unsigned int>(item_owner_type::player)) +
		" AND owner_revision.owner_id=" + pid +
		" AND owner_revision.owner_context_id=0 LEFT JOIN item_current_owner own ON "
		"own.owner_type=" +
		std::to_string(static_cast<unsigned int>(item_owner_type::player)) +
		" AND own.owner_id=" + pid + " AND own.owner_context_id=0 AND own.state=" +
		std::to_string(static_cast<unsigned int>(item_custody_state::active)) +
		" LEFT JOIN (SELECT pi.obj_uid FROM player_items pi WHERE pi.pid=" + pid +
		" UNION SELECT ppi.obj_uid FROM player_pet_items ppi JOIN player_pets pp ON "
		"pp.id=ppi.pet_id WHERE pp.owner_pid=" +
		pid + ") payload ON payload.obj_uid=own.item_uid" +
		" GROUP BY owner_revision.revision,owner_revision.owner_id";
	// An ownership row whose payload row is gone is an item the character no longer
	// holds; its next holder claims it. It is only counted.
	if (!load_rows(connection, ownership_summary_sql, result,
		       [&](MYSQL_ROW row)
		       {
			       uint64_t missing_count = 0;
			       parse_unsigned(row[0], UINT64_MAX, &result->item_owner_revision);
			       if (parse_unsigned(row[2], PLAYER_LOAD_ITEM_MAX, &missing_count))
				       result->missing_payload_rows = missing_count;
			       return true;
		       }))
		return false;
	for (player_load_item_identity &identity : result->item_identities)
		identity.owner_revision = result->item_owner_revision;
	result->authoritative_item_count = result->item_identities.size();

	std::vector<int> legacy_affect_counts;
	try
	{
		legacy_affect_counts.resize(result->snapshot.items.size());
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}
	const std::string metadata_sql =
		"SELECT 0 AS row_kind,ia.id AS metadata_id,ia.item_id,ia.location,"
		"ia.modifier,NULL AS keyword,NULL AS description,ia.affect_slot,ia.affect_slot IS NULL AS legacy_slot FROM player_item_affects ia "
		"JOIN player_items pi ON pi.id=ia.item_id WHERE pi.pid=" +
		pid +
		" UNION ALL SELECT 1,ed.id,ed.item_id,0,0,ed.keyword,ed.description,NULL,0 FROM "
		"player_item_extra_descr ed JOIN player_items pi ON pi.id=ed.item_id WHERE "
		"pi.pid=" +
		pid + " ORDER BY 1,9,2,3";
	previous_bytes = result->metrics.byte_count;
	const unsigned long *metadata_lengths = nullptr;
	if (!load_rows(
		    connection, metadata_sql, result,
		    [&](MYSQL_ROW row)
		    {
			    const size_t source_bytes = result->metrics.byte_count - previous_bytes;
			    previous_bytes = result->metrics.byte_count;
			    uint64_t row_kind = 0;
			    uint64_t database_id = 0;
			    if (!parse_unsigned(row[0], 1, &row_kind) ||
				!parse_unsigned(row[2], UINT64_MAX, &database_id))
				    return false;
			    const auto raw = source_by_id.find(database_id);
			    if (raw == source_by_id.end())
				    return false;
			    source[raw->second].bytes += source_bytes;
			    // Metadata of a row that was not loaded goes with it.
			    const auto found = item_by_database_id.find(database_id);
			    if (found == item_by_database_id.end())
			    {
				    if (retained.count(database_id))
					    result->snapshot.retained_items.bytes += source_bytes;
				    return true;
			    }
			    const size_t index = found->second;
			    player_item_snapshot &item = result->snapshot.items[index];
			    player_load_item_identity &identity = result->item_identities[index];
			    if (row_kind == 0)
			    {
				    return load_item_affect(row, item, identity,
							    legacy_affect_counts[index], result);
			    }
			    // Exact duplicates are semantically identical, and legacy raw
			    // spellbook rows are normalized without reading their truncated bitmap.
			    // A description that cannot be read is dropped, not the character.
			    if (!loaded_named_origin_is_readable(row, metadata_lengths, result))
				    return false;
			    return append_loaded_extra_description(item.extra_descriptions, row[5],
								   row[6], result) ||
				   result->outcome != player_load_outcome::limit_exceeded;
		    },
		    &metadata_lengths))
		return false;
	result->item_sources = std::move(source);
	return result->snapshot.items.size() == result->item_identities.size();
}

bool load_pets(MYSQL *connection, player_load_result *result)
{
	const std::string pid = std::to_string(result->pid);
	std::unordered_map<uint64_t, size_t> pet_indices;
	std::unordered_set<int32_t> pet_orders;
	try
	{
		pet_indices.reserve(PLAYER_LOAD_PET_MAX);
		pet_orders.reserve(PLAYER_LOAD_PET_MAX);
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}
	const std::string pet_sql =
		"SELECT pp.id,pp.mob_vnum,pp.pet_order,pp.hit,pp.max_hit,pp.mana,"
		"pp.max_mana,pp.vitality,pp.max_vitality,pp.charm_duration,pp.room_vnum,"
		"pp.restore_state,pp.hold_reason,COALESCE(pp.pet_uid,0),"
		"COALESCE(rev.revision,0) FROM player_pets pp LEFT JOIN item_owner_revision rev "
		"ON rev.owner_type=" +
		std::to_string(static_cast<unsigned>(item_owner_type::pet)) +
		" AND rev.owner_id=pp.pet_uid AND rev.owner_context_id=" + pid +
		" WHERE pp.owner_pid=" + pid + " ORDER BY pp.pet_order,pp.id";
	if (!load_rows(connection, pet_sql, result,
		       [&](MYSQL_ROW row)
		       {
			       if (result->snapshot.pets.size() >= PLAYER_LOAD_PET_MAX)
			       {
				       result->outcome = player_load_outcome::limit_exceeded;
				       return false;
			       }
			       // A pet row that cannot be read is left behind with its items.
			       uint64_t database_id = 0;
			       int64_t values[10] = {};
			       if (!parse_unsigned(row[0], UINT64_MAX, &database_id) ||
				   !database_id)
				       return true;
			       for (size_t index = 0; index < std::size(values); ++index)
				       if (!parse_signed(row[index + 1], INT32_MIN, INT32_MAX,
							 &values[index]))
					       return true;
			       if (values[0] <= 0 || values[1] < 0 ||
				   values[1] >= static_cast<int64_t>(PLAYER_LOAD_PET_MAX) ||
				   pet_indices.count(database_id) ||
				   pet_orders.count(static_cast<int32_t>(values[1])))
				       return true;
			       try
			       {
				       const size_t index = result->snapshot.pets.size();
				       pet_indices.emplace(database_id, index);
				       pet_orders.insert(static_cast<int32_t>(values[1]));
				       player_pet_snapshot pet = {};
				       pet.mob_vnum = static_cast<int32_t>(values[0]);
				       pet.order = static_cast<int32_t>(values[1]);
				       pet.hit = static_cast<int32_t>(values[2]);
				       pet.max_hit = static_cast<int32_t>(values[3]);
				       pet.mana = static_cast<int32_t>(values[4]);
				       pet.max_mana = static_cast<int32_t>(values[5]);
				       pet.vitality = static_cast<int32_t>(values[6]);
				       pet.max_vitality = static_cast<int32_t>(values[7]);
				       pet.charm_duration = static_cast<int32_t>(values[8]);
				       pet.room_vnum = static_cast<int32_t>(values[9]);
				       if (row[11])
				       {
					       const size_t length = strnlen(
						       row[11], PET_RESTORE_STATE_MAX_BYTES + 1);
					       if (length <= PET_RESTORE_STATE_MAX_BYTES)
						       pet.restore_state.assign(row[11], length);
				       }
				       uint64_t reason = 0;
				       parse_unsigned(row[12], UINT32_MAX, &reason);
				       pet.hold_reason = static_cast<pet_hold_reason>(reason);
				       uint64_t pet_uid = 0;
				       uint64_t owner_revision = 0;
				       parse_unsigned(row[13], UINT64_MAX, &pet_uid);
				       parse_unsigned(row[14], UINT64_MAX, &owner_revision);
				       pet.pet_uid = pet_uid;
				       result->snapshot.pets.push_back(std::move(pet));
				       result->pet_identities.push_back(
					       { database_id, pet_uid, owner_revision, {} });
			       }
			       catch (const std::bad_alloc &)
			       {
				       result->outcome = player_load_outcome::retryable_failure;
				       return false;
			       }
			       return true;
		       }))
		return false;

	std::vector<std::unordered_map<uint64_t, size_t>> database_indices;
	std::vector<std::unordered_map<uint64_t, size_t>> uid_indices;
	std::unordered_map<uint64_t, std::pair<size_t, size_t>> metadata_indices;
	std::unordered_set<uint64_t> aggregate_uids;
	std::vector<std::pair<size_t, size_t>> unrecorded;
	try
	{
		database_indices.resize(result->snapshot.pets.size());
		uid_indices.resize(result->snapshot.pets.size());
		metadata_indices.reserve(PLAYER_LOAD_ITEM_MAX);
		aggregate_uids.reserve(PLAYER_LOAD_ITEM_MAX);
		for (const player_load_item_identity &identity : result->item_identities)
			aggregate_uids.insert(identity.item_uid);
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}
	const std::string item_sql =
		"SELECT ppi.id,ppi.vnum,ppi.equip_slot,ppi.container_id,1,ppi.weight,ppi.cost,"
		"ppi.timer,ppi.extra_flags,ppi.wear_flags,ppi.item_type,ppi.value0,ppi.value1,"
		"ppi.value2,ppi.value3,ppi.value4,ppi.value5,ppi.value6,ppi.value7,ppi.name,"
		"ppi.short_descr,ppi.description,ppi.action_descr,ppi.bitvector1,ppi.bitvector2,"
		"ppi.bitvector3,ppi.bitvector4,ppi.bitvector5,ppi.item_material,ppi.obj_uid,"
		"ppi.item_condition,own.item_uid,own.root_item_uid,own.parent_item_uid,"
		"own.owner_type,own.owner_id,own.owner_context_id,own.item_revision,own.vnum,"
		"own.state,owner_revision.revision,ppi.pet_id,"
		"ppi.extra2_flags,ppi.anti_flags,ppi.anti2_flags,ppi.craftsmanship FROM player_pet_items ppi JOIN "
		"player_pets pp ON pp.id=ppi.pet_id LEFT JOIN item_current_owner own ON "
		"own.item_uid=ppi.obj_uid LEFT JOIN item_owner_revision owner_revision ON "
		"owner_revision.owner_type=own.owner_type AND owner_revision.owner_id=own.owner_id "
		"AND owner_revision.owner_context_id=own.owner_context_id WHERE pp.owner_pid=" +
		pid + " ORDER BY ppi.pet_id,ppi.id";
	size_t total_items = result->snapshot.items.size();
	if (!load_rows(
		    connection, item_sql, result,
		    [&](MYSQL_ROW row)
		    {
			    if (total_items >= PLAYER_LOAD_ITEM_MAX)
			    {
				    result->outcome = player_load_outcome::limit_exceeded;
				    return false;
			    }
			    uint64_t pet_database_id = 0;
			    parse_unsigned(row[41], UINT64_MAX, &pet_database_id);
			    const auto pet_found = pet_indices.find(pet_database_id);
			    if (pet_found == pet_indices.end())
				    return true;
			    const size_t pet_index = pet_found->second;
			    const uint64_t pet_uid = result->pet_identities[pet_index].pet_uid;
			    player_item_snapshot item = {};
			    player_load_item_identity identity = {};
			    const item_row_outcome parsed =
				    parse_item_payload(row, result, &item, &identity, pet_uid);
			    if (parsed == item_row_outcome::invalid &&
				result->outcome == player_load_outcome::limit_exceeded)
				    return false;
			    // Pet inventories get the same filter as the character's own.
			    const bool duplicate =
				    parsed == item_row_outcome::accepted &&
				    (database_indices[pet_index].count(identity.database_id) ||
				     aggregate_uids.count(identity.item_uid));
			    if (parsed != item_row_outcome::accepted || duplicate)
			    {
				    if (parsed == item_row_outcome::foreign)
					    dupe_log_item(
						    "load_skipped", item.object_uid, item.vnum,
						    pet_uid ?
							    item_owner_identity{
								    item_owner_type::pet, pet_uid,
								    static_cast<uint64_t>(
									    result->pid) } :
							    item_owner_identity{
								    item_owner_type::player,
								    static_cast<uint64_t>(
									    result->pid),
								    0 },
						    identity.owner);
				    ++result->stale_item_rows;
				    return true;
			    }
			    try
			    {
				    const size_t item_index =
					    result->snapshot.pets[pet_index].items.size();
				    database_indices[pet_index].emplace(identity.database_id,
									item_index);
				    uid_indices[pet_index].emplace(identity.item_uid, item_index);
				    aggregate_uids.insert(identity.item_uid);
				    metadata_indices.emplace(identity.database_id,
							     std::make_pair(pet_index, item_index));
				    if (!row[31])
					    unrecorded.emplace_back(pet_index, item_index);
				    result->snapshot.pets[pet_index].items.push_back(
					    std::move(item));
				    result->pet_identities[pet_index].item_identities.push_back(
					    identity);
			    }
			    catch (const std::bad_alloc &)
			    {
				    result->outcome = player_load_outcome::retryable_failure;
				    return false;
			    }
			    ++total_items;
			    return true;
		    }))
		return false;

	// A pet item nobody has recorded sits where its payload row puts it, and every
	// pet item carries its owner's revision.
	for (const auto &[pet_index, item_index] : unrecorded)
	{
		player_load_item_identity &identity =
			result->pet_identities[pet_index].item_identities[item_index];
		const auto parent = database_indices[pet_index].find(identity.serialized_parent_id);
		identity.parent_item_uid = parent == database_indices[pet_index].end() ?
						   0 :
						   result->pet_identities[pet_index]
							   .item_identities[parent->second]
							   .item_uid;
	}
	size_t pet_owned_count = 0;
	for (player_load_pet_identity &pet : result->pet_identities)
		for (player_load_item_identity &identity : pet.item_identities)
		{
			const bool pet_owned = identity.owner.type == item_owner_type::pet;
			identity.owner_revision = pet_owned ? pet.owner_revision :
							      result->item_owner_revision;
			// A legacy pet without a UID carries items its owner holds.
			if (pet_owned)
				++pet_owned_count;
			else
				++result->authoritative_item_count;
		}

	for (size_t pet_index = 0; pet_index < result->snapshot.pets.size(); ++pet_index)
	{
		std::vector<player_load_item_identity> &identities =
			result->pet_identities[pet_index].item_identities;
		std::vector<player_item_snapshot> &items = result->snapshot.pets[pet_index].items;
		if (!player_load_reconcile_item_topology(&items, &identities,
							 &result->promoted_item_rows,
							 &result->repaired_item_rows))
			return false;
	}

	std::vector<std::vector<int>> legacy_affect_counts;
	try
	{
		legacy_affect_counts.resize(result->snapshot.pets.size());
		for (size_t pet_index = 0; pet_index < result->snapshot.pets.size(); ++pet_index)
			legacy_affect_counts[pet_index].resize(
				result->snapshot.pets[pet_index].items.size());
	}
	catch (const std::bad_alloc &)
	{
		result->outcome = player_load_outcome::retryable_failure;
		return false;
	}
	const std::string metadata_sql =
		"SELECT 0,ia.id,ia.item_id,ia.location,ia.modifier,NULL,NULL,ia.affect_slot,ia.affect_slot IS NULL FROM "
		"player_pet_item_affects ia JOIN player_pet_items ppi ON ppi.id=ia.item_id JOIN "
		"player_pets pp ON pp.id=ppi.pet_id WHERE pp.owner_pid=" +
		pid +
		" UNION ALL SELECT 1,ed.id,ed.item_id,0,0,ed.keyword,ed.description,NULL,0 FROM "
		"player_pet_item_extra_descr ed JOIN player_pet_items ppi ON ppi.id=ed.item_id "
		"JOIN player_pets pp ON pp.id=ppi.pet_id WHERE pp.owner_pid=" +
		pid + " ORDER BY 1,9,2,3";
	const unsigned long *metadata_lengths = nullptr;
	if (!load_rows(
		    connection, metadata_sql, result,
		    [&](MYSQL_ROW row)
		    {
			    uint64_t row_kind = 0;
			    uint64_t database_id = 0;
			    if (!parse_unsigned(row[0], 1, &row_kind) ||
				!parse_unsigned(row[2], UINT64_MAX, &database_id))
				    return false;
			    const auto found = metadata_indices.find(database_id);
			    if (found == metadata_indices.end())
				    return true;
			    const size_t pet_index = found->second.first;
			    const size_t item_index = found->second.second;
			    player_item_snapshot &item =
				    result->snapshot.pets[pet_index].items[item_index];
			    player_load_item_identity &identity =
				    result->pet_identities[pet_index].item_identities[item_index];
			    if (row_kind == 0)
			    {
				    return load_item_affect(
					    row, item, identity,
					    legacy_affect_counts[pet_index][item_index], result);
			    }
			    if (!loaded_named_origin_is_readable(row, metadata_lengths, result))
				    return false;
			    return append_loaded_extra_description(item.extra_descriptions, row[5],
								   row[6], result) ||
				   result->outcome != player_load_outcome::limit_exceeded;
		    },
		    &metadata_lengths))
		return false;
	result->authoritative_pet_item_count = pet_owned_count;
	return result->snapshot.pets.size() == result->pet_identities.size();
}

bool load_gameplay_reads(MYSQL *connection, player_load_result *result)
{
	const std::string pid = std::to_string(result->pid);
	const std::string recent_sql =
		"SELECT UNIX_TIMESTAMP(pe.stamp) FROM pkill_info pi JOIN pkill_event pe ON "
		"pe.id=pi.event_id WHERE pi.pid=" +
		pid + " AND pi.pk_type='VICTIM' ORDER BY pe.stamp DESC, pi.id DESC LIMIT 20";
	if (!load_rows(connection, recent_sql, result,
		       [&](MYSQL_ROW row)
		       {
			       int64_t occurred_at = 0;
			       if (result->recent_pvp_deaths.size() >= PLAYER_LOAD_RECENT_PVP_MAX)
			       {
				       result->outcome = player_load_outcome::limit_exceeded;
				       return false;
			       }
			       if (!parse_signed(row[0], 1, INT64_MAX, &occurred_at) ||
				   (!result->recent_pvp_deaths.empty() &&
				    result->recent_pvp_deaths.back() < occurred_at))
				       return false;
			       try
			       {
				       result->recent_pvp_deaths.push_back(occurred_at);
			       }
			       catch (const std::bad_alloc &)
			       {
				       result->outcome = player_load_outcome::retryable_failure;
				       return false;
			       }
			       return true;
		       }))
		return false;
	result->read_components |= PLAYER_LOAD_READ_RECENT_PVP;

	const std::string completion_sql =
		"SELECT zone_number FROM (SELECT type_id AS zone_number FROM epic_gain WHERE "
		"pid=" +
		pid +
		" AND type=0 UNION SELECT reason_id AS zone_number FROM epic_ledger WHERE pid=" +
		pid + " AND reason_type IN (" +
		std::to_string(static_cast<unsigned>(epic_reason_type::zone_award)) + "," +
		std::to_string(static_cast<unsigned>(epic_reason_type::divine_zone_award)) +
		")) completed ORDER BY zone_number";
	if (!load_rows(connection, completion_sql, result,
		       [&](MYSQL_ROW row)
		       {
			       int64_t zone_number = 0;
			       if (result->completed_epic_zones.size() >=
				   PLAYER_LOAD_COMPLETED_ZONE_MAX)
			       {
				       result->outcome = player_load_outcome::limit_exceeded;
				       return false;
			       }
			       if (!parse_signed(row[0], 1, INT32_MAX, &zone_number) ||
				   (!result->completed_epic_zones.empty() &&
				    result->completed_epic_zones.back() >= zone_number))
				       return false;
			       try
			       {
				       result->completed_epic_zones.push_back(
					       static_cast<int32_t>(zone_number));
			       }
			       catch (const std::bad_alloc &)
			       {
				       result->outcome = player_load_outcome::retryable_failure;
				       return false;
			       }
			       return true;
		       }))
		return false;
	result->read_components |= PLAYER_LOAD_READ_EPIC_COMPLETIONS;
	return true;
}

bool load_divine_epics(MYSQL *connection, player_load_result *result)
{
	uint64_t after = 0;
	if (!player_snapshot_divine_delivery_sequence(result->snapshot, &after))
		return false;
	const std::string pid = std::to_string(result->pid), watermark = std::to_string(after);
	// One bounded query retains the existing login query budget. Both producers
	// are read from the same consistent snapshot and ordered by issued revision.
	const std::string sql =
		"SELECT HEX(p.operation_id),i.result_payload,OCTET_LENGTH(i.result_payload),p.epic_revision,"
		"p.epic_delta,p.flags,i.status,i.result_code,0,0,0 "
		"FROM combat_outcome_participant p JOIN critical_operation_inbox i ON i.operation_id=p.operation_id "
		"WHERE p.pid=" +
		pid + " AND p.epic_revision>" + watermark + " AND (p.flags & " +
		std::to_string(COMBAT_PARTICIPANT_DIVINE_EPIC) +
		")<>0 "
		"UNION ALL SELECT HEX(e.operation_id),i.result_payload,OCTET_LENGTH(i.result_payload),e.epic_revision,"
		"e.delta,0,i.status,i.result_code,1,0,0 FROM epic_ledger e JOIN critical_operation_inbox i "
		"ON i.operation_id=e.operation_id WHERE e.pid=" +
		pid + " AND e.reason_type=" +
		std::to_string(static_cast<uint16_t>(epic_reason_type::divine_zone_award)) +
		" AND e.epic_revision>" + watermark +
		// Bartender receipts: the ledger row is an ordinary quest award, so the
		// receipt (joined to its committed ledger row) marks the delivery.
		" UNION ALL SELECT HEX(r.operation_id),'',0,r.epic_revision,r.amount,0,1,0,2,"
		"r.previous_revision,r.occurred_at FROM bartender_epic_receipt r JOIN epic_ledger e "
		"ON e.operation_id=r.operation_id AND e.pid=r.pid AND e.epic_revision=r.epic_revision "
		"AND e.delta=r.amount WHERE r.pid=" +
		pid + " AND r.amount>0 AND r.epic_revision>" + watermark + " ORDER BY 4 LIMIT " +
		std::to_string(DIVINE_EPIC_RECOVERY_MAX + 1);
	return load_rows(
		connection, sql, result,
		[&](MYSQL_ROW row)
		{
			if (result->divine_epic_deliveries.size() == DIVINE_EPIC_RECOVERY_MAX)
			{
				result->outcome = player_load_outcome::limit_exceeded;
				return false;
			}
			critical_operation_id operation;
			uint64_t size = 0, sequence = 0, flags = 0, status = 0, code = 0, zone = 0,
				 previous = 0;
			int64_t amount = 0, occurred_at = 0;
			if (!row[0] || !row[1] ||
			    !critical_operation_id_from_hex(row[0], &operation) ||
			    !parse_unsigned(row[2], COMBAT_OUTCOME_RESULT_BYTES, &size) ||
			    !parse_unsigned(row[3], UINT64_MAX, &sequence) ||
			    !parse_signed(row[4], 1, INT32_MAX, &amount) ||
			    !parse_unsigned(row[5], UINT8_MAX, &flags) ||
			    !parse_unsigned(row[6], 1, &status) || status != 1 ||
			    !parse_unsigned(row[7], 0, &code) ||
			    !parse_unsigned(row[8], 2, &zone) ||
			    !parse_unsigned(row[9], UINT64_MAX, &previous) ||
			    !parse_signed(row[10], 0, INT64_MAX, &occurred_at))
				return false;
			divine_epic_delivery delivery;
			if (zone == 2)
			{
				if (!divine_epic_delivery_from_bartender(
					    operation, static_cast<uint32_t>(result->pid), amount,
					    sequence, previous, occurred_at, &delivery))
					return false;
			}
			else if (zone)
			{
				zone_touch_result touch;
				if (!zone_touch_command_decode_result(
					    reinterpret_cast<const uint8_t *>(row[1]), size,
					    &touch))
					return false;
				// The ledger row must be the child of the parent embedded in
				// this durable receipt, not merely a matching PID/amount.
				critical_operation_id expected_child;
				if (!critical_operation_id_derive(
					    touch.parent_operation, 0x5a544132,
					    static_cast<uint32_t>(result->pid), &expected_child) ||
				    !critical_operation_id_equal(operation, expected_child))
					return false;
				for (size_t i = 0; i < touch.group_size; ++i)
					if (touch.participant_pids[i] ==
					    static_cast<uint32_t>(result->pid))
					{
						if (!divine_epic_delivery_from_zone(
							    touch.parent_operation, touch, i,
							    &delivery))
							return false;
						break;
					}
			}
			else
			{
				combat_outcome_result outcome;
				if (!combat_outcome_command_decode_result(
					    reinterpret_cast<const uint8_t *>(row[1]), size,
					    &outcome))
					return false;
				for (size_t i = 0; i < outcome.participant_count; ++i)
					if (outcome.participants[i].pid ==
					    static_cast<uint32_t>(result->pid))
					{
						if (!divine_epic_delivery_from_combat(
							    operation, outcome, i, &delivery) ||
						    outcome.participants[i].epic_delivery_flags !=
							    (flags &
							     (COMBAT_PARTICIPANT_DIVINE_EPIC |
							      COMBAT_PARTICIPANT_SPILL_BLOOD)))
							return false;
						break;
					}
			}
			if (!delivery.pid || delivery.sequence != sequence ||
			    delivery.amount != amount)
				return false;
			result->divine_epic_deliveries.push_back(delivery);
			return true;
		});
}

} // namespace

bool player_load_request_valid(const player_load_request &request, uint64_t now_usec)
{
	// A session's load names the account that must own the character; an offline load
	// (player_load_offline()) names none.
	const bool pid_identity = request.pid > 0 &&
				  request.account_name.size() <= PLAYER_LOAD_ACCOUNT_MAX;
	const bool name_identity = request.pid == 0 && !request.player_name.empty() &&
				   request.player_name.size() <= PLAYER_LOAD_NAME_MAX;
	return request.schema_version == PLAYER_LOAD_SCHEMA_VERSION && request.request_id > 0 &&
	       (pid_identity || name_identity) && request.deadline_usec > now_usec &&
	       request.deadline_usec - now_usec <= PLAYER_LOAD_TIMEOUT_USEC &&
	       (!request.include_pets || request.include_items);
}

player_load_result player_load_repository_execute(MYSQL *connection,
						  const player_load_request &request)
{
	player_load_result result = {};
	result.request_id = request.request_id;
	result.pid = request.pid;
	const uint64_t started = persistence_observability_now_usec();
	if (!connection || !player_load_request_valid(request, started))
	{
		result.outcome = request.deadline_usec <= started ?
					 player_load_outcome::timed_out :
					 player_load_outcome::component_failure;
		return result;
	}
	if (!execute(connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ", &result) ||
	    !execute(connection, "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY", &result))
	{
		result.error_code = mysql_errno(connection);
		result.outcome = failure_outcome(result.error_code);
		return result;
	}
	result.snapshot.schema_version = PLAYER_SNAPSHOT_SCHEMA_VERSION;
	result.snapshot.components = request.include_pets  ? PLAYER_LOAD_SESSION03_COMPONENTS :
				     request.include_items ? PLAYER_LOAD_SESSION02_COMPONENTS :
							     PLAYER_LOAD_SESSION01_COMPONENTS;
	if (!load_status(connection, request, &result))
	{
		result.failed_component = "status";
		if (result.outcome == player_load_outcome::component_failure &&
		    mysql_errno(connection))
		{
			result.error_code = mysql_errno(connection);
			result.outcome = failure_outcome(result.error_code);
		}
		execute(connection, "ROLLBACK", &result);
		result.metrics.transaction_usec = persistence_observability_now_usec() - started;
		return result;
	}

	// A step fails only on a database error or a limit. The load then fails as a whole
	// and the login tries again: a character admitted without part of its state would
	// write that loss back with its next save.
	auto fail = [&](const char *component)
	{
		result.failed_component = component;
		if (result.outcome == player_load_outcome::component_failure)
		{
			result.error_code = mysql_errno(connection);
			result.outcome = result.error_code ? failure_outcome(result.error_code) :
							     player_load_outcome::component_failure;
		}
		execute(connection, "ROLLBACK", &result);
		result.metrics.transaction_usec = persistence_observability_now_usec() - started;
		return result;
	};
	if (!load_components(connection, request, &result))
		return fail("components");
	if (request.include_items && !load_items(connection, &result))
		return fail("items");
	if (request.include_items && request.include_pets && !load_pets(connection, &result))
		return fail("pets");
	if (!load_gameplay_reads(connection, &result))
		return fail("gameplay_reads");
	if (!load_divine_epics(connection, &result))
		return fail("divine_epic_delivery");
	if (!load_bank(connection, request, &result))
		return fail("bank");
	result.snapshot.pid = result.pid;
	if (!before_deadline(request))
	{
		result.outcome = player_load_outcome::timed_out;
		return fail("deadline");
	}
	if (!within_budget(result))
	{
		result.outcome = player_load_outcome::limit_exceeded;
		return fail("budget");
	}
	if (!execute(connection, "COMMIT", &result))
	{
		result.outcome = player_load_outcome::retryable_failure;
		return fail("commit");
	}
	result.outcome = player_load_outcome::applied;
	result.metrics.transaction_usec = persistence_observability_now_usec() - started;
	return result;
}
