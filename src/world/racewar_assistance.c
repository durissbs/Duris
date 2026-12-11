/****************************************************************************
 *
 *  File: racewar_assistance.c                                  Part of Duris
 *  Usage: Phase 3 adaptive faction assistance, runtime authority
 *
 *  Additions since 2025 by the Duris maintainers are public domain
 *    (Unlicense, see LICENSE)
 *
 *  The hourly scorer (scripts/racewar_phase3_publish.py) publishes one
 *  immutable decision per hour into racewar_score. The game reads only the
 *  latest row of the running season and grants nothing unless that row is
 *  fresh, available and of the current policy revision. Every benefit has its
 *  own property under the global kill switch racewar.assist.enabled; all
 *  default off.
 *
 ****************************************************************************/

#include "world/racewar_assistance.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/prototypes.h"
#include "core/utils.h"
#include "sql/sql.h"
#include "sql/sql_async.h"

static racewar_assistance_decision current_decision = {};

// A staff override replaces the published tier until cleared or a new season. It is
// stored in racewar_assist_override and reloaded with every refresh.
static bool override_set = false;
static int override_tier = 0;
static uint64_t override_epoch = 0;
// A local change wins over reads that may predate its queued write.
static time_t override_changed_at = 0;

static bool assist_enabled(void)
{
	return get_property("racewar.assist.enabled", 0) == 1;
}

int racewar_assistance_signed_tier(void)
{
	if (!assist_enabled())
		return 0;
	const uint64_t epoch = sql_season_epoch();
	if (override_set)
		return override_epoch == epoch ? override_tier : 0;
	return racewar_assistance_decision_tier(current_decision, epoch, time(nullptr));
}

static const char *benefit_property(racewar_benefit benefit)
{
	switch (benefit)
	{
	case racewar_benefit::land:
		return "racewar.assist.land";
	case racewar_benefit::naval:
		return "racewar.assist.naval";
	case racewar_benefit::epics:
		return "racewar.assist.epics";
	case racewar_benefit::cargo:
		return "racewar.assist.cargo";
	case racewar_benefit::repair:
		return "racewar.assist.repair";
	}
	return nullptr;
}

int racewar_assistance_tier(int side, racewar_benefit benefit)
{
	const int signed_tier = racewar_assistance_signed_tier();
	if (!signed_tier || get_property(benefit_property(benefit), 0) != 1)
		return 0;
	// Purchases need the scorer's economic eligibility, which it keeps false until
	// production validation; population-only grants never carry economics.
	if ((benefit == racewar_benefit::cargo || benefit == racewar_benefit::repair) &&
	    (override_set || !current_decision.economic_eligible ||
	     current_decision.population_only))
		return 0;
	return racewar_assistance::faction_tier(side, signed_tier);
}

racewar_assistance::benefits racewar_assistance_rates(P_char ch, racewar_benefit benefit)
{
	if (!ch || IS_NPC(ch) || IS_TRUSTED(ch))
		return {};
	return racewar_assistance::defaults(racewar_assistance_tier(GET_RACEWAR(ch), benefit));
}

// Who is acting. Mortals act for their side; an NPC under anyone's control,
// a trap's caster, or anything else whose ownership is unclear gets nothing.
// Hometown residents, guards and protectors defend a faction: fighting them is
// racewar, not PvE, so they are never assisted against.
static racewar_assistance::actor classify(P_char ch)
{
	using racewar_assistance::actor;
	if (IS_SET(ch->runtime_flags, CHAR_RFLAG_TRAP_CASTER))
		return actor::unknown;
	if (IS_PC(ch))
		return IS_TRUSTED(ch) ? actor::unknown : actor::mortal;
	if (ch->desc || GET_MASTER(ch) || IS_AFFECTED(ch, AFF_CHARM) ||
	    (ch->following && !IS_NPC(ch->following)))
		return actor::controlled_npc;
	if (IS_GUARD(ch) || IS_SET(ch->specials.act, ACT_PROTECTOR) ||
	    (ch->in_room >= 0 && IS_HOMETOWN(ch->in_room)))
		return actor::unknown;
	return actor::natural_npc;
}

