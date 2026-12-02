// Boon system for DurisMUD.
// Redmine Ticket #577 by Seif
// Created April 2011 - Venthix

// TODO:
// in addition to the debug's setup some real logging incase someone completes a boon
//   and gets an error message to contact an imm because the db wouldn't update or
//   create.
// make automatic random boon engine
// finish boon command random controller
// the boon shop
// Add live boon listings to the website.

// To add new boon types or options:
// Add the define to boon.h
// Update boon_types or boon_options with the appropriate messages
// Update boon_data to include the new type or option
// Update parse_boon_args if special circumstances require, especially
//   if the bonus or criteria arguments require words instead of numbers.
// Update validate_boon_data with appropriate checks
// Update check_boon_completion
// Update boon_notify
// If you want it to be included in the random generator instead of only
//   being manually added, update the random_std array to include the new
//   boon_data array number.

#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <limits>
#include <string>
#include <time.h>
using namespace std;

#include "core/prototypes.h"
#include "core/structs.h"
#include "cmd/interp.h"
#include "core/utility.h"
#include "core/utils.h"
#include "guild/assocs.h"
#include "economy/auction_houses.h"
#include "economy/boon.h"
#include "economy/divine_boon_runtime.h"
#include "economy/boon_reward_transaction.h"
#include "world/buildings.h"
#include "combat/ctf.h"
#include "economy/currency_transaction.h"
#include "world/epic.h"
#include "guild/guildhall.h"
#include "economy/nexus_stones.h"
#include "magic/spells.h"
#include "sql/sql.h"
#include "sql/sql_async.h"
#include "sql/sql_player.h"

extern P_desc descriptor_list;
extern P_room world;
extern Skill skills[];
extern struct race_names race_names_table[];
extern P_index mob_index;
extern P_index obj_index;
extern const struct attr_names_struct attr_names[];
extern int top_of_zone_table;
extern struct zone_data *zone_table;
extern const flagDef affected1_bits[];
extern const flagDef affected2_bits[];
extern const flagDef affected3_bits[];
extern const flagDef affected4_bits[];
extern const flagDef affected5_bits[];
extern long new_exp_table[]; // Arih: Fixed type mismatch bug - was int, should be long
extern struct ctfData ctfdata[];

// Max_btype + 1 since we have a null ender.
struct boon_types_struct boon_types[MAX_BTYPE + 1] = { { "none", "No bonus exists" },
						       { "expm", "Gain %d%% bonus to exp" },
						       { "exp", "Gain exp" },
						       { "epic", "Gain %d epics" },
						       { "cash", "Receive %s" },
						       { "level", "Gain a level" },
						       { "power", "Gain the power of '%s'" },
						       { "spell", "Gain the spell '%s'" },
						       { "stat", "Notch the %s attribute" },
						       { "stats",
							 "Notch %d attributes of your choice" },
						       { "point", "Receive %d boon points" },
						       { "item", "Receive '%s'" },
						       {} };

struct boon_options_struct boon_options[] = {
	// RACE		DESC					PROGRESS
	{ "none", "from the zone %s&n.", 0 },
	{ "zone", "when you complete the zone %s&n.", 0 },
	{ "level", "when you obtain level %d.", 0 },
	{ "mob", "when you kill %d %s&n(s).", 1 },
	{ "race", "when you kill %d %s&n(s).", 1 },
	{ "frag", "when you receive a %.2f frag or better.", 0 },
	{ "frags", "when you obtain %.2f frags.", 1 },
	{ "guildhall", "when you sack the %s&n guildhall.", 0 },
	{ "outpost", "when you capture the %s&n outpost.", 0 },
	{ "nexus", "when you capture the %s&n nexus.", 0 },
	{ "cargo", "when you sell %d cargo.", 0 },
	{ "auction", "when you auction %d equipment.", 0 },
	{ "ctf", "when you capture the CTF flag # %d.", 0 },
	{ "ctfb", "when you capture the CTF flag # %d.", 0 },
	{}
};

static void boon_mob_label(int criteria2, char *buf, size_t len, int for_list);
static void boon_race_label(int criteria2, char *buf, size_t len);

struct cash_boon_context
{
	int boon_id;
	int cash;
};

static void cash_boon_committed(P_char ch, bool committed,
				const currency_command_result & /*result*/,
				unsigned int /*error_code*/, const uint8_t *raw_context,
				size_t context_size)
{
	if (!ch || context_size != sizeof(cash_boon_context))
		return;
	cash_boon_context context = {};
	memcpy(&context, raw_context, sizeof(context));
	if (!committed)
	{
		logit(LOG_DEBUG, "Cash boon bank transaction rejected for pid %d", GET_PID(ch));
		if (insert_money_pickup(GET_PID(ch), context.cash))
			send_to_char("Your cash boon is waiting at the auction house instead.\r\n",
				     ch);
		else
			send_to_char(
				"Your cash boon could not be deposited. Please contact staff.\r\n",
				ch);
		return;
	}
	send_to_char_f(ch, "Your bank receives a deposit of %s&n.\r\n", coin_stringv(context.cash));
}

// level 0 means it can be randomly set, otherwise manually by the listed level.
// Can make more randomly set once the data_validation is updated so we don't end
// up with crazy bonuses for easy accomplishments.
struct boon_data_struct boon_data[] = {
	// Type         Option        Level Requirement
	{ BTYPE_EXPM, BOPT_NONE, 0 }, // 0
	{ BTYPE_EXPM, BOPT_RACE, 0 },
	{ BTYPE_EXPM, BOPT_MOB, 0 },
	{ BTYPE_EXP, BOPT_ZONE, 0 },
	{ BTYPE_EXP, BOPT_MOB, 0 },
	{ BTYPE_EXP, BOPT_FRAG, 0 },
	{ BTYPE_EXP, BOPT_FRAGS, 0 }, // 6
	{ BTYPE_EXP, BOPT_LEVEL, 0 },
	{ BTYPE_EXP, BOPT_OP, 0 },
	{ BTYPE_EXP, BOPT_NEXUS, 0 },
	{ BTYPE_EXP, BOPT_CTF, 0 },
	{ BTYPE_EXP, BOPT_CTFB, 0 },
	{ BTYPE_EPIC, BOPT_ZONE, 0 },
	{ BTYPE_EPIC, BOPT_MOB, 0 }, // 11
	{ BTYPE_EPIC, BOPT_RACE, GREATER_G },
	{ BTYPE_EPIC, BOPT_FRAG, 0 },
	{ BTYPE_EPIC, BOPT_FRAGS, 0 },
	{ BTYPE_EPIC, BOPT_LEVEL, GREATER_G },
	{ BTYPE_EPIC, BOPT_OP, 0 }, // 16
	{ BTYPE_EPIC, BOPT_NEXUS, 0 },
	{ BTYPE_EPIC, BOPT_CTF, 0 },
	{ BTYPE_EPIC, BOPT_CTFB, 0 },
	{ BTYPE_CASH, BOPT_ZONE, 0 },
	{ BTYPE_CASH, BOPT_MOB, 0 },
	{ BTYPE_CASH, BOPT_RACE, GREATER_G },
	{ BTYPE_CASH, BOPT_FRAG, 0 }, // 21
	{ BTYPE_CASH, BOPT_FRAGS, 0 },
	{ BTYPE_CASH, BOPT_LEVEL, GREATER_G },
	{ BTYPE_CASH, BOPT_OP, 0 },
	{ BTYPE_CASH, BOPT_NEXUS, 0 },
	{ BTYPE_CASH, BOPT_CTF, 0 },
	{ BTYPE_CASH, BOPT_CTFB, 0 },
	{ BTYPE_LEVEL, BOPT_ZONE, GREATER_G }, // 26
	{ BTYPE_LEVEL, BOPT_MOB, GREATER_G },
	{ BTYPE_LEVEL, BOPT_RACE, GREATER_G },
	{ BTYPE_LEVEL, BOPT_FRAG, FORGER },
	{ BTYPE_LEVEL, BOPT_FRAGS, FORGER },
	{ BTYPE_LEVEL, BOPT_OP, FORGER }, // 31
	{ BTYPE_LEVEL, BOPT_NEXUS, FORGER },
	{ BTYPE_LEVEL, BOPT_CTF, FORGER },
	{ BTYPE_LEVEL, BOPT_CTFB, FORGER },
	{ BTYPE_POWER, BOPT_ZONE, GREATER_G },
	{ BTYPE_POWER, BOPT_MOB, GREATER_G },
	{ BTYPE_POWER, BOPT_FRAG, GREATER_G },
	{ BTYPE_POWER, BOPT_FRAGS, GREATER_G }, // 36
	{ BTYPE_POWER, BOPT_OP, GREATER_G },
	{ BTYPE_POWER, BOPT_NEXUS, GREATER_G },
	{ BTYPE_POWER, BOPT_CTF, GREATER_G },
	{ BTYPE_POWER, BOPT_CTFB, GREATER_G },
	{ BTYPE_SPELL, BOPT_ZONE, GREATER_G },
	{ BTYPE_SPELL, BOPT_MOB, GREATER_G },
	{ BTYPE_SPELL, BOPT_FRAG, GREATER_G }, // 41
	{ BTYPE_SPELL, BOPT_FRAGS, GREATER_G },
	{ BTYPE_SPELL, BOPT_OP, GREATER_G },
	{ BTYPE_SPELL, BOPT_NEXUS, GREATER_G },
	{ BTYPE_SPELL, BOPT_CTF, GREATER_G },
	{ BTYPE_SPELL, BOPT_CTFB, GREATER_G },
	{ BTYPE_STAT, BOPT_ZONE, FORGER },
	{ BTYPE_STAT, BOPT_MOB, FORGER }, // 46
	{ BTYPE_STAT, BOPT_FRAG, FORGER },
	{ BTYPE_STAT, BOPT_FRAGS, FORGER },
	{ BTYPE_STAT, BOPT_OP, FORGER },
	{ BTYPE_STAT, BOPT_NEXUS, FORGER },
	{ BTYPE_STAT, BOPT_CTF, FORGER },
	{ BTYPE_STAT, BOPT_CTFB, FORGER },
	{ BTYPE_STATS, BOPT_ZONE, FORGER }, // 51
	{ BTYPE_STATS, BOPT_MOB, FORGER },
	{ BTYPE_STATS, BOPT_FRAG, FORGER },
	{ BTYPE_STATS, BOPT_FRAGS, FORGER },
	{ BTYPE_STATS, BOPT_OP, FORGER },
	{ BTYPE_STATS, BOPT_NEXUS, FORGER }, // 56
	{ BTYPE_STATS, BOPT_CTF, FORGER },
	{ BTYPE_STATS, BOPT_CTFB, FORGER },
	{ BTYPE_POINT, BOPT_ZONE, GREATER_G },
	{ BTYPE_POINT, BOPT_MOB, GREATER_G },
	{ BTYPE_POINT, BOPT_RACE, GREATER_G },
	{ BTYPE_POINT, BOPT_FRAG, GREATER_G },
	{ BTYPE_POINT, BOPT_FRAGS, GREATER_G }, // 61
	{ BTYPE_POINT, BOPT_LEVEL, GREATER_G },
	{ BTYPE_POINT, BOPT_OP, GREATER_G },
	{ BTYPE_POINT, BOPT_NEXUS, GREATER_G },
	{ BTYPE_POINT, BOPT_CTF, GREATER_G },
	{ BTYPE_POINT, BOPT_CTFB, GREATER_G },
	{ BTYPE_ITEM, BOPT_ZONE, GREATER_G },
	{ BTYPE_ITEM, BOPT_MOB, GREATER_G },
	{ BTYPE_ITEM, BOPT_RACE, GREATER_G },
	{ BTYPE_ITEM, BOPT_FRAG, GREATER_G },
	{ BTYPE_ITEM, BOPT_FRAGS, GREATER_G },
	{ BTYPE_ITEM, BOPT_CTF, GREATER_G },
	{ BTYPE_ITEM, BOPT_CTFB, GREATER_G },
	{}
};

