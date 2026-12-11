/****************************************************************************
 *
 *  File: player_snapshot_repository.c                          Part of Duris
 *  Usage: SQL player snapshot repository: writes, items, and lockers
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#include "sql/item_affect_rows.h"
#include "sql/item_instance_fields.h"
#include "player/player_snapshot_repository.h"

#include "account/account.h"
#include "core/defines.h"
#include "core/files.h"
#include "economy/collector_eligibility.h"
#include "economy/collector_repository.h"
#include "economy/divine_trade_result.h"
#include "item/item_claim_repository.h"
#include "item/item_transfer_command.h"
#include "persistence/persistence_observability.h"
#include "persistence/persistence_log.h"
#include "world/bartender_settlement.h"
#include "player/player_snapshot_codec.h"
#include "sql/item_extra_descr_codec.h"
#include "sql/sql_pool.h"

#include <mysql/mysql.h>

#include <array>
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <unordered_set>
#include <sstream>
#include <string>
#include <strings.h>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace
{
struct query_result
{
	bool ok;
	unsigned int error_code;
};

query_result
canonicalize_snapshot_extra_description(const player_item_extra_description_snapshot &description,
					std::string *keyword_out, std::string *description_out)
{
	if (!keyword_out || !description_out)
		return { false, EINVAL };
	if (description.spellbook != (description.keyword == "SPELLBOOK"))
		return { false, EINVAL };
	if (description.spellbook && !description.description.empty() &&
	    !description.spell_ids.empty())
		return { false, EINVAL };

	int origin = 0;
	if (sql_decode_named_set_origin(description.keyword, description.description, &origin) ==
	    sql_named_set_origin_decode_status::invalid)
		return { false, EINVAL };
	*keyword_out = description.keyword;
	*description_out = description.description;
	if (!description.spellbook)
	{
		if (!description.spell_ids.empty())
			return { false, EINVAL };
		return { true, 0 };
	}

	std::array<char, (MAX_SKILLS + 1) / 8 + 1> spell_bits = {};
	if (!description.description.empty())
	{
		if (sql_decode_stored_spellbook("SPELLBOOK", description.description.c_str(),
						spell_bits.data(), spell_bits.size()) !=
		    sql_spellbook_decode_status::decoded)
			return { false, EINVAL };
	}
	else
	{
		std::array<bool, MAX_SKILLS> seen = {};
		for (int32_t spell : description.spell_ids)
		{
			if (spell < 0 || spell >= MAX_SKILLS || seen[spell])
				return { false, EINVAL };
			seen[spell] = true;
			const size_t byte = static_cast<size_t>(spell) / 8;
			spell_bits[byte] =
				static_cast<char>(static_cast<unsigned char>(spell_bits[byte]) |
						  static_cast<unsigned char>(1U << (spell % 8)));
		}
	}

	const char marker[] = { 3, 1, 3, 0 };
	char *db_keyword = nullptr;
	char *db_description = nullptr;
	if (!sql_encode_item_extra_descr(marker, spell_bits.data(), &db_keyword, &db_description))
		return { false, ENOMEM };
	if (!db_keyword || !db_description)
	{
		std::free(db_keyword);
		std::free(db_description);
		return { false, ENOMEM };
	}
	*keyword_out = db_keyword;
	*description_out = db_description;
	std::free(db_keyword);
	std::free(db_description);
	return { true, 0 };
}

query_result execute(MYSQL *connection, const std::string &sql)
{
	const uint64_t started = persistence_observability_now_usec();
	const int rc = mysql_real_query(connection, sql.data(), sql.size());
	const uint64_t finished = persistence_observability_now_usec();
	const unsigned int error_code = rc ? mysql_errno(connection) : 0;
	persistence_query_record(PERSISTENCE_QUERY_SITE,
				 PERSISTENCE_QUERY_CONTEXT_PLAYER_SAVE_WORKER,
				 persistence_statement_kind_from_sql(sql.c_str()),
				 finished - started, rc == 0, error_code,
				 rc ? mysql_sqlstate(connection) : "00000");
	return { rc == 0, error_code };
}

bool retryable_error(unsigned int error_code)
{
	return error_code == 1040 || error_code == 1205 || error_code == 1213 ||
	       error_code == 2002 || error_code == 2003 || error_code == 2006 || error_code == 2013;
}

bool connection_error(unsigned int error_code)
{
	return error_code == 2002 || error_code == 2003 || error_code == 2006 || error_code == 2013;
}

player_save_apply_result failure(unsigned int error_code)
{
	return { retryable_error(error_code) ? player_save_apply_outcome::retryable_failure :
					       player_save_apply_outcome::terminal_failure,
		 0, error_code };
}

std::string escape(MYSQL *connection, const std::string &value)
{
	std::string escaped(value.size() * 2 + 1, '\0');
	const unsigned long size =
		mysql_real_escape_string(connection, escaped.data(), value.data(), value.size());
	escaped.resize(size);
	return escaped;
}

std::string quote(MYSQL *connection, const std::string &value)
{
	return "'" + escape(connection, value) + "'";
}

uint64_t integer_value(const player_snapshot_integer &row)
{
	return row.is_unsigned ? row.unsigned_value : static_cast<uint64_t>(row.signed_value);
}

const char *status_column(player_status_field field)
{
	static constexpr std::array<const char *, 61> columns = {
		"m_class",
		"secondary_class",
		"spec",
		"race",
		"racewar",
		"level",
		"sex",
		"weight",
		"height",
		"size",
		"hometown",
		"birthplace",
		"orig_birthplace",
		"birth_time",
		"played_time",
		"base_str",
		"base_dex",
		"base_agi",
		"base_con",
		"base_pow",
		"base_int",
		"base_wis",
		"base_cha",
		"base_kar",
		"base_luk",
		"mana",
		"base_mana",
		"hit_diff",
		"base_hit",
		"vitality",
		"base_vitality",
		"spells_memmed_extra",
		"copper",
		"silver",
		"gold",
		"platinum",
		"exp",
		"epics",
		"epic_skill_points",
		"skillpoints",
		"spell_bind_used",
		"act",
		"act2",
		"act3",
		"vote",
		"alignment",
		"prestige",
		"assoc_id",
		"guild_status",
		"time_left_guild",
		"nb_left_guild",
		"time_unspecced",
		"frags",
		"oldfrags",
		"numb_deaths",
		"echo_toggle",
		"prompt",
		"wiz_invis",
		"wimpy",
		"aggressive",
		"highest_level",
	};
	static constexpr std::array<const char *, 7> tail = {
		"screen_length",	  "last_ip",
		"learned_flight_stops",	  "divine_boon_delivery_seq",
		"quest_origin_room",	  "quest_replacement_due",
		"quest_reward_item_count"
	};
	const size_t index = static_cast<size_t>(field);
	if (index < columns.size())
		return columns[index];
	return index - columns.size() < tail.size() ? tail[index - columns.size()] : nullptr;
}

const char *status_string_column(player_status_string_field field)
{
	static constexpr std::array<const char *, 8> columns = {
		"name",	 "short_descr", "long_descr", "description",
		"title", "poof_in",	"poof_out",   "last_read_news_hash",
	};
	const size_t index = static_cast<size_t>(field);
	return index < columns.size() ? columns[index] : nullptr;
}

bool status_time_field(player_status_field field)
{
	return field == player_status_field::birth_time ||
	       field == player_status_field::time_left_guild ||
	       field == player_status_field::time_unspecialized;
}

enum class world_quest_history_match
{
	absent,
	same,
	different
};

query_result find_world_quest_history(MYSQL *connection, const player_snapshot &snapshot,
				      world_quest_history_match *match)
{
	const auto &quest = snapshot.pending_world_quest;
	// The player row is locked by ensure_player_row(). A target is never issued
	// twice to one character, but a retry must match the actual event rather than
	// silently treating an older, unrelated row as this completion.
	const std::string pid = std::to_string(snapshot.pid);
	const std::string target = std::to_string(quest.target);
	sql_rows existing;
	const auto error =
		sql_select(connection,
			   "SELECT UNIX_TIMESTAMP(timestamp),quest_giver,player_name,player_level,"
			   "reward_vnum,reward_desc FROM world_quest_accomplished WHERE pid=" +
				   pid + " AND quest_target=" + target + " FOR UPDATE",
			   &existing);
	if (error)
		return { false, error };
	*match = world_quest_history_match::absent;
	if (!existing.empty())
	{
		*match = world_quest_history_match::different;
		for (const auto &row : existing)
			if (row[0] && row[1] && row[2] && row[3] && row[4] && row[5] &&
			    std::to_string(quest.occurred_at) == row[0] &&
			    std::to_string(quest.giver) == row[1] && quest.player_name == row[2] &&
			    std::to_string(quest.level) == row[3] &&
			    std::to_string(quest.reward_vnum) == row[4] &&
			    quest.reward_description == row[5])
			{
				*match = world_quest_history_match::same;
				break;
			}
	}
	return { true, 0 };
}

query_result apply_world_quest_history(MYSQL *connection, const player_snapshot &snapshot)
{
	const auto &quest = snapshot.pending_world_quest;
	if (!quest.present || quest.fallback_only)
		return { true, 0 };
	if (!(snapshot.components & PLAYER_COMPONENT_STATUS) || quest.target <= 0 ||
	    quest.level <= 0 || quest.giver < 0 || quest.occurred_at <= 0 ||
	    quest.player_name.empty() || (quest.final_kill_reward && !quest.awaiting_reward) ||
	    (!quest.awaiting_reward && !quest.reward_items.empty()) ||
	    (quest.reward_items.empty() != (quest.reward_encoded_size == 0)) ||
	    (!quest.reward_items.empty() &&
	     (snapshot.components & (PLAYER_COMPONENT_EQUIPMENT | PLAYER_COMPONENT_INVENTORY)) !=
		     (PLAYER_COMPONENT_EQUIPMENT | PLAYER_COMPONENT_INVENTORY)))
		return { false, EINVAL };
	world_quest_history_match match = world_quest_history_match::absent;
	const auto found = find_world_quest_history(connection, snapshot, &match);
	if (!found.ok || match == world_quest_history_match::same)
		return found;
	if (match == world_quest_history_match::different)
		return { false, EEXIST };
	const std::string pid = std::to_string(snapshot.pid);
	const std::string target = std::to_string(quest.target);
	const query_result inserted = execute(
		connection,
		"INSERT INTO world_quest_accomplished (pid,timestamp,quest_giver,player_name,"
		"player_level,quest_target,reward_vnum,reward_desc) VALUES (" +
			pid + ",FROM_UNIXTIME(" + std::to_string(quest.occurred_at) + ")," +
			std::to_string(quest.giver) + "," + quote(connection, quest.player_name) +
			"," + std::to_string(quest.level) + "," + target + "," +
			std::to_string(quest.reward_vnum) + "," +
			quote(connection, quest.reward_description) + ")");
	if (!inserted.ok || quest.bartender_epics <= 0)
		return inserted;
	// The bartender receipt commits with this history row, or neither does.
	bartender_settlement_input input;
	input.pid = static_cast<uint32_t>(snapshot.pid);
	input.quest_target = quest.target;
	input.quest_started = quest.quest_started;
	input.occurred_at = quest.occurred_at;
	input.account_name = quest.account_name;
	input.amount = quest.bartender_epics;
	input.cap = quest.bartender_cap;
	input.signed_tier = quest.bartender_tier;
	input.accepted_level = quest.accepted_level;
	input.completion_level = quest.level;
	input.racewar = quest.racewar;
	bartender_settlement_result settled;
	unsigned int error = 0;
	if (!bartender_settle(connection, input, &settled, &error))
		return { false, error };
	if (!settled.linked)
	{
		char record[96];
		snprintf(record, sizeof(record), "bartender_epic unlinked_account pid=%d amount=0",
			 snapshot.pid);
		persistence_log_submit(record);
	}
	return { true, 0 };
}

query_result apply_status(MYSQL *connection, const player_snapshot &snapshot, bool wallet_current)
{
	std::ostringstream sql;
	sql << "UPDATE player_data SET last_room=" << snapshot.room_vnum << ",last_save=NOW()";
	sql << ",output_preferences=" << quote(connection, snapshot.output_preferences);
	if (wallet_current && player_snapshot_writes_wallet(snapshot))
		sql << ",wallet_revision=" << snapshot.wallet_revision;
	// The wallet, epic points and frags are memory's, and the save writes them.
	for (const player_snapshot_integer &row : snapshot.status_integers)
	{
		if (!wallet_current && row.field >= player_status_field::copper &&
		    row.field <= player_status_field::platinum)
			continue;
		const char *column = status_column(row.field);
		if (!column)
			return { false, EINVAL };
		sql << ',' << column << '=';
		if (status_time_field(row.field))
			sql << "FROM_UNIXTIME(NULLIF(" << integer_value(row) << ",0))";
		else if (row.is_unsigned)
			sql << row.unsigned_value;
		else
			sql << row.signed_value;
	}
	for (const player_snapshot_string &row : snapshot.status_strings)
	{
		const char *column = status_string_column(row.field);
		if (!column || row.field == player_status_string_field::name)
			continue;
		sql << ',' << column << '=' << quote(connection, row.value);
	}
	for (size_t index = 0; index < snapshot.conditions.size(); ++index)
		sql << ",condition_" << index << '=' << snapshot.conditions[index];
	static constexpr std::array<const char *, 14> quest_columns = {
		"quest_active",	  "quest_mob_vnum",    "quest_type",	      "quest_accomplished",
		"quest_started",  "quest_zone_number", "quest_giver",	      "quest_level",
		"quest_receiver", "quest_shares_left", "quest_kill_how_many", "quest_kill_original",
		"quest_map_room", "quest_map_bought",
	};
	for (size_t index = 0; index < snapshot.quest_values.size(); ++index)
		sql << ',' << quest_columns[index] << '=' << snapshot.quest_values[index];
	sql << " WHERE pid=" << snapshot.pid;
	return execute(connection, sql.str());
}

template <typename Row, typename Append>
query_result replace_rows(MYSQL *connection, int pid, const char *table, const char *columns,
			  const std::vector<Row> &rows, Append append)
{
	query_result result = execute(connection, "DELETE FROM " + std::string(table) +
							  " WHERE pid=" + std::to_string(pid));
	if (!result.ok || rows.empty())
		return result;
	std::ostringstream sql;
	sql << "INSERT INTO " << table << " (pid," << columns << ") VALUES ";
	for (size_t index = 0; index < rows.size(); ++index)
	{
		if (index)
			sql << ',';
		sql << '(' << pid << ',';
		append(sql, rows[index]);
		sql << ')';
	}
	return execute(connection, sql.str());
}

query_result apply_replacement_rows(MYSQL *connection, const player_snapshot &snapshot)
{
	query_result result = { true, 0 };
	if (snapshot.components & PLAYER_COMPONENT_LANGUAGES)
		result = replace_rows(connection, snapshot.pid, "player_languages",
				      "tongue_id,proficiency", snapshot.languages,
				      [](auto &sql, const auto &row)
				      { sql << row.index << ',' << row.value; });
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_INTRODUCTIONS))
		result = replace_rows(connection, snapshot.pid, "player_intros",
				      "intro_index,intro_pid,intro_time", snapshot.introductions,
				      [](auto &sql, const auto &row) {
					      sql << row.index << ',' << row.value
						  << ",FROM_UNIXTIME(NULLIF(" << row.auxiliary
						  << ",0))";
				      });
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_TIMERS))
		result = replace_rows(
			connection, snapshot.pid, "player_timers", "timer_id,timer_value",
			snapshot.timers, [](auto &sql, const auto &row)
			{ sql << row.index << ",FROM_UNIXTIME(NULLIF(" << row.value << ",0))"; });
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_UNDEAD_SLOTS))
		result = replace_rows(connection, snapshot.pid, "player_undead_slots",
				      "circle,slots", snapshot.undead_slots,
				      [](auto &sql, const auto &row)
				      { sql << row.index << ',' << row.value; });
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_FORGED_ITEMS))
		result = replace_rows(connection, snapshot.pid, "player_forged_items",
				      "forge_index,item_vnum", snapshot.forged_items,
				      [](auto &sql, const auto &row)
				      { sql << row.index << ',' << row.value; });
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_GRANTED_COMMANDS))
	{
		result = execute(connection, "DELETE FROM player_granted_cmds WHERE pid=" +
						     std::to_string(snapshot.pid));
		if (result.ok && !snapshot.granted_commands.empty())
		{
			std::ostringstream sql;
			sql << "INSERT INTO player_granted_cmds (pid,cmd_num) VALUES ";
			for (size_t index = 0; index < snapshot.granted_commands.size(); ++index)
				sql << (index ? "," : "") << '(' << snapshot.pid << ','
				    << snapshot.granted_commands[index] << ')';
			result = execute(connection, sql.str());
		}
	}
	return result;
}

query_result apply_skills(MYSQL *connection, const player_snapshot &snapshot)
{
	return replace_rows(connection, snapshot.pid, "player_skills", "skill_id,learned,taught",
			    snapshot.skills,
			    [](auto &sql, const auto &row)
			    {
				    sql << row.skill_id << ','
					<< static_cast<unsigned int>(row.learned) << ','
					<< static_cast<unsigned int>(row.taught);
			    });
}

query_result apply_affects(MYSQL *connection, const player_snapshot &snapshot,
			   bool cargo_only = false, bool preserve_cargo = false)
{
	query_result result = execute(
		connection,
		"DELETE FROM player_affects WHERE pid=" + std::to_string(snapshot.pid) +
			(cargo_only ? " AND type=" + std::to_string(PLAYER_TRADE_CARGO_AFFECT) :
			 preserve_cargo ?
				      " AND type<>" + std::to_string(PLAYER_TRADE_CARGO_AFFECT) :
				      ""));
	if (!result.ok || snapshot.affects.empty())
		return result;
	std::ostringstream sql;
	sql << "INSERT INTO player_affects (pid,type,duration,flags,modifier,location,level,"
	       "bitvector1,bitvector2,bitvector3,bitvector4,bitvector5,custom_msg_char,"
	       "custom_msg_room) VALUES ";
	bool first = true;
	for (size_t index = 0; index < snapshot.affects.size(); ++index)
	{
		const auto &row = snapshot.affects[index];
		if (preserve_cargo && row.type == PLAYER_TRADE_CARGO_AFFECT)
			continue;
		sql << (first ? "" : ",") << '(' << snapshot.pid << ',' << row.type << ','
		    << row.duration << ',' << row.flags << ',' << row.modifier << ','
		    << static_cast<unsigned int>(row.location) << ',' << row.level;
		for (uint64_t bitvector : row.bitvectors)
			sql << ',' << bitvector;
		sql << ','
		    << (row.wear_off_character.empty() ? "NULL" :
							 quote(connection, row.wear_off_character))
		    << ','
		    << (row.wear_off_room.empty() ? "NULL" : quote(connection, row.wear_off_room))
		    << ')';
		first = false;
	}
	return first ? query_result{ true, 0 } : execute(connection, sql.str());
}

std::string optional_item_string(MYSQL *connection, const player_item_snapshot &row, uint8_t mask,
				 const std::string &value)
{
	return row.string_mask & mask ? quote(connection, value) : "NULL";
}

// The tables an item graph is written to: a player's, a pet's, a corpse's or a saved
// room item's.
struct item_tables
{
	const char *items;
	const char *owner_columns;
	bool equip_slot;
	bool quantity;
	bool condition;
	const char *affects;
	const char *descriptions;
};

constexpr item_tables player_item_tables = {
	"player_items", "pid", true, true, true, "player_item_affects", "player_item_extra_descr"
};
constexpr item_tables pet_item_tables = {
	"player_pet_items",	      "pet_id", true, false, true, "player_pet_item_affects",
	"player_pet_item_extra_descr"
};
constexpr item_tables corpse_item_tables = {
	"corpse_items",		  "corpse_id", false, true, true, "corpse_item_affects",
	"corpse_item_extra_descr"
};
constexpr item_tables locker_item_tables = {
	"locker_items",	       "locker_id,chest_id",	 false, true, true,
	"locker_item_affects", "locker_item_extra_descr"
};
constexpr item_tables shopkeeper_item_tables = {
	"shopkeeper_items",	      "shopkeeper_id", true, true, false, "shopkeeper_item_affects",
	"shopkeeper_item_extra_descr"
};
constexpr item_tables saved_item_tables = {
	"saved_items",	      "item_key,room_vnum",    false, true, false,
	"saved_item_affects", "saved_item_extra_descr"
};

// `owner_values` fills the table's owner columns.
query_result insert_item_rows(MYSQL *connection, const std::vector<player_item_snapshot> &items,
			      const std::string &owner_values, const item_tables &tables)
{
	std::vector<unsigned long long> ids;
	ids.reserve(items.size());
	for (size_t index = 0; index < items.size(); ++index)
	{
		const player_item_snapshot &row = items[index];
		if (row.parent_index >= static_cast<int32_t>(index) || row.parent_index < -1)
			return { false, EINVAL };
		const std::string container =
			row.parent_index < 0 ? "NULL" : std::to_string(ids[row.parent_index]);
		std::ostringstream sql;
		sql << "INSERT INTO " << tables.items << " (" << tables.owner_columns << ",vnum,"
		    << (tables.equip_slot ? "equip_slot," : "") << "container_id,"
		    << (tables.quantity ? "quantity," : "")
		    << "weight,cost,timer,extra_flags,wear_flags,item_type,value0,value1,value2,"
		       "value3,value4,value5,value6,value7,name,short_descr,description,action_descr,"
		       "bitvector1,bitvector2,bitvector3,bitvector4,bitvector5,item_material,obj_uid,"
		       "extra2_flags,anti_flags,anti2_flags,craftsmanship"
		    << (tables.condition ? ",item_condition" : "") << ") VALUES (" << owner_values
		    << ',' << row.vnum;
		if (tables.equip_slot)
			sql << ',' << row.equipment_slot;
		sql << ',' << container;
		if (tables.quantity)
			sql << ",1";
		sql << ',' << row.weight << ',' << row.cost << ',' << row.timers[0] << ','
		    << row.extra_flags << ',' << row.wear_flags << ','
		    << static_cast<int>(row.type);
		for (int32_t value : row.values)
			sql << ',' << value;
		sql << ',' << optional_item_string(connection, row, 1, row.name) << ','
		    << optional_item_string(connection, row, 4, row.short_description) << ','
		    << optional_item_string(connection, row, 2, row.description) << ','
		    << optional_item_string(connection, row, 8, row.action_description);
		for (uint64_t bitvector : row.bitvectors)
			sql << ',' << bitvector;
		sql << ',' << static_cast<int>(row.material) << ',' << row.object_uid << ','
		    << sql_item_permanent_extra2(row) << ',' << row.anti_flags << ','
		    << row.anti2_flags << ',' << row.craftsmanship;
		if (tables.condition)
			sql << ',' << row.condition;
		sql << ')';
		query_result result = execute(connection, sql.str());
		if (!result.ok)
			return result;
		const unsigned long long item_id = mysql_insert_id(connection);
		if (!item_id)
			return { false, EIO };
		ids.push_back(item_id);

		result = execute(connection,
				 sql_item_affect_insert(tables.affects, item_id, row.affects));
		if (!result.ok)
			return result;
		std::unordered_set<std::string> description_keys;
		bool origin_seen = false;
		for (const auto &description : row.extra_descriptions)
		{
			if (description.keyword.empty())
			{
				if (description.spellbook || !description.spell_ids.empty())
					return { false, EINVAL };
				continue;
			}
			if (description.keyword == SQL_ITEM_NAMED_SET_ORIGIN_KEYWORD)
			{
				if (origin_seen)
					return { false, EINVAL };
				origin_seen = true;
			}
			std::string encoded_keyword;
			std::string encoded_description;
			const query_result canonical = canonicalize_snapshot_extra_description(
				description, &encoded_keyword, &encoded_description);
			if (!canonical.ok)
				return canonical;
			std::string description_key = encoded_keyword;
			description_key.push_back('\0');
			description_key += encoded_description;
			if (!description_keys.insert(std::move(description_key)).second)
				continue;
			result = execute(connection,
					 "INSERT INTO " + std::string(tables.descriptions) +
						 " (item_id,keyword,description) VALUES (" +
						 std::to_string(item_id) + "," +
						 quote(connection, encoded_keyword) + "," +
						 quote(connection, encoded_description) + ")");
			if (!result.ok)
				return result;
		}
	}
	return { true, 0 };
}

struct claimed_graph
{
	item_owner_identity owner;
	item_claim_outcome outcome;
};

query_result claim_graph(MYSQL *connection, const item_owner_identity &owner,
			 const std::vector<player_item_snapshot> &items,
			 std::vector<claimed_graph> *claims,
			 std::vector<player_item_snapshot> *written)
{
	claimed_graph claim;
	claim.owner = owner;
	const unsigned int failed = claim_items(connection, owner, items, &claim.outcome);
	if (failed)
		return { false, failed };
	*written = item_claim_written_items(items, claim.outcome.left_out);
	if (claims && !claim.outcome.dupes.empty())
		claims->push_back(std::move(claim));
	return { true, 0 };
}

// Validate and lock the complete retained component before claiming or deleting
// anything. These rows remain untouched, including nullable fields and metadata.
query_result retained_player_rows(MYSQL *connection, const player_snapshot &snapshot,
				  std::string *ids)
{
	const auto &retained = snapshot.retained_items;
	if (snapshot.items.size() > PLAYER_SNAPSHOT_MAX_OBJECTS ||
	    retained.rows.size() > PLAYER_SNAPSHOT_MAX_OBJECTS - snapshot.items.size() ||
	    retained.bytes > PLAYER_SNAPSHOT_MAX_BYTES || (retained.rows.empty() && retained.bytes))
		return { false, EINVAL };
	if (retained.rows.empty())
		return { true, 0 };
	std::unordered_set<uint64_t> protected_ids, active_uids;
	for (const auto &item : snapshot.items)
		if (item.object_uid)
			active_uids.insert(item.object_uid);
	if (snapshot.components & PLAYER_COMPONENT_PETS)
		for (const auto &pet : snapshot.pets)
			for (const auto &item : pet.items)
				if (item.object_uid)
					active_uids.insert(item.object_uid);
	for (const auto &row : retained.rows)
	{
		if (!row.source_row_id || row.source_row_id > UINT32_MAX ||
		    !protected_ids.insert(row.source_row_id).second)
			return { false, EINVAL };
		if (!ids->empty())
			*ids += ',';
		*ids += std::to_string(row.source_row_id);
	}
	const auto selected =
		execute(connection, "SELECT id,container_id,obj_uid FROM player_items WHERE pid=" +
					    std::to_string(snapshot.pid) + " AND (id IN (" + *ids +
					    ") OR container_id IN (" + *ids + ")) FOR UPDATE");
	if (!selected.ok)
		return selected;
	std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> rows(
		mysql_store_result(connection), mysql_free_result);
	if (!rows)
		return { false, mysql_errno(connection) ? mysql_errno(connection) : EIO };
	if (mysql_num_rows(rows.get()) != protected_ids.size())
		return { false, ESTALE };
	while (MYSQL_ROW row = mysql_fetch_row(rows.get()))
	{
		const uint64_t id = strtoull(row[0], nullptr, 10);
		const uint64_t parent = row[1] ? strtoull(row[1], nullptr, 10) : 0;
		const uint64_t uid = row[2] ? strtoull(row[2], nullptr, 10) : 0;
		if (!protected_ids.count(id) || (parent && !protected_ids.count(parent)) ||
		    (uid && active_uids.count(uid)))
			return { false, ESTALE };
	}
	return { true, 0 };
}

query_result apply_items(MYSQL *connection, const player_snapshot &snapshot,
			 std::vector<claimed_graph> *claims)
{
	const item_owner_identity owner = { item_owner_type::player,
					    static_cast<uint64_t>(snapshot.pid), 0 };
	const auto &reward = snapshot.pending_world_quest.reward_items;
	if (snapshot.pending_world_quest.present && !snapshot.pending_world_quest.fallback_only &&
	    !reward.empty())
	{
		if (reward.size() > PLAYER_SNAPSHOT_MAX_OBJECTS ||
		    reward.size() > snapshot.items.size())
			return { false, EINVAL };
		const size_t offset = snapshot.items.size() - reward.size();
		struct expected_reward
		{
			uint64_t root, parent;
			int vnum;
		};
		std::unordered_map<uint64_t, expected_reward> expected;
		std::vector<uint64_t> roots;
		std::string ids;
		for (size_t index = 0; index < reward.size(); ++index)
		{
			const auto &item = reward[index];
			const auto &captured = snapshot.items[offset + index];
			if (!item.object_uid || item.vnum <= 0 ||
			    item.parent_index < PLAYER_SNAPSHOT_NO_PARENT ||
			    item.parent_index >= static_cast<int32_t>(index) ||
			    captured.object_uid != item.object_uid || captured.vnum != item.vnum ||
			    captured.parent_index !=
				    (item.parent_index == PLAYER_SNAPSHOT_NO_PARENT ?
					     PLAYER_SNAPSHOT_NO_PARENT :
					     item.parent_index + static_cast<int32_t>(offset)))
				return { false, EINVAL };
			const uint64_t root = item.parent_index == PLAYER_SNAPSHOT_NO_PARENT ?
						      item.object_uid :
						      roots[item.parent_index];
			const uint64_t parent = item.parent_index == PLAYER_SNAPSHOT_NO_PARENT ?
							0 :
							reward[item.parent_index].object_uid;
			if (!expected.emplace(item.object_uid,
					      expected_reward{ root, parent, item.vnum })
				     .second)
				return { false, EINVAL };
			roots.push_back(root);
			ids += (ids.empty() ? "" : ",") + std::to_string(item.object_uid);
		}
		sql_rows existing;
		const auto error = sql_select(
			connection,
			"SELECT item_uid,root_item_uid,COALESCE(parent_item_uid,0),owner_type,owner_id,"
			"owner_context_id,vnum,state FROM item_current_owner WHERE item_uid IN (" +
				ids + ") FOR UPDATE",
			&existing);
		if (error)
			return { false, error };
		for (const auto &row : existing)
		{
			if (!row[0] || !row[1] || !row[2] || !row[3] || !row[4] || !row[5] ||
			    !row[6] || !row[7])
				return { false, EILSEQ };
			const auto found = expected.find(strtoull(row[0], nullptr, 10));
			if (found == expected.end() ||
			    std::to_string(found->second.root) != row[1] ||
			    std::to_string(found->second.parent) != row[2] ||
			    std::to_string(static_cast<unsigned>(item_owner_type::player)) !=
				    row[3] ||
			    std::to_string(snapshot.pid) != row[4] || strcmp(row[5], "0") ||
			    std::to_string(found->second.vnum) != row[6] ||
			    std::to_string(static_cast<unsigned>(item_custody_state::active)) !=
				    row[7])
				return { false, EILSEQ };
		}
	}
	std::string retained_ids;
	query_result result = retained_player_rows(connection, snapshot, &retained_ids);
	if (!result.ok)
		return result;
	std::vector<player_item_snapshot> written;
	result = claim_graph(connection, owner, snapshot.items, claims, &written);
	if (!result.ok)
		return result;
	if (snapshot.pending_world_quest.present && !snapshot.pending_world_quest.fallback_only &&
	    !snapshot.pending_world_quest.reward_items.empty())
	{
		std::unordered_set<uint64_t> retained;
		for (const auto &item : written)
			if (item.object_uid)
				retained.insert(item.object_uid);
		for (const auto &item : snapshot.pending_world_quest.reward_items)
			if (!item.object_uid || !retained.count(item.object_uid))
				return { false, EILSEQ };
	}
	// Detach only replaced rows inside this transaction. A valid nested graph
	// plus its metadata can exceed InnoDB's recursive DELETE CASCADE limit.
	// Retained components keep their original IDs, parent links and metadata.
	const std::string replaced =
		"pid=" + std::to_string(snapshot.pid) +
		(retained_ids.empty() ? "" : " AND id NOT IN (" + retained_ids + ")");
	result = execute(connection, "UPDATE player_items SET container_id=NULL WHERE " + replaced);
	if (!result.ok)
		return result;
	result = execute(connection, "DELETE FROM player_items WHERE " + replaced);
	if (!result.ok)
		return result;
	return insert_item_rows(connection, written, std::to_string(snapshot.pid),
				player_item_tables);
}

query_result pet_has_live_custody(MYSQL *connection, int pid, uint64_t pet_uid, bool *has_custody)
{
	if (!has_custody)
		return { false, EINVAL };
	*has_custody = false;
	if (!pet_uid)
		return { true, 0 };
	const std::string sql =
		"SELECT 1 FROM item_current_owner WHERE owner_type=" +
		std::to_string(static_cast<unsigned>(item_owner_type::pet)) +
		" AND owner_id=" + std::to_string(pet_uid) +
		" AND owner_context_id=" + std::to_string(pid) + " AND state IN (" +
		std::to_string(static_cast<unsigned>(item_custody_state::active)) + "," +
		std::to_string(static_cast<unsigned>(item_custody_state::quarantined)) +
		") LIMIT 1";
	query_result result = execute(connection, sql);
	if (!result.ok)
		return result;
	MYSQL_RES *rows = mysql_store_result(connection);
	if (!rows)
		return { false, mysql_errno(connection) };
	MYSQL_ROW row = mysql_fetch_row(rows);
	*has_custody = row != nullptr;
	mysql_free_result(rows);
	return { true, 0 };
}

query_result apply_pets(MYSQL *connection, const player_snapshot &snapshot,
			std::vector<claimed_graph> *claims)
{
	query_result result = { true, 0 };
	std::unordered_set<uint64_t> retained;
	std::unordered_set<uint64_t> pet_uids;
	for (const player_pet_snapshot &pet : snapshot.pets)
	{
		if (pet.pet_uid && !pet_uids.insert(pet.pet_uid).second)
			return { false, EINVAL };
		if (pet.hold_reason == pet_hold_reason::custody_pending)
		{
			bool has_custody = false;
			result = pet_has_live_custody(connection, snapshot.pid, pet.pet_uid,
						      &has_custody);
			if (!result.ok)
				return result;
			if (!has_custody)
				continue;
		}
		uint64_t pet_id = 0;
		if (pet.pet_uid)
		{
			// The pet is whoever holds it in memory; its row follows it.
			result = execute(connection, "SELECT id FROM player_pets WHERE pet_uid=" +
							     std::to_string(pet.pet_uid) +
							     " FOR UPDATE");
			if (!result.ok)
				return result;
			MYSQL_RES *rows = mysql_store_result(connection);
			if (!rows)
				return { false, mysql_errno(connection) };
			MYSQL_ROW row = mysql_fetch_row(rows);
			if (row && row[0])
				pet_id = std::strtoull(row[0], nullptr, 10);
			mysql_free_result(rows);
		}
		// A pet's items belong to the pet; a legacy pet without a UID keeps its
		// items under its owner.
		const item_owner_identity owner =
			pet.pet_uid ? item_owner_identity{ item_owner_type::pet, pet.pet_uid,
							   static_cast<uint64_t>(snapshot.pid) } :
				      item_owner_identity{ item_owner_type::player,
							   static_cast<uint64_t>(snapshot.pid), 0 };
		std::vector<player_item_snapshot> written;
		result = claim_graph(connection, owner, pet.items, claims, &written);
		if (!result.ok)
			return result;
		std::ostringstream sql;
		if (pet_id)
			sql << "UPDATE player_pets SET owner_pid=" << snapshot.pid
			    << ",mob_vnum=" << pet.mob_vnum << ",pet_order=" << pet.order
			    << ",hit=" << pet.hit << ",max_hit=" << pet.max_hit
			    << ",mana=" << pet.mana << ",max_mana=" << pet.max_mana
			    << ",vitality=" << pet.vitality << ",max_vitality=" << pet.max_vitality
			    << ",charm_duration=" << pet.charm_duration
			    << ",room_vnum=" << pet.room_vnum << ",saved_at=NOW(),restore_state="
			    << quote(connection, pet.restore_state)
			    << ",hold_reason=" << static_cast<uint32_t>(pet.hold_reason)
			    << " WHERE id=" << pet_id;
		else
		{
			sql << "INSERT INTO player_pets (owner_pid,mob_vnum,pet_order,hit,"
			       "max_hit,mana,max_mana,vitality,max_vitality,charm_duration,room_vnum,"
			       "saved_at,restore_state,hold_reason";
			if (pet.pet_uid)
				sql << ",pet_uid";
			sql << ") VALUES (" << snapshot.pid << ',' << pet.mob_vnum << ','
			    << pet.order << ',' << pet.hit << ',' << pet.max_hit << ',' << pet.mana
			    << ',' << pet.max_mana << ',' << pet.vitality << ',' << pet.max_vitality
			    << ',' << pet.charm_duration << ',' << pet.room_vnum << ",NOW(),"
			    << quote(connection, pet.restore_state) << ','
			    << static_cast<uint32_t>(pet.hold_reason);
			if (pet.pet_uid)
				sql << ',' << pet.pet_uid;
			sql << ')';
		}
		result = execute(connection, sql.str());
		if (!result.ok)
			return result;
		if (!pet_id)
			pet_id = mysql_insert_id(connection);
		if (!pet_id ||
		    pet_id > static_cast<unsigned long long>(std::numeric_limits<int>::max()))
			return { false, EIO };
		retained.insert(pet_id);
		result = execute(connection, "DELETE FROM player_pet_items WHERE pet_id=" +
						     std::to_string(pet_id));
		if (!result.ok)
			return result;
		result = insert_item_rows(connection, written, std::to_string(pet_id),
					  pet_item_tables);
		if (!result.ok)
			return result;
	}
	std::string missing = "owner_pid=" + std::to_string(snapshot.pid);
	if (!retained.empty())
	{
		missing += " AND id NOT IN (";
		for (uint64_t id : retained)
			missing += std::to_string(id) + ',';
		missing.back() = ')';
	}
	const std::string custody =
		"EXISTS (SELECT 1 FROM item_current_owner own WHERE own.owner_type=" +
		std::to_string(static_cast<unsigned>(item_owner_type::pet)) +
		" AND own.owner_id=player_pets.pet_uid AND own.owner_context_id=" +
		std::to_string(snapshot.pid) + " AND own.state IN (" +
		std::to_string(static_cast<unsigned>(item_custody_state::active)) + "," +
		std::to_string(static_cast<unsigned>(item_custody_state::quarantined)) + "))";
	result = execute(connection, "UPDATE player_pets SET hold_reason=" +
					     std::to_string(static_cast<uint32_t>(
						     pet_hold_reason::custody_pending)) +
					     ",room_vnum=" + std::to_string(snapshot.room_vnum) +
					     " WHERE " + missing + " AND " + custody);
	if (!result.ok)
		return result;
	return execute(connection,
		       "DELETE FROM player_pets WHERE " + missing + " AND NOT " + custody);
}

query_result apply_shapes(MYSQL *connection, const player_snapshot &snapshot)
{
	return replace_rows(connection, snapshot.pid, "player_shapechanges",
			    "mob_vnum,times_researched,last_researched,last_shapechanged",
			    snapshot.shapes,
			    [](auto &sql, const auto &row)
			    {
				    sql << row.mob_vnum << ',' << row.times_researched
					<< ",FROM_UNIXTIME(NULLIF(" << row.last_researched
					<< ",0)),FROM_UNIXTIME(NULLIF(" << row.last_shapechanged
					<< ",0))";
			    });
}

query_result apply_trophies(MYSQL *connection, const player_snapshot &snapshot)
{
	query_result result = execute(connection, "DELETE FROM zone_trophy WHERE pid=" +
							  std::to_string(snapshot.pid));
	if (!result.ok || snapshot.trophies.empty())
		return result;
	std::ostringstream sql;
	sql << "INSERT INTO zone_trophy (pid,zone_number,exp) VALUES ";
	for (size_t index = 0; index < snapshot.trophies.size(); ++index)
		sql << (index ? "," : "") << '(' << snapshot.pid << ','
		    << snapshot.trophies[index].zone_number << ','
		    << snapshot.trophies[index].experience << ')';
	return execute(connection, sql.str());
}

query_result apply_components(MYSQL *connection, const player_snapshot &snapshot,
			      std::vector<claimed_graph> *claims, bool status_current,
			      bool wallet_current, bool preserve_cargo)
{
	query_result result = { true, 0 };
	if ((snapshot.components & PLAYER_COMPONENT_STATUS) && status_current)
		result = apply_status(connection, snapshot, wallet_current);
	if (result.ok)
		result = apply_replacement_rows(connection, snapshot);
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_SKILLS))
		result = apply_skills(connection, snapshot);
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_AFFECTS))
		result = apply_affects(connection, snapshot, false, preserve_cargo);
	if (result.ok &&
	    (snapshot.components & (PLAYER_COMPONENT_EQUIPMENT | PLAYER_COMPONENT_INVENTORY)))
		result = apply_items(connection, snapshot, claims);
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_PETS))
		result = apply_pets(connection, snapshot, claims);
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_SHAPECHANGES))
		result = apply_shapes(connection, snapshot);
	if (result.ok && (snapshot.components & PLAYER_COMPONENT_TROPHIES))
		result = apply_trophies(connection, snapshot);
	return result;
}

// A missing row requires the immutable first-save account. Identity, membership,
// components and opening balances are published by the same transaction.
query_result ensure_player_row(MYSQL *connection, const player_snapshot &snapshot, bool *created,
			       bool *creation_absent, player_revision_t *stored_revision,
			       uint64_t *delivered_sequence, uint64_t *wallet_revision)
{
	*created = false;
	*creation_absent = false;
	*stored_revision = 0;
	*delivered_sequence = 0;
	*wallet_revision = 0;
	const bool creation = !snapshot.creation_account.empty();
	bool account_allowed = true;
	bool account_exists = true;
	const auto name = std::find_if(snapshot.status_strings.begin(),
				       snapshot.status_strings.end(),
				       [](const player_snapshot_string &entry)
				       { return entry.field == player_status_string_field::name; });
	if (creation)
	{
		if (snapshot.creation_account.size() > 50 ||
		    snapshot.components != PLAYER_CHECKPOINT_COMPONENT_ALL ||
		    name == snapshot.status_strings.end() || name->value.empty())
			return { false, EINVAL };
		const auto account = execute(
			connection, "SELECT COALESCE(blocked,0) FROM accounts WHERE account_name=" +
					    quote(connection, snapshot.creation_account) +
					    " FOR UPDATE");
		if (!account.ok)
			return account;
		MYSQL_RES *accounts = mysql_store_result(connection);
		if (!accounts)
			return { false, mysql_errno(connection) };
		MYSQL_ROW owner = mysql_fetch_row(accounts);
		const bool found = owner && owner[0];
		account_exists = found;
		account_allowed = found && !strcmp(owner[0], "0");
		mysql_free_result(accounts);
	}
	query_result result = execute(
		connection,
		"SELECT save_revision,divine_boon_delivery_seq,wallet_revision,name,account_name,active FROM player_data WHERE pid=" +
			std::to_string(snapshot.pid) + " FOR UPDATE");
	if (!result.ok)
		return result;
	MYSQL_RES *rows = mysql_store_result(connection);
	if (!rows)
		return { false, mysql_errno(connection) };
	MYSQL_ROW row = mysql_fetch_row(rows);
	const bool present = row != nullptr;
	*creation_absent = creation && !present;
	if (present && row[0] && row[1] && row[2])
	{
		*stored_revision = strtoull(row[0], nullptr, 10);
		*delivered_sequence = strtoull(row[1], nullptr, 10);
		*wallet_revision = strtoull(row[2], nullptr, 10);
	}
	const bool valid =
		!present ||
		(row[0] && row[1] && row[2] &&
		 (!creation || (row[3] && !strcasecmp(row[3], name->value.c_str()) && row[4] &&
				!strcasecmp(row[4], snapshot.creation_account.c_str()) && row[5] &&
				!strcmp(row[5], "1"))));
	mysql_free_result(rows);
	if (!valid)
		return { false, EEXIST };
	if (creation && !account_exists)
		return { false, EACCES };
	// Blocking entry cannot undo a prior committed Keep. Permit reconciliation
	// of that exact baseline, but refuse fresh creation or any newer capture.
	if (creation && !account_allowed && (!present || *stored_revision < snapshot.revision))
		return { false, EACCES };
	if (creation)
	{
		result = execute(
			connection,
			"SELECT pid,account_name,char_name,deleted_at,id FROM account_characters WHERE pid=" +
				std::to_string(snapshot.pid) +
				" OR char_name=" + quote(connection, name->value) + " FOR UPDATE");
		if (!result.ok)
			return result;
		rows = mysql_store_result(connection);
		if (!rows)
			return { false, mysql_errno(connection) };
		bool mapping_valid = !present;
		std::vector<std::string> retired_mappings;
		while ((row = mysql_fetch_row(rows)))
		{
			const bool same_pid = row[0] && strtoull(row[0], nullptr, 10) ==
								static_cast<uint64_t>(snapshot.pid);
			const bool matching =
				same_pid && present && row[1] &&
				!strcasecmp(row[1], snapshot.creation_account.c_str()) && row[2] &&
				!strcasecmp(row[2], name->value.c_str()) && !row[3];
			if (matching && !mapping_valid)
				mapping_valid = true;
			else if (!same_pid && !present && row[3] && row[4])
				retired_mappings.emplace_back(row[4]);
			else
			{
				mapping_valid = false;
				break;
			}
		}
		mysql_free_result(rows);
		if (!mapping_valid)
			return { false, EEXIST };
		// Keep the old PID tombstone, releasing only its reusable public name.
		for (const auto &id : retired_mappings)
		{
			result = execute(
				connection,
				"UPDATE account_characters SET char_name=CONCAT('~deleted-',id) WHERE id=" +
					id);
			if (!result.ok)
				return result;
		}
		result = execute(connection, "SELECT pid FROM player_data WHERE name=" +
						     quote(connection, name->value) +
						     " AND active=1 AND pid<>" +
						     std::to_string(snapshot.pid) + " FOR UPDATE");
		if (!result.ok)
			return result;
		rows = mysql_store_result(connection);
		if (!rows)
			return { false, mysql_errno(connection) };
		const bool conflict = mysql_fetch_row(rows) != nullptr;
		mysql_free_result(rows);
		if (conflict)
			return { false, EEXIST };
	}
	if (present)
		return { true, 0 };
	if (!creation)
		return { false, ENOENT };
	// The account row is locked, so concurrent first saves share the same cap.
	result = execute(
		connection,
		"SELECT COUNT(*) FROM account_characters WHERE deleted_at IS NULL AND account_name=" +
			quote(connection, snapshot.creation_account) + " FOR UPDATE");
	if (!result.ok)
		return result;
	rows = mysql_store_result(connection);
	if (!rows)
		return { false, mysql_errno(connection) };
	row = mysql_fetch_row(rows);
	const bool room = row && row[0] && strtoull(row[0], nullptr, 10) < MAX_CHARS_PER_ACCOUNT;
	mysql_free_result(rows);
	if (!room)
		return { false, ENOSPC };
	*created = true;
	return execute(connection,
		       "INSERT INTO player_data (pid,name,account_name,active) VALUES (" +
			       std::to_string(snapshot.pid) + "," + quote(connection, name->value) +
			       "," + quote(connection, snapshot.creation_account) + ",1)");
}

// A new character's opening balances, from the row its first save has just written: the
// accounting ledgers start from them.
query_result insert_opening_baselines(MYSQL *connection, int pid)
{
	const std::string from = " FROM player_data WHERE pid=" + std::to_string(pid);
	query_result result = execute(
		connection, "INSERT IGNORE INTO currency_wallet_baseline(pid,opening_copper,"
			    "opening_silver,opening_gold,opening_platinum,opening_revision) "
			    "SELECT pid,copper,silver,gold,platinum,wallet_revision" +
				    from);
	if (result.ok)
		result =
			execute(connection, "INSERT IGNORE INTO epic_balance_baseline(pid,"
					    "opening_balance,opening_revision) SELECT pid,epics,0" +
						    from);
	if (result.ok)
		result = execute(connection, "INSERT IGNORE INTO combat_frag_baseline(pid,"
					     "opening_frags,opening_revision) SELECT pid,frags,0" +
						     from);
	return result;
}

// A save captured before publication lacks the paid roots. Keep their durable
// rows and their bag subtree while applying the rest of the capture.
query_result retain_paid_creation(MYSQL *connection, const std::string &operation,
				  const item_transfer_result &receipt, player_snapshot *snapshot)
{
	if (!(snapshot->components & (PLAYER_COMPONENT_INVENTORY | PLAYER_COMPONENT_EQUIPMENT)))
		return { true, 0 };
	const auto ledger_query = execute(
		connection,
		"SELECT item_uid FROM item_ownership_ledger WHERE operation_id=UNHEX('" +
			operation + "') AND to_owner_type=1 AND to_owner_id=" +
			std::to_string(snapshot->pid) + " AND reason_type=2 AND reason_id=" +
			std::to_string(snapshot->pending_trade.payment) +
			" ORDER BY event_index FOR UPDATE");
	if (!ledger_query.ok)
		return ledger_query;
	std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> ledger(
		mysql_store_result(connection), mysql_free_result);
	if (!ledger)
		return { false, mysql_errno(connection) ? mysql_errno(connection) : EIO };
	std::unordered_set<uint64_t> purchased;
	bool root_present = false;
	while (MYSQL_ROW row = mysql_fetch_row(ledger.get()))
	{
		if (!row[0])
			return { false, EILSEQ };
		const uint64_t uid = strtoull(row[0], nullptr, 10);
		root_present |= uid == receipt.root_item_uid;
		if (!uid || !purchased.insert(uid).second)
			return { false, EILSEQ };
	}
	if (!root_present || purchased.size() != receipt.item_count)
		return { false, ESTALE };
	ledger.reset();
	const auto item_query = execute(
		connection,
		"SELECT i.id,i.obj_uid,COALESCE(i.container_id,0),o.root_item_uid "
		"FROM player_items i JOIN item_current_owner o ON o.item_uid=i.obj_uid "
		"WHERE i.pid=" +
			std::to_string(snapshot->pid) +
			" AND o.owner_type=1 AND o.owner_id=i.pid AND o.state=1 FOR UPDATE");
	if (!item_query.ok)
		return item_query;
	std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> stored(
		mysql_store_result(connection), mysql_free_result);
	if (!stored)
		return { false, mysql_errno(connection) ? mysql_errno(connection) : EIO };
	struct item_row
	{
		uint64_t id, uid, parent, root;
	};
	std::unordered_map<uint64_t, item_row> by_id;
	std::unordered_map<uint64_t, uint64_t> by_uid;
	if (mysql_num_rows(stored.get()) > PLAYER_SNAPSHOT_MAX_OBJECTS)
		return { false, E2BIG };
	while (MYSQL_ROW row = mysql_fetch_row(stored.get()))
	{
		if (!row[0] || !row[1] || !row[2] || !row[3])
			return { false, EILSEQ };
		const item_row item{ strtoull(row[0], nullptr, 10), strtoull(row[1], nullptr, 10),
				     strtoull(row[2], nullptr, 10), strtoull(row[3], nullptr, 10) };
		if (!item.id || !item.uid || !item.root || !by_id.emplace(item.id, item).second ||
		    !by_uid.emplace(item.uid, item.id).second)
			return { false, EILSEQ };
	}
	stored.reset();
	std::unordered_set<uint64_t> protected_ids;
	for (uint64_t uid : purchased)
	{
		auto item = by_uid.find(uid);
		if (item == by_uid.end())
			return { false, ESTALE };
		uint64_t id = item->second;
		for (size_t depth = 0; id && depth <= PLAYER_SNAPSHOT_MAX_DEPTH; ++depth)
		{
			auto found = by_id.find(id);
			if (found == by_id.end())
				return { false, ESTALE };
			protected_ids.insert(id);
			id = found->second.parent;
		}
		if (id)
			return { false, E2BIG };
	}
	// Retaining the bag also retains every SQL child whose foreign key names it.
	for (const auto &[id, row] : by_id)
	{
		uint64_t ancestor = row.parent;
		for (size_t depth = 0; ancestor && depth <= PLAYER_SNAPSHOT_MAX_DEPTH; ++depth)
		{
			if (protected_ids.count(ancestor))
			{
				protected_ids.insert(id);
				break;
			}
			auto found = by_id.find(ancestor);
			if (found == by_id.end())
				return { false, ESTALE };
			ancestor = found->second.parent;
		}
		if (ancestor && !protected_ids.count(ancestor))
			return { false, E2BIG };
	}
	std::unordered_set<uint64_t> protected_uids;
	for (uint64_t id : protected_ids)
		protected_uids.insert(by_id.at(id).uid);
	std::vector<player_item_snapshot> other_items;
	std::vector<int32_t> remap(snapshot->items.size(), PLAYER_SNAPSHOT_NO_PARENT);
	for (size_t index = 0; index < snapshot->items.size(); ++index)
	{
		auto item = snapshot->items[index];
		if (protected_uids.count(item.object_uid))
			continue;
		if (item.parent_index != PLAYER_SNAPSHOT_NO_PARENT)
		{
			if (item.parent_index < 0 ||
			    static_cast<size_t>(item.parent_index) >= index ||
			    remap[item.parent_index] == PLAYER_SNAPSHOT_NO_PARENT)
				return { false, ESTALE };
			item.parent_index = remap[item.parent_index];
		}
		remap[index] = static_cast<int32_t>(other_items.size());
		other_items.push_back(std::move(item));
	}
	std::unordered_set<uint64_t> already_retained;
	for (const auto &row : snapshot->retained_items.rows)
		already_retained.insert(row.source_row_id);
	// Existing captured rows already contributed to the snapshot bound. The
	// receipt can add at most one encoded item-transfer blob beyond that capture.
	if (snapshot->retained_items.bytes >
	    PLAYER_SNAPSHOT_MAX_BYTES - ITEM_TRANSFER_ITEM_BLOB_MAX_BYTES)
		return { false, E2BIG };
	snapshot->retained_items.bytes += ITEM_TRANSFER_ITEM_BLOB_MAX_BYTES;
	for (uint64_t id : protected_ids)
		if (already_retained.insert(id).second)
			snapshot->retained_items.rows.push_back({ id, by_id.at(id).root });
	snapshot->items = std::move(other_items);
	return { true, 0 };
}

// The critical writer locks inbox before player_data; use that order here too.
query_result settle_pending_trade(MYSQL *connection, player_snapshot *snapshot)
{
	const auto &tag = snapshot->pending_trade;
	constexpr char digits[] = "0123456789abcdef";
	std::string operation;
	for (uint8_t byte : tag.operation)
	{
		operation += digits[byte >> 4];
		operation += digits[byte & 15];
	}
	auto query = execute(
		connection,
		"SELECT command_hash,command_type,status,result_code=0,result_payload,payload_version FROM critical_operation_inbox "
		"WHERE operation_id=UNHEX('" +
			operation + "') FOR UPDATE");
	if (!query.ok)
		return query;
	MYSQL_RES *rows = mysql_store_result(connection);
	if (!rows)
		return { false, mysql_errno(connection) ? mysql_errno(connection) : EIO };
	MYSQL_ROW row = mysql_fetch_row(rows);
	bool valid = true, committed = false;
	bool collector_receipt = false;
	bool auction_receipt = false;
	bool auction_durable = false;
	bool auction_item_receipt = false;
	collector_command_result purchased = {};
	bool paid_creation = false;
	item_transfer_result paid_receipt{};
	if (row)
	{
		const auto *lengths = mysql_fetch_lengths(rows);
		valid = lengths && row[0] && lengths[0] == tag.command_hash.size() &&
			!memcmp(row[0], tag.command_hash.data(), tag.command_hash.size()) &&
			row[1] && row[2] && !strcmp(row[2], "1") && row[3] &&
			(!strcmp(row[3], "0") || !strcmp(row[3], "1"));
		collector_receipt = row[1] && !strcmp(row[1], "18");
		auction_receipt = row[1] && !strcmp(row[1], "7");
		auction_durable = auction_receipt && row[5] &&
				  (!strcmp(row[5], "2") || !strcmp(row[5], "3"));
		auction_item_receipt = auction_receipt && row[5] && !strcmp(row[5], "3");
		paid_creation = row[1] && !strcmp(row[1], "5");
		if (paid_creation)
		{
			valid = valid && row[5] && !strcmp(row[5], "8") && tag.payment < 0 &&
				!tag.has_cargo_effect;
			if (valid && !strcmp(row[3], "1"))
			{
				valid = row[4] &&
					item_transfer_command_decode_result(
						reinterpret_cast<const uint8_t *>(row[4]),
						lengths[4], &paid_receipt) &&
					paid_receipt.corpse_revision == tag.wallet_revision + 1;
			}
		}
		else if (valid && auction_receipt)
			valid = (tag.payment > 0 || auction_durable) && !tag.has_cargo_effect;
		else if (valid && collector_receipt)
		{
			valid = row[5] && !strcmp(row[5], "2") && tag.payment < 0 &&
				!tag.has_cargo_effect;
			if (valid && !strcmp(row[3], "1"))
				valid = row[4] &&
					collector_command_decode_result(
						reinterpret_cast<const uint8_t *>(row[4]),
						lengths[4], &purchased) &&
					purchased.record_present &&
					purchased.action == collector_action::purchase &&
					purchased.entry.beneficiary ==
						static_cast<uint32_t>(snapshot->pid) &&
					purchased.entry.price_value ==
						static_cast<uint64_t>(-tag.payment) &&
					purchased.wallet_revision == tag.wallet_revision + 1 &&
					purchased.materialized_item_id;
		}
		else if (valid)
		{
			divine_trade_result result{};
			valid = !strcmp(row[1], "19") && row[4] &&
				divine_trade_result_decode(
					reinterpret_cast<const uint8_t *>(row[4]), lengths[4],
					&result) &&
				result.pid == static_cast<uint32_t>(snapshot->pid) &&
				result.payment == tag.payment &&
				result.wallet_revision == tag.wallet_revision + 1;
		}
		committed = valid && !strcmp(row[3], "1");
	}
	mysql_free_result(rows);
	if (!valid)
		return { false, static_cast<unsigned int>(
					collector_receipt || auction_receipt ? EBADMSG : EILSEQ) };
	if (auction_receipt && committed)
	{
		// The hashed receipt binds the command; its ledger supplies the actual bid
		// delta (an own-bid increment or buy-now clamp can cost less than reserved).
		query = execute(
			connection,
			"SELECT value_delta,event_type,auction_id,item_count FROM auction_ledger WHERE operation_id=UNHEX('" +
				operation + "') AND actor_pid=" + std::to_string(snapshot->pid));
		if (!query.ok)
			return query;
		rows = mysql_store_result(connection);
		if (!rows)
			return { false, mysql_errno(connection) ? mysql_errno(connection) : EIO };
		row = mysql_fetch_row(rows);
		char *end = nullptr;
		errno = 0;
		const int64_t payment = row && row[0] ? strtoll(row[0], &end, 10) : 0;
		valid = row && row[0] && end && !*end && !errno && row[1] && row[2] && row[3];
		const bool listing = valid && !strcmp(row[1], "1");
		const bool bid = valid && (!strcmp(row[1], "2") || !strcmp(row[1], "3"));
		const bool item_claim = valid && !strcmp(row[1], "6");
		const std::string auction = valid ? row[2] : "";
		const size_t item_count = valid ? strtoul(row[3], nullptr, 10) : 0;
		valid = valid &&
			(tag.payment > 0 ?
				 (!strcmp(row[1], "5") && payment == tag.payment) :
				 (auction_durable &&
				  (listing ? payment == tag.payment :
					     (bid && payment >= tag.payment && payment <= 0) ||
						     (auction_item_receipt && item_claim &&
						      tag.payment == 0 && payment == 0))));
		mysql_free_result(rows);
		if (!valid)
			return { false, EBADMSG };
		snapshot->pending_trade.payment = payment;
		if (listing && (snapshot->components &
				(PLAYER_COMPONENT_INVENTORY | PLAYER_COMPONENT_EQUIPMENT)))
		{
			query = execute(
				connection,
				"SELECT item_uid FROM auction_item_custody WHERE auction_id=" +
					auction);
			if (!query.ok)
				return query;
			rows = mysql_store_result(connection);
			if (!rows)
				return { false,
					 mysql_errno(connection) ? mysql_errno(connection) : EIO };
			std::unordered_set<uint64_t> listed;
			while ((row = mysql_fetch_row(rows)))
				if (row[0])
					listed.insert(strtoull(row[0], nullptr, 10));
			mysql_free_result(rows);
			if (listed.empty() || listed.size() != item_count)
				return { false, EBADMSG };
			// A pre-publication save still carries the listed UIDs. It must never
			// claim them back from the auction whose receipt just committed.
			snapshot->items = item_claim_written_items(snapshot->items, listed);
		}
		if (item_claim && (snapshot->components &
				   (PLAYER_COMPONENT_INVENTORY | PLAYER_COMPONENT_EQUIPMENT)))
		{
			query = execute(
				connection,
				"SELECT pi.id,c.item_uid FROM auction_item_custody c JOIN player_items pi "
				"ON pi.obj_uid=c.item_uid AND pi.pid=" +
					std::to_string(snapshot->pid) +
					" WHERE c.auction_id=" + auction +
					" AND c.claim_pid=" + std::to_string(snapshot->pid) +
					" AND c.claim_operation_id=UNHEX('" + operation + "')");
			if (!query.ok)
				return query;
			rows = mysql_store_result(connection);
			if (!rows)
				return { false,
					 mysql_errno(connection) ? mysql_errno(connection) : EIO };
			size_t retained_count = 0;
			while ((row = mysql_fetch_row(rows)))
			{
				if (!row[0] || !row[1])
					continue;
				++retained_count;
				const uint64_t id = strtoull(row[0], nullptr, 10),
					       uid = strtoull(row[1], nullptr, 10);
				if (std::none_of(snapshot->items.begin(), snapshot->items.end(),
						 [&](const auto &item)
						 { return item.object_uid == uid; }) &&
				    std::none_of(snapshot->retained_items.rows.begin(),
						 snapshot->retained_items.rows.end(),
						 [&](const auto &item)
						 { return item.source_row_id == id; }))
				{
					snapshot->retained_items.rows.push_back({ id, uid });
					snapshot->retained_items.bytes +=
						sizeof(player_retained_item_row);
				}
			}
			mysql_free_result(rows);
			if (!retained_count || retained_count != item_count)
				return { false, EBADMSG };
		}
	}
	if (paid_creation && committed)
	{
		const auto retained =
			retain_paid_creation(connection, operation, paid_receipt, snapshot);
		if (!retained.ok)
			return retained;
	}
	if (collector_receipt && committed &&
	    (snapshot->components & (PLAYER_COMPONENT_INVENTORY | PLAYER_COMPONENT_EQUIPMENT)) &&
	    std::none_of(snapshot->items.begin(), snapshot->items.end(), [&](const auto &item)
			 { return item.object_uid == purchased.entry.uid; }) &&
	    std::none_of(snapshot->retained_items.rows.begin(), snapshot->retained_items.rows.end(),
			 [&](const auto &item)
			 { return item.source_row_id == purchased.materialized_item_id; }))
	{
		// A save captured before live delivery must not delete the newly purchased UID.
		try
		{
			snapshot->retained_items.rows.push_back(
				{ purchased.materialized_item_id, purchased.entry.uid });
			snapshot->retained_items.bytes += sizeof(player_retained_item_row);
		}
		catch (const std::bad_alloc &)
		{
			return { false, ENOMEM };
		}
	}
	const auto settled = player_snapshot_settle_trade(snapshot, committed);
	return { settled == player_snapshot_codec_result::ok,
		 static_cast<unsigned int>(
			 settled == player_snapshot_codec_result::allocation_failure ? ENOMEM :
										       EILSEQ) };
}

player_save_apply_result apply_snapshot(MYSQL *connection, const player_snapshot &captured)
{
	if (captured.pending_world_quest.present && !captured.pending_world_quest.fallback_only)
	{
		try
		{
			// Save unrelated live state first with the quest and wallet as they
			// were before completion. If the history INSERT fails, logout or
			// shutdown must not discard those unrelated changes.
			player_snapshot fallback;
			if (!player_snapshot_world_quest_fallback(captured, &fallback))
				return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
			const auto saved = apply_snapshot(connection, fallback);
			if (saved.outcome != player_save_apply_outcome::applied &&
			    saved.outcome != player_save_apply_outcome::already_applied)
				return saved;
		}
		catch (const std::bad_alloc &)
		{
			return failure(ENOMEM);
		}
	}
	std::unique_ptr<player_snapshot> revised;
	if (player_snapshot_trade_pending(captured))
	{
		try
		{
			revised = std::make_unique<player_snapshot>(captured);
		}
		catch (const std::bad_alloc &)
		{
			return failure(ENOMEM);
		}
	}
	const auto &snapshot = revised ? *revised : captured;
	if (!connection || snapshot.pid <= 0 || !snapshot.revision || !snapshot.components ||
	    (snapshot.components & ~PLAYER_CHECKPOINT_COMPONENT_ALL))
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	if (snapshot.schema_version != PLAYER_SNAPSHOT_SCHEMA_VERSION)
		return { player_save_apply_outcome::terminal_failure, 0, ENOTSUP };
	uint64_t delivered_sequence = 0;
	if (!player_snapshot_divine_delivery_sequence(snapshot, &delivered_sequence))
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };

	query_result query = execute(connection, "START TRANSACTION");
	if (!query.ok)
		return failure(query.error_code);
	std::vector<claimed_graph> claims;
	bool created = false;
	bool creation_absent = false;
	player_revision_t stored_revision = 0;
	uint64_t stored_delivery_sequence = 0, stored_wallet_revision = 0;
	bool unresolved_trade = false;
	if (revised)
	{
		query = settle_pending_trade(connection, revised.get());
		if (!query.ok && query.error_code == EILSEQ)
		{
			// Keep the stored financial projection; a terminal actor no longer
			// exists to recapture its unrelated state.
			unresolved_trade = true;
			revised->pending_trade = {};
			query = { true, 0 };
			char record[128];
			snprintf(
				record, sizeof(record),
				"player_save trade_receipt_unresolved pid=%d financial_state=retained",
				captured.pid);
			persistence_log_submit(record);
		}
	}
	if (query.ok)
		query = ensure_player_row(connection, snapshot, &created, &creation_absent,
					  &stored_revision, &stored_delivery_sequence,
					  &stored_wallet_revision);
	if (query.ok && !snapshot.creation_account.empty() && !created &&
	    stored_revision >= snapshot.revision)
	{
		// Reconcile an ambiguous first COMMIT without replaying an older level-0
		// capture over a character that has already continued into the game.
		query = execute(
			connection,
			"SELECT pd.pid FROM player_data pd JOIN currency_wallet_baseline wallet ON wallet.pid=pd.pid "
			"JOIN epic_balance_baseline epic ON epic.pid=pd.pid JOIN combat_frag_baseline combat ON combat.pid=pd.pid "
			"WHERE pd.pid=" +
				std::to_string(snapshot.pid));
		if (query.ok)
		{
			MYSQL_RES *rows = mysql_store_result(connection);
			if (!rows)
				query = { false, mysql_errno(connection) };
			else
			{
				const bool complete = mysql_fetch_row(rows) != nullptr;
				mysql_free_result(rows);
				query = { complete, complete ? 0u : static_cast<unsigned>(EILSEQ) };
			}
		}
		bool reconciled = true;
		if (query.ok && snapshot.pending_world_quest.present &&
		    !snapshot.pending_world_quest.fallback_only)
		{
			world_quest_history_match match = world_quest_history_match::absent;
			query = find_world_quest_history(connection, snapshot, &match);
			if (query.ok && match != world_quest_history_match::same)
			{
				// Equal revision can be only the committed fallback. Finish its
				// quest, but never replay it over a newer character revision.
				reconciled = false;
				if (match != world_quest_history_match::absent ||
				    stored_revision != snapshot.revision)
					query = { false, EILSEQ };
			}
		}
		if (query.ok && reconciled)
		{
			const auto rollback = execute(connection, "ROLLBACK");
			return rollback.ok ?
				       player_save_apply_result{
					       player_save_apply_outcome::already_applied,
					       stored_revision, 0
				       } :
				       failure(rollback.error_code);
		}
	}
	if (query.ok && snapshot.pending_world_quest.present &&
	    snapshot.pending_world_quest.fallback_only)
	{
		world_quest_history_match match = world_quest_history_match::absent;
		query = find_world_quest_history(connection, snapshot, &match);
		if (query.ok && match == world_quest_history_match::same)
		{
			const auto rolled_back = execute(connection, "ROLLBACK");
			return rolled_back.ok ?
				       player_save_apply_result{
					       player_save_apply_outcome::already_applied,
					       stored_revision, 0
				       } :
				       failure(rolled_back.error_code);
		}
	}
	if (query.ok && (snapshot.components & PLAYER_COMPONENT_STATUS) &&
	    delivered_sequence > stored_delivery_sequence &&
	    std::none_of(snapshot.status_integers.begin(), snapshot.status_integers.end(),
			 [](const auto &field)
			 { return field.field == player_status_field::epics; }))
		query = { false, EINVAL };
	const bool status_current = delivered_sequence >= stored_delivery_sequence;
	// A terminal save has no live actor to recapture. Preserve every other
	// component while leaving a newer committed purse untouched.
	const bool wallet_current = !unresolved_trade &&
				    snapshot.wallet_revision >= stored_wallet_revision;
	if (query.ok && snapshot.pending_world_quest.present &&
	    (!status_current || (!snapshot.pending_world_quest.fallback_only && !wallet_current)))
		query = { false, EAGAIN };
	if (query.ok && snapshot.components == PLAYER_COMPONENT_STATUS && !status_current)
	{
		const auto rolled_back = execute(connection, "ROLLBACK");
		if (!rolled_back.ok)
			return failure(rolled_back.error_code);
		return { player_save_apply_outcome::stale_revision, stored_revision, 0 };
	}
	if (query.ok)
		query = apply_components(
			connection, snapshot, &claims, status_current, wallet_current,
			unresolved_trade && captured.pending_trade.has_cargo_effect);
	if (query.ok)
		query = apply_world_quest_history(connection, snapshot);
	if (query.ok && created)
		query = insert_opening_baselines(connection, snapshot.pid);
	if (query.ok && created)
		query = execute(
			connection,
			"INSERT INTO account_characters(account_name,pid,char_name,login_count,last_login,racewar) "
			"SELECT account_name,pid,name,1,NOW(),racewar FROM player_data WHERE pid=" +
				std::to_string(snapshot.pid));
	if (query.ok)
		query = execute(connection,
				"UPDATE player_data SET save_revision=" +
					std::to_string(snapshot.revision) +
					",save_intent=" + std::to_string(snapshot.save_intent) +
					" WHERE pid=" + std::to_string(snapshot.pid));
	if (!query.ok)
	{
		player_save_apply_result result = failure(query.error_code);
		// Numeric/truncation errors name the column. Copy only a bounded SQL identifier
		// before ROLLBACK replaces mysql_error(); never publish SQL or player values.
		const char *field = mysql_errno(connection) == query.error_code ?
					    strstr(mysql_error(connection), " for column '") :
					    nullptr;
		if (field)
		{
			field += strlen(" for column '");
			const size_t length = strspn(
				field,
				"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
			if (length && length < result.failed_field.size() && field[length] == '\'')
				memcpy(result.failed_field.data(), field, length);
		}
		if (!connection_error(query.error_code))
			result.rolled_back = execute(connection, "ROLLBACK").ok;
		result.creation_not_committed = creation_absent && result.rolled_back;
		return result;
	}
	query = execute(connection, "COMMIT");
	if (!query.ok)
	{
		// A lost connection may or may not have committed. The save is a full
		// replacement, so writing it again is always safe.
		if (connection_error(query.error_code))
			return { player_save_apply_outcome::ambiguous_commit, 0, query.error_code };
		auto result = failure(query.error_code);
		result.rolled_back = execute(connection, "ROLLBACK").ok;
		result.creation_not_committed = creation_absent && result.rolled_back;
		return result;
	}
	for (const claimed_graph &claim : claims)
		item_claim_log_dupes("save_left_out", claim.owner, claim.outcome);
	return { player_save_apply_outcome::applied, snapshot.revision, 0 };
}

// Reads one unsigned value; *found is false when the query returns no row.
query_result read_value(MYSQL *connection, const std::string &sql, bool *found, uint64_t *value)
{
	*found = false;
	query_result result = execute(connection, sql);
	if (!result.ok)
		return result;
	MYSQL_RES *rows = mysql_store_result(connection);
	if (!rows)
		return { false, mysql_errno(connection) ? mysql_errno(connection) : EIO };
	if (MYSQL_ROW row = mysql_fetch_row(rows))
	{
		char *end = nullptr;
		*value = row[0] ? std::strtoull(row[0], &end, 10) : 0;
		*found = row[0] && end && !*end && !mysql_fetch_row(rows);
		if (!*found)
		{
			mysql_free_result(rows);
			return { false, EILSEQ };
		}
	}
	mysql_free_result(rows);
	return { true, 0 };
}

// Record the player's death and the corpse's eligible items as collector candidates. A
// refusal (a full catalog, a death recorded differently) leaves the corpse saved without,
// and is set in refused.
query_result enroll_collector_death(MYSQL *connection, const collector_death_snapshot &death,
				    const std::vector<player_item_snapshot> &items,
				    unsigned int *refused)
{
	std::vector<uint64_t> eligible;
	try
	{
		for (const player_item_snapshot &item : items)
			if (collector_death_item_snapshot_eligible(item))
				eligible.push_back(item.object_uid);
	}
	catch (const std::bad_alloc &)
	{
		return { false, ENOMEM };
	}
	std::sort(eligible.begin(), eligible.end());
	if (!collector_repository_enroll_death(connection, death, eligible, refused))
		return { false, errno ? static_cast<unsigned int>(errno) : EIO };
	return { true, 0 };
}

query_result write_corpse(MYSQL *connection, const corpse_snapshot &corpse,
			  std::vector<claimed_graph> *claims, unsigned int *collector_refused)
{
	bool found = false;
	uint64_t catalog_revision = 0;
	query_result result = read_value(
		connection,
		"SELECT catalog_revision FROM corpse_catalog_state WHERE state_id=1 FOR UPDATE",
		&found, &catalog_revision);
	if (!result.ok)
		return result;
	if (!found || !catalog_revision || catalog_revision == UINT64_MAX)
		return { false, EILSEQ };
	const std::string key = "player_name=" + quote(connection, corpse.player_name) +
				" AND save_id=" + std::to_string(corpse.save_id);
	uint64_t corpse_revision = 0;
	result = read_value(connection,
			    "SELECT corpse_revision FROM corpses WHERE " + key + " FOR UPDATE",
			    &found, &corpse_revision);
	if (!result.ok)
		return result;
	if (!found && corpse.remove)
		return { true, 0 };
	// The corpse's items, affects and descriptions go with its row.
	if (found && !(result = execute(connection, "DELETE FROM corpses WHERE " + key)).ok)
		return result;
	if (!corpse.remove)
	{
		std::ostringstream sql;
		sql << "INSERT INTO corpses (player_name,save_id,corpse_revision,room_vnum,"
		       "short_descr,description,name,weight,value0,value1,value2,value3,value4,"
		       "value5,value7) VALUES ("
		    << quote(connection, corpse.player_name) << ',' << corpse.save_id << ','
		    << (found ? corpse_revision + 1 : 1) << ',' << corpse.room_vnum << ','
		    << quote(connection, corpse.short_description) << ','
		    << quote(connection, corpse.description) << ','
		    << quote(connection, corpse.keywords) << ',' << corpse.weight;
		for (size_t index : { 0, 1, 2, 3, 4, 5, 7 })
			sql << ',' << corpse.values[index];
		sql << ')';
		if (!(result = execute(connection, sql.str())).ok)
			return result;
		const unsigned long long corpse_id = mysql_insert_id(connection);
		if (!corpse_id)
			return { false, EIO };
		std::vector<player_item_snapshot> written;
		if (!(result =
			      claim_graph(connection, corpse.owner, corpse.items, claims, &written))
			     .ok ||
		    !(result = insert_item_rows(connection, written, std::to_string(corpse_id),
						corpse_item_tables))
			     .ok)
			return result;
		if (!critical_operation_id_is_zero(corpse.collector_death.operation_id) &&
		    !(result = enroll_collector_death(connection, corpse.collector_death, written,
						      collector_refused))
			     .ok)
			return result;
	}
	result = execute(connection, "UPDATE corpse_catalog_state SET catalog_revision=" +
					     std::to_string(catalog_revision + 1) +
					     " WHERE state_id=1 AND catalog_revision=" +
					     std::to_string(catalog_revision));
	if (result.ok && mysql_affected_rows(connection) != 1)
		return { false, EILSEQ };
	return result;
}

// Run one corpse, saved-item or locker chest write in its own transaction, then log
// what the claims left out.
template <typename Write> player_save_apply_result apply_owner_write(MYSQL *connection, Write write)
{
	query_result query = execute(connection, "START TRANSACTION");
	if (!query.ok)
		return failure(query.error_code);
	std::vector<claimed_graph> claims;
	query = write(&claims);
	if (!query.ok)
	{
		if (!connection_error(query.error_code))
			execute(connection, "ROLLBACK");
		return failure(query.error_code);
	}
	query = execute(connection, "COMMIT");
	if (!query.ok)
	{
		// The write is a full replacement, so writing it again is safe.
		if (!connection_error(query.error_code))
			execute(connection, "ROLLBACK");
		return { connection_error(query.error_code) ?
				 player_save_apply_outcome::ambiguous_commit :
				 failure(query.error_code).outcome,
			 0, query.error_code };
	}
	for (const claimed_graph &claim : claims)
		item_claim_log_dupes("save_left_out", claim.owner, claim.outcome);
	return { player_save_apply_outcome::applied, 0, 0 };
}

player_save_apply_result apply_corpse(MYSQL *connection, const corpse_snapshot &corpse)
{
	if (!connection || corpse.owner.type != item_owner_type::corpse || !corpse.owner.id ||
	    corpse.save_id <= 0 || corpse.player_name.empty())
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	unsigned int collector_refused = 0;
	player_save_apply_result result = apply_owner_write(
		connection, [&](std::vector<claimed_graph> *claims)
		{ return write_corpse(connection, corpse, claims, &collector_refused); });
	// A corpse saved without its death says why.
	if (result.outcome == player_save_apply_outcome::applied)
		result.error_code = collector_refused;
	return result;
}

query_result write_saved_item(MYSQL *connection, const saved_item_snapshot &item,
			      std::vector<claimed_graph> *claims)
{
	const std::string key = quote(connection, item.item_key);
	query_result result = execute(connection, "DELETE FROM saved_items WHERE item_key=" + key);
	if (!result.ok || item.remove)
		return result;
	std::vector<player_item_snapshot> written;
	if (!(result = claim_graph(connection, item.owner, item.items, claims, &written)).ok)
		return result;
	return insert_item_rows(connection, written, key + "," + std::to_string(item.room_vnum),
				saved_item_tables);
}

player_save_apply_result apply_saved_item(MYSQL *connection, const saved_item_snapshot &item)
{
	if (!connection || item.owner.type != item_owner_type::room || item.item_key.empty() ||
	    (!item.remove && item.items.empty()))
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	return apply_owner_write(connection, [&](std::vector<claimed_graph> *claims)
				 { return write_saved_item(connection, item, claims); });
}

player_save_apply_result apply_shopkeeper(MYSQL *connection, const flatfile_shopkeeper_record &shop)
{
	if (!connection || !shop.mob_vnum)
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	return apply_owner_write(
		connection,
		[&](std::vector<claimed_graph> *claims)
		{
			const std::string shop_id = std::to_string(shop.shop_id);
			query_result result = execute(
				connection, "DELETE FROM shopkeepers WHERE shop_id=" + shop_id);
			if (result.ok)
				result = execute(
					connection,
					"INSERT INTO shopkeepers (shop_id,mob_vnum,room_vnum,"
					"save_time) VALUES (" +
						shop_id + "," + std::to_string(shop.mob_vnum) +
						"," + std::to_string(shop.room_vnum) +
						",FROM_UNIXTIME(NULLIF(" +
						std::to_string(shop.saved_at) + ",0)))");
			if (!result.ok)
				return result;
			const std::string keeper = std::to_string(mysql_insert_id(connection));
			for (const flatfile_shopkeeper_affect_record &affect : shop.affects)
			{
				std::ostringstream sql;
				sql << "INSERT INTO shopkeeper_affects (shopkeeper_id,type,duration,"
				       "modifier,location,bitvector1,bitvector2,bitvector3,bitvector4,"
				       "bitvector5) VALUES ("
				    << keeper << ',' << affect.type << ',' << affect.duration << ','
				    << affect.modifier << ',' << affect.location;
				for (uint64_t bitvector : affect.bitvectors)
					sql << ',' << bitvector;
				sql << ')';
				if (!(result = execute(connection, sql.str())).ok)
					return result;
			}
			std::vector<player_item_snapshot> written;
			result = claim_graph(connection,
					     { item_owner_type::shopkeeper,
					       item_shopkeeper_owner_id(shop.shop_id), 0 },
					     shop.items, claims, &written);
			return result.ok ? insert_item_rows(connection, written, keeper,
							    shopkeeper_item_tables) :
					   result;
		});
}

player_save_apply_result apply_locker_chest(MYSQL *connection, const locker_chest_snapshot &chest)
{
	if (!connection || chest.locker_id <= 0 || chest.chest_id <= 0)
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	const item_owner_identity owner = { item_owner_type::locker,
					    static_cast<uint64_t>(chest.locker_id),
					    static_cast<uint64_t>(chest.chest_id) };
	const std::string keys =
		std::to_string(chest.locker_id) + "," + std::to_string(chest.chest_id);
	return apply_owner_write(
		connection,
		[&](std::vector<claimed_graph> *claims)
		{
			query_result result =
				execute(connection,
					"DELETE FROM locker_items WHERE locker_id=" +
						std::to_string(chest.locker_id) +
						" AND chest_id=" + std::to_string(chest.chest_id));
			std::vector<player_item_snapshot> written;
			if (result.ok)
				result = claim_graph(connection, owner, chest.items, claims,
						     &written);
			return result.ok ? insert_item_rows(connection, written, keys,
							    locker_item_tables) :
					   result;
		});
}

// The locker's row and its public chest, created for a new locker.
query_result find_locker(MYSQL *connection, const locker_snapshot &locker, uint64_t *locker_id,
			 uint64_t *public_id)
{
	const std::string name = quote(connection, locker.locker_name);
	bool found = false;
	query_result result = read_value(
		connection, "SELECT id FROM lockers WHERE locker_name=" + name, &found, locker_id);
	if (result.ok && !found)
	{
		const std::string owner_pid =
			locker.owner_name.empty() ?
				"NULL" :
				"(SELECT pid FROM player_data WHERE LOWER(name)=LOWER(" +
					quote(connection, locker.owner_name) + ") LIMIT 1)";
		result = execute(
			connection,
			"INSERT INTO lockers (locker_name,owner_pid,owner_assoc_id,racewar,race) "
			"VALUES (" +
				name + ',' + owner_pid + ',' +
				(locker.owner_assoc_id > 0 ? std::to_string(locker.owner_assoc_id) :
							     "NULL") +
				',' + std::to_string(locker.racewar) + ',' +
				std::to_string(locker.race) + ')');
		*locker_id = result.ok ? mysql_insert_id(connection) : 0;
	}
	if (!result.ok)
		return result;
	if (!*locker_id)
		return { false, EIO };
	const std::string id = std::to_string(*locker_id);
	result = read_value(connection,
			    "SELECT id FROM private_chests WHERE locker_id=" + id +
				    " AND is_public=1 ORDER BY id LIMIT 1",
			    &found, public_id);
	if (result.ok && !found)
	{
		result = execute(
			connection,
			"INSERT INTO private_chests (locker_id,chest_name,is_public) VALUES (" +
				id + ",'public',1)");
		*public_id = result.ok ? mysql_insert_id(connection) : 0;
	}
	if (result.ok && !*public_id)
		return { false, EIO };
	return result;
}

player_save_apply_result apply_locker(MYSQL *connection, const locker_snapshot &locker)
{
	if (!connection || locker.locker_name.empty())
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	return apply_owner_write(
		connection,
		[&](std::vector<claimed_graph> *claims)
		{
			uint64_t locker_id = 0, public_id = 0;
			query_result result =
				find_locker(connection, locker, &locker_id, &public_id);
			const std::string keys =
				std::to_string(locker_id) + "," + std::to_string(public_id);
			// Rows written before public chests existed have no chest_id.
			if (result.ok)
				result = execute(connection,
						 "DELETE FROM locker_items WHERE locker_id=" +
							 std::to_string(locker_id) +
							 " AND (chest_id IS NULL OR chest_id=" +
							 std::to_string(public_id) + ")");
			std::vector<player_item_snapshot> written;
			if (result.ok)
				result = claim_graph(connection,
						     { item_owner_type::locker, locker_id,
						       public_id },
						     locker.items, claims, &written);
			return result.ok ? insert_item_rows(connection, written, keys,
							    locker_item_tables) :
					   result;
		});
}

player_save_apply_result apply_log_entry(MYSQL *connection, const log_entry_snapshot &entry)
{
	if (!connection || entry.kind.empty())
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	const query_result result = execute(
		connection,
		"INSERT INTO log_entries (date,kind,ip_address,pid,player_name,zone_number,"
		"room_vnum,message) VALUES (FROM_UNIXTIME(" +
			std::to_string(entry.logged_at) + ")," + quote(connection, entry.kind) +
			',' + quote(connection, entry.ip_address) + ',' +
			std::to_string(entry.pid) + ',' + quote(connection, entry.player_name) +
			',' + std::to_string(entry.zone_number) + ',' +
			std::to_string(entry.room_vnum) + ',' + quote(connection, entry.message) +
			')');
	if (!result.ok)
		return failure(result.error_code);
	return { player_save_apply_outcome::applied, 0, 0 };
}

player_save_apply_result apply_sql_work(MYSQL *connection, const sql_work &work,
					bool retry_ambiguous_commit = false)
{
	query_result query = execute(connection, "START TRANSACTION");
	if (!query.ok)
		return failure(query.error_code);
	if (const unsigned int error_code = work(connection))
	{
		if (!connection_error(error_code))
			execute(connection, "ROLLBACK");
		return failure(error_code);
	}
	query = execute(connection, "COMMIT");
	if (query.ok)
		return { player_save_apply_outcome::applied, 0, 0 };
	if (connection_error(query.error_code))
		return { retry_ambiguous_commit ? player_save_apply_outcome::ambiguous_commit :
						  player_save_apply_outcome::terminal_failure,
			 0, query.error_code };
	execute(connection, "ROLLBACK");
	return failure(query.error_code);
}

player_save_apply_result apply_bank_delta(MYSQL *connection, const bank_delta_snapshot &bank)
{
	if (!connection || bank.account_name.empty())
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	static constexpr std::array<const char *, 4> columns = { "bank_copper", "bank_silver",
								 "bank_gold", "bank_platinum" };
	std::ostringstream sql;
	sql << "INSERT INTO account_banks (account_name,racewar,bank_copper,bank_silver,bank_gold,"
	       "bank_platinum) VALUES ("
	    << quote(connection, bank.account_name) << ',' << bank.racewar;
	for (int64_t amount : bank.delta)
		sql << ',' << std::max<int64_t>(amount, 0);
	sql << ") ON DUPLICATE KEY UPDATE bank_revision=bank_revision+1";
	// The columns are unsigned: a debit subtracts, so one the row cannot cover fails.
	for (size_t index = 0; index < columns.size(); ++index)
		if (bank.delta[index] > 0)
			sql << ',' << columns[index] << '=' << columns[index] << '+'
			    << bank.delta[index];
		else if (bank.delta[index] < 0)
			sql << ',' << columns[index] << '=' << columns[index] << '-'
			    << -bank.delta[index];
	// Boot refuses a bank without an opening baseline, so the delta that creates the
	// row writes one from it, as a new character's first save does.
	const std::string baseline =
		"INSERT IGNORE INTO currency_bank_baseline(bank_id,opening_copper,opening_silver,"
		"opening_gold,opening_platinum,opening_revision) SELECT id,bank_copper,bank_silver,"
		"bank_gold,bank_platinum,bank_revision FROM account_banks WHERE account_name=" +
		quote(connection, bank.account_name) +
		" AND racewar=" + std::to_string(bank.racewar);
	// A delta written twice pays twice. In a transaction, a connection lost before
	// the commit leaves nothing written, so the retry is safe; a commit whose outcome
	// is unknown is reported instead of retried.
	return apply_sql_work(connection,
			      [&](MYSQL *transaction)
			      {
				      const unsigned int error_code =
					      execute(transaction, sql.str()).error_code;
				      return error_code ? error_code :
							  execute(transaction, baseline).error_code;
			      });
}

template <typename Apply> player_save_apply_result apply_with_pool(Apply apply)
{
	MYSQL *connection = sql_pool_acquire();
	if (!connection)
		return { player_save_apply_outcome::retryable_failure, 0, ETIMEDOUT };
	const player_save_apply_result applied = apply(connection);
	if (applied.outcome == player_save_apply_outcome::ambiguous_commit ||
	    connection_error(applied.error_code))
		connection = sql_pool_replace_connection(connection);
	sql_pool_release(connection);
	return applied;
}
} // namespace

bool player_snapshot_repository_write_cargo_effect(MYSQL *connection, int32_t pid,
						   const player_affect_snapshot &effect)
{
	if (!connection || pid <= 0 || effect.type != PLAYER_TRADE_CARGO_AFFECT ||
	    effect.modifier < 0)
	{
		errno = EINVAL;
		return false;
	}
	player_snapshot image{};
	image.pid = pid;
	image.affects.push_back(effect);
	auto result = apply_affects(connection, image, true);
	if (!result.ok)
		errno = result.error_code;
	return result.ok;
}

bool player_snapshot_repository_write_pets(MYSQL *connection, const player_snapshot &snapshot)
{
	if (!connection || snapshot.pid <= 0)
		return false;
	std::vector<claimed_graph> claims;
	if (!apply_pets(connection, snapshot, &claims).ok)
		return false;
	for (const claimed_graph &claim : claims)
		item_claim_log_dupes("save_left_out", claim.owner, claim.outcome);
	return true;
}

player_save_apply_result player_snapshot_repository_apply(MYSQL *connection,
							  const player_snapshot &snapshot)
{
	return apply_snapshot(connection, snapshot);
}

player_save_apply_result player_snapshot_repository_apply_from_pool(const player_snapshot &snapshot,
								    void * /*context*/)
{
	return apply_with_pool([&](MYSQL *connection)
			       { return apply_snapshot(connection, snapshot); });
}