double racewar_assistance_damage(P_char ch, P_char victim, double dam)
{
	if (!ch || !victim || ch == victim || dam <= 0)
		return dam;
	const int signed_tier = racewar_assistance_signed_tier();
	if (!signed_tier)
		return dam;
	// Boarding fights on a ship are naval; everything else is land.
	const racewar_benefit benefit = ch->in_room >= 0 && IS_SHIP_ROOM(ch->in_room) ?
						racewar_benefit::naval :
						racewar_benefit::land;
	const int side = racewar_assistance::assisted_faction(signed_tier);
	const int tier = racewar_assistance_tier(side, benefit);
	if (!tier)
		return dam;
	return racewar_assistance::damage(dam, classify(ch), classify(victim),
					  IS_PC(ch) ? GET_RACEWAR(ch) : 0,
					  IS_PC(victim) ? GET_RACEWAR(victim) : 0, side, tier,
					  racewar_assistance::defaults(tier));
}

const racewar_assistance_decision &racewar_assistance_current(void)
{
	return current_decision;
}

void racewar_assistance_set_for_tests(const racewar_assistance_decision &decision)
{
	current_decision = decision;
	override_set = false;
}

void racewar_assistance_refresh_event(P_char, P_char, P_obj, void *)
{
	const uint64_t epoch = sql_season_epoch();
	char query[320];
	// The latest row decides even when malformed: a bad row revokes the grant
	// rather than letting an older, still fresh row speak for it.
	snprintf(query, sizeof(query),
		 "SELECT UNIX_TIMESTAMP(hour_start),"
		 "IF(JSON_VALID(domains),JSON_EXTRACT(domains,'$.phase3'),NULL) "
		 "FROM racewar_score WHERE season_epoch=%llu ORDER BY hour_start DESC LIMIT 1",
		 static_cast<unsigned long long>(epoch));
	sql_read(
		query,
		[epoch](bool ok, const sql_rows &rows)
		{
			if (!ok)
			{
				// Keep the last decision: it expires on its own after two hours.
				return;
			}
			racewar_assistance_decision decision = {};
			// The latest row decides. A row without Phase 3 data revokes the grant
			// rather than falling back to an older one.
			if (!rows.empty() && rows.front()[0] &&
			    !racewar_assistance_parse(rows.front()[1], epoch,
						      atoll(rows.front()[0]), &decision))
				decision = {};
			decision.epoch = epoch;
			if (decision.tier != current_decision.tier ||
			    decision.available != current_decision.available ||
			    decision.loaded != current_decision.loaded)
				logit(LOG_STATUS,
				      "RACEWAR ASSIST: decision hour %lld tier %d available %d loaded %d",
				      static_cast<long long>(decision.hour), decision.tier,
				      decision.available, decision.loaded);
			current_decision = decision;
		});
	// The staff override is durable: every server and every boot reads the same row.
	sql_read("SELECT season_epoch,tier,set_by FROM racewar_assist_override WHERE id=1",
		 [](bool ok, const sql_rows &rows)
		 {
			 if (!ok || time(nullptr) - override_changed_at < 120)
				 return;
			 const bool set = !rows.empty() && rows.front()[0] && rows.front()[1];
			 const uint64_t season = set ? strtoull(rows.front()[0], nullptr, 10) : 0;
			 const int tier = set ? atoi(rows.front()[1]) : 0;
			 if (set != override_set || season != override_epoch ||
			     tier != override_tier)
				 logit(LOG_STATUS,
				       "RACEWAR ASSIST: override %s (tier %d, season %llu, by %s)",
				       set ? "active" : "none", tier,
				       static_cast<unsigned long long>(season),
				       set && rows.front()[2] ? rows.front()[2] : "-");
			 override_set = set && tier >= -4 && tier <= 4;
			 override_epoch = season;
			 override_tier = override_set ? tier : 0;
		 });
}

static const char *side_name(int signed_tier)
{
	return signed_tier > 0 ? "Good" : signed_tier < 0 ? "Evil" : "neither side";
}