struct BoonRandomStandards random_std[] = {
	// ID	Racewar Side 	low	high	boon_data
	{ 0, 0, 0, 0, 0 },
	{ 1, RACEWAR_GOOD, 1, 20, 0 },
	{ 2, RACEWAR_EVIL, 1, 20, 0 },
	{}
};

bool check_boon_combo(int type, int option, int random)
{
	for (int i = 0; boon_data[i].type; i++)
	{
		if (boon_data[i].type == type && boon_data[i].option == option)
		{
			if (random)
			{
				if (boon_data[i].level)
				{
					return FALSE;
				}
				else
				{
					return TRUE;
				}
			}
			else
			{
				return TRUE;
			}
		}
	}
	return FALSE;
}

int get_boon_level(int type, int option)
{
	for (int i = 0; boon_data[i].type; i++)
	{
		if (boon_data[i].type == type && boon_data[i].option == option)
		{
			return boon_data[i].level;
		}
	}
	return 0;
}

int get_valid_boon_type(char *arg)
{
	for (int i = 1; i < MAX_BTYPE; i++)
	{
		if (!strcmp(boon_types[i].type, arg))
			return i;
		else
			continue;
	}
	return -1;
}

int get_valid_boon_option(char *arg)
{
	for (int i = 0; i < MAX_BOPT; i++)
	{
		if (!strcmp(boon_options[i].option, arg))
			return i;
		else
			continue;
	}
	return -1;
}

void zero_boon_data(BoonData *bdata)
{
	if (!bdata)
		return;

	bdata->id = 0;
	bdata->time = 0;
	bdata->duration = 0;
	bdata->racewar = 0;
	bdata->type = 0;
	bdata->option = 0;
	bdata->criteria = 0;
	bdata->criteria2 = 0;
	bdata->bonus = 0;
	bdata->bonus2 = 0;
	bdata->random = 0;
	bdata->author = '\0';
	bdata->active = 0;
	bdata->pid = 0;
	bdata->repeat = 0;

	return;
}

// Data validation for data in BoonData struct
// Flag = which variable in the struct you want to validate
// Can also select an all option
// Returns 0 if data validates OK
// returns number for error msg to display in parse_boon_args
// Special return for BARG_ALL that fails:
//   retval / 100 = which BARG flag we failed
//   retval % 100 = true retval for diagnosing problem
int validate_boon_data(BoonData *bdata, int flag)
{
	int i, j, z, retval = 0, iCriteria;
	double dCriteria;
	Guildhall *gh;
	NexusStoneInfo nexus;

	if (!bdata)
	{
		debug("validate_boon_data: NULL BoonData sent to function");
		return FALSE;
	}

	switch (flag)
	{
	case BARG_RACEWAR:
		if (bdata->racewar < 0 || bdata->racewar > RACEWAR_NEUTRAL)
		{
			return 1;
		}
		break;
	case BARG_TYPE:
		if (bdata->type <= BTYPE_NONE || bdata->type >= MAX_BTYPE)
		{
			return 1;
		}
		break;
	case BARG_OPTION:
		if (bdata->option < 0 || bdata->option >= MAX_BOPT)
		{
			return 1;
		}
		if (bdata->type && !check_boon_combo(bdata->type, bdata->option, FALSE))
		{
			return 2;
		}
		break;
	case BARG_CRITERIA:
		dCriteria = bdata->criteria;
		iCriteria = (int)dCriteria;
		switch (bdata->option)
		{
		case BOPT_NONE:
		case BOPT_ZONE:
			for (i = 0; i <= top_of_zone_table; i++)
			{
				if (zone_table[i].number == iCriteria)
				{
					break;
				}
			}
			if (i > top_of_zone_table)
			{
				return 1;
			}
			if (bdata->option == BOPT_ZONE)
			{
				vector<epic_zone_data> epic_zones = get_epic_zones();

				// Is epic zone already complete?
				if (epic_zone_done_now(zone_table[i].number))
				{
					return 2;
				}
				// Is it even an epic zone?
				for (j = 0; j < (int)epic_zones.size(); j++)
				{
					if (epic_zones[j].number == iCriteria)
					{
						break;
					}
				}
				if (j >= (int)epic_zones.size())
				{
					return 3;
				}
			}
			break;

		case BOPT_MOB:
			// Vnum must be > 0 (-1 means any mob)
			if (bdata->criteria2 <= 0 && bdata->criteria2 != -1)
			{
				return 1;
			}

			// Get the R_num from the vnum. .. Do we really car what the R_num is? no.
			//   This is to verify that there is an actual mob type with said vnum.
			if (bdata->criteria2 != -1 && real_mobile((int)bdata->criteria2) < 0)
			{
				return 2;
			}

			/* Need to remove this as it puts a copy of the mob in room 0?!?
					 *   It's not needed as we can trust that the mob is loadable if it has an R_num.
					 *   Since we don't need this, we don't need to record the R_num in the previous if.
					if( !read_mobile(r_num, REAL) )
					{
					  return 3;
					}
					 */

			// Exp multiplier always has a 1 mob criteria.
			if (bdata->type == BTYPE_EXPM)
			{
				bdata->criteria = 1;
				// If it wasn't set to 1 already, return 3.
				if (iCriteria != bdata->criteria)
				{
					return 3;
				}
			}

			// criteria is the number you must kill in order to get the boon.
			if (iCriteria < 1)
			{
				return 4;
			}
			break;

		case BOPT_RACE:
			// Number of chars that have to be killed to complete the boon.
			if (iCriteria < 1)
			{
				return 1;
			}
			// criteria2 is the number corresponding to what race to kill.
			if (bdata->criteria2 < RACE_NONE || bdata->criteria2 > LAST_RACE)
			{
				return 2;
			}

			// Exp multiplier always has a 1 mob criteria.
			if (bdata->type == BTYPE_EXPM)
			{
				bdata->criteria = 1;
				// If it wasn't set to 1 already, return 3.
				if (iCriteria != bdata->criteria)
				{
					return 3;
				}
			}
			break;

		case BOPT_GH:
			gh = Guildhall::find_by_id(iCriteria);
			if (!gh)
			{
				return 1;
			}
			else if (bdata->racewar != 0 && gh->racewar == bdata->racewar)
			{
				return 2;
			}
			break;

		case BOPT_NEXUS:
			// If we can't find the nexus stone
			if (!nexus_stone_info(iCriteria, &nexus))
			{
				return 1;
			}
			if ((nexus.align == 3 && bdata->racewar == RACEWAR_GOOD) ||
			    (nexus.align == -3 && bdata->racewar == RACEWAR_EVIL))
			{
				return 2;
			}
			break;

		case BOPT_OP:
			// If we can't find the building.
			if (get_building_from_id(iCriteria) == NULL)
			{
				return 1;
			}
			break;

		case BOPT_LEVEL:
			// criteria is the level gained.  You start at lvl 1 so min level gained is 2.
			//   And the max level for mortals is 56.
			if (iCriteria < 2 || iCriteria > 56)
			{
				return 1;
			}
			break;

		case BOPT_FRAG:
			// Criteria is the amount of frags gained at one time.  Can't gain 0 or less.
			//   And you can't gain more than the multiplier for killing above your level.
			if (dCriteria <= 0 ||
			    dCriteria > get_property("frag.leveldiff.modifier.high", 1.200))
			{
				return 1;
			}
			break;

		case BOPT_FRAGS:
			// criteria is the cumulative number of frags gained within the time limit.
			//   Makes no sense for this to be <= 0, but can be as high as you want.
			if (dCriteria <= 0)
			{
				return 1;
			}
			break;

		case BOPT_CTF:
			if (iCriteria <= 0)
			{
				return 1;
			}
			for (z = 1; ctfdata[z].id; z++)
			{
				if (ctfdata[z].id == iCriteria)
				{
					break;
				}
			}
			if (!ctfdata[z].id || !ctfdata[z].room)
			{
				return 2;
			}
			bdata->criteria2 = ctfdata[z].room;
			break;

		case BOPT_CTFB:
			if (bdata->racewar != RACEWAR_NONE)
			{
				bdata->racewar = RACEWAR_NONE;
			}

			if (!real_room0(bdata->criteria2))
			{
				return 1;
			}

			// Walk through ctf data and look for a ctf boon type that's not in a room?
			for (z = 1; ctfdata[z].id; z++)
			{
				// Skip non boon type ctf data.
				if (ctfdata[z].type != CTF_BOON)
				{
					continue;
				}
				// Stop at data that doesn't have a room?
				if (!ctfdata[z].room)
				{
					break;
				}
			}

			// No boon ctf's left to pick
			if (!ctfdata[z].id)
			{
				return 2;
			}
			break;

		default:
			break;
		}
		// End of BARG_CRITERIA
		break;

	case BARG_BONUS:
		switch (bdata->type)
		{
		case BTYPE_EXP:
		case BTYPE_EXPM:
		case BTYPE_EPIC:
		case BTYPE_CASH:
			if (bdata->bonus <= 0)
			{
				return 1;
			}
			break;

		case BTYPE_LEVEL:
			// Makes no sense to grant less than level 2.  Also, don't want to grant Immortality.
			if (bdata->bonus < 2 || bdata->bonus > 56)
			{
				return 1;
			}
			break;

		case BTYPE_SPELL:
			// Faster to do it this way, than to make a zillion IS_SET checks.
			if (IS_SET(skills[(int)bdata->bonus].targets,
				   TAR_FIGHT_VICT | TAR_OBJ_INV | TAR_OBJ_ROOM | TAR_OBJ_WORLD |
					   TAR_OBJ_EQUIP | TAR_OFFAREA | TAR_AGGRO | TAR_WALL))
			{
				return 1;
			}
			break;

		case BTYPE_ITEM:
			// Must be a positive vnum for a real item.
			if (bdata->bonus <= 0 || real_object(bdata->bonus) == -1)
			{
				return 1;
			}
			break;

		default:
			break;
		}
		break;

	case BARG_REPEAT:
		// Setting default repeats...
		if (bdata->type == BTYPE_EXPM && bdata->option == BOPT_NONE)
		{
			bdata->repeat = TRUE;
			break;
		}
		break;

	case BARG_ALL:
		for (i = 1; i < MAX_BARG; i++)
		{
			if ((retval = validate_boon_data(bdata, i)))
			{
				return (i % 100) * 100 + retval % 100;
				/* Above does the same thing, but faster.
					snprintf(buff, MAX_STRING_LENGTH, "%02d%02d", i, retval);
					  return (atoi(buff));
					 */
			}
		}
		break;

	default:
		return 1;
		break;
	}

	// Data validates OK
	return 0;
}