player_save_apply_result corpse_snapshot_repository_apply(MYSQL *connection,
							  const corpse_snapshot &corpse)
{
	return apply_corpse(connection, corpse);
}

player_save_apply_result corpse_snapshot_repository_apply_from_pool(const corpse_snapshot &corpse)
{
	return apply_with_pool([&](MYSQL *connection) { return apply_corpse(connection, corpse); });
}

player_save_apply_result
shopkeeper_snapshot_repository_apply(MYSQL *connection, const flatfile_shopkeeper_record &shop)
{
	return apply_shopkeeper(connection, shop);
}

player_save_apply_result
shopkeeper_snapshot_repository_apply_from_pool(const flatfile_shopkeeper_record &shop)
{
	return apply_with_pool([&](MYSQL *connection)
			       { return apply_shopkeeper(connection, shop); });
}

player_save_apply_result saved_item_snapshot_repository_apply(MYSQL *connection,
							      const saved_item_snapshot &item)
{
	return apply_saved_item(connection, item);
}

player_save_apply_result
saved_item_snapshot_repository_apply_from_pool(const saved_item_snapshot &item)
{
	return apply_with_pool([&](MYSQL *connection)
			       { return apply_saved_item(connection, item); });
}

player_save_apply_result locker_chest_snapshot_repository_apply(MYSQL *connection,
								const locker_chest_snapshot &chest)
{
	return apply_locker_chest(connection, chest);
}