void racewar_assistance_staff(P_char ch, const char *argument)
{
	char verb[MAX_INPUT_LENGTH], value[MAX_INPUT_LENGTH];
	argument = one_argument(argument, verb);
	one_argument(argument, value);
	if (!*verb)
	{
		const int live = racewar_assistance_signed_tier();
		send_to_char_f(ch,
			       "Assistance: %s; live tier %d for %s%s.\r\n"
			       "Switches: land %d, naval %d, epics %d, cargo %d, repair %d, "
			       "bartender %d.\r\n",
			       assist_enabled() ? "&+Genabled&n" : "&+Rdisabled&n", abs(live),
			       side_name(live), override_set ? " (&+Ystaff override&n)" : "",
			       get_property("racewar.assist.land", 0),
			       get_property("racewar.assist.naval", 0),
			       get_property("racewar.assist.epics", 0),
			       get_property("racewar.assist.cargo", 0),
			       get_property("racewar.assist.repair", 0),
			       get_property("racewar.bartender.enabled", 0));
		return;
	}
	if (GET_LEVEL(ch) < GREATER_G || str_cmp(verb, "override"))
	{
		send_to_char("Usage: world racewar override <-4..4|clear>\r\n", ch);
		return;
	}
	if (!str_cmp(value, "clear"))
	{
		if (!sql_queue("DELETE FROM racewar_assist_override WHERE id=1"))
		{
			send_to_char("The override could not be saved; nothing changed.\r\n", ch);
			return;
		}
		override_set = false;
		override_changed_at = time(nullptr);
		wizlog(GET_LEVEL(ch), "%s cleared the racewar assistance override.", GET_NAME(ch));
		logit(LOG_WIZ, "RACEWAR ASSIST: %s cleared the override", GET_NAME(ch));
		send_to_char("Override cleared: the published decision applies.\r\n", ch);
		return;
	}
	char *end = nullptr;
	const long tier = *value ? strtol(value, &end, 10) : 99;
	if (!end || *end || tier < -4 || tier > 4)
	{
		send_to_char("Usage: world racewar override <-4..4|clear>\r\n", ch);
		return;
	}
	const uint64_t epoch = sql_season_epoch();
	if (!sql_queue("REPLACE INTO racewar_assist_override(id,season_epoch,tier,set_by) "
		       "VALUES(1,%llu,%ld,'%s')",
		       static_cast<unsigned long long>(epoch), tier, GET_NAME(ch)))
	{
		send_to_char("The override could not be saved; nothing changed.\r\n", ch);
		return;
	}
	override_set = true;
	override_tier = static_cast<int>(tier);
	override_epoch = epoch;
	override_changed_at = time(nullptr);
	wizlog(GET_LEVEL(ch), "%s set the racewar assistance override to tier %ld for %s.",
	       GET_NAME(ch), labs(tier), side_name(static_cast<int>(tier)));
	logit(LOG_WIZ, "RACEWAR ASSIST: %s set override tier %ld", GET_NAME(ch), tier);
	send_to_char_f(ch,
		       "Override set: tier %ld for %s until cleared or the season resets. "
		       "Cargo and repair discounts stay off under an override.\r\n",
		       labs(tier), side_name(static_cast<int>(tier)));
}

void racewar_assistance_public(P_char ch)
{
	const int signed_tier = racewar_assistance_signed_tier();
	const int side = racewar_assistance::assisted_faction(signed_tier);
	if (!side)
	{
		send_to_char("&+WRacewar balance&n: no faction is receiving assistance now.\r\n",
			     ch);
		return;
	}
	send_to_char_f(ch, "&+WRacewar balance&n: %s is receiving tier %d assistance.\r\n",
		       side_name(signed_tier), abs(signed_tier));
	const auto show = [&](racewar_benefit benefit, const char *label, int percent)
	{
		if (racewar_assistance_tier(side, benefit) && percent)
			send_to_char_f(ch, "  %-36s %d%%\r\n", label, percent);
	};
	const auto rates = racewar_assistance::defaults(abs(signed_tier));
	show(racewar_benefit::land, "Damage against creatures", rates.damage);
	show(racewar_benefit::land, "Protection from creatures", rates.protection);
	show(racewar_benefit::naval, "Ship damage against NPC ships", rates.damage);
	show(racewar_benefit::naval, "Ship protection from NPC ships", rates.protection);
	show(racewar_benefit::epics, "Extra epics from epic stones", rates.epics);
	show(racewar_benefit::cargo, "Cargo purchase discount", rates.cargo);
	show(racewar_benefit::repair, "Ship repair discount", rates.repair);
}