// sort data from argument into BoonData struct
int parse_boon_args(P_char ch, BoonData *bdata, char *argument)
{
	char arg[MAX_STRING_LENGTH];
	int i, retval;

	// Handle racewar argument
	argument = one_argument(argument, arg);
	if (!strcmp(arg, "all"))
	{
		bdata->racewar = 0;
	}
	else if (!strcmp(arg, "good"))
	{
		bdata->racewar = RACEWAR_GOOD;
	}
	else if (!strcmp(arg, "evil"))
	{
		bdata->racewar = RACEWAR_EVIL;
	}
	else if (!strcmp(arg, "undead"))
	{
		bdata->racewar = RACEWAR_UNDEAD;
	}
	else if (!strcmp(arg, "neutral"))
	{
		bdata->racewar = RACEWAR_NEUTRAL;
	}
	else
	{
		send_to_char_f(ch, "&+W'%s' is not a valid racewar.&n\r\n", arg);
		send_to_char(
			"&+cAvailable Racewars:&n\r\nall\r\ngood\r\nevil\r\nundead\r\nneutral\r\n",
			ch);
		return FALSE;
	}

	// Handle type (2nd) argument
	argument = one_argument(argument, arg);
	for (i = 1; i < MAX_BTYPE; i++)
	{
		if (!strcmp(boon_types[i].type, arg))
		{
			break;
		}
	}
	bdata->type = i;

	if (validate_boon_data(bdata, BARG_TYPE))
	{
		send_to_char_f(ch, "&+W'%s' is not a valid boon type.&n\r\n", arg);
		send_to_char("&+cAvailable Boon Types:&n\r\n", ch);
		for (i = 1; i < MAX_BTYPE; i++)
		{
			send_to_char_f(ch, "%s\r\n", boon_types[i].type);
		}
		return FALSE;
	}

	// Handle bonus argument
	argument = setbit_parseArgument(argument, arg);

	// First we handle char type arguments
	if (bdata->type == BTYPE_POWER)
	{
		if (!*arg)
		{
			send_to_char("&+WPlease enter an affect.&n\r\n", ch);
			return FALSE;
		}
		int aff = 0, bit = 0;
		for (i = 0; affected1_bits[i].flagLong; i++)
		{
			if (!strcasecmp(arg, affected1_bits[i].flagLong) ||
			    !strcasecmp(arg, affected1_bits[i].flagShort))
			{
				aff = 1;
				bit = i;
				break;
			}
			else if (!strcasecmp(arg, affected2_bits[i].flagLong) ||
				 !strcasecmp(arg, affected2_bits[i].flagShort))
			{
				aff = 2;
				bit = i;
				break;
			}
			else if (!strcasecmp(arg, affected3_bits[i].flagLong) ||
				 !strcasecmp(arg, affected3_bits[i].flagShort))
			{
				aff = 3;
				bit = i;
				break;
			}
			else if (!strcasecmp(arg, affected4_bits[i].flagLong) ||
				 !strcasecmp(arg, affected4_bits[i].flagShort))
			{
				aff = 4;
				bit = i;
				break;
			}
			else if (affected5_bits[i].flagLong &&
				 (!strcasecmp(arg, affected5_bits[i].flagLong) ||
				  !strcasecmp(arg, affected5_bits[i].flagShort)))
			{
				aff = 5;
				bit = i;
				break;
			}
		}
		if (!bit || !aff)
		{
			char flagbuff[MAX_STRING_LENGTH];

			send_to_char_f(ch,
				       "&+W'%s' is not a valid affect.  Valid options are:&n\r\n",
				       arg);
			*flagbuff = '\0';
			concat_which_flagsde("Aff1", affected1_bits, flagbuff);
			concat_which_flagsde("Aff2", affected2_bits, flagbuff);
			concat_which_flagsde("Aff3", affected3_bits, flagbuff);
			concat_which_flagsde("aff4", affected4_bits, flagbuff);
			concat_which_flagsde("aff5", affected5_bits, flagbuff);
			page_string(ch->desc, flagbuff, 1);
			return FALSE;
		}
		bdata->bonus = aff;
		bdata->bonus2 = bit;
	}
	else if (bdata->type == BTYPE_SPELL)
	{
		if (!*arg)
		{
			send_to_char("&+WPlease enter a spell name.&n\r\n", ch);
			return FALSE;
		}
		if (isdigit(*arg))
		{
			send_to_char(
				"&+WThat's not a valid spell name.  Use single quotes (') if necessesary.&n\r\n",
				ch);
			return FALSE;
		}
		for (i = 1; i <= LAST_SPELL; i++)
		{
			if (is_abbrev(skills[i].name, arg))
			{
				break;
			}
		}
		if (i > LAST_SPELL)
		{
			send_to_char_f(
				ch,
				"&+W'%s' is not a valid spell name.  Try using single quotes (') if needed.&n\r\n",
				arg);
			return FALSE;
		}
		bdata->bonus = i;
	}
	else if (bdata->type == BTYPE_STAT)
	{
		if (!*arg)
		{
			send_to_char("&+WPlease enter an attribute.&n\r\n", ch);
			return FALSE;
		}
		if (isdigit(*arg))
		{
			send_to_char(
				"&+WThat bonus is not a valid stat, please choose from: str, dex, agi, con, pow, int, wis, cha, karma, and luck.&n\r\n",
				ch);
			return FALSE;
		}

		for (i = 1; i < MAX_ATTRIBUTES; i++)
		{
			if (is_abbrev(arg, attr_names[i].abrv) ||
			    is_abbrev(arg, attr_names[i].name))
			{
				bdata->bonus = i;
				break;
			}
		}
		if (!bdata->bonus)
		{
			send_to_char(
				"The bonus is not a valid stat, please choose from: str, dex, agi, con, pow, int, wis, cha, karma, and luck.\r\n",
				ch);
			return FALSE;
		}
	}
	else if (bdata->type == BTYPE_ITEM)
	{
		i = atoi(arg);
		if (i <= 0 || real_object(i) < 0)
		{
			send_to_char_f(
				ch,
				"&+W'%s' is not a valid item vnum.  Please enter a number.&n\r\n",
				arg);
			return FALSE;
		}
		bdata->bonus = i;
	}

	// Then we handle the normal number type stats
	if (!bdata->bonus && (!isdigit(*arg)))
	{
		send_to_char_f(ch, "&+W'%s' is not a valid bonus.  Please enter a number.&n\r\n",
			       arg);
		return FALSE;
	}
	else if (!bdata->bonus)
	{
		bdata->bonus = atof(arg);
	}

	if (bdata->type == BTYPE_LEVEL)
	{
		argument = setbit_parseArgument(argument, arg);
		if (*arg && !strcmp(arg, "yes"))
		{
			bdata->bonus2 = 1;
		}
		else if (*arg && !strcmp(arg, "no"))
		{
			bdata->bonus2 = 0;
		}
		else if (*arg && atoi(arg) == 0)
		{
			bdata->bonus2 = 0;
		}
		else if (*arg && atoi(arg) == 1)
		{
			bdata->bonus2 = 1;
		}
		else
		{
			send_to_char(
				"Invalid secondary bonus, please indicate whether or not to bypass epics (1 or yes, 0 or no).\r\n",
				ch);
			return FALSE;
		}
	}

	if ((retval = validate_boon_data(bdata, BARG_BONUS)))
	{
		switch (bdata->type)
		{
		case BTYPE_LEVEL:
			if (retval == 1)
			{
				send_to_char(
					"That level cap is out of range, please choose a cap on what level you can achieve (56 means, you can gain a level up to level 56).",
					ch);
			}
			break;
		case BTYPE_SPELL:
			if (retval == 1)
			{
				send_to_char(
					"&+WThat spell is not an appropriate bonus, choose a non aggressive spell that doesn't interact with objects or other targets in the room (hint choose a spellup).&n\r\n",
					ch);
			}
			break;
		case BTYPE_EXPM:
		case BTYPE_EXP:
		case BTYPE_EPIC:
		case BTYPE_CASH:
			if (retval == 1)
			{
				send_to_char("&+WNegative bonus? What's the point?&n\r\n", ch);
			}
			break;
		case BTYPE_ITEM:
			if (retval == 1)
			{
				send_to_char("&+WCould not find an item with that vnum.&n\r\n", ch);
			}
			else
				send_to_char_f(ch,
					       "&+WUnknown error with boon item bonus '%d'.&n\r\n",
					       retval);
			break;
		default:
			send_to_char_f(ch, "&+WUnknown error with boon bonus '%d'.&n\r\n", retval);
			break;
		}
		return FALSE;
	}

	// Handle option argument
	argument = one_argument(argument, arg);
	// Keeping this here instead of the validation function because this is specific to manually
	//   created boons.  Randomly created boons cannot generate anything requiring a level.
	for (i = 0; i < MAX_BOPT; i++)
	{
		if (!strcmp(boon_options[i].option, arg))
		{
			if (get_boon_level(bdata->type, i) > GET_LEVEL(ch))
			{
				send_to_char_f(ch,
					       "That combination requires level %d to create.\r\n",
					       get_boon_level(bdata->type, i));
				return FALSE;
			}
			// Found option, level requirement met: Everything's good, let's continue...
			break;
		}
	}

	bdata->option = i;

	if ((retval = validate_boon_data(bdata, BARG_OPTION)))
	{
		if (retval == 3)
		{
			send_to_char(
				"CTF boon's are not available when CTF_MUD is not enabled.\r\n",
				ch);
		}
		else if (retval == 2)
		{
			send_to_char("That is not a valid type and option combination.\r\n", ch);
		}
		else if (retval == 1)
		{
			send_to_char_f(ch, "&+W'%s' is not a valid boon option.&n\r\n", arg);
		}
		else
		{
			send_to_char_f(ch, "&+WUnknown error with boon option '%s'.&n\r\n", arg);
		}
		send_to_char("&+cAvailable Boon Options:&n\r\n", ch);
		for (i = 0; i < MAX_BOPT; i++)
		{
			if (check_boon_combo(bdata->type, i, FALSE) &&
			    get_boon_level(bdata->type, i) <= GET_LEVEL(ch))
				send_to_char_f(ch, "%s\r\n", boon_options[i].option);
			else
				continue;
		}
		return FALSE;
	}

	// Handle criteria argument
	argument = setbit_parseArgument(argument, arg);

	/*
	These have a return 3 option:
	This is random code for retval 3 handling:
	  BARG_CRITERIA
	        case BOPT_NONE:
	        case BOPT_ZONE:
	          if( retval == 3 )
	          {
	            send_to_char("Could not find the zone.", ch);
	          }
	          break;

	  BOPT_MOB
	  BOPT_RACE
	        case BTYPE_EXPM:
	          if( retval == 3 )
	          {
	            send_to_char( "Set number of mobs to kill for boon completion to 1.\n\r", ch );
	          }
	          break;
	*/
	if (bdata->option == BOPT_NONE || bdata->option == BOPT_ZONE)
	{
		if (*arg && !isdigit(*arg))
		{
			for (i = 0; i <= top_of_zone_table; i++)
			{
				if (is_abbrev(strip_ansi(zone_table[i].name).c_str(), arg) ||
				    !strcmp(zone_table[i].filename, arg))
				{
					// debug("strip: %s, zt: %s, arg: %s", strip_ansi(zone_table[i].name).c_str(), zone_table[i].filename, arg);
					break;
				}
			}
			if (i > top_of_zone_table)
			{
				send_to_char_f(
					ch,
					"&+W'%s' is not a valid zone name or filename.  Try using single quotes (') if you're using the zone name.\r\n",
					arg);
				return FALSE;
			}
			bdata->criteria = zone_table[i].number;
			// debug("bdata->criteria: %d, i: %d, num: %d", (int)bdata->criteria, i, zone_table[i].number);
		}
	}

	if (bdata->option == BOPT_CTF)
	{
		if (*arg)
		{
			if (!isdigit(*arg))
			{
				if (!strcmp(arg, "good"))
					bdata->criteria = CTF_FLAG_GOOD;
				else if (!strcmp(arg, "evil"))
					bdata->criteria = CTF_FLAG_EVIL;
				else
				{
					send_to_char(
						"Please enter good, evil, or the ctf flag ID #.\r\n",
						ch);
					return FALSE;
				}
			}
			else
			{
				bdata->criteria = atof(arg);
			}
		}
		else
		{
			send_to_char("Please enter good, evil, or the ctf flag ID #.\r\n", ch);
			return FALSE;
		}
	}

	if (bdata->option == BOPT_CTFB)
	{
		if (*arg && !isdigit(*arg))
		{
			send_to_char(
				"Please enter the vnum of the room you wish this ctf flag to load.",
				ch);
			return FALSE;
		}
		else
		{
			bdata->criteria2 = atof(arg);
		}
		if (bdata->racewar != RACEWAR_NONE)
		{
			send_to_char(
				"CTF Flag Boons must be for all racewars, setting racewar to all.\r\n",
				ch);
			bdata->racewar = RACEWAR_NONE;
		}
	}

	if (!bdata->criteria && (!*arg || !isdigit(*arg)))
	{
		send_to_char_f(ch, "&+W'%s' is not a valid criteria.  Please enter a number.&n\r\n",
			       arg);
		return FALSE;
	}

	if (!bdata->criteria)
	{
		bdata->criteria = atof(arg);
	}

	if ((bdata->option == BOPT_MOB || bdata->option == BOPT_RACE) &&
	    bdata->type == BTYPE_EXPM && bdata->bonus > 1 && bdata->criteria != 1)
	{
		send_to_char(
			"Exp modification is designed to work per mob, so defaulting your kills per completion criteria to 1.\r\n",
			ch);
		bdata->criteria = 1;
	}

	// secondary arguments
	if (bdata->option == BOPT_MOB)
	{
		argument = one_argument(argument, arg);
		if (!*arg || !atof(arg))
		{
			send_to_char_f(
				ch,
				"&+W'%s' is not a valid secondary criteria.  Please enter a number.&n\r\n",
				arg);
			return FALSE;
		}
		bdata->criteria2 = atof(arg);
	}

	if (bdata->option == BOPT_RACE)
	{
		argument = setbit_parseArgument(argument, arg);
		if (!*arg)
		{
			send_to_char_f(
				ch,
				"&+W'%s' is not a valid race.  Please enter a race name or corresponding number.&n\r\n",
				arg);
			return FALSE;
		}
		if (atoi(arg) > 0 && atoi(arg) <= LAST_RACE)
		{
			bdata->criteria2 = atoi(arg);
		}
		else
		{
			bdata->criteria2 = 0;
			// check for exact match first, skip RACE_NONE
			for (i = 1; i <= LAST_RACE; i++)
			{
				// isname doesn't work here 'cause some races have 2-word name (ie Aquatic Animal comes before Animal).
				if (!strcmp(arg, race_names_table[i].normal))
				{
					bdata->criteria2 = i;
					break;
				}
			}
			// otherwise check for abbreviation
			if (bdata->criteria2 == 0)
			{
				for (i = 0; i <= LAST_RACE; i++)
				{
					if (is_abbrev(arg, race_names_table[i].normal))
					{
						bdata->criteria2 = i;
						break;
					}
				}
			}
		}
		if (bdata->criteria2 == 0)
		{
			send_to_char_f(
				ch,
				"&+W'%s' is not a valid race.  Please enter a race name or corresponding number.&n\r\n",
				arg);
			return FALSE;
		}
	}

	if ((retval = validate_boon_data(bdata, BARG_CRITERIA)))
	{
		switch (bdata->option)
		{
		case BOPT_NONE:
		case BOPT_ZONE:
		{
			if (retval == 1)
				send_to_char_f(
					ch,
					"&+W'%d' is an invalid criteria.  Zone does not exist.&n\r\n",
					(int)bdata->criteria);
			if (retval == 2)
				send_to_char("&+WThat zone is already complete.&n\r\n", ch);
			if (retval == 3)
				send_to_char("&+WThat is not an epic zone.&n\r\n", ch);
			break;
		}
		case BOPT_MOB:
		{
			if (retval == 1)
				send_to_char("&+WA negative vnum?&n\r\n", ch);
			if (retval == 2)
				send_to_char_f(ch, "&+WThere is no monster with vnum '%d'.&n\r\n",
					       (int)bdata->criteria2);
			if (retval == 3)
				send_to_char("&+WMonster failed to load.&n\r\n", ch);
			if (retval == 4)
				send_to_char("&+WA neverending kill quest?&n\r\n", ch);
			break;
		}
		case BOPT_RACE:
		{
			if (retval == 1)
				send_to_char("&+WA neverending kill quest?&n\r\n", ch);
			if (retval == 2)
				send_to_char(
					"&+WYou shouldn't see this, race # is out of range.\r\n",
					ch);
			break;
		}
		case BOPT_GH:
		{
			if (retval == 1)
				send_to_char_f(ch, "&+WGuildhall # %d does not exist.&n\r\n",
					       (int)bdata->criteria);
			if (retval == 2)
				send_to_char(
					"&+WThat guildhall is already owned by that racewar side&n.\r\n",
					ch);
			break;
		}
		case BOPT_NEXUS:
		{
			if (retval == 1)
				send_to_char_f(ch, "&+W'%d' is not a valid nexus stone ID.&n\r\n",
					       (int)bdata->criteria);
			if (retval == 2)
				send_to_char(
					"&+WThat nexus is already owned by that racewar side.&n\r\n",
					ch);
			break;
		}
		case BOPT_OP:
		{
			if (retval == 1)
				send_to_char_f(ch, "&+W'%d' is not a valid outpost ID.&n\r\n",
					       (int)bdata->criteria);
			break;
		}
		case BOPT_LEVEL:
		{
			if (retval == 1)
				send_to_char(
					"&+WNice try.  Stick to a valid level range.  Use 0 for any level to qualify.\r\n",
					ch);
			break;
		}
		case BOPT_FRAG:
		case BOPT_FRAGS:
		{
			if (retval == 1)
				send_to_char("&+WWhat's the point?&n\r\n", ch);
			break;
		}
		case BOPT_CTF:
		{
			if (retval == 1)
				send_to_char("&+WPlease enter a valid CTF flag ID.\r\n", ch);
			if (retval == 2)
				send_to_char("&+WThat is not a valid CTF flag ID.\r\n", ch);
			break;
		}
		case BOPT_CTFB:
		{
			if (retval == 1)
				send_to_char("&+WThat room vnum does not exist.\r\n", ch);
			if (retval == 2)
				send_to_char(
					"&+WThere are no ctf boon flags available for use.\r\n",
					ch);
			break;
		}
		default:
		{
			send_to_char("&+RA case was not handled by parse_boon_args().&n\r\n", ch);
			break;
		}
		}
		return FALSE;
	}

	// Handle duration argument
	argument = one_argument(argument, arg);
	if (!*arg || !atoi(arg))
	{
		send_to_char_f(
			ch,
			"&+W'%s' is not a valid duration.  Please enter a number or -1 for no duration.&n\r\n",
			arg);
		return FALSE;
	}
	bdata->duration = atoi(arg);

	// Other flags
	while (*argument)
	{
		argument = one_argument(argument, arg);
		// Do we want to bind this to a single player?
		if (!strcmp(arg, "repeat"))
		{
			bdata->repeat = TRUE;
		}
		if (!strcmp(arg, "-p"))
		{
			argument = one_argument(argument, arg);

			if (!(bdata->pid = get_player_pid_from_name(arg)))
			{
				send_to_char("That player does not exist or is invalid.\r\n", ch);
				return FALSE;
			}
		}
	}

	if ((retval = validate_boon_data(bdata, BARG_REPEAT)))
	{
		if (retval == 1)
			send_to_char(
				"Experience gain modification for zones set to repeat automatically.\r\n",
				ch);
	}

	// This is being created manually, so lets set the author.
	bdata->author = GET_NAME(ch);

	return TRUE;
}