player_save_apply_result
locker_chest_snapshot_repository_apply_from_pool(const locker_chest_snapshot &chest)
{
	return apply_with_pool([&](MYSQL *connection)
			       { return apply_locker_chest(connection, chest); });
}

player_save_apply_result locker_snapshot_repository_apply(MYSQL *connection,
							  const locker_snapshot &locker)
{
	return apply_locker(connection, locker);
}

player_save_apply_result locker_snapshot_repository_apply_from_pool(const locker_snapshot &locker)
{
	return apply_with_pool([&](MYSQL *connection) { return apply_locker(connection, locker); });
}

player_save_apply_result log_entry_repository_apply(MYSQL *connection,
						    const log_entry_snapshot &entry)
{
	return apply_log_entry(connection, entry);
}

player_save_apply_result log_entry_repository_apply_from_pool(const log_entry_snapshot &entry)
{
	return apply_with_pool([&](MYSQL *connection)
			       { return apply_log_entry(connection, entry); });
}

player_save_apply_result sql_work_repository_apply(MYSQL *connection, const sql_work &work)
{
	if (!connection || !work)
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	return apply_sql_work(connection, work);
}

player_save_apply_result sql_work_repository_apply_from_pool(const sql_work &work,
							     bool retry_ambiguous_commit)
{
	if (!work)
		return { player_save_apply_outcome::terminal_failure, 0, EINVAL };
	return apply_with_pool(
		[&](MYSQL *connection)
		{ return apply_sql_work(connection, work, retry_ambiguous_commit); });
}