// MariaDB `boon extend`: the boon is read and extended in one writer job, and ch hears on
// a later pulse. A boon that never expires is left as it is.
static void extend_boon_on_writer(P_char ch, int id, int extend)
{
	if (!divine_boon_legacy_admissions_allowed())
		return;
	const std::string name = GET_NAME(ch);
	boon_reward_definition_view_invalidate();
	sql_read_work_for(
		ch,
		[id, extend, name](MYSQL *connection, sql_rows *rows) -> unsigned int
		{
			sql_rows found;
			if (const unsigned int error_code = sql_select(
				    connection,
				    sql_format(
					    "SELECT time, duration, active, racewar, pid FROM boons "
					    "WHERE id = %d",
					    id),
				    &found))
				return error_code;
			if (found.empty() || !found[0][0] || !found[0][1] || !found[0][2])
				return 0;
			if (atoi(found[0][1]) != -1)
			{
				const long now = time(nullptr);
				const long ct = std::max(0L, atol(found[0][0]) +
								     atol(found[0][1]) * 60 - now) +
						now;
				if (const unsigned int error_code = sql_execute(
					    connection,
					    sql_format(
						    "UPDATE boons SET time = '%ld', duration = '%d', "
						    "active = '1', author = '*%s' WHERE id = '%d'",
						    ct, extend, name.c_str(), id)))
					return error_code;
			}
			boon_reward_definition_view_invalidate();
			rows->push_back(std::move(found[0]));
			return 0;
		},
		[id, extend](P_char god, const sql_rows &rows)
		{
			if (rows.empty())
			{
				send_to_char_f(god, "&+WBoon # %d does not exist.&n\r\n", id);
				return;
			}
			const sql_row &boon = rows[0];
			// -1 duration = !expiration, no need to extend
			if (atoi(boon[1]) == -1)
			{
				debug("%s is trying to extend a boon that has no expiration.\r\n",
				      GET_NAME(god));
				send_to_char("Extension failed.\r\n", god);
				return;
			}
			boon_notify_snapshot(id, boon[3] ? atoi(boon[3]) : 0,
					     boon[4] ? atoi(boon[4]) : 0,
					     atoi(boon[2]) ? BN_EXTEND : BN_REACTIVATE);
			send_to_char_f(god, "Boon # %d has been extended for %d minutes.\r\n", id,
				       extend);
		});
}

void do_boon(P_char ch, char *argument, int /*cmd*/)
{
	char arg[MAX_STRING_LENGTH];
	char buff[MAX_STRING_LENGTH], buffline[MAX_STRING_LENGTH];
	int duration = 0, id = 0;
	int i, dresult;

	argument = one_argument(argument, arg);
	if ((!strcmp(arg, "add") || !strcmp(arg, "extend") || !strcmp(arg, "random")) &&
	    !divine_boon_legacy_admissions_allowed())
	{
		send_to_char("Legacy boons are closed while Divine Boons are prepared.\r\n", ch);
		return;
	}

	// The mortal arguments
	// Handle list (or no arguments)
	if (*arg == '\0' || !strcmp(arg, "list"))
	{
		dresult = boon_display(ch, argument);
		if (dresult == -1)
		{
			send_to_char("Something's wrong, can't read from the DB", ch);
			return;
		}
		else if (!dresult)
		{
			send_to_char("No results.\r\n", ch);
			return;
		}
		return;
	}
	// Handle Shops
	else if (!strcmp(arg, "shop"))
	{
		// handle shop stuff
		// send_to_char("Boon Shops not implemented yet.\r\n", ch);
		// return;

		boon_shop(ch, argument);
		return;
	}

	// No more mortal arguments past this point
	if (!IS_TRUSTED(ch))
	{
		send_to_char("Invalid argument.  Valid arguments: list, shop.\r\n", ch);
		return;
	}

	// Immortal arguments
	// Adding boons (manually)
	if (!strcmp(arg, "add"))
	{
		BoonData bdata;

		zero_boon_data(&bdata);

		// Let's check the arguments and sort them into BoonData
		if (!parse_boon_args(ch, &bdata, argument))
			return;

		if (bdata.option == BOPT_CTFB)
			if (!ctf_use_boon(&bdata))
			{
				send_to_char("Failed to create a CTF Boon Flag.\r\n", ch);
				return;
			}

		// Ok, we should have everything we need, time to create the boon
		create_boon(&bdata, ch);
		return;
	}
	// Removing boons (essentially making them inactive)
	else if (!strcmp(arg, "remove"))
	{
		argument = one_argument(argument, arg);
		if (!*arg || !isdigit(*arg))
		{
			send_to_char_f(ch, "&+W'%s' is not a valid boon ID.&n\r\n", arg);
			return;
		}
		id = atoi(arg);
		// MariaDB: the boon is read on the writer and removed on a later pulse.
		sql_read_for(
			ch, sql_format("SELECT racewar, pid FROM boons WHERE id = '%d'", id),
			[id](P_char god, const sql_rows &rows)
			{
				if (rows.empty())
				{
					send_to_char_f(god, "&+WBoon # %d does not exist&n.\r\n",
						       id);
					return;
				}
				remove_boon(id);
				boon_notify_snapshot(id, rows[0][0] ? atoi(rows[0][0]) : 0,
						     rows[0][1] ? atoi(rows[0][1]) : 0, BN_VOID);
				send_to_char_f(god, "&+WSuccessfully removed boon # %d.&n\r\n", id);
			});
		return;
	}
	// Extend duration on existing boon
	else if (!strcmp(arg, "extend"))
	{
		argument = one_argument(argument, arg);
		if (!*arg || !isdigit(*arg))
		{
			send_to_char_f(
				ch,
				"&+w'%s' is not a valid boon ID.  Please enter the boon ID you wish to extend.&n\r\n",
				arg);
			return;
		}
		id = atoi(arg);
		argument = one_argument(argument, arg);
		if (!*arg || !isdigit(*arg))
		{
			send_to_char_f(
				ch,
				"&+W'%s' is not a valid duration.  Please enter the amount of time you wish to extend the boon duration in minutes.&n\r\n",
				arg);
			return;
		}
		duration = atoi(arg);
		// debug("passing id %d duration %d", id, duration);
		extend_boon_on_writer(ch, id, duration);
		return;
	}
	// Randonized boon controller
	else if (!strcmp(arg, "random"))
	{
		boon_randomize(ch, argument);
		return;
	}
	else if (!strcmp(arg, "help") || !strcmp(arg, "?"))
	{
		snprintf(buff, MAX_STRING_LENGTH, "&+WBoon Command Help&n\r\n");
		strcat(buff, "&+CNo Argument&n   display current boons(Default flags: hmr)\r\n");
		strcat(buff, "&+CList&n          display current boons\r\n");
		strcat(buff, "       &+Lsyntax&n boon list im u venthix\r\n");
		strcat(buff, "            &+ch&n show active boons\r\n");
		strcat(buff, "            &+ci&n show inactive boons\r\n");
		strcat(buff, "            &+cm&n list manually created boons\r\n");
		strcat(buff, "            &+cr&n list randomly created boons\r\n");
		strcat(buff, "     &+cu [name]&n show only boons created by name\r\n");
		strcat(buff, "                   You can use the '%%' symbol as a wildcard\r\n");
		strcat(buff, "     &+ct [type]&n show only boons of a specified type\r\n");
		strcat(buff, "   &+co [option]&n show only boons of a specified option\r\n");
		strcat(buff, "     &+cp [name]&n show only boons specified for name\r\n");
		strcat(buff, "&+CAdd&n           add a new boon\r\n");
		strcat(buff,
		       "       &+Lsyntax&n boon add racewar type bonus [bonus2] option criteria [criteria2] duration [repeat] -p playername\r\n");
		strcat(buff, "      &+cracewar&n [all|good|evil|undead|neutral]\r\n");
		strcat(buff,
		       "         &+ctype&n [expm|exp|epic|cash|level|power|spell|stat|stats|point|item]\r\n");
		strcat(buff,
		       "        &+cbonus&n the amount of the boon type bonus (200 epics, 2000 copper, etc)\r\n");
		strcat(buff,
		       "       &+coption&n [none|zone|level|mob|race|frag|frags|guildhall|outpost|nexus|cargo|auction|ctf|ctfb]\r\n");
		strcat(buff,
		       "     &+ccriteria&n zone number, level, frag requirement, mob vnum, outpost ID, etc\r\n");
		strcat(buff,
		       "     &+cduration&n time limit till boon expires in minutes (-1 for no expiration)\r\n");
		strcat(buff,
		       "       &+crepeat&n designates the completing the boon is repeatable\r\n");
		strcat(buff,
		       "           &+c-p&n create boon for specified person only (searches by name).\r\n");
		strcat(buff, "&+CRemove&n        remove an existing boon\r\n");
		strcat(buff, "       &+Lsyntax&n boon remove boon_id\r\n");
		strcat(buff,
		       "&+CExtend&n        Extend an existing boon's duration, An * will show next to author name\r\n");
		strcat(buff,
		       "                   (extending an inactive boon will reactivate the boon\r\n");
		strcat(buff, "&+CRandom&n        replace existing random boons with new ones.\r\n");
		strcat(buff, "       &+Lsyntax&n boon random [optional boon_id]\r\n");
		strcat(buff,
		       "      &+cboon_id&n You can select a specific random boon to replace instead\r\n");
		strcat(buff, "              of replacing them all.\r\n\r\n");
		send_to_char(buff, ch);
		send_to_char("&+WValid boon type and option combinations:&n\r\n", ch);
		send_to_char("'&+mM&n' designates manual set by a specific level.\r\n\r\n", ch);
		snprintf(buff, MAX_STRING_LENGTH, "          ");
		for (i = 1; i < MAX_BTYPE; i++)
		{
			checked_snprintf(buff + strlen(buff), MAX_STRING_LENGTH - strlen(buff),
					 "|&+C%-5s&n", boon_types[i].type);
		}
		strcat(buff, "|&n\r\n");
		send_to_char(buff, ch);
		snprintf(buffline, MAX_STRING_LENGTH, "-");
		for (i = 0; i < ((6 * (MAX_BTYPE - 1)) + 10); i++)
		{
			strcat(buffline, "-");
		}
		strcat(buffline, "\r\n");
		send_to_char(buffline, ch);
		for (i = 0; i < MAX_BOPT; i++)
		{
			snprintf(buff, MAX_STRING_LENGTH, "&+C%-10s&n", boon_options[i].option);
			for (int k = 1; k < MAX_BTYPE; k++)
			{
				if (check_boon_combo(k, i, FALSE))
					if (!check_boon_combo(k, i, TRUE))
						checked_snprintf(buff + strlen(buff),
								 MAX_STRING_LENGTH - strlen(buff),
								 "|&+mM&n(&+c%2d&n)",
								 get_boon_level(k, i));
					else
						strcat(buff, "|&+W  X  &n");
				else
					strcat(buff, "|     ");
			}
			strcat(buff, "|\r\n");
			send_to_char(buff, ch);
			send_to_char(buffline, ch);
		}

		return;
	}

	// How'd we get here?  wrong arguments...
	send_to_char(
		"Invalid control argument.  Valid arguments: list, add, remove, extend, random, help.\r\n",
		ch);
	return;
}

// Raises ch's stat by the point bought in the boon shop. Returns false, having said so,
// when the stat is already at 100.
static bool boon_shop_raise_stat(P_char ch, int stat)
{
	sh_int *value = nullptr;
	const char *message = nullptr;
	switch (stat)
	{
	case STR:
		value = &ch->base_stats.Str;
		message = "You feel stronger!\r\n";
		break;
	case DEX:
		value = &ch->base_stats.Dex;
		message = "You feel more dextrous!\r\n";
		break;
	case AGI:
		value = &ch->base_stats.Agi;
		message = "You feel more agile!\r\n";
		break;
	case CON:
		value = &ch->base_stats.Con;
		message = "You feel ten years younger!\r\n";
		break;
	case POW:
		value = &ch->base_stats.Pow;
		message = "Your mind suddenly feels ten times as powerful!\r\n";
		break;
	case INT:
		value = &ch->base_stats.Int;
		message = "You feel smarter! Man, you were a real dumbass before.\r\n";
		break;
	case WIS:
		value = &ch->base_stats.Wis;
		message = "You feel wiser!\r\n";
		break;
	case CHA:
		value = &ch->base_stats.Cha;
		message = "Suddenly one of the pimples on your face dissapears!\r\n";
		break;
	case LUCK:
		value = &ch->base_stats.Luk;
		message = "You feel as if you could roll Triple Tiamat's at the slots...\r\n";
		break;
	case KARMA:
		value = &ch->base_stats.Kar;
		message = "You feel strange.\r\n";
		break;
	default:
		// well that's not suppose to happen...
		return false;
	}
	if (*value >= 100)
	{
		send_to_char("You already have 100 points in that stat.\r\n", ch);
		return false;
	}
	*value = BOUNDED(0, *value + 1, 100);
	send_to_char(message, ch);
	return true;
}