player_save_apply_result bank_delta_repository_apply(MYSQL *connection,
						     const bank_delta_snapshot &bank)
{
	return apply_bank_delta(connection, bank);
}

player_save_apply_result bank_delta_repository_apply_from_pool(const bank_delta_snapshot &bank)
{
	return apply_with_pool([&](MYSQL *connection)
			       { return apply_bank_delta(connection, bank); });
}

unsigned int sql_execute(MYSQL *connection, const std::string &statement)
{
	if (const unsigned int error_code = execute(connection, statement).error_code)
		return error_code;
	// A statement that returns rows must still be drained.
	if (MYSQL_RES *result = mysql_store_result(connection))
		mysql_free_result(result);
	return mysql_errno(connection);
}

unsigned int sql_select(MYSQL *connection, const std::string &query, sql_rows *rows)
{
	if (const unsigned int error_code = execute(connection, query).error_code)
		return error_code;
	MYSQL_RES *result = mysql_store_result(connection);
	if (!result)
		return mysql_errno(connection);
	const unsigned int width = mysql_num_fields(result);
	try
	{
		rows->reserve(rows->size() + mysql_num_rows(result));
		while (MYSQL_ROW row = mysql_fetch_row(result))
		{
			const unsigned long *lengths = mysql_fetch_lengths(result);
			sql_row copied;
			copied.fields.reserve(width);
			for (unsigned int index = 0; index < width; ++index)
				if (row[index])
					copied.fields.emplace_back(std::in_place, row[index],
								   lengths[index]);
				else
					copied.fields.emplace_back();
			rows->push_back(std::move(copied));
		}
	}
	catch (const std::bad_alloc &)
	{
		mysql_free_result(result);
		return ENOMEM;
	}
	mysql_free_result(result);
	return 0;
}