static void boon_shop_show(P_char ch, int points, int stats)
{
	send_to_char("&+WBoon Shop&n\r\n", ch);
	send_to_char_f(ch, "&+CShop points available: %d\r\n", points);
	send_to_char_f(ch, "&+CStat points available: %d\r\n", stats);
	send_to_char("&+CItems available:\r\n", ch);
	// send data
	//  but for now...
	send_to_char("No items available.\r\n", ch);
}

void boon_shop(P_char ch, char *argument)
{
	char arg[MAX_STRING_LENGTH];
	int stat = 0;
	int i;

	argument = one_argument(argument, arg);
	if ((!strcmp(arg, "stat") || !strcmp(arg, "stats")) &&
	    !divine_boon_legacy_admissions_allowed())
	{
		send_to_char("The legacy boon shop is closed.\r\n", ch);
		return;
	}

	// MariaDB reads the shop on the writer, where the boon rewards add the points.

	// handle arg's.. buy, etc...
	if (!strcmp(arg, "stat") || !strcmp(arg, "stats"))
	{
		argument = one_argument(argument, arg);

		if (!*arg || isdigit(*arg))
		{
			send_to_char(
				"Please choose a stat you wish to apply your stat point towards.\r\n",
				ch);
			return;
		}
		for (i = 1; i < MAX_ATTRIBUTES; i++)
		{
			if (is_abbrev(arg, attr_names[i].abrv) ||
			    is_abbrev(arg, attr_names[i].name))
			{
				stat = i;
				break;
			}
		}
		if (!stat)
		{
			send_to_char(
				"That's not a valid stat, please choose from the following: str, dex, agi, con, pow, int, wis, con.\r\n",
				ch);
			return;
		}
		// MariaDB: the point is spent on the writer and the stat rises on a later pulse.
		// A point spent on a stat already at 100 is given back.
		const int pid = GET_PID(ch);
		if (!sql_read_work_for(
			    ch,
			    [pid](MYSQL *connection, sql_rows *rows) -> unsigned int
			    {
				    if (const unsigned int error_code = sql_execute(
						connection,
						sql_format("UPDATE boons_shop SET stats = stats - 1 "
							   "WHERE pid = %d AND stats > 0",
							   pid)))
					    return error_code;
				    if (mysql_affected_rows(connection) == 1)
					    rows->emplace_back();
				    return 0;
			    },
			    [stat](P_char buyer, const sql_rows &rows)
			    {
				    if (rows.empty())
					    send_to_char(
						    "You don't have any stat points available.\r\n",
						    buyer);
				    else if (!boon_shop_raise_stat(buyer, stat))
					    sql_queue(
						    "UPDATE boons_shop SET stats = stats + 1 WHERE pid = %d",
						    GET_PID(buyer));
			    }))
			send_to_char("The boon shop is temporarily unavailable.\r\n", ch);
		return;
	}

	// no arguments
	if (!*arg)
	{
		sql_read_for(ch,
			     sql_format("SELECT points, stats FROM boons_shop WHERE pid = %d",
					GET_PID(ch)),
			     [](P_char viewer, const sql_rows &rows)
			     {
				     const bool found = !rows.empty() && rows[0][0] && rows[0][1];
				     boon_shop_show(viewer, found ? atoi(rows[0][0]) : 0,
						    found ? atoi(rows[0][1]) : 0);
			     });
	}
}

template <typename T>
static bool boon_filter_contains(const std::vector<T> &values, const T &candidate)
{
	return values.empty() || std::find(values.begin(), values.end(), candidate) != values.end();
}

static const char *boon_racewar_label(int racewar)
{
	if (!racewar)
		return "All";
	if (racewar == RACEWAR_GOOD)
		return "Good";
	if (racewar == RACEWAR_EVIL)
		return "Evil";
	if (racewar == RACEWAR_UNDEAD)
		return "Undead";
	if (racewar == RACEWAR_NEUTRAL)
		return "Neutral";
	return "Unknown";
}

static const char *boon_affect_label(int field, int bit)
{
	const flagDef *flags = nullptr;
	if (field == 1)
		flags = affected1_bits;
	else if (field == 2)
		flags = affected2_bits;
	else if (field == 3)
		flags = affected3_bits;
	else if (field == 4)
		flags = affected4_bits;
	else if (field == 5)
		flags = affected5_bits;
	if (!flags || bit < 0)
		return "Invalid Affect";
	for (int index = 0; flags[index].flagLong; ++index)
		if (index == bit)
			return flags[index].flagLong;
	return "Invalid Affect";
}

static void boon_type_description(const BoonData &boon, char *description)
{
	if (!description)
		return;
	*description = '\0';
	switch (boon.type)
	{
	case BTYPE_LEVEL:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 static_cast<int>(boon.bonus));
		if (static_cast<int>(boon.bonus) != -1)
			checked_snprintf(description + strlen(description),
					 MAX_STRING_LENGTH - strlen(description), " (up to %d)",
					 static_cast<int>(boon.bonus));
		if (boon.bonus2)
			checked_snprintf(description + strlen(description),
					 MAX_STRING_LENGTH - strlen(description),
					 " and bypass epics");
		break;
	case BTYPE_EXP:
		snprintf(description, MAX_STRING_LENGTH, "%s", boon_types[boon.type].desc);
		break;
	case BTYPE_EXPM:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 static_cast<int>(boon.bonus * 100));
		break;
	case BTYPE_EPIC:
	case BTYPE_STATS:
	case BTYPE_POINT:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 static_cast<int>(boon.bonus));
		break;
	case BTYPE_CASH:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 coin_stringv(boon.bonus));
		break;
	case BTYPE_POWER:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 boon_affect_label(static_cast<int>(boon.bonus),
							   static_cast<int>(boon.bonus2)));
		break;
	case BTYPE_SPELL:
	{
		const int spell = static_cast<int>(boon.bonus);
		const char *name = spell >= 0 && spell < MAX_SKILLS && skills[spell].name ?
					   skills[spell].name :
					   "Invalid Spell";
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 name);
		break;
	}
	case BTYPE_STAT:
	{
		const int attribute = static_cast<int>(boon.bonus);
		const char *name = attribute >= STR && attribute <= MAX_ATTRIBUTES ?
					   attr_names[attribute].name :
					   "Invalid Attribute";
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 name);
		break;
	}
	case BTYPE_ITEM:
	{
		const int object = real_object(static_cast<int>(boon.bonus));
		checked_snprintf_runtime(description, MAX_STRING_LENGTH, boon_types[boon.type].desc,
					 object >= 0 ? obj_index[object].desc2 :
						       "&+RBUGGY ITEM VNUM&n");
		break;
	}
	default:
		if (boon.type >= 0 && boon.type < MAX_BTYPE)
			snprintf(description, MAX_STRING_LENGTH, "%s", boon_types[boon.type].desc);
		else
			snprintf(description, MAX_STRING_LENGTH, "Error, type is invalid.");
		break;
	}
}

static void boon_option_description(const BoonData &boon, char *description)
{
	if (!description)
		return;
	*description = '\0';
	switch (boon.option)
	{
	case BOPT_FRAG:
	case BOPT_FRAGS:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH,
					 boon_options[boon.option].desc, boon.criteria);
		break;
	case BOPT_LEVEL:
		if (!boon.criteria)
			snprintf(description, MAX_STRING_LENGTH, " when you raise a level.");
		else
			checked_snprintf_runtime(description, MAX_STRING_LENGTH,
						 boon_options[boon.option].desc,
						 static_cast<int>(boon.criteria));
		break;
	case BOPT_CARGO:
	case BOPT_AUCTION:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH,
					 boon_options[boon.option].desc,
					 static_cast<int>(boon.criteria));
		break;
	case BOPT_NONE:
	case BOPT_ZONE:
	{
		int index = 0;
		while (index <= top_of_zone_table &&
		       zone_table[index].number != static_cast<int>(boon.criteria))
			++index;
		if (index > top_of_zone_table)
			snprintf(description, MAX_STRING_LENGTH, "Error, invalid zone number.");
		else
			checked_snprintf_runtime(description, MAX_STRING_LENGTH,
						 boon_options[boon.option].desc,
						 zone_table[index].name);
		break;
	}
	case BOPT_MOB:
	{
		char label[MAX_STRING_LENGTH];
		boon_mob_label(static_cast<int>(boon.criteria2), label, sizeof(label), TRUE);
		if (!strcmp(label, "unknown mob"))
			snprintf(description, MAX_STRING_LENGTH, "Error, can't read mobile.");
		else
			checked_snprintf_runtime(description, MAX_STRING_LENGTH,
						 boon_options[boon.option].desc,
						 static_cast<int>(boon.criteria), label);
		break;
	}
	case BOPT_RACE:
	{
		char label[MAX_STRING_LENGTH];
		boon_race_label(static_cast<int>(boon.criteria2), label, sizeof(label));
		checked_snprintf_runtime(description, MAX_STRING_LENGTH,
					 boon_options[boon.option].desc,
					 static_cast<int>(boon.criteria), label);
		break;
	}
	case BOPT_GH:
	{
		Guildhall *hall = Guildhall::find_by_id(static_cast<int>(boon.criteria));
		if (!hall)
			snprintf(description, MAX_STRING_LENGTH,
				 "&+W'%d' is not a valid guildhall ID.&n",
				 static_cast<int>(boon.criteria));
		else
			checked_snprintf_runtime(description, MAX_STRING_LENGTH,
						 boon_options[boon.option].desc,
						 hall->get_assoc()->get_name().c_str());
		break;
	}
	case BOPT_NEXUS:
	{
		NexusStoneInfo nexus;
		if (!nexus_stone_info(boon.criteria, &nexus))
			snprintf(description, MAX_STRING_LENGTH,
				 "&+W'%d' is not a valid nexus stone ID.&n",
				 static_cast<int>(boon.criteria));
		else
			checked_snprintf_runtime(description, MAX_STRING_LENGTH,
						 boon_options[boon.option].desc,
						 nexus.name.c_str());
		break;
	}
	case BOPT_OP:
	{
		Building *building = get_building_from_id(static_cast<int>(boon.criteria));
		if (!building)
			snprintf(description, MAX_STRING_LENGTH,
				 "&+W'%d' is not a valid outpost ID.&n",
				 static_cast<int>(boon.criteria));
		else
			checked_snprintf_runtime(
				description, MAX_STRING_LENGTH, boon_options[boon.option].desc,
				continent_name(world[building->location()].continent));
		break;
	}
	case BOPT_CTF:
	case BOPT_CTFB:
		checked_snprintf_runtime(description, MAX_STRING_LENGTH,
					 boon_options[boon.option].desc,
					 static_cast<int>(boon.criteria));
		break;
	default:
		snprintf(description, MAX_STRING_LENGTH, "Error, option is invalid.");
		break;
	}
}

static void boon_display_row(P_char ch, const BoonData &boon)
{
	char row[MAX_STRING_LENGTH], duration[MAX_STRING_LENGTH];
	char type_description[MAX_STRING_LENGTH], option_description[MAX_STRING_LENGTH];
	snprintf(row, sizeof(row), "%-6d %s ", boon.id, boon.repeat ? "R" : " ");
	if (IS_TRUSTED(ch))
		checked_snprintf(row + strlen(row), sizeof(row) - strlen(row), "%-10s ",
				 boon.random ? "Yes" : boon.author.c_str());
	if (boon.duration == -1)
		snprintf(duration, sizeof(duration), "%-8s", "Forever");
	else
	{
		const time_info_data remaining =
			real_time_countdown(time(nullptr), boon.time, boon.duration * 60);
		snprintf(duration, sizeof(duration), "%2d:%02d:%02d",
			 remaining.day * 24 + remaining.hour, remaining.minute, remaining.second);
	}
	checked_snprintf(row + strlen(row), sizeof(row) - strlen(row), "%-8s %-7s ", duration,
			 boon_racewar_label(boon.racewar));
	if (IS_TRUSTED(ch))
	{
		const char *assigned = boon.pid ? get_player_name_from_pid(boon.pid) : "";
		checked_snprintf(row + strlen(row), sizeof(row) - strlen(row),
				 "%-6s %-9s %9.2f %9.2f %10.2f %7.2f %-10s \r\n &+CDescription&n: ",
				 boon_types[boon.type].type, boon_options[boon.option].option,
				 boon.criteria, boon.criteria2, boon.bonus, boon.bonus2,
				 assigned ? assigned : "");
	}
	boon_type_description(boon, type_description);
	boon_option_description(boon, option_description);
	checked_snprintf(row + strlen(row), sizeof(row) - strlen(row), "%s %s&n\r\n",
			 type_description, option_description);
	send_to_char(row, ch);
}

// The MariaDB boon list, from the boons read on the writer.
static void boon_display_rows(P_char ch, const sql_rows &rows)
{
	int count = 0;

	if (IS_TRUSTED(ch))
		send_to_char_f(ch,
			       "&+C%-6s   %-10s %-8s %-7s %-6s %-9s %9s %9s %10s %7s %-10s&n\r\n",
			       "ID", "Random", "Duration", "Racewar", "Type", "Option", "Criteria",
			       "Criteria2", "Bonus", "Bonus2", "Assigned");
	else
		send_to_char_f(ch, "&+C%-6s   %-8s %-7s %s&n\r\n", "ID", "Duration", "Racewar",
			       "Description");

	for (const sql_row &row : rows)
	{
		int id = atoi(row[0]);
		int timethen = atoi(row[1]);
		int duration = atoi(row[2]);
		int racewar = atoi(row[3]);
		int type = atoi(row[4]);
		int option = atoi(row[5]);
		double criteria = atof(row[6]);
		double criteria2 = atof(row[7]);
		double bonus = atof(row[8]);
		double bonus2 = atof(row[9]);
		int row_random = atoi(row[10]);
		const char *author = row[11];
		int pid = atoi(row[13]);
		int repeat = atoi(row[14]);

		if (type < 0 || type >= MAX_BTYPE || option < 0 || option >= MAX_BOPT)
		{
			continue;
		}

		// Should we display this line to ch?
		if (!IS_TRUSTED(ch) && ((racewar != 0 && GET_RACEWAR(ch) != racewar) ||
					(pid != 0 && GET_PID(ch) != pid)))
			continue;

		count++;
		BoonData boon = { id,
				  timethen,
				  duration,
				  racewar,
				  type,
				  option,
				  criteria,
				  criteria2,
				  bonus,
				  bonus2,
				  row_random,
				  1,
				  author ? author : "",
				  pid,
				  repeat };
		boon_display_row(ch, boon);
	}

	send_to_char_f(ch, "Displaying %d result(s).\r\n", count);
}

int boon_display(P_char ch, char *argument)
{
	char arg[MAX_STRING_LENGTH];
	char dbqry[MAX_STRING_LENGTH];
	int i, pid = 0;
	int active = 0, inactive = 0, random = 0, manual = 0;
	char name[MAX_STRING_LENGTH], type[MAX_STRING_LENGTH], option[MAX_STRING_LENGTH];
	char player[MAX_STRING_LENGTH];

	*name = *type = *option = *player = '\0';

	// Handle flags
	while (*argument)
	{
		argument = one_argument(argument, arg);
		switch (LOWER(*arg))
		{
		case 'p':
		{
			argument = one_argument(argument, arg);
			pid = get_player_pid_from_name(arg);
			if (!pid)
			{
				send_to_char_f(
					ch, "&+W'%s' player does not exist or is not valid.&n\r\n",
					arg);
				return -2;
			}
			if (*player)
				checked_snprintf(player + strlen(player),
						 MAX_STRING_LENGTH - strlen(player),
						 "OR pid = '%d' ", pid);
			else
				snprintf(player, MAX_STRING_LENGTH, "pid = '%d' ", pid);
			break;
		}
		case 'u':
		{
			argument = one_argument(argument, arg);
			// Any player may filter by author: the name goes into the query escaped.
			const string author = escape_str(arg);
			if (*name)
				checked_snprintf(name + strlen(name),
						 MAX_STRING_LENGTH - strlen(name),
						 "OR author LIKE '%s' ", author.c_str());
			else
				checked_snprintf(name, MAX_STRING_LENGTH, "author LIKE '%s' ",
						 author.c_str());
			break;
		}
		case 't':
		{
			argument = one_argument(argument, arg);
			if (get_valid_boon_type(arg) == -1)
			{
				send_to_char_f(ch, "&+W'%s' is not a valid boon type.&n\r\n", arg);
				send_to_char("&+cAvailable Boon Types:&n\r\n", ch);
				for (i = 1; i < MAX_BTYPE; i++)
					send_to_char_f(ch, "%s\r\n", boon_types[i].type);
				return -2;
			}
			else
			{
				const int boon_type = get_valid_boon_type(arg);
				if (*type)
					checked_snprintf(type + strlen(type),
							 MAX_STRING_LENGTH - strlen(type),
							 "OR type = '%d' ", boon_type);
				else
					snprintf(type, MAX_STRING_LENGTH, "type = '%d' ",
						 boon_type);
			}
			break;
		}
		case 'o':
		{
			argument = one_argument(argument, arg);
			if (get_valid_boon_option(arg) == -1)
			{
				send_to_char_f(ch, "&+W'%s' is not a valid boon option.&n\r\n",
					       arg);
				send_to_char("&+cAvailable Boon Options:&n\r\n", ch);
				for (i = 0; i < MAX_BOPT; i++)
					send_to_char_f(ch, "%s\r\n", boon_options[i].option);
				return -2;
			}
			else
			{
				const int boon_option = get_valid_boon_option(arg);
				if (*option)
					checked_snprintf(option + strlen(option),
							 MAX_STRING_LENGTH - strlen(option),
							 "OR opt = '%d' ", boon_option);
				else
					snprintf(option, MAX_STRING_LENGTH, "opt = '%d' ",
						 boon_option);
			}
			break;
		}
		default:
		{
			i = 0;
			while (arg[i] != '\0')
			{
				switch (LOWER(arg[i]))
				{
				case 'h':
				{
					active = TRUE;
					break;
				}
				case 'i':
				{
					inactive = TRUE;
					break;
				}
				case 'm':
				{
					manual = TRUE;
					break;
				}
				case 'r':
				{
					random = TRUE;
					break;
				}
				default:
					break;
				}
				i++;
			}
			break;
		}
		}
	}
	if (!active && !inactive && !random && !manual && !*name && !*type && !*option && !*player)
	{
		// No arguments given, set defaults to 'hmr'
		active = 1;
		random = 1;
		manual = 1;
	}
	// debug("active: %d, inactive: %d, random: %d, manual: %d", active, inactive, random, manual);
	// debug("name: %s, type: %s, option: %s", name, type, option);

	const char *heading =
		"&+WThe Gods of Duris have given you and your allies the following boons:&n\r\n";
	// zone_table[zone_count].number = zone number
	// pad_ansi(zone_table[zone_count].name, 45].c_str() = zone name
	// zone_table[zone_count].avg_mob_level = way to find out range of zone
	const bool has_active_filter = active || inactive;
	const bool has_mode_filter = manual || random;
	const bool has_name_filter = *name != '\0';
	const bool has_type_filter = *type != '\0';
	const bool has_option_filter = *option != '\0';
	const bool has_player_filter = *player != '\0';
	const bool has_any_filter = has_active_filter || has_mode_filter || has_name_filter ||
				    has_type_filter || has_option_filter || has_player_filter;

	// Please do not touch, thanks.
	checked_snprintf(
		dbqry, MAX_STRING_LENGTH,
		"SELECT id, time, duration, racewar, type, opt, criteria, "
		"criteria2, bonus, bonus2, random, author, active, pid, rpt FROM boons "
		"%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s"
		"ORDER BY id ASC",
		(has_any_filter ? "WHERE " : ""), (has_active_filter ? "( " : ""),
		(active ? "active = '1' " : ""), (active && inactive ? "OR " : ""),
		(inactive ? "active = '0' " : ""), (has_active_filter ? ") " : ""),
		(has_active_filter && manual ? "AND " : ""), (manual ? "( " : ""),
		(manual ? "random = '0' " : ""),
		(has_active_filter && random && !manual ? "AND " : ""),
		(random && !manual ? "( " : ""), (random && manual ? "OR " : ""),
		(random ? "random = '1' " : ""), (manual || random ? ") " : ""),
		((has_active_filter || has_mode_filter) && has_name_filter ? "AND " : ""),
		(has_name_filter ? "( " : ""), (has_name_filter ? name : ""),
		(has_name_filter ? ") " : ""),
		((has_active_filter || has_mode_filter || has_name_filter) && has_type_filter ?
			 "AND " :
			 ""),
		(has_type_filter ? "( " : ""), (has_type_filter ? type : ""),
		(has_type_filter ? ") " : ""),
		((has_active_filter || has_mode_filter || has_name_filter || has_type_filter) &&
				 has_option_filter ?
			 "AND " :
			 ""),
		(has_option_filter ? "( " : ""), (has_option_filter ? option : ""),
		(has_option_filter ? ") " : ""),
		((has_active_filter || has_mode_filter || has_name_filter || has_type_filter ||
		  has_option_filter) &&
				 has_player_filter ?
			 "AND " :
			 ""),
		(has_player_filter ? "( " : ""), (has_player_filter ? player : ""),
		(has_player_filter ? ") " : ""));
	// debug(dbqry);
	// Read on the writer; the list follows on a later pulse.
	return sql_read_for(ch, dbqry,
			    [heading](P_char viewer, const sql_rows &rows)
			    {
				    send_to_char(heading, viewer);
				    if (rows.empty())
				    {
					    send_to_char("No results.\r\n", viewer);
					    return;
				    }
				    boon_display_rows(viewer, rows);
			    }) ?
		       TRUE :
		       -1;
}

static void boon_create_told(P_char ch, bool created)
{
	if (ch)
		send_to_char(created ? "Boon successfully created.\r\n" :
				       "Something went wrong.  Boon failed to create.\r\n",
			     ch);
}

// Creates the boon and announces it. ch, when given, is told whether it was created: on
// MariaDB on a later pulse, since the count, the insert and its id come from the writer.
int create_boon(BoonData *bdata, P_char ch)
{
	if (!divine_boon_legacy_admissions_allowed())
		return FALSE;
	if (!bdata)
	{
		debug("create_boon(): NULL bdata passed to function");
		return FALSE;
	}
	const BoonData boon = *bdata;
	const uint64_t runtime_id = ch ? ch->runtime_id : 0;
	boon_reward_definition_view_invalidate();
	return sql_read_work(
		[boon](MYSQL *connection, sql_rows *rows) -> unsigned int
		{
			sql_rows active;
			if (const unsigned int error_code = sql_select(
				    connection, "SELECT COUNT(*) FROM boons WHERE active = 1",
				    &active))
				return error_code;
			if (active.empty() || !active[0][0] || atoi(active[0][0]) >= MAX_BOONS)
				return 0;
			if (const unsigned int error_code = sql_execute(
				    connection,
				    sql_format(
					    "INSERT INTO boons (time, duration, racewar, type, opt, criteria, criteria2, bonus, bonus2, random, author, active, pid, rpt) VALUES "
					    "(%ld, %d, %d, %d, %d, %f, %f, %f, %f, %d, '%s', 1, '%d', '%d')",
					    static_cast<long>(time(nullptr)), boon.duration,
					    boon.racewar, boon.type, boon.option, boon.criteria,
					    boon.criteria2, boon.bonus, boon.bonus2, boon.random,
					    boon.author.c_str(), boon.pid, boon.repeat)))
				return error_code;
			boon_reward_definition_view_invalidate();
			return sql_select(connection, "SELECT LAST_INSERT_ID()", rows);
		},
		[boon, runtime_id](bool ok, const sql_rows &rows)
		{
			const int id = ok && !rows.empty() && rows[0][0] ? atoi(rows[0][0]) : 0;
			if (id > 0)
				boon_notify_snapshot(id, boon.racewar, boon.pid, BN_CREATE);
			else if (ok)
				debug("Maximum number of boons has been reached.  Aborting create_boon().");
			boon_create_told(find_character_by_runtime_id(runtime_id), id > 0);
		});
}

int remove_boon(int id)
{
	// Gona leave boons on the DB for history lookup purposes. Queued on the writer.
	boon_reward_definition_view_invalidate();
	return sql_queue("UPDATE boons SET active='0', duration='0' WHERE id='%d'", id);
}

/* Mob-kill boon text from criteria2 only (matches list vs progress wording). */
static void boon_mob_label(int criteria2, char *buf, size_t len, int for_list)
{
	int r_num;

	if (!buf || !len)
	{
		return;
	}
	if (criteria2 == -1)
	{
		snprintf(buf, len, for_list ? "of anything" : "anything");
		return;
	}
	if (criteria2 > 0 && (r_num = real_mobile(criteria2)) >= 0 && mob_index[r_num].desc2 &&
	    *mob_index[r_num].desc2)
	{
		checked_snprintf(buf, len, "%s", mob_index[r_num].desc2);
		return;
	}
	checked_snprintf(buf, len, "unknown mob");
}

static void boon_race_label(int criteria2, char *buf, size_t len)
{
	if (!buf || !len)
	{
		return;
	}
	if (criteria2 < 0 || criteria2 > LAST_RACE || !race_names_table[criteria2].ansi ||
	    !*race_names_table[criteria2].ansi)
	{
		checked_snprintf(buf, len, "unknown race");
		return;
	}
	checked_snprintf(buf, len, "%s", race_names_table[criteria2].ansi);
}

void boon_notify_snapshot(int id, int racewar, int pid, int action)
{
	if (id <= 0 || (action != BN_CREATE && action != BN_VOID && action != BN_EXPIRE &&
			action != BN_EXTEND && action != BN_REACTIVATE))
		return;
	for (P_desc descriptor = descriptor_list; descriptor; descriptor = descriptor->next)
	{
		P_char character = descriptor->character;
		if (descriptor->connected || !character ||
		    !IS_SET(character->specials.act2, PLR2_BOON) ||
		    (!IS_TRUSTED(character) && ((racewar && GET_RACEWAR(character) != racewar) ||
						(pid && GET_PID(character) != pid))))
			continue;
		if (action == BN_CREATE)
			send_to_char_f(
				character,
				"&+CYou qualify for a new boon (#%d) that has been created.&n\r\n",
				id);
		else if (action == BN_REACTIVATE)
			send_to_char_f(
				character,
				"&+CYou qualify for a boon (#%d) that has been reactivated.&n\r\n",
				id);
		else if (action == BN_EXTEND)
			send_to_char_f(character,
				       "&+CThe duration for Boon # %d has been extended.&n\r\n",
				       id);
		else if (action == BN_EXPIRE)
			send_to_char_f(character, "&+CBoon # %d has expired.&n\r\n", id);
		else
			send_to_char_f(character, "&+CBoon # %d is no longer available.&n\r\n", id);
	}
}

void boon_randomize(P_char ch, char *argument)
{
	send_to_char_f(ch, "Randomizing boon list with argument: %s.\r\n", argument);
	send_to_char_f(ch, "Under construction.\r\n");
	return;
}

void check_boon_completion(P_char ch, P_char victim, double data, int option)
{
	if (!divine_boon_legacy_admissions_allowed())
		return;
	if (!ch || IS_NPC(ch) || option < 0 || option >= MAX_BOPT ||
	    !IS_SET(ch->specials.act2, PLR2_BOON))
		return;
	if (!boon_reward_transaction_submit(ch, victim, data, option))
		logit(LOG_FILE,
		      "boon_reward: component=trigger outcome=submission_unavailable actor=redacted");
}

void boon_publish_transaction_result(P_char ch, double event_data, const boon_reward_result &result)
{
	if (!ch || IS_NPC(ch) || result.pid != static_cast<uint32_t>(GET_PID(ch)))
		return;
	for (size_t index = 0; index < result.entry_count; ++index)
	{
		const auto &entry = result.entries[index];
		if (entry.flags & BOON_RESULT_PROGRESS)
		{
			if (entry.counter >= 0 && !(entry.flags & BOON_RESULT_COMPLETED))
				send_to_char_f(
					ch,
					"&+CYour progress for boon # %u is now %.2f of %.2f.&n\r\n",
					entry.boon_id, entry.counter, entry.criteria);
		}
		if (!(entry.flags & BOON_RESULT_COMPLETED))
			continue;
		send_to_char_f(ch, "&+CYou have completed boon # %u.&n\r\n", entry.boon_id);
		switch (entry.type)
		{
		case BTYPE_EXPM:
			gain_exp(ch, nullptr,
				 static_cast<int>(std::clamp<double>(event_data * entry.bonus,
								     INT_MIN, INT_MAX)),
				 EXP_BOON_SHARE);
			break;
		case BTYPE_EXP:
			gain_exp(
				ch, nullptr,
				static_cast<int>(std::clamp<double>(entry.bonus, INT_MIN, INT_MAX)),
				EXP_BOON);
			break;
		case BTYPE_EPIC:
			if (!gain_epic(ch, EPIC_BOON, GET_PID(ch), static_cast<int>(entry.bonus)))
				send_to_char("&+yNo epic points were awarded for this boon.&n\r\n",
					     ch);
			break;
		case BTYPE_CASH:
		{
			const int cash = static_cast<int>(entry.bonus);
			const cash_boon_context context = { static_cast<int>(entry.boon_id), cash };
			if (cash <= 0 || !currency_transaction_submit_bank_reward(
						 ch, cash, currency_reason_type::boon_reward,
						 entry.boon_id, critical_source_site::combat,
						 critical_deadline_class::background,
						 cash_boon_committed, &context, sizeof(context)))
				send_to_char(
					"Your cash boon could not be deposited. Please contact staff.\r\n",
					ch);
			break;
		}
		case BTYPE_LEVEL:
			if (GET_LEVEL(ch) + 1 <= static_cast<int>(entry.bonus))
			{
				if (static_cast<int>(entry.bonus2))
				{
					GET_EXP(ch) -= new_exp_table[GET_LEVEL(ch) + 1];
					advance_level(ch);
				}
				else
					epic_free_level(ch);
			}
			break;
		case BTYPE_POWER:
		{
			struct affected_type af = {};
			const int field = static_cast<int>(entry.bonus);
			const int bit = static_cast<int>(entry.bonus2);
			if (bit < 0 || bit >= static_cast<int>(sizeof(long) * 8))
				break;
			af.type = TAG_BOON;
			af.duration = 60;
			if (field == 1)
				af.bitvector = static_cast<long>(1) << bit;
			else if (field == 2)
				af.bitvector2 = static_cast<long>(1) << bit;
			else if (field == 3)
				af.bitvector3 = static_cast<long>(1) << bit;
			else if (field == 4)
				af.bitvector4 = static_cast<long>(1) << bit;
			else if (field == 5)
				af.bitvector5 = static_cast<long>(1) << bit;
			else
				break;
			affect_to_char_with_messages(ch, &af,
						     "&+CYour bonus power fa&+cdes away...&n\r\n",
						     "$n&+C's bonus power fades.&n\r\n");
			break;
		}
		case BTYPE_SPELL:
		{
			const int skill = static_cast<int>(entry.bonus);
			if (skill >= 0 && skill < MAX_SKILLS && skills[skill].spell_pointer)
				((*skills[skill].spell_pointer)(56, ch, nullptr, SPELL_TYPE_SPELL,
								ch, nullptr));
			break;
		}
		case BTYPE_STAT:
		{
			sh_int *attribute = nullptr;
			switch (static_cast<int>(entry.bonus))
			{
			case STR:
				attribute = &ch->base_stats.Str;
				break;
			case DEX:
				attribute = &ch->base_stats.Dex;
				break;
			case AGI:
				attribute = &ch->base_stats.Agi;
				break;
			case CON:
				attribute = &ch->base_stats.Con;
				break;
			case POW:
				attribute = &ch->base_stats.Pow;
				break;
			case INT:
				attribute = &ch->base_stats.Int;
				break;
			case WIS:
				attribute = &ch->base_stats.Wis;
				break;
			case CHA:
				attribute = &ch->base_stats.Cha;
				break;
			case LUCK:
				attribute = &ch->base_stats.Luk;
				break;
			case KARMA:
				attribute = &ch->base_stats.Kar;
				break;
			default:
				break;
			}
			if (attribute)
			{
				*attribute = BOUNDED(0, *attribute + 1, 100);
				affect_total(ch, TRUE);
			}
			break;
		}
		case BTYPE_ITEM:
		{
			P_obj reward = read_object(static_cast<int>(entry.bonus), VIRTUAL);
			if (reward)
			{
				if (obj_to_char(reward, ch))
					send_to_char_f(ch, "&+WYou receive %s&+W!&n\r\n",
						       reward->short_description);
			}
			break;
		}
		default:
			break;
		}
	}
}
