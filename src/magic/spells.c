/*
 ***************************************************************************
 *  File: spells.c                                           Part of Duris *
 *  Usage: Preprocessing of spells.                                          *
 *  Copyright  1990, 1991 - see 'license.doc' for complete information.      *
 *  Copyright 1994 - 2008 - Duris Systems Ltd.                             *
 ***************************************************************************
 */

#include "core/prototypes.h"
#include "core/structs.h"
#include "net/comm.h"
#include "world/db.h"
#include "world/events.h"
#include "cmd/interp.h"
#include "core/utils.h"
#include "magic/spells.h"
#include <stdio.h>
#include <string.h>
#include <vector>
#include "combat/ctf.h"
#include "combat/damage.h"
#include "classes/disguise.h"
#include "combat/justice.h"
#include "world/map.h"
#include "classes/necromancy.h"
#include "world/specs.prototypes.h"
#include "world/vnum.obj.h"
#include "world/weather.h"
#include "persistence/persistence_checkpoint.h"
#include "abilities/abilities.h"

/*
   external variables
 */

extern int get_multicast_chars(P_char leader, int m_class, int min_level);
int fight_in_room(P_char ch);
extern P_obj object_list;
extern P_room world;
extern P_nevent ne_schedule[PULSES_IN_TICK];
extern const int top_of_world;
extern struct minor_create_struct minor_create_name_list[];
extern struct zone_data *zone_table;
extern struct sector_data *sector_table;
extern P_index obj_index;
extern const char *dirs[], *dirs2[];
extern const int rev_dir[];
extern P_desc descriptor_list;
extern const struct race_names race_names_table[];
extern struct time_info_data time_info;
extern bool exit_wallable(int room, int dir, P_char ch);
extern bool create_walls(int room, int exit, P_char ch, int level, int type, int power, int decay,
			 const char *short_desc, const char *desc, ulong flags);

void cast_call_lightning(int level, P_char ch, char * /*arg*/, int type, P_char victim,
			 P_obj tar_obj)
{
	P_char next;

	switch (type)
	{
	case SPELL_TYPE_SPELL:
		spell_call_lightning(level, ch, victim, 0);
		break;
	case SPELL_TYPE_POTION:
		send_to_char("Call Lightning cannot be invoked by drinking a potion.\r\n", ch);
		break;
	case SPELL_TYPE_SCROLL:
		if (victim)
			spell_call_lightning(level, ch, victim, 0);
		else if (!tar_obj)
			spell_call_lightning(level, ch, ch, 0);
		break;
	case SPELL_TYPE_STAFF:
		if (!OUTSIDE(ch))
			spell_call_lightning(level, ch, nullptr, 0);
		else
		{
			for (victim = world[ch->in_room].people; victim; victim = next)
			{
				next = victim->next_in_room;
				if (victim != ch)
					spell_call_lightning(level, ch, victim, 0);
			}
		}
		break;
	default:
		send_to_char("Call Lightning does not support that activation.\r\n", ch);
		break;
	}
}

void cast_control_weather(int level, P_char ch, char *arg, int type, P_char /*tar_ch*/,
			  P_obj /*tar_obj*/)
{
	char Gbuf4[MAX_STRING_LENGTH];
	int var;
	struct sector_data *zone;
	const char *variables[] = { "cold", "warm", "wet", "dry", "windy", "calm", "\n" };

	switch (type)
	{
	case SPELL_TYPE_SPELL:

		one_argument(arg, Gbuf4);

		var = old_search_block(Gbuf4, 0, strlen(Gbuf4), variables, 0);
		if (var == -1)
		{
			send_to_char(
				"What kind of weather do you want?\r\n(cold, warm, wet, dry, windy, calm)\r\n",
				ch);
			return;
		}
		if (in_weather_sector(ch->in_room) > -1)
			zone = &sector_table[in_weather_sector(ch->in_room)];
		else
		{
			send_to_char("But there is no weather here!\r\n", ch);
			return;
		}

		if ((zone->climate.flags & NON_CONTROLLABLE) ||
		    (zone->conditions.flags & WEATHER_CONTROLLED))
		{
			send_to_char(
				"Someone seems to have control already of the weather here.\r\n",
				ch);
			return;
		}

		switch (var - 1)
		{
		case 0: /* cold */
			zone->conditions.temp = MAX(zone->conditions.temp - level / 2, -level);
			send_to_weather_sector(ch->in_room, "The temperature suddenly dips.\r\n");
			break;
		case 1: /* warm */
			zone->conditions.temp = MIN(zone->conditions.temp + level / 2, 45 + level);
			send_to_weather_sector(ch->in_room, "The temperature suddenly rises.\r\n");
			break;
		case 2: /* wet */
			if (zone->climate.season_precip[(int)get_season(
				    in_weather_sector(ch->in_room))] == SEASON_NO_PRECIP_EVER)
			{
				send_to_char("There is no moisture in the area!\r\n", ch);
				return;
			}
			if (!zone->conditions.precip_rate)
			{
				zone->conditions.precip_rate++;
				if (zone->conditions.temp > 0)
					send_to_weather_sector(
						ch->in_room,
						"A few drops of rain begin to fall.\r\n");
				else
					send_to_weather_sector(
						ch->in_room,
						"A few flakes of snow begin to fall.\r\n");
			}
			else
			{
				zone->conditions.precip_rate += level;
				if (zone->conditions.temp > 0)
					send_to_weather_sector(ch->in_room,
							       "It rains a bit faster.\r\n");
				else
					send_to_weather_sector(
						ch->in_room,
						"The snow comes down a bit harder.\r\n");
			}
			zone->conditions.humidity = MIN(100, zone->conditions.humidity + level);
			break;
		case 3: /* dry */
			if (!zone->conditions.humidity && !zone->conditions.precip_rate)
			{
				send_to_char("There's no more moisture left in the air!\r\n", ch);
				return;
			}
			else
			{
				if (zone->conditions.precip_rate)
				{
					zone->conditions.precip_rate =
						MAX(0, zone->conditions.precip_rate - level);
					if (zone->conditions.precip_rate)
					{
						if (zone->conditions.temp > 0)
							send_to_weather_sector(
								ch->in_room,
								"The rain lets up suddenly.\r\n");
						else
							send_to_weather_sector(
								ch->in_room,
								"The snow suddenly lets up a bit.\r\n");
					}
				}
				else
				{
					zone->conditions.humidity =
						MAX(0, zone->conditions.humidity - level);
					send_to_weather_sector(ch->in_room,
							       "The air feels a bit drier.\r\n");
				}
			}
			break;
		case 4: /* windy */
			zone->conditions.windspeed += level / 2;
			send_to_weather_sector(ch->in_room, "The wind picks up.\r\n");
			break;
		case 5: /* calm */
			zone->conditions.windspeed -= level;
			if (zone->conditions.windspeed <= 0)
			{
				zone->conditions.windspeed = 0;
				send_to_weather_sector(
					ch->in_room,
					"The air seems to come to a stagnant, dead halt.\r\n");
			}
			else
				send_to_weather_sector(ch->in_room,
						       "The wind calms down a bit.\r\n");
			break;
		default:
			break;
		}
		SET_BIT(zone->conditions.flags, WEATHER_CONTROLLED);
		break;
	default:
		logit(LOG_DEBUG, "Serious screw-up in control weather!");
		break;
	}
}

void cast_minor_creation(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
			 P_obj tar_obj)
{
	int i;
	sh_int obj_num;

	obj_num = 0;
	tar_obj = NULL; /* in case silly thing provides a tar_obj */

	if (!arg)
	{
		send_to_char("You really should focus on what it is you're trying to create.\r\n",
			     ch);
		return;
	}
	for (i = 0; minor_create_name_list[i].keyword[0]; i++)
	{
		if (isname(arg, minor_create_name_list[i].keyword))
		{
			obj_num = minor_create_name_list[i].obj_number;
			break;
		}
	}

	if (obj_num == 0)
	{
		send_to_char("You cannot fathom the power needed to create that.\r\n", ch);
		return;
	}
	else
	{
		tar_obj = read_object(obj_num, VIRTUAL);
		if (tar_obj)
			SET_BIT(tar_obj->extra_flags, ITEM_NOSELL);
		else
			logit(LOG_DEBUG, "cast_minor_create(): obj %d not loadable", obj_num);
	}

	spell_minor_creation(level, ch, 0, tar_obj);
}

void cast_channel(int level, P_char ch, char * /*arg*/, int type, P_char /*tar_ch*/,
		  P_obj /*tar_obj*/)
{
	P_char t_ch, is_head = get_linked_char(ch, LNK_CONSENT);
	P_obj t_obj;
	int num_valid_chars = 0, obj_found = FALSE, obj_num;
	int curr_time = time(NULL);

	switch (type)
	{
	case SPELL_TYPE_SPELL:
		if (!IS_PC(ch))
			return;
		if (ch->only.pc->pc_timer[3] + 7200 > curr_time)
		{
			send_to_char(
				"You have not built up enough energy to summon another diety.\r\n",
				ch);
			return;
		}
		if (!is_head)
		{ // caster is the head
			if ((num_valid_chars = get_multicast_chars(ch, CLASS_CLERIC, 51)) < 3)
			{
				send_to_char(
					"You need more participants to begin the channeling.\r\n",
					ch);
				return;
			}
			else
				t_ch = ch;
		}
		else
		{ // caster is a participant, is_head is leader
			if ((num_valid_chars = get_multicast_chars(is_head, CLASS_CLERIC, 51)) < 4)
			{
				send_to_char(
					"Your channeler needs more participants to begin the channeling.\r\n",
					ch);
				return;
			}
			else
				t_ch = is_head;
		}

		// Ok we have the participants, now check for the object
		if (IS_EVIL(ch))
			obj_num = EVIL_AVATAR_OBJ;
		else
			obj_num = GOOD_AVATAR_OBJ;

		for (t_obj = world[ch->in_room].contents; t_obj; t_obj = t_obj->next_content)
		{
			if (obj_index[t_obj->R_num].virtual_number == obj_num)
			{
				obj_found = TRUE;
				break;
			}
		}
		if (obj_found)
		{
			spell_channel(level, ch, t_ch, t_obj);
			return;
		}
		else if (t_ch == ch)
		{
			if (IS_EVIL(ch))
				t_obj = read_object(EVIL_AVATAR_OBJ, VIRTUAL);
			else
				t_obj = read_object(GOOD_AVATAR_OBJ, VIRTUAL);
			if (!t_obj)
			{
				send_to_char(
					"Avatar summoning object missing, please tell a god.\r\n",
					ch);
				return;
			}
			t_obj->timer[0] = 0;
			obj_to_room(t_obj, ch->in_room);
			act("$n's eyes roll back in $s head as $e begins the incantation... specs of light begin to form in the room.",
			    FALSE, ch, 0, 0, TO_ROOM);
			act("Your eyes roll back in your head as you begin the incantation... specs of light begin to form in the room.",
			    FALSE, ch, 0, 0, TO_CHAR);
			set_obj_affected(t_obj, 500, TAG_OBJ_DECAY, 0);
			spell_channel(level, ch, t_ch, t_obj);
			return;
		}
		send_to_char("The channeler must begin the incantation.\r\n", ch);
		break;
	case SPELL_TYPE_POTION:
		break;
	case SPELL_TYPE_SCROLL:
		break;
	case SPELL_TYPE_WAND:
		break;
	case SPELL_TYPE_STAFF:
		break;
	default:
		logit(LOG_DEBUG, "Serious screw-up in channel!");
		break;
	}
}

int planes_room_num[] = { 23801, 23201, 12401, 24401, 19701, 25401, SURFACE_MAP_START,
			  32385, 26600, 0 };

const char *planes_name[] = { "earth", "water", "ethereal", "air",	"astral",
			      "fire",  "prime", "hell",	    "negative", "\n" };

// How many may pass a gate or nether gate. Zero or below means no limit.
static int gate_throughput()
{
	return get_property("portals.gate.maxToPass", -1);
}

// A gate or nether gate stays open this many pulses.
static int gate_decay()
{
	return get_property("portals.gate.decayTimeout", 240);
}

static std::string gate_common_facts()
{
	const int throughput = gate_throughput();
	return fact("People who can pass",
		    throughput > 0 ? std::to_string(throughput) : "no limit") +
	       fact("Stays open", real_time(gate_decay())) +
	       "  You and any target must be raidable.\n";
}

std::string gate_facts(P_char /*ch*/)
{
	return gate_common_facts() +
	       "  It fails from or to a hometown, castle or no-gate room.\n"
	       "  It fails going to a no-magic room.\n"
	       "  It cannot run from prime to prime except from a map room.\n";
}

std::string nether_gate_facts(P_char /*ch*/)
{
	return gate_common_facts() + "  It fails from or to a hometown, castle or no-gate room.\n";
}

void cast_gate(int level, P_char ch, char *arg, int type, P_char tar_ch, P_obj /*tar_obj*/)
{
	struct portal_settings set = {
		752, /* portal type  */
		-1, /* from room */
		-1, /* to room */
		0, /* How many can pass before closes */
		0, /* Timeout before anyone can enter after open */
		0, /* Timeout before next person can enter */
		0, /* Lag person gets when steps out portal */
		0 /* Portal decay timer */
	};
	struct portal_create_messages msg = {
		/*ch   */ "The portal opens for a brief second and then closes.\r\n",
		/*ch r */ 0,
		/*vic  */ 0,
		/*vic r*/ 0,
		/*ch   */
		"&+cA sudden breeze blows by, creating a &+ycloud of dust&+c that quickly condenses into $p&n&+c.",
		/*ch r */
		"&+cA sudden breeze blows by, creating a &+ycloud of dust&+c that quickly condenses into $p&n&+c.",
		/*vic  */
		"&+cA sudden breeze blows by, creating a &+ycloud of dust&+c that quickly condenses into $p&n&+c.",
		/*vic r*/
		"&+cA sudden breeze blows by, creating a &+ycloud of dust&+c that quickly condenses into $p&n&+c.",
		/*npc  */ 0,
		/*bad  */ "Gate is used for interplanar travel, try walking!\n"
	};

	char Gbuf4[MAX_STRING_LENGTH];
	int to_room, plane_id, from_zone, from_room;

	if ((ch && !is_Raidable(ch, 0, 0)) || (tar_ch && !is_Raidable(tar_ch, 0, 0)))
	{
		send_to_char("&+WYou or your target is not raidable. The spell fails!\r\n", ch);
		return;
	}

	switch (type)
	{
	case SPELL_TYPE_SPELL:
		one_argument(arg, Gbuf4);

		plane_id = search_block(Gbuf4, planes_name, FALSE);
		if ((plane_id < 0) || (plane_id > 8))
		{
			send_to_char(
				"You may only travel to the Prime, Negative, Hell, Ethereal, Astral, Earth, Fire, Water or Air planes!\r\n",
				ch);
			return;
		}
		from_room = ch->in_room;
		from_zone = world[from_room].zone;

		if (plane_id != 6)
		{
			if (from_zone == world[MAX(0, real_room(planes_room_num[plane_id]))].zone)
			{
				/*
					   trying to use gate as a teleport, nah nah
					 */
				send_to_char(msg.bad_target_caster, ch);
				return;
			}

			if (plane_id == 8)
				to_room = real_room(number(26601, 26681));
			else if (plane_id == 7)
				to_room = real_room(number(32101, 32399));
			else
				do
				{
					to_room = get_room_in_zone(planes_room_num[plane_id], ch);
				} while (zone_table[world[to_room].zone].flags & ZONE_CLOSED);
		}
		else
		{
			if ((from_zone == world[MAX(0, real_room(SURFACE_MAP_START))].zone) ||
			    (from_zone == world[MAX(0, real_room(UD_MAP_START))].zone))
			{
				/* trying to use gate as a teleport, nah nah  */
				send_to_char(msg.bad_target_caster, ch);
				return;
			}

			do
			{
				to_room = number(real_room(planes_room_num[6]), top_of_world);
			} while ((world[MAX(0, real_room(planes_room_num[1]))].zone ==
				  world[to_room].zone) ||
				 (world[to_room].sector_type == SECT_OCEAN) ||
				 (world[to_room].sector_type == SECT_FIREPLANE) ||
				 (world[to_room].zone == 83) || (world[to_room].zone == 260) ||
				 (world[to_room].sector_type == SECT_AIR_PLANE) ||
				 (world[to_room].sector_type ==
				  SECT_MOUNTAIN) || /* mountains are no-walk on maps nowdays*/
				 (world[to_room].sector_type ==
				  SECT_UNDRWLD_MOUNTAIN) || /* underworld mountains double so */
				 (zone_table[world[to_room].zone].flags & ZONE_CLOSED) ||
				 (!IS_MAP_ROOM(to_room)) // not a map room
			);
		}

		if ((to_room == NOWHERE) || (to_room == from_room) ||
		    IS_ROOM(to_room, ROOM_NO_MAGIC) || IS_ROOM(from_room, ROOM_NO_GATE) ||
		    IS_ROOM(to_room, ROOM_NO_GATE) || IS_HOMETOWN(to_room) ||
		    IS_HOMETOWN(from_room))
		{
			send_to_char(msg.fail_to_caster, ch);
			return;
		}

		if (is_prime_plane(from_room) && is_prime_plane(to_room) && !IS_MAP_ROOM(from_room))
		{
			send_to_char(msg.fail_to_caster, ch);
			return;
		}

		set.to_room = to_room;
		set.throughput = gate_throughput();
		set.init_timeout = get_property("portals.gate.initTimeout", 0);
		set.post_enter_timeout = get_property("portals.gate.postEnterTimeout", 0);
		set.post_enter_lag = get_property("portals.gate.postEnterLag", 0);
		set.decay_timer = gate_decay();

		if (spell_general_portal(level, ch, 0, &set, &msg))
		{
			snprintf(Gbuf4, MAX_STRING_LENGTH,
				 "A gateway is opened to the %s plane!\r\n", planes_name[plane_id]);
			send_to_char(Gbuf4, ch);
		}

		break;
	default:
		send_to_char("Gate requires a spell, scroll, wand or staff and a named plane.\r\n",
			     ch);
		break;
	}
}

void cast_nether_gate(int level, P_char ch, char *arg, int type, P_char tar_ch, P_obj /*tar_obj*/)
{
	struct portal_settings set = {
		781, /* portal type  */
		-1, /* from room */
		-1, /* to room */
		0, /* How many can pass before closes */
		0, /* Timeout before anyone can enter after open */
		0, /* Timeout before next person can enter */
		0, /* Lag person gets when steps out portal */
		0 /* Portal decay timer */
	};
	struct portal_create_messages msg = {
		/*ch   */ "The portal opens for a brief second and then closes.\r\n",
		/*ch r */ 0,
		/*vic  */ 0,
		/*vic r*/ 0,
		/*ch   */
		"&+LA dark &n&+brift&+L peels through reality, accompanied by the &n&+gstench&+L of &+Rhell.",
		/*ch r */
		"&+LA dark &n&+brift&+L peels through reality, accompanied by the &n&+gstench&+L of &+Rhell.",
		/*vic  */
		"&+LA dark &n&+brift&+L peels through reality, accompanied by the &n&+gstench&+L of &+Rhell.",
		/*vic r*/
		"&+LA dark &n&+brift&+L peels through reality, accompanied by the &n&+gstench&+L of &+Rhell.",
		/*npc  */ 0,
		/*bad  */ "Nether gate is used for interplanar travel, try walking!\n"
	};

	char Gbuf4[MAX_STRING_LENGTH];
	int to_room, plane_id, from_zone, from_room;

	if ((ch && !is_Raidable(ch, 0, 0)) || (tar_ch && !is_Raidable(tar_ch, 0, 0)))
	{
		send_to_char("&+WYou or your target is not raidable. The spell fails!\r\n", ch);
		return;
	}

	switch (type)
	{
	case SPELL_TYPE_SPELL:
		one_argument(arg, Gbuf4);

		plane_id = search_block(Gbuf4, planes_name, FALSE);
		if ((plane_id < 0) || (plane_id > 8))
		{
			send_to_char(
				"You may only travel to the Negative, Hell, Ethereal, Astral, Earth, Fire, Water or Air planes!\r\n",
				ch);
			return;
		}
		from_room = ch->in_room;
		from_zone = world[from_room].zone;

		if (plane_id != 6)
		{
			if (from_zone == world[MAX(0, real_room(planes_room_num[plane_id]))].zone)
			{
				/*
					   trying to use gate as a teleport, nah nah
					 */
				send_to_char(msg.bad_target_caster, ch);
				return;
			}
			if (plane_id == 8)
				to_room = real_room(number(26601, 26681));
			else
				to_room = get_room_in_zone(planes_room_num[plane_id], ch);
		}
		else
		{
			if ((from_zone == world[MAX(0, real_room(SURFACE_MAP_START))].zone) ||
			    (from_zone == world[MAX(0, real_room(UD_MAP_START))].zone))
			{
				/*
					   trying to use gate as a teleport, nah nah
					 */
				send_to_char(msg.bad_target_caster, ch);
				return;
			}
			do
			{
				to_room = number(real_room(planes_room_num[3]), top_of_world);
			} while ((world[MAX(0, real_room(planes_room_num[1]))].zone ==
				  world[to_room].zone) ||
				 (world[to_room].sector_type == SECT_OCEAN) ||
				 (world[to_room].sector_type == SECT_FIREPLANE) ||
				 (world[to_room].zone == 83) || (world[to_room].zone == 260) ||
				 (world[to_room].sector_type == SECT_AIR_PLANE));
		}

		if ((to_room == NOWHERE) || (to_room == from_room) ||
		    IS_ROOM(from_room, ROOM_NO_GATE) || IS_ROOM(to_room, ROOM_NO_GATE) ||
		    IS_HOMETOWN(to_room) || IS_HOMETOWN(from_room))
		{
			send_to_char(msg.fail_to_caster, ch);
			return;
		}

		set.to_room = to_room;
		set.throughput = gate_throughput();
		set.init_timeout = get_property("portals.gate.initTimeout", 0);
		set.post_enter_timeout = get_property("portals.gate.postEnterTimeout", 0);
		set.post_enter_lag = get_property("portals.gate.postEnterLag", 0);
		set.decay_timer = gate_decay();

		if (spell_general_portal(level, ch, 0, &set, &msg))
		{
			snprintf(Gbuf4, MAX_STRING_LENGTH,
				 "A gateway is opened to the %s plane!\r\n", planes_name[plane_id]);
			send_to_char(Gbuf4, ch);
		}

		break;
	default:
		logit(LOG_DEBUG, "Serious screw-up in nether gate!");
		break;
	}
}

int char_is_on_plane(P_char ch)
{
	int i;

	if (IS_ALIVE(ch))
	{
		for (i = 0; i < 9; i++)
		{
			// Skip Prime plane.
			if (i == 6)
			{
				continue;
			}
			if (world[ch->in_room].zone ==
			    world[MAX(0, real_room(planes_room_num[i]))].zone)
			{
				return TRUE;
			}
		}
	}
	return FALSE;
}

// A druid must reach this level to plane shift.
static int plane_shift_druid_level()
{
	return 41;
}

std::string plane_shift_facts(P_char /*ch*/)
{
	return fact("Level a druid needs", std::to_string(plane_shift_druid_level())) +
	       "  You and any target must be raidable.\n"
	       "  It fails from or to a hometown or no-gate room, or to a no-magic room.\n"
	       "  To reach prime you must be on the water, fire or air plane.\n";
}

void cast_plane_shift(int /*level*/, P_char ch, char *arg, int type, P_char tar_ch,
		      P_obj /*tar_obj*/)
{
	char Gbuf4[MAX_STRING_LENGTH];
	int to_room, plane_id, from_zone;

	if (!IS_ALIVE(ch))
	{
		if (ch)
			send_to_char("The dead do not shift!\r\n", ch);
		return;
	}

	if (!is_Raidable(ch, 0, 0) || (tar_ch && !is_Raidable(tar_ch, 0, 0)))
	{
		send_to_char("&+WYou or your target is not raidable. The spell fails!\r\n", ch);
		return;
	}

	switch (type)
	{
	case SPELL_TYPE_SPELL:
		one_argument(arg, Gbuf4);

		if ((GET_CLASS(ch, CLASS_DRUID) ||
		     (IS_MULTICLASS_PC(ch) && GET_SECONDARY_CLASS(ch, CLASS_DRUID))) &&
		    GET_LEVEL(ch) < plane_shift_druid_level())
		{
			send_to_char("You must reach level 41 to use this ability.\r\n", ch);
			return;
		}
		/*
			 *   Allowing mortals to shift, gate, word and well from ocean tiles
			 *   to encourage naval battles: 22Aug08 Lucrot
			 *
			 *   if (world[ch->in_room].sector_type == SECT_OCEAN)
			 *    {
			 *      send_to_char("Chant such a complex spell while swimming?\r\n", ch);
			 *      return;
			 *    }
			 */
		// plane_id
		// 0    earth,
		// 1    water,
		// 2    ethereal,
		// 3    air,
		// 4    astral,
		// 5    fire,
		// 6    prime,
		// 7    hell,
		// 8    negative,

		plane_id = search_block(Gbuf4, planes_name, FALSE);

#if defined(CTF_MUD) && (CTF_MUD == 1)
		if (ctf_carrying_flag(ch) == CTF_PRIMARY)
		{
			send_to_char("You can't carry that with you.\r\n", ch);
			drop_ctf_flag(ch);
		}
#endif

		if (plane_id == 6 && char_is_on_plane(ch) && !IS_MULTICLASS_PC(ch) &&
		    (GET_PRIME_CLASS(ch, CLASS_DRUID) || GET_PRIME_CLASS(ch, CLASS_BLIGHTER)))
		{
			act("$n slowly fades away...", 0, ch, 0, 0, TO_ROOM);
			char_from_room(ch);
			snprintf(Gbuf4, MAX_STRING_LENGTH, "You materialize on the %s plane!\r\n",
				 planes_name[plane_id]);
			send_to_char(Gbuf4, ch);
			char_to_room(ch, real_room(GET_BIRTHPLACE(ch)), 0);
			act("$n slowly materializes...", 0, ch, 0, 0, TO_ROOM);
			return;
		}
		if ((plane_id < 0) || (plane_id > 8))
		{
			send_to_char(
				"You may only travel to the Prime, Negative, Hell, Ethereal, Astral, Earth, Fire, Water or Air planes!\r\n",
				ch);
			return;
		}
		from_zone = world[ch->in_room].zone;

		if (plane_id != 6)
		{
			if (from_zone == world[MAX(0, real_room(planes_room_num[plane_id]))].zone)
			{
				send_to_char(
					"Plane shift is used for interplanar travel, try walking!\n",
					ch);
				return;
			}
			if (plane_id == 8)
			{
				to_room = real_room(number(26601, 26681));
			}
			else
			{
				do
				{
					to_room = get_room_in_zone(planes_room_num[plane_id], ch);
				} while (zone_table[world[to_room].zone].flags & ZONE_CLOSED);
			}
		}
		else
		{
			// If not on water plane, fire plane, or air plane.. gotta walk.
			if ((from_zone != world[MAX(0, real_room(planes_room_num[1]))].zone) &&
			    (world[ch->in_room].sector_type != SECT_FIREPLANE) &&
			    (world[ch->in_room].sector_type != SECT_AIR_PLANE))
			{
				/*  trying to use plane shift as a teleport, nah nah  */
				send_to_char(
					"&+WPlane shift is used for interplanar travel, try walking!&n\n",
					ch);
				return;
			}
			do
			{
				to_room = number(real_room(planes_room_num[6]), top_of_world);
			} while ((world[MAX(0, real_room(planes_room_num[1]))].zone ==
				  world[to_room].zone) ||
				 (world[to_room].sector_type == SECT_OCEAN) ||
				 (world[to_room].sector_type == SECT_FIREPLANE) ||
				 (world[to_room].zone == 83) || (world[to_room].zone == 260) ||
				 (world[to_room].sector_type == SECT_AIR_PLANE) ||
				 (world[to_room].sector_type ==
				  SECT_MOUNTAIN) || /* mountains are no-walk on maps nowdays*/
				 (world[to_room].sector_type ==
				  SECT_UNDRWLD_MOUNTAIN) || /* underworld mountains double so */
				 (zone_table[world[to_room].zone].flags & ZONE_CLOSED) ||
				 (!IS_MAP_ROOM(to_room)) // not a map room
			);
		}

		if ((to_room == NOWHERE) || (to_room == ch->in_room) ||
		    IS_ROOM(to_room, ROOM_NO_MAGIC) || IS_ROOM(ch->in_room, ROOM_NO_GATE) ||
		    IS_ROOM(to_room, ROOM_NO_GATE) || IS_HOMETOWN(to_room) ||
		    IS_HOMETOWN(ch->in_room))
		{
			send_to_char("Strange... nothing happens.\r\n", ch);
			return;
		}
		act("$n slowly fades away...", 0, ch, 0, 0, TO_ROOM);
		char_from_room(ch);
		snprintf(Gbuf4, MAX_STRING_LENGTH, "You materialize in the %s plane!\r\n",
			 planes_name[plane_id]);
		send_to_char(Gbuf4, ch);
		char_to_room(ch, to_room, 0);
		act("$n slowly materializes...", 0, ch, 0, 0, TO_ROOM);
		break;
	default:
		logit(LOG_DEBUG, "Serious screw-up in plane shift!");
		break;
	}
}

// Aura of rebirth leaves its caster this many hit points after raising `raised` corpses.
static int aura_of_rebirth_hit_points(int raised)
{
	return (20 - raised);
}

// Raising more corpses than this kills the caster.
static int aura_of_rebirth_fatal_above()
{
	return 19;
}

static int aura_of_rebirth_lag(int raised)
{
	return raised * PULSE_VIOLENCE;
}

std::string aura_of_rebirth_facts(P_char ch)
{
	return fact("Your hit points after",
		    std::to_string(aura_of_rebirth_hit_points(0)) + ", less 1 per corpse raised") +
	       fact("Corpses that kill you", std::to_string(aura_of_rebirth_fatal_above() + 1)) +
	       fact("Afterwards, lag per corpse", seconds(aura_of_rebirth_lag(1))) +
	       "  Each raise also lags you as resurrect does.\n" + resurrect_facts(ch) +
	       "  It raises every player corpse in the room.\n"
	       "  It charges hit points only if at least one corpse is successfully raised.\n"
	       "  It is refused while anyone in the room is fighting.\n";
}

void cast_area_resurrect(int level, P_char ch, char * /*arg*/, [[maybe_unused]] int type,
			 P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	P_obj t_obj;
	P_obj obj;
	int i = 0;

	if (!ch)
		return;

	if (fight_in_room(ch))
	{
		send_to_char("There is no way to focus enough in this room!!\r\n", ch);
		return;
	}

	send_to_char(
		"&+rYou silently prepare for the incantation, as it will surely draw you close to &+Ldeath&+r.\r\n",
		ch);

	for (obj = world[ch->in_room].contents; obj; obj = t_obj)
	{
		t_obj = obj->next_content;
		if (obj->type == ITEM_CORPSE && IS_SET(obj->value[1], PC_CORPSE))
		{
			if (resurrect_corpse(level, ch, obj))
				i++;
		}
	}

	if (IS_TRUSTED(ch) || i == 0)
		return;

	GET_HIT(ch) = aura_of_rebirth_hit_points(i);
	update_pos(ch);

	if (i > aura_of_rebirth_fatal_above())
	{
		send_to_char(
			"&+rThe strain on your body is too much, and the &+Ccold &+rembrace of &+Ldeath&+r welcomes you.&n\r\n",
			ch);
		die(ch, ch);
	}
	else
	{
		send_to_char(
			"&+LThe strain of returning your comrade's souls to their bodies is almost too much...&n\r\n",
			ch);
		CharWait(ch, aura_of_rebirth_lag(i));
	}
}

// Every wall stays this many pulses.
static int wall_decay()
{
	return 1800;
}

// A stone, iron or force wall's strength: what hits must wear away.
static int wall_strength(int level)
{
	return level;
}

// wall_generic() reads the numbers below when someone meets a wall.

// A wall climber goes over a wall when this roll beats wall_climb_above().
int wall_climb_roll(const Rolls &rolls)
{
	return rolls.number(1, 100);
}

int wall_climb_above()
{
	return 60;
}

// Hitting a breakable wall lags the hitter this many pulses.
int wall_hit_lag()
{
	return PULSE_VIOLENCE * 4;
}

// Protection from fire leaves this much of a wall of flames' burn.
int wall_of_flames_protected(int dam)
{
	return dam / 3;
}

// A wall of flames kills whoever it would leave under this many hit points.
int wall_of_flames_margin()
{
	return 8;
}

// Protection from cold leaves this much of a wall of ice's chill.
int wall_of_ice_protected(int dam)
{
	return dam - dam / 3;
}

int wall_of_ice_bump(int dam)
{
	return MAX(dam / 2, 20);
}

int wall_of_ice_climb(int dam)
{
	return MAX(dam, 20);
}

// Protection from lightning leaves this much of a lightning curtain's shock.
int lightning_curtain_protected(int dam)
{
	return dam - dam / 3;
}

// A lightning curtain kills whoever it would leave under this many hit points.
int lightning_curtain_margin()
{
	return 10;
}

// A roll of 0 lets someone through a prismatic wall, for this many hit points.
int prismatic_wall_pass_roll(const Rolls &rolls)
{
	return rolls.number(0, 2);
}

int prismatic_wall_pass_cost()
{
	return 75;
}

// The colour a bump into a prismatic wall lands on.
int prismatic_wall_colour_roll(const Rolls &rolls)
{
	return rolls.number(0, 6);
}

int prismatic_wall_red()
{
	return 100;
}

int prismatic_wall_orange()
{
	return 70;
}

int prismatic_wall_yellow()
{
	return 40;
}

// The level a prismatic wall casts its other colours at.
int prismatic_wall_effect_level()
{
	return 50;
}

int prismatic_wall_saved(int dam)
{
	return dam >> 1;
}

// A web's paralysis, in pulses.
int web_paralysis(const Rolls &rolls)
{
	return rolls.number(4, 15) * WAIT_SEC;
}

// A roll of 0 lets someone through a life ward unharmed.
int life_ward_pass_roll(const Rolls &rolls)
{
	return rolls.number(0, 3);
}

int life_ward_climb_drain(const Rolls &rolls)
{
	return rolls.number(10, 28);
}

int life_ward_bump_drain(const Rolls &rolls)
{
	return rolls.number(8, 22);
}

static std::string wall_climb_text()
{
	return std::to_string(wall_climb_roll(highest_rolls) - wall_climb_above()) + "%";
}

std::string wall_climbing_innate_facts(P_char /*ch*/)
{
	return fact("Chance to get over a wall", wall_climb_text()) +
	       "  It works on walls of ice, force, iron, stone and bones, and on prismatic\n"
	       "  walls, life wards and watching walls. Ice and a life ward still hurt.\n";
}

static std::string wall_breakable_facts()
{
	return fact("Lag from hitting it", seconds(wall_hit_lag())) +
	       "  Your own hit destroys it.\n";
}

static std::string wall_exit_facts()
{
	return fact("Stays", real_time(wall_decay())) +
	       "  It blocks the exit you name. Doors and exits with a wall refuse it.\n";
}

// A wall of flames' or lightning curtain's damage to those who cross it.
static int wall_of_flames_power(const Rolls &rolls, int level)
{
	return rolls.dice(level / 4, 10);
}

std::string wall_of_flames_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	const Range burn = { wall_of_flames_power(lowest_rolls, level),
			     wall_of_flames_power(highest_rolls, level) };
	return fact("Burn when crossing", show(burn) + " at your level, " + std::to_string(level)) +
	       fact("With protection from fire", show({ wall_of_flames_protected(burn.low),
							wall_of_flames_protected(burn.high) })) +
	       fact("It kills anyone it would leave under",
		    std::to_string(wall_of_flames_margin()) + " hit points") +
	       "  Crossing also tries to blind them. Those who enjoy fire heal by it instead.\n"
	       "  An NPC that is not a pet or morph takes 1.\n" +
	       wall_exit_facts() + "  It will not stay lit underwater.\n";
}

void spell_wall_of_flames(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
			  P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (IS_ROOM(ch->in_room, ROOM_UNDERWATER))
	{
		send_to_char("Fire has a problem staying lit underwater...", ch);
		return;
	}

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, WALL_OF_FLAMES,
			 wall_of_flames_power(live_rolls, level), wall_decay(),
			 "&+Ra billowing wall of flames&n",
			 "&+RA towering wall of flames is here to the %s.&n", 0))
	{
		snprintf(
			buf1, MAX_STRING_LENGTH,
			"&+RYou feel a blast of heat as a huge wall of flames bursts to the %s!&n\r\n",
			dirs[var]);
		snprintf(
			buf2, MAX_STRING_LENGTH,
			"&+RYou feel a blast of heat as a huge wall of flames bursts to the %s!&n\r\n",
			dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

static int wall_of_ice_power()
{
	return 40;
}

std::string wall_of_ice_facts(P_char /*ch*/)
{
	const int power = wall_of_ice_power();
	return fact("Strength", std::to_string(power)) +
	       fact("Bumping it takes",
		    std::to_string(wall_of_ice_bump(power)) + " hit points, never below 1") +
	       fact("A wall climber gets over", wall_climb_text()) +
	       fact("Going over takes", "up to " + std::to_string(wall_of_ice_climb(power)) +
						" hit points, never below 1") +
	       fact("With protection from cold",
		    "up to " + std::to_string(wall_of_ice_climb(wall_of_ice_protected(power)))) +
	       wall_breakable_facts() + wall_exit_facts();
}

void spell_wall_of_ice(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
		       P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, WALL_OF_ICE, wall_of_ice_power(),
			 wall_decay(), "&+Wa wall of ice&N",
			 "&+WA huge block of solid ice is here to the %s.&n", 0))
	{
		SET_BIT(EXIT(ch, var)->exit_info, EX_BREAKABLE);
		SET_BIT(VIRTUAL_EXIT((world[ch->in_room].dir_option[var])->to_room, rev_dir[var])
				->exit_info,
			EX_BREAKABLE);

		snprintf(buf1, MAX_STRING_LENGTH,
			 "&+WYou feel a gust of cold as a huge block of ice forms to the %s!&n\r\n",
			 dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH,
			 "&+WYou feel a gust of cold as a huge block of ice forms to the %s!&n\r\n",
			 dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

std::string life_ward_facts(P_char /*ch*/)
{
	const int pass = life_ward_pass_roll(highest_rolls) - life_ward_pass_roll(lowest_rolls) + 1;
	return "  You pass your own ward.\n" +
	       fact("Anyone else passes unharmed", "1 in " + std::to_string(pass)) +
	       fact("Vitality lost bumping it", show({ life_ward_bump_drain(lowest_rolls),
						       life_ward_bump_drain(highest_rolls) }) +
							", never below 1") +
	       fact("A wall climber gets over", wall_climb_text()) +
	       fact("Vitality lost going over", show({ life_ward_climb_drain(lowest_rolls),
						       life_ward_climb_drain(highest_rolls) })) +
	       wall_exit_facts();
}

void cast_life_ward(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
		    P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, LIFE_WARD, 40, wall_decay(),
			 "&+La wall of &n&+bnegative energy&n",
			 "&+LA strange blackness cloaks the %s exit here.&n", 0))
	{
		snprintf(buf1, MAX_STRING_LENGTH,
			 "&+LA wall of blackness begins to spread to the %s!&n\r\n", dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH,
			 "&+LA wall of blackness begins to spread to the %s!&n\r\n",
			 dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

std::string wall_of_stone_facts(P_char ch)
{
	return fact("Strength", std::to_string(wall_strength(GET_LEVEL(ch))) + " at your level") +
	       fact("A wall climber gets over", wall_climb_text()) + wall_breakable_facts() +
	       wall_exit_facts();
}

void spell_wall_of_stone(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
			 P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, WALL_OF_STONE, wall_strength(level),
			 wall_decay(), "&+La greyish stone wall&N",
			 "&+LA greyish stone wall is here to the %s.&n", 0))
	{
		SET_BIT(EXIT(ch, var)->exit_info, EX_BREAKABLE);
		SET_BIT(VIRTUAL_EXIT((world[ch->in_room].dir_option[var])->to_room, rev_dir[var])
				->exit_info,
			EX_BREAKABLE);

		snprintf(buf1, MAX_STRING_LENGTH, "&+LA block of grey stone forms to the %s!&n\r\n",
			 dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH, "&+LA block of grey stone forms to the %s!&n\r\n",
			 dirs[rev_dir[var]]);
		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

std::string wall_of_iron_facts(P_char ch)
{
	return fact("Strength", std::to_string(wall_strength(GET_LEVEL(ch))) + " at your level") +
	       fact("A wall climber gets over", wall_climb_text()) + wall_breakable_facts() +
	       wall_exit_facts();
}

void spell_wall_of_iron(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
			P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, WALL_OF_IRON, wall_strength(level),
			 wall_decay(), "&+ya massive wall of iron&N",
			 "&+yA massive wall of iron is here to the %s.&n", 0))
	{
		SET_BIT(EXIT(ch, var)->exit_info, EX_BREAKABLE);
		SET_BIT(VIRTUAL_EXIT((world[ch->in_room].dir_option[var])->to_room, rev_dir[var])
				->exit_info,
			EX_BREAKABLE);

		snprintf(buf1, MAX_STRING_LENGTH, "&+yA massive iron wall forms to the %s!&n\r\n",
			 dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH, "&+yA massive iron wall forms to the %s!&n\r\n",
			 dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

std::string wall_of_force_facts(P_char ch)
{
	return fact("Strength", std::to_string(wall_strength(GET_LEVEL(ch))) + " at your level") +
	       "  It is invisible. Players walk through it; it stops NPCs.\n" +
	       wall_breakable_facts() + wall_exit_facts();
}

void spell_wall_of_force(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
			 P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, WALL_OF_FORCE, wall_strength(level),
			 wall_decay(), "&+Wa wall of force&n",
			 "&+WThe outline of some wall is here to the %s.&n", ITEM_INVISIBLE))
	{
		SET_BIT(EXIT(ch, var)->exit_info, EX_BREAKABLE);
		SET_BIT(VIRTUAL_EXIT((world[ch->in_room].dir_option[var])->to_room, rev_dir[var])
				->exit_info,
			EX_BREAKABLE);

		snprintf(buf1, MAX_STRING_LENGTH, "&+WThe air swirls and thickens to the %s!&n\r\n",
			 dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH, "&+WThe air swirls and thickens to the %s!&n\r\n",
			 dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

static int lightning_curtain_power(const Rolls &rolls, int level)
{
	return rolls.dice(level / 4, 10);
}

std::string lightning_curtain_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	const Range shock = { lightning_curtain_power(lowest_rolls, level),
			      lightning_curtain_power(highest_rolls, level) };
	return fact("Shock when crossing",
		    show(shock) + " at your level, " + std::to_string(level)) +
	       fact("With protection from lightning",
		    show({ lightning_curtain_protected(shock.low),
			   lightning_curtain_protected(shock.high) })) +
	       fact("It kills anyone it would leave under",
		    std::to_string(lightning_curtain_margin()) + " hit points") +
	       "  An NPC that is not a morph takes 1.\n" + wall_exit_facts();
}

void cast_lightning_curtain(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/,
			    P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, LIGHTNING_CURTAIN,
			 lightning_curtain_power(live_rolls, level), wall_decay(),
			 "&+Ya crackling curtain of lightning&n",
			 "&+BA rippling curtain of lightning crackles to the %s.&n", 0))
	{
		snprintf(buf1, MAX_STRING_LENGTH, "&+BYou see an electrical surge to the %s!&n\r\n",
			 dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH, "&+BYou see an electrical surge to the %s!&n\r\n",
			 dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

std::string web_facts(P_char /*ch*/)
{
	return fact("Paralysis if a crosser fails a paralysis save",
		    seconds(web_paralysis(lowest_rolls)) + " to " +
			    seconds(web_paralysis(highest_rolls))) +
	       "  Freedom of movement prevents it.\n"
	       "  The first to cross tears the web down.\n" +
	       wall_exit_facts();
}

void cast_web(int level, P_char ch, char *arg, int /*type*/, P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH], Gbuf4[MAX_STRING_LENGTH];
	int var = 0;

	one_argument(arg, Gbuf4);
	var = dir_from_keyword(Gbuf4);

	if (!exit_wallable(ch->in_room, var, ch))
	{
		return;
	}

	if (create_walls(ch->in_room, var, ch, level, WEB, 0, wall_decay(), "&+Wa sticky web&n",
			 "A large web appears %s!", 0))
	{
		snprintf(buf1, MAX_STRING_LENGTH, "A large web appears %s!\r\n", dirs[var]);
		snprintf(buf2, MAX_STRING_LENGTH, "A large web appears %s!\r\n",
			 dirs[rev_dir[var]]);

		send_to_room(buf1, ch->in_room);
		send_to_room(buf2, (world[ch->in_room].dir_option[var])->to_room);
	}
}

std::string prismatic_cube_facts(P_char /*ch*/)
{
	const int pass = prismatic_wall_pass_roll(highest_rolls) -
			 prismatic_wall_pass_roll(lowest_rolls) + 1;
	const int colours = prismatic_wall_colour_roll(highest_rolls) -
			    prismatic_wall_colour_roll(lowest_rolls) + 1;
	return fact("Stays", real_time(wall_decay())) +
	       "  A wall rises on every exit that can take one. You walk through them.\n" +
	       fact("A player or pet gets through",
		    "1 in " + std::to_string(pass) + " for " +
			    std::to_string(prismatic_wall_pass_cost()) +
			    " hit points, never below 1") +
	       "  A player who gets through destroys that wall.\n" +
	       fact("A wall climber gets over", wall_climb_text() + ", unharmed") +
	       fact("Bumping it lands on", "1 of " + std::to_string(colours) + " colours") +
	       fact("Fire damage, halved on a save",
		    "red " + std::to_string(prismatic_wall_red()) + ", orange " +
			    std::to_string(prismatic_wall_orange()) + ", yellow " +
			    std::to_string(prismatic_wall_yellow())) +
	       fact("Cast at level " + std::to_string(prismatic_wall_effect_level()),
		    "minor paralysis, feeblemind, poison, blindness") +
	       "  An NPC that is not a morph takes 1 from the fire.\n";
}

void cast_prismatic_cube(int level, P_char ch, char * /*arg*/, int /*type*/, P_char /*tar_ch*/,
			 P_obj /*tar_obj*/)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH];
	int dir, room;

	if (!IS_ALIVE(ch) || (room = ch->in_room) == NOWHERE)
		return;

	for (dir = 0; dir < NUM_EXITS; dir++)
	{
		if (!exit_wallable(room, dir, NULL))
		{
			continue;
		}

		if (create_walls(
			    room, dir, ch, level, PRISMATIC_WALL, level, wall_decay(),
			    "a prismatic wall",
			    "A &+rw&N&+ca&N&+bl&N&+yl&N of &+gs&N&+Rh&N&+Ci&N&+Bf&N&+Yt&N&+Gi&N&+rn&N&+Cg&N &+bc&N&+yo&N&+Gl&N&+Ro&N&+cr&N is here to the %s.",
			    0))
		{
			snprintf(
				buf1, MAX_STRING_LENGTH,
				"A &+rw&N&+ca&N&+bl&N&+yl&N of &+gs&N&+Rh&N&+Ci&N&+Bf&N&+Yt&N&+Gi&N&+rn&N&+Cg&N &+bc&N&+yo&N&+gl&N&+ro&N&+cr&N appears to the %s!\r\n",
				dirs[dir]);
			snprintf(
				buf2, MAX_STRING_LENGTH,
				"A &+rw&N&+ca&N&+bl&N&+yl&N of &+gs&N&+Rh&N&+Ci&N&+Bf&N&+Yt&N&+Gi&N&+rn&N&+Cg&N &+bc&N&+yo&N&+gl&N&+ro&N&+cr&N appears to the %s!\r\n",
				dirs[rev_dir[dir]]);

			send_to_room(buf1, room);
			send_to_room(buf2, (world[room].dir_option[dir])->to_room);
		}
	}
}

// A roll below earthen_tomb_quake_below() only shakes the ground.
static int earthen_tomb_quake_roll(const Rolls &rolls)
{
	return rolls.number(1, 10);
}

static int earthen_tomb_quake_below()
{
	return 5;
}

// The next try comes after this many pulses, or longer if no exit can take a wall.
static int earthen_tomb_interval()
{
	return PULSE_VIOLENCE;
}

static int earthen_tomb_blocked_interval()
{
	return (int)(PULSE_VIOLENCE * 1.5);
}

// An earthen wall's level and strength.
static int earthen_tomb_wall_level()
{
	return 50;
}

// The ground shakes this many pulses.
static int earthen_tomb_duration(const Rolls &rolls)
{
	return rolls.number(8, 10) * PULSE_VIOLENCE;
}

std::string earthen_tomb_facts(P_char /*ch*/)
{
	const int low = earthen_tomb_quake_roll(lowest_rolls);
	const int outcomes = earthen_tomb_quake_roll(highest_rolls) - low + 1;
	return fact("The ground shakes for",
		    seconds(earthen_tomb_duration(lowest_rolls)) + " to " +
			    seconds(earthen_tomb_duration(highest_rolls))) +
	       fact("Chance of a wall every " + seconds(earthen_tomb_interval()),
		    std::to_string(outcomes - (earthen_tomb_quake_below() - low)) + " in " +
			    std::to_string(outcomes)) +
	       fact("With no exit to wall, it waits", seconds(earthen_tomb_blocked_interval())) +
	       fact("Walls stay", real_time(wall_decay())) +
	       fact("Wall level", std::to_string(earthen_tomb_wall_level())) +
	       "  Walls rise on side exits only, not up or down. They cannot be hit down.\n"
	       "  It needs ground to raise.\n";
}

void event_earthen_tomb(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	char buf1[MAX_STRING_LENGTH], buf2[MAX_STRING_LENGTH];
	int exit = -1, room;
	int available_exits, picked, i;

	room = *((int *)data);

	if (!get_spell_from_room(&world[room], SPELL_EARTHEN_TOMB))
	{
		return;
	}

	if (earthen_tomb_quake_roll(live_rolls) < earthen_tomb_quake_below())
	{
		send_to_room(
			"&+yThe ground &+Lr&+yu&+Lm&+ybl&+ye&+Ls &+yand quivers under your feet.&n\r\n",
			room);
		add_event(event_earthen_tomb, earthen_tomb_interval(), 0, 0, 0, 0, &room,
			  sizeof(room));
		return;
	}

	available_exits = 0;

	for (i = 0; i < NUM_EXITS; i++)
	{
		if (exit_wallable(room, i, NULL) && i != DIR_UP && i != DIR_DOWN)
		{
			available_exits++;
		}
	}

	if (available_exits == 0)
	{
		send_to_room(
			"&+yThe ground &+Lr&+yu&+Lm&+ybl&+ye&+Ls &+yand quivers under your feet.&n\r\n",
			room);
		add_event(event_earthen_tomb, earthen_tomb_blocked_interval(), 0, 0, 0, 0, &room,
			  sizeof(room));
		return;
	}

	picked = number(0, available_exits - 1);

	for (i = 0; i < NUM_EXITS; i++)
	{
		if (exit_wallable(room, i, NULL) && i != DIR_UP && i != DIR_DOWN)
		{
			if (!picked--)
			{
				exit = i;
				break;
			}
		}
	}
	if (exit < 0)
	{
		logit(LOG_SYS, "event_earthen_tomb could not select one of %d exits",
		      available_exits);
		return;
	}

	if (create_walls(room, exit, NULL, earthen_tomb_wall_level(), WALL_OF_STONE,
			 earthen_tomb_wall_level(), wall_decay(), "&+yAn earthen wall&n",
			 "&+yAn earthen wall blocks the exit to the %s.&n", 0))
	{
		snprintf(
			buf1, MAX_STRING_LENGTH,
			"&+ySuddenly a tall earthen wall rises from the ground blocking the exit to the %s!&n\r\n",
			dirs[exit]);
		snprintf(
			buf2, MAX_STRING_LENGTH,
			"&+ySuddenly a tall earthen wall rises from the ground blocking the exit to the %s!&n\r\n",
			dirs[rev_dir[exit]]);

		send_to_room(buf1, room);
		send_to_room(buf2, (world[room].dir_option[exit])->to_room);
	}
	add_event(event_earthen_tomb, earthen_tomb_interval(), 0, 0, 0, 0, &room, sizeof(room));
}

void cast_earthen_tomb(int /*level*/, P_char ch, char * /*arg*/, [[maybe_unused]] int type,
		       P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	struct room_affect af;

	if (!HAS_FOOTING(ch))
	{
		send_to_char("There is no ground here to raise!\r\n", ch);
		return;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_EARTHEN_TOMB))
	{
		send_to_char("The ground here is all shakin already!\r\n", ch);
		return;
	}

	send_to_room(
		"&+ySuddenly the earth beneath your feet starts &+Lr&+yu&+Lm&+ybl&+yi&+Ln&+yg and moving!&n\r\n",
		ch->in_room);
	memset(&af, 0, sizeof(struct room_affect));
	af.type = SPELL_EARTHEN_TOMB;
	af.duration = earthen_tomb_duration(live_rolls);
	affect_to_room(ch->in_room, &af);
	add_event(event_earthen_tomb, earthen_tomb_interval(), 0, 0, 0, 0, &ch->in_room,
		  sizeof(ch->in_room));
}

/*
 * Start Druid Specs
 */

struct grow_data
{
	int room;
	::byte old_sect;
	ulong flags;
	event_func_type func_bye;
	int skill;
	int duration;
};

//-------------------------------------------------------------------------------
void event_transmute_bye(P_char ch, P_char victim, P_obj obj, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	if (g_data && g_data->func_bye)
	{
		g_data->func_bye(ch, victim, obj, data);
	}
	else
	{
		world[g_data->room].sector_type = g_data->old_sect;
		world[g_data->room].room_flags = g_data->flags;
	}
}

//-------------------------------------------------------------------------------
bool prepare_room_transmute(P_char ch, int room, int skill, int duration, int delay,
			    event_func_type trans_func, event_func_type func_bye)
{
	// cannot transmute if another transmute in action
	if (get_spell_from_room(&world[room], TAG_TRANSMUTE_ROOM))
	{
		send_to_char(
			"Sparks flow from your hands, but CHAOS in room disperse your magic.\r\n",
			ch);
		return FALSE;
	}

	struct grow_data g_data;
	g_data.room = ch->in_room;
	g_data.skill = skill;
	g_data.duration = duration;
	g_data.func_bye = func_bye;

	if (delay > 0)
	{
		// mark for other transmutes that action in progress
		struct room_affect af;
		memset(&af, 0, sizeof(struct room_affect));
		af.type = TAG_TRANSMUTE_ROOM;
		af.duration = delay + 10;
		af.ch = ch;
		affect_to_room(room, &af);

		// mark for current transmute that action in progress
		struct room_affect af1;
		memset(&af1, 0, sizeof(struct room_affect));
		af1.type = skill;
		af1.duration = delay + 10;
		af1.ch = ch;
		affect_to_room(room, &af1);

		add_event(trans_func, delay, ch, NULL, NULL, 0, &g_data, sizeof(g_data));
	}
	else
	{
		trans_func(ch, NULL, NULL, &g_data);
	}

	return TRUE;
}

//-------------------------------------------------------------------------------
void finish_room_transmute(P_char /*ch*/, struct grow_data *data)
{
	struct grow_data g_data;
	struct room_affect *af;

	af = get_spell_from_room(&world[data->room], TAG_TRANSMUTE_ROOM);
	if (af)
	{
		affect_room_remove(data->room, af);
	}
	af = get_spell_from_room(&world[data->room], data->skill);
	if (af)
	{
		affect_room_remove(data->room, af);
	}

	g_data.room = data->room;
	g_data.old_sect = world[g_data.room].sector_type;
	g_data.flags = world[g_data.room].room_flags;
	g_data.func_bye = data->func_bye;

	// find an associated event and disarm it
	// also take original room sector/flags
	for (int i = 0; i < PULSES_IN_TICK; i++)
	{
		for (P_nevent e = ne_schedule[i]; e; e = e->next_sched)
		{
			if (e->func != event_transmute_bye || !e->data)
				continue;
			const auto *original = static_cast<grow_data *>(e->data);
			if (original->room != data->room)
				continue;
			g_data.old_sect = original->old_sect;
			g_data.flags = original->flags;
			nevent_cancel(nevent_handle_from_event(e));
			add_event(event_transmute_bye, data->duration, 0, NULL, NULL, 0, &g_data,
				  sizeof(g_data));
			return;
		}
	}

	add_event(event_transmute_bye, data->duration, 0, NULL, NULL, 0, &g_data, sizeof(g_data));
}
//-------------------------------------------------------------------------------

// A transmutation's roll before it takes hold.
static int transmute_seconds(const Rolls &rolls)
{
	return 5 + rolls.dice(2, 5);
}

// It takes hold after this many pulses.
static int transmute_delay(int secs)
{
	return 4 * secs;
}

// It then lasts this many pulses.
static int transmute_lasts()
{
	return 4 * 60;
}

static std::string transmute_facts()
{
	return fact("Takes hold after",
		    seconds(transmute_delay(transmute_seconds(lowest_rolls))) + " to " +
			    seconds(transmute_delay(transmute_seconds(highest_rolls)))) +
	       fact("Lasts", real_time(transmute_lasts())) +
	       "  Another transmutation under way in the room blocks it.\n";
}

//--------- SPELL_ETHEREAL_GROUNDS ------------
void event_ethereal_grounds_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room(
		"&+LAs mysterious &+wh&+Waz&+we &+Wf&+wad&+Les the surroundings start to look familiar again.\n",
		g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_ethereal_grounds(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room(
		"&+LThe surroundings begin to &+cb&+Cl&+cu&+Cr &+Land &+ct&+Cw&+ci&+Cs&+ct &+Las mysterious &+wh&+Waz&+we &+Lfills the area.\n",
		g_data->room);

	world[g_data->room].sector_type = SECT_ETHEREAL;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string ethereal_grounds_facts(P_char /*ch*/)
{
	return transmute_facts() +
	       "  It turns any room that is not already ethereal into ethereal ground.\n";
}

void spell_ethereal_grounds(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			    P_char /*victim*/, P_obj /*obj*/)
{
	int terrain_type, seconds;

	if (!require_char(ch, "spell_ethereal_grounds", "called with no ch"))
		return;

	seconds = transmute_seconds(live_rolls);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_ETHEREAL:
		send_to_char("This room is ethereal enough!\n", ch);
		return;
	default:
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_ETHEREAL_GROUNDS))
	{
		send_to_char("The earth is already starting to transform!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_ETHEREAL_GROUNDS, transmute_lasts(),
				    transmute_delay(seconds), event_ethereal_grounds,
				    event_ethereal_grounds_bye))
		return;

	send_to_room("&+cThe ground starts to swirl together...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_MUD_ROCK ------------
void event_mud_rock_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The water in the ground rises, becoming &+mswampy&n.\n", g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_mud_rock(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+yThe muddy ground swirls together and becomes &nsolid.\n", g_data->room);

	world[g_data->room].sector_type = SECT_FIELD;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

void cast_transmute_mud_rock(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			     P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = 5 + dice(2, 5);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_FIELD:
	case SECT_FOREST:
	case SECT_SWAMP:
		break;
	default:
		send_to_char("There's no mud to form earth here!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_MUD_ROCK))
	{
		send_to_char("The earth is already starting to transform!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_MUD_ROCK, 4 * 60, 4 * seconds,
				    event_trans_mud_rock, event_mud_rock_bye))
		return;

	send_to_room("&+yThe ground starts to swirl together...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_ROCK_MUD ------------
void event_rock_mud_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The swamp dries out and becomes &+ysolid&n.\n", g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_rock_mud(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+yThe ground swirls around and becomes &+mswampy!&n\n", g_data->room);

	world[g_data->room].sector_type = SECT_SWAMP;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string trans_rock_mud_facts(P_char /*ch*/)
{
	return transmute_facts() +
	       "  It turns rocky or wooded ground, on the surface or below, into swamp.\n";
}

void cast_transmute_rock_mud(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			     P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = transmute_seconds(live_rolls);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_MOUNTAIN:
	case SECT_HILLS:
	case SECT_FIELD:
	case SECT_FOREST:
	case SECT_ARCTIC:
	case SECT_UNDRWLD_WILD:
	case SECT_UNDRWLD_CITY:
	case SECT_UNDRWLD_MOUNTAIN:
	case SECT_UNDRWLD_LOWCEIL:
	case SECT_UNDRWLD_LIQMITH:
	case SECT_UNDRWLD_MUSHROOM:
	case SECT_EARTH_PLANE:
		break;
	default:
		send_to_char("You'll have a tough time making lots of mud here!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_ROCK_MUD))
	{
		send_to_char("The earth is already starting to transform!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_ROCK_MUD, transmute_lasts(),
				    transmute_delay(seconds), event_trans_rock_mud,
				    event_rock_mud_bye))
		return;

	send_to_room("&+yThe ground starts to &+Bswirl together...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_MUD_WATER ------------
void event_mud_water_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The water in this room drains and the area becomes more &+mswampy&n.\n",
		     g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_mud_water(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+yThe &+mswamp &+Bwater &+yrises and fills the area!&n\n", g_data->room);

	world[g_data->room].sector_type = SECT_WATER_SWIM;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string trans_mud_water_facts(P_char /*ch*/)
{
	return transmute_facts() + "  It turns forest, field or swamp into water.\n";
}

void cast_transmute_mud_water(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			      P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = transmute_seconds(live_rolls);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_FOREST:
	case SECT_FIELD:
	case SECT_SWAMP:
		break;
	default:
		send_to_char("This might as well be a desert!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_MUD_WATER))
	{
		send_to_char("&+bThe area is already filling with water!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_MUD_WATER, transmute_lasts(),
				    transmute_delay(seconds), event_trans_mud_water,
				    event_mud_water_bye))
		return;

	send_to_room("&+BThe area starts to flood...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_WATER_MUD ------------
void event_water_mud_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The swamp becomes so filled with water, it returns to &+Bwater&n.\n",
		     g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_water_mud(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+BThe water in this area drains, turning the area into &+ma swamp&n!&n\n",
		     g_data->room);

	world[g_data->room].sector_type = SECT_SWAMP;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

void cast_transmute_water_mud(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			      P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = 5 + dice(2, 5);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_UNDRWLD_WATER:
	case SECT_UNDERWATER:
	case SECT_UNDERWATER_GR:
	case SECT_OCEAN:
	case SECT_WATER_SWIM:
	case SECT_WATER_PLANE:
	case SECT_WATER_NOSWIM:
		break;
	default:
		send_to_char("You need a fair amount of water and mud to work with!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_WATER_MUD))
	{
		send_to_char("&+yThe land is already &+Brising!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_WATER_MUD, 4 * 60, 4 * seconds,
				    event_trans_water_mud, event_water_mud_bye))
		return;

	send_to_room("&+bThe water clouds &+yand becomes more solid...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_WATER_AIR ------------
void event_water_air_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The air once again condenses into &+Bwater&n.\n", g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_water_air(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+BThe water in this area &+Wevaporates!&n\n", g_data->room);

	world[g_data->room].sector_type = SECT_AIR_PLANE;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string trans_water_air_facts(P_char /*ch*/)
{
	return transmute_facts() + "  It turns water into open air.\n";
}

void cast_transmute_water_air(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			      P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = transmute_seconds(live_rolls);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_UNDRWLD_WATER:
	case SECT_UNDERWATER:
	case SECT_UNDERWATER_GR:
	case SECT_OCEAN:
	case SECT_WATER_SWIM:
	case SECT_WATER_PLANE:
	case SECT_WATER_NOSWIM:
		break;
	default:
		send_to_char("You need a fair amount of water to work with!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_WATER_AIR))
	{
		send_to_char("&+yThe land is already &+Brising!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_WATER_AIR, transmute_lasts(),
				    transmute_delay(seconds), event_trans_water_air,
				    event_water_air_bye))
		return;

	send_to_room("&+BThe water starts to &+Cevaporate...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_AIR_WATER ------------
void event_air_water_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The water evaporates and reverts to &+Cair&n.\n", g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_air_water(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+CThe air becomes heavy and finally condenses into &+Bwater!&n\n",
		     g_data->room);

	world[g_data->room].sector_type = SECT_WATER_SWIM;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

void cast_transmute_air_water(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			      P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = 5 + dice(2, 5);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_AIR_PLANE:
		break;
	default:
		send_to_char("You need more air than this!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_AIR_WATER))
	{
		send_to_char("&+cThe air is already gathering moisture!\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_AIR_WATER, 4 * 60, 4 * seconds,
				    event_trans_air_water, event_air_water_bye))
		return;

	send_to_room("&+cThe air starts becoming &+Bvery moist...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_ROCK_LAVA ------------
void event_rock_lava_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The &+rlava&n cools down and forms to rock.\n", g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_rock_lava(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+RThe ground opens up spewing lava everywhere!&n\n", g_data->room);

	world[g_data->room].sector_type = SECT_FIREPLANE;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string trans_rock_lava_facts(P_char /*ch*/)
{
	return transmute_facts() +
	       "  It turns rock, forest, field or city ground into lava. Not in town.\n";
}

void cast_transmute_rock_lava(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			      P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	if (CHAR_IN_TOWN(ch))
	{
		send_to_char("Disabled in town due to abuse.\n", ch);
		return;
	}

	seconds = transmute_seconds(live_rolls);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_DESERT:
	case SECT_ARCTIC:
	case SECT_CITY:
	case SECT_FOREST:
	case SECT_FIELD:
	case SECT_HILLS:
	case SECT_MOUNTAIN:
	case SECT_UNDRWLD_WILD:
	case SECT_EARTH_PLANE:
		break;
	default:
		send_to_char("How about trying this with more rock?\r\n", ch);
		return;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_ROCK_LAVA))
	{
		send_to_char("&+rThe rocks are already starting to melt...\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_ROCK_LAVA, transmute_lasts(),
				    transmute_delay(seconds), event_trans_rock_lava,
				    event_rock_lava_bye))
		return;

	send_to_room("&+LThe rocky ground &+Rstarts to melt before your eyes...&n\n", ch->in_room);
}

//--------- SPELL_TRANS_LAVA_ROCK ------------
void event_lava_rock_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The &+rlava&n bursts through the ground and once again surrounds you!\n",
		     g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_trans_lava_rock(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+RThe lava &+Ccools&+r and forms an island of &+Lrock&n!&n\n", g_data->room);

	world[g_data->room].sector_type = SECT_HILLS;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

void cast_transmute_lava_rock(int /*level*/, P_char ch, char * /*arg*/, int /*type*/,
			      P_char /*tar_ch*/, P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = 5 + dice(2, 5);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_FIREPLANE:
	case SECT_LAVA:
		break;
	default:
		send_to_char("How about trying this with more lava?\r\n", ch);
		return;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_TRANS_LAVA_ROCK))
	{
		send_to_char("&+rThe lava is already starting to cool...\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_TRANS_LAVA_ROCK, 4 * 60, 4 * seconds,
				    event_trans_lava_rock, event_lava_rock_bye))
		return;

	send_to_room("&+LThe lava starts to &+Ccool &+Lright before your eyes!&n\n", ch->in_room);
}

//--------- SPELL_DEPRESSED_EARTH ------------
void event_depressed_earth_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("&+cThe &+Wspiritual &+cpresence in this land returns to normal&n.\n",
		     g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_depressed_earth(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	send_to_room("&+LA wave of spiritual dread turns this area into &+ma swamp!&n\n",
		     g_data->room);

	world[g_data->room].sector_type = SECT_SWAMP;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string depressed_earth_facts(P_char /*ch*/)
{
	return transmute_facts() + "  It turns forest, hills, field, road or city into swamp.\n";
}

void cast_depressed_earth(int /*level*/, P_char ch, char * /*arg*/, int /*type*/, P_char /*tar_ch*/,
			  P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = transmute_seconds(live_rolls);
	terrain_type = world[ch->in_room].sector_type;

	switch (terrain_type)
	{
	case SECT_FOREST:
	case SECT_HILLS:
	case SECT_FIELD:
	case SECT_UNDRWLD_WILD:
	case SECT_CITY:
	case SECT_ROAD:
	case SECT_UNDRWLD_CITY:
		break;
	default:
		send_to_char("The spirits of this area withstand your spell!\r\n", ch);
		return;
		break;
	}

	if (get_spell_from_room(&world[ch->in_room], SPELL_DEPRESSED_EARTH))
	{
		send_to_char("&+LThis area is already depressed.\r\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_DEPRESSED_EARTH, transmute_lasts(),
				    transmute_delay(seconds), event_depressed_earth,
				    event_depressed_earth_bye))
		return;

	send_to_room("&+LA wave of depression sweeps through these &+ylands...&n\n", ch->in_room);
}

//--------- SPELL_GROW ------------
void event_grow_bye(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;

	send_to_room("The &+Gtrees&n start to wither and die and within "
		     "minutes nothing is left of the once proud forest.\n",
		     g_data->room);

	world[g_data->room].sector_type = g_data->old_sect;
	world[g_data->room].room_flags = g_data->flags;
}

void event_grow(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct grow_data *g_data = (struct grow_data *)data;
	finish_room_transmute(ch, g_data);

	if (IS_UNDERWORLD(g_data->room))
	{
		send_to_room("The ground buckles and splits apart as large "
			     "&+Mmushrooms&n and flailing\n"
			     "&+Gtrees&n grow from pod to full stature in a "
			     "matter of seconds.\n",
			     g_data->room);
	}
	else
	{
		send_to_room("Small &+Gplants&n sprout up from the ground and "
			     "start to grow at an incredible speed.\n"
			     "Within seconds you are surrounded by a small forest!\n",
			     g_data->room);
	}

	world[g_data->room].sector_type = SECT_FOREST;
	REMOVE_BIT(world[g_data->room].room_flags, ROOM_INDOORS);
}

std::string grow_facts(P_char /*ch*/)
{
	return transmute_facts() +
	       "  It grows a forest on most open ground. Not on water or in a guild room.\n";
}

void cast_grow(int /*level*/, P_char ch, char * /*arg*/, int /*type*/, P_char /*tar_ch*/,
	       P_obj /*tar_obj*/)
{
	int terrain_type, seconds;

	seconds = transmute_seconds(live_rolls);

	terrain_type = world[ch->in_room].sector_type;

	if (IS_WATER_ROOM(ch->in_room))
	{
		send_to_char("Forests don't grow on water.\n", ch);
		return;
	}
	if (get_spell_from_room(&world[ch->in_room], SPELL_GROW))
	{
		send_to_char("The vegetation is already starting to grow!\r\n", ch);
		return;
	}

	switch (terrain_type)
	{
	case SECT_FOREST:
		send_to_char("&+GThere seems to be enough vegetation here already.&n\n", ch);
		return;
	case SECT_FIELD:
	case SECT_SWAMP:
	case SECT_MOUNTAIN:
	case SECT_HILLS:
	case SECT_ARCTIC:
	case SECT_CITY:
	case SECT_EARTH_PLANE:
	case SECT_ASTRAL:
	case SECT_ETHEREAL:
		break;
	case SECT_DESERT:
	case SECT_UNDRWLD_MOUNTAIN:
	case SECT_ROAD:
	case SECT_INSIDE:
	default:
		send_to_char("This terrain is not fit for a forest.\n", ch);
		return;
		break;
	}

	if (IS_ROOM(ch->in_room, ROOM_GUILD))
	{
		send_to_char("This terrain is not fit for a forest.\n", ch);
		return;
	}

	if (!prepare_room_transmute(ch, ch->in_room, SPELL_GROW, transmute_lasts(),
				    transmute_delay(seconds), event_grow, event_grow_bye))
		return;

	send_to_room("&+GThe ground starts to glow with a soft green light.&n\n", ch->in_room);
}

// Vines take at most this many herbs.
static int vines_most_herbs()
{
	return 4;
}

static int vines_duration(int level)
{
	return level / 2;
}

// The damage the vines absorb from `count` herbs.
static int vines_absorb(int count)
{
	return 40 * count;
}

std::string vines_facts(P_char ch)
{
	return fact("Damage absorbed", std::to_string(vines_absorb(1)) + " per green herb, up to " +
					       std::to_string(vines_most_herbs()) + " herbs") +
	       fact("Chance to absorb a blow",
		    "20 in 100, plus 1 per 4 damage they can still absorb") +
	       fact("Duration", game_hours(vines_duration(GET_LEVEL(ch))) + " at your level") +
	       "  You need at least one green herb; it uses up to the most it takes.\n"
	       "  An absorbed blow is taken whole, even the last.\n"
	       "  Other blows cost them nothing. Moving crumbles them.\n"
	       "  A backstab that lands breaks them and deals 1.\n"
	       "  Fist of dragon does not get through them.\n";
}

void cast_vines(int level, P_char ch, char * /*arg*/, [[maybe_unused]] int type, P_char /*tar_ch*/,
		P_obj /*tar_obj*/)
{
	P_obj t_obj, next_obj;
	P_obj used_obj[4];
	struct affected_type af;
	int count, i;

	if (IS_AFFECTED5(ch, AFF5_VINES))
		return;

	/*
	  if (world[ch->in_room].sector_type != SECT_FOREST || world[ch->in_room].sector_type == SECT_FIELD
	      || world[ch->in_room].sector_type == SECT_SWAMP) {
	     send_to_char("There doesn't appear to be many vines around here.\n", ch);
	     return;
	  }
	*/

	if (IS_PC(ch) || IS_PC_PET(ch))
	{
		for (count = 0, t_obj = ch->carrying; t_obj; t_obj = next_obj)
		{
			next_obj = t_obj->next_content;

			if (obj_index[t_obj->R_num].virtual_number == VOBJ_FORAGE_GREEN_HERB)
			{
				used_obj[count] = t_obj;
				if (++count == vines_most_herbs())
				{
					break;
				}
			}
		}

		if (count == 0)
		{
			send_to_char("You must have &+ga green herb&n in your inventory.\r\n", ch);
			return;
		}

		for (i = 0; i < count; i++)
		{
			extract_obj(used_obj[i], TRUE); // Just herb ingred, but 'in game.'
		}
	}
	else
		count = (int)(level / 10);

	act("&+GGreen&n vines sprout up around you forming a protective shield.", FALSE, ch, 0, 0,
	    TO_CHAR);
	act("&+GVines&n sprout up around $n forming a protective shield.", FALSE, ch, 0, 0,
	    TO_NOTVICT);

	memset(&af, 0, sizeof(af));
	af.type = SPELL_VINES;
	af.flags = AFFTYPE_NOSHOW | AFFTYPE_NODISPEL;
	af.bitvector5 = AFF5_VINES;
	af.duration = vines_duration(level);
	af.modifier = vines_absorb(count);
	affect_to_char(ch, &af);
}

// Poor terrain weakens every damaging outcome, including the grow-spike hit.
int spike_growth_damage(int damage, int room)
{
	switch (world[room].sector_type)
	{
	case SECT_FOREST:
	case SECT_HILLS:
	case SECT_UNDRWLD_MUSHROOM:
	case SECT_UNDRWLD_SLIME:
	case SECT_UNDRWLD_INSIDE:
	case SECT_UNDRWLD_WILD:
	case SECT_UNDRWLD_CITY:
	case SECT_CITY:
	case SECT_INSIDE:
	case SECT_MOUNTAIN:
	case SECT_ARCTIC:
	case SECT_EARTH_PLANE:
	case SECT_ROAD:
		return damage;
	default:
		return damage * 9 / 10;
	}
}

struct spike_growth_data
{
	int room;
	int iter;
};

struct awaken_forest_data
{
	int room;
	int iter;
};

// Spike growth starts this many pulses after the cast and then works every interval.
static int spike_growth_start()
{
	return WAIT_SEC;
}

static int spike_growth_interval()
{
	return WAIT_SEC * 2;
}

// The room stays affected this many pulses.
static int spike_growth_duration(const Rolls &rolls)
{
	return WAIT_SEC * (10 + rolls.dice(3, 2));
}

static int spike_growth_affect_chance()
{
	return (int)get_property("spell.spikeGrowth.affectChance", 10.00);
}

// A target is passed over when this is below 100 - spike_growth_affect_chance().
static int spike_growth_affect_roll(const Rolls &rolls)
{
	return rolls.dice(1, 100);
}

static int spike_growth_technique(const Rolls &rolls)
{
	return rolls.dice(1, 3);
}

static int spike_growth_foot_damage(const Rolls &rolls, P_char ch)
{
	return GET_LEVEL(ch) * rolls.number(1, 3);
}

static int spike_growth_foot_lag()
{
	return PULSE_VIOLENCE;
}

static int spike_growth_bone_damage(const Rolls &rolls, P_char ch)
{
	return rolls.dice(1, GET_LEVEL(ch)) + 160;
}

std::string spike_growth_facts(P_char ch)
{
	const int chance =
		spike_growth_affect_roll(highest_rolls) - (100 - spike_growth_affect_chance()) + 1;
	const int kinds =
		spike_growth_technique(highest_rolls) - spike_growth_technique(lowest_rolls) + 1;
	return fact("Lasts", seconds(spike_growth_duration(lowest_rolls)) + " to " +
				     seconds(spike_growth_duration(highest_rolls))) +
	       fact("Works every",
		    seconds(spike_growth_interval()) + ", first " +
			    seconds(spike_growth_start() + 2 * spike_growth_interval()) +
			    " after the cast") +
	       fact("Chance per target each time", std::to_string(chance) + "%") +
	       fact("A hit is one of", std::to_string(kinds) + " equally likely effects") +
	       "  Grow spike, cast at your level.\n" +
	       fact("Spike in the foot", show({ spike_growth_foot_damage(lowest_rolls, ch),
						spike_growth_foot_damage(highest_rolls, ch) }) +
						 ", knocks down, lags " +
						 seconds(spike_growth_foot_lag())) +
	       fact("Snapped bones", show({ spike_growth_bone_damage(lowest_rolls, ch),
					    spike_growth_bone_damage(highest_rolls, ch) })) +
	       "  Globes and spirit wards do not stop this damage.\n"
	       "  It stays in the original room when you move.\n"
	       "  Poor terrain deals 10% less damage on every damaging outcome.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void event_spike_growth(P_char ch, P_char /*victim*/, P_obj /*obj*/, void *data)
{
	struct spike_growth_data *sgd;
	P_char tch, next;
	int dam, technique, duration, chance;
	struct room_affect af;

	struct damage_messages message = {
		"From out of nowhere &+yspikes in the ground&n shoot out piercing $N!",
		"From out of nowhere &+yspikes in the ground&n shoot out at you, that really hurt!",
		"From out of nowhere &+yspikes in the ground&n shoot out at piercing $N!",
		"You cringe as you hear the snapping of &+Wbones&n.",
		"The last thing you hear before darkness claims you is the noise of snapping &+Wbones&n...",
		"You cringe as you hear the snapping of &+Wbones.&n",
		0
	};

	sgd = (struct spike_growth_data *)data;

	if (sgd->iter == 0)
	{
		send_to_room(
			"The creaking of the &+yearth&n can be heard as it starts to move beneath your feet...\r\n",
			sgd->room);
		sgd->iter++;

		duration = spike_growth_duration(live_rolls);

		memset(&af, 0, sizeof(struct room_affect));
		af.type = SPELL_SPIKE_GROWTH;
		af.duration = duration;
		af.ch = ch;
		affect_to_room(sgd->room, &af);

		goto spike_grow_next;
	}

	if (sgd->iter == 1)
	{
		send_to_room(
			"The ground fissures and &+ytiny spikes&n can be seen in the broken ground.\r\n",
			sgd->room);

		sgd->iter++;

		goto spike_grow_next;
	}

	tch = world[sgd->room].people;

	chance = spike_growth_affect_chance();

	for (tch = world[sgd->room].people; tch; tch = next)
	{
		next = tch->next_in_room;
		char buf[1024];

		memset(buf, 0, sizeof(buf));

		if (tch == ch)
			continue;

		if (!should_stationary_area_hit(ch, tch))
			continue;

		if (spike_growth_affect_roll(live_rolls) < 100 - chance)
			continue;

		technique = spike_growth_technique(live_rolls);
		switch (technique)
		{
		case 1:
			if (grow_spike(GET_LEVEL(ch), ch, tch, sgd->room, true) < DAM_NONEDEAD)
				return;
			break;
		case 2:
			act("A &+yHUGE SPIKE&n bursts from the &+yground&n and pierces you in the foot!.",
			    FALSE, tch, 0, 0, TO_CHAR);
			act("A &+yHUGE SPIKE&n bursts from the &+yground&n piercing&n $n's &+yfoot!&n",
			    FALSE, tch, 0, 0, TO_NOTVICT);
			dam = spike_growth_damage(spike_growth_foot_damage(live_rolls, ch),
						  sgd->room);
			{
				const int result =
					spell_damage(ch, tch, dam, SPLDAM_GENERIC, 0, &message);
				if (result < DAM_NONEDEAD)
					return;
				if (result == DAM_VICTDEAD)
					break;
			}
			SET_POS(tch, POS_SITTING + GET_STAT(tch));
			CharWait(tch, spike_growth_foot_lag());
			break;
		case 3:
			dam = spike_growth_damage(spike_growth_bone_damage(live_rolls, ch),
						  sgd->room);
			if (spell_damage(ch, tch, dam, SPLDAM_GENERIC, 0, &message) < DAM_NONEDEAD)
				return;
			break;
		}
	}

	if (!get_spell_from_room(&world[sgd->room], SPELL_SPIKE_GROWTH))
	{
		send_to_room(
			"The spike-filled fissures in the &+yearth&n close up and smooth over.\r\n",
			sgd->room);
		return;
	}

spike_grow_next:
	add_event(event_spike_growth, spike_growth_interval(), ch, NULL, NULL, 0, sgd,
		  sizeof(struct spike_growth_data));
}

// Awaken forest starts this many pulses after the cast and then works every interval.
static int awaken_forest_start()
{
	return WAIT_SEC;
}

static int awaken_forest_interval()
{
	return WAIT_SEC * 3 / 2;
}

// The room stays affected this many pulses.
static int awaken_forest_duration(const Rolls &rolls)
{
	return WAIT_SEC * (5 + rolls.dice(3, 2));
}

// A target is passed over when this is above awaken_forest_pass_above().
static int awaken_forest_affect_roll(const Rolls &rolls, int nCnt)
{
	return rolls.number(0, MAX(2, nCnt));
}

static int awaken_forest_pass_above()
{
	return 2;
}

static int awaken_forest_technique(const Rolls &rolls)
{
	return rolls.dice(1, 3);
}

// The level its entangle is cast at.
static int awaken_forest_entangle_level()
{
	return 60;
}

// Roots topple a standing target whose agility is below this.
static int awaken_forest_root_roll(const Rolls &rolls)
{
	return rolls.number(0, 125);
}

// Toppled targets save at this modifier or take the lag.
static int awaken_forest_root_save()
{
	return 3;
}

static int awaken_forest_root_lag()
{
	return (int)(PULSE_VIOLENCE * 1.5);
}

static int awaken_forest_branch_damage(const Rolls &rolls)
{
	return rolls.dice(1, 40) + 160;
}

std::string awaken_forest_facts(P_char /*ch*/)
{
	const int kinds =
		awaken_forest_technique(highest_rolls) - awaken_forest_technique(lowest_rolls) + 1;
	return fact("Lasts", seconds(awaken_forest_duration(lowest_rolls)) + " to " +
				     seconds(awaken_forest_duration(highest_rolls))) +
	       fact("Works every",
		    seconds(awaken_forest_interval()) + ", first " +
			    seconds(awaken_forest_start() + 2 * awaken_forest_interval()) +
			    " after the cast") +
	       fact("Chance per target with more than " +
			    std::to_string(awaken_forest_pass_above()) + " targets",
		    std::to_string(awaken_forest_pass_above() + 1) + " in (targets + 1)") +
	       fact("A hit is one of", std::to_string(kinds) + " equally likely effects") +
	       fact("Entangle", "cast at level " + std::to_string(awaken_forest_entangle_level())) +
	       fact("Roots", "topple a standing target with agility below a roll of " +
				     show({ awaken_forest_root_roll(lowest_rolls),
					    awaken_forest_root_roll(highest_rolls) })) +
	       fact("If it then fails a save, " + std::to_string(awaken_forest_root_save()) +
			    " harder, lag",
		    seconds(awaken_forest_root_lag())) +
	       fact("Crushing branches", show({ awaken_forest_branch_damage(lowest_rolls),
						awaken_forest_branch_damage(highest_rolls) })) +
	       "  Globes and spirit wards do not stop this damage.\n"
	       "  It needs a forest, or grow under way, and waits for the room to be forest.\n"
	       "  It expires even if the terrain changes before its duration ends.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void event_awaken_forest(P_char ch, P_char /*victim*/, P_obj obj, void *data)
{
	struct awaken_forest_data *awd;
	P_char tch;
	int dam, technique, duration;
	struct room_affect af;
	int nCnt = 0;
	std::vector<P_char> targets;

	struct damage_messages messages = {
		"From out of nowhere &+ybranches&n wrap themselves around $N crushing $M in their grip.",
		"From out of nowhere branches wrap themselves around you, crushing you in their grip.",
		"From out of nowhere &+ybranches&n wrap themselves around $N crushing $M in their grip.",
		"You cringe as you hear the snapping of &+Wbones&n.",
		"The last thing you hear before darkness claims you is the noise of snapping &+Wbones&n...",
		"You cringe as you hear the snapping of &+Wbones.&n",
		0
	};

	awd = (struct awaken_forest_data *)data;

	if (awd->iter > 0 && !get_spell_from_room(&world[awd->room], SPELL_AWAKEN_FOREST))
	{
		send_to_room(
			"The flailing &+Gforest&n calms down and returns to its normal state.\r\n",
			awd->room);
		return;
	}

	if (world[awd->room].sector_type != SECT_FOREST)
	{
		if (awd->iter == 0 && !get_spell_from_room(&world[awd->room], SPELL_GROW))
			return;
		goto awaken_next;
	}

	if (awd->iter == 0)
	{
		send_to_room(
			"The creaking of &+ytree trunks&n shifting and a low groaning sound can be heard throughout the &+Gforest&n.\r\n",
			awd->room);
		awd->iter++;

		duration = awaken_forest_duration(live_rolls);

		memset(&af, 0, sizeof(struct room_affect));
		af.type = SPELL_AWAKEN_FOREST;
		af.duration = duration;
		af.ch = ch;
		affect_to_room(awd->room, &af);

		goto awaken_next;
	}

	if (awd->iter == 1)
	{
		send_to_room(
			"The &+Gtrees&n stretch their old gnarly &+ybranches&n and you feel their roots slowly moving beneath the ground.\r\n",
			awd->room);

		awd->iter++;

		goto awaken_next;
	}

	for (tch = world[awd->room].people; tch; tch = tch->next_in_room)
	{
		if (should_stationary_area_hit(ch, tch))
		{
			targets.push_back(tch);
			nCnt++;
		}
	}
	// now use the nCnt to determine the chance of a hit...
	// the more people, the less the chance.

	for (P_char target : targets)
	{
		if (!is_char_in_room(target, awd->room))
			continue;
		tch = target;
		char buf[1024];

		memset(buf, 0, sizeof(buf));

		if (awaken_forest_affect_roll(live_rolls, nCnt) > awaken_forest_pass_above())
			continue;

		technique = awaken_forest_technique(live_rolls);
		switch (technique)
		{
		case 1:
			spell_entangle(awaken_forest_entangle_level(), ch, 0, 0, tch, obj);
			break;
		case 2:

			if (GET_POS(tch) == POS_STANDING &&
			    (GET_C_AGI(tch) < awaken_forest_root_roll(live_rolls)))
			{
				act("Thick &+groots&n burst from the &+yground&n knocking you off balance.",
				    FALSE, tch, 0, 0, TO_CHAR);
				act("Thick &+groots&n burst from the &+yground&n knocking&n $n &+yoff balance.&n",
				    FALSE, tch, 0, 0, TO_NOTVICT);
				SET_POS(tch, POS_SITTING + GET_STAT(tch));
				if (!NewSaves(tch, SAVING_SPELL, awaken_forest_root_save()))
				{
					act(" .. the &+groots&n hit you really hard!", FALSE, tch,
					    0, 0, TO_CHAR);
					act(" .. the &+groots&n hit $n really hard!", FALSE, tch, 0,
					    0, TO_NOTVICT);
					CharWait(tch, awaken_forest_root_lag());
				}
			}
			else
			{
				act("Thick &+groots&n burst from the &+yground&n missing you.",
				    FALSE, tch, 0, 0, TO_CHAR);
				act("Thick &+groots&n burst from the &+yground&n missing&n $n.",
				    FALSE, tch, 0, 0, TO_NOTVICT);
			}
			break;
		case 3:
			dam = awaken_forest_branch_damage(live_rolls);
			if (spell_damage(ch, tch, dam, SPLDAM_GENERIC, 0, &messages) < DAM_NONEDEAD)
				return;

			break;
		}
	}

awaken_next:
	add_event(event_awaken_forest, awaken_forest_interval(), ch, NULL, NULL, 0, awd,
		  sizeof(struct awaken_forest_data));
}

void cast_spike_growth(int /*level*/, P_char ch, char * /*arg*/, int /*type*/, P_char /*tar_ch*/,
		       P_obj /*tar_obj*/)
{
	struct spike_growth_data sgd;

	memset(&sgd, 0, sizeof(sgd));

	if (get_spell_from_room(&world[ch->in_room], SPELL_SPIKE_GROWTH))
	{
		send_to_char("You're already growing &+yspikes&n!\r\n", ch);
		return;
	}

	if (spike_growth_damage(100, ch->in_room) < 100)
		send_to_char(
			"The poor terrain weakens your spikes, reducing their damage by 10%.\r\n",
			ch);

	sgd.room = ch->in_room;
	sgd.iter = 0;

	add_event(event_spike_growth, spike_growth_start(), ch, NULL, NULL, 0, &sgd, sizeof(sgd));
}

void cast_awaken_forest(int /*level*/, P_char ch, char * /*arg*/, int /*type*/, P_char /*tar_ch*/,
			P_obj /*tar_obj*/)
{
	struct awaken_forest_data awd;

	memset(&awd, 0, sizeof(awd));

	if (get_spell_from_room(&world[ch->in_room], SPELL_AWAKEN_FOREST))
	{
		send_to_char("The forest is already awake!\r\n", ch);
		return;
	}

	if (!get_spell_from_room(&world[ch->in_room], SPELL_GROW) &&
	    world[ch->in_room].sector_type != SECT_FOREST)
	{
		send_to_char("What forest do you expect to wake?\r\n", ch);
		return;
	}

	act("&+gThe &+Gforest&+g begins to move and rumble!&n", FALSE, ch, 0, 0, TO_CHAR);
	act("&+gThe &+Gforest&+g begins to move and rumble!&n", FALSE, ch, 0, 0, TO_NOTVICT);
	awd.room = ch->in_room;
	awd.iter = 0;

	add_event(event_awaken_forest, awaken_forest_start(), ch, NULL, NULL, 0, &awd, sizeof(awd));
}

/*** STORM DRUID ***/

// One roll sets the damage for the whole cast.
int hurricane_damage(const Rolls &rolls, int level)
{
	return 40 + level * 6 + rolls.number(1, 30);
}

// A target escapes when this is below hurricane_miss_below().
static int hurricane_miss_roll(const Rolls &rolls)
{
	return rolls.dice(1, 100);
}

static int hurricane_miss_below()
{
	return 30;
}

// A target is knocked down outdoors when hurricane_knockdown_roll() is at most this.
static int hurricane_knockdown_chance(bool flying, int caster_level)
{
	int chance;

	if (flying)
		chance = 5;
	else
		chance = 1;

	if (caster_level >= 51)
		chance *= 2;

	return chance;
}

static int hurricane_knockdown_roll(const Rolls &rolls)
{
	return rolls.number(1, 100);
}

std::string hurricane_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	const int first = hurricane_knockdown_roll(lowest_rolls);
	const bool tempest = GET_SPEC(ch, CLASS_ETHERMANCER, SPEC_TEMPESTMAGUS);
	const int flying = hurricane_knockdown_chance(true, level) + (tempest ? 5 : 0) - first + 1;
	const int grounded =
		hurricane_knockdown_chance(false, level) + (tempest ? 3 : 0) - first + 1;
	const int low = hurricane_damage(lowest_rolls, level);
	const int high = hurricane_damage(highest_rolls, level);
	return fact("Damage to everyone it hits",
		    show({ tempest ? low * 110 / 100 : low, tempest ? high * 110 / 100 : high }) +
			    " at your level, " + std::to_string(level)) +
	       fact("Chance a target escapes",
		    std::to_string(hurricane_miss_below() - hurricane_miss_roll(lowest_rolls)) +
			    "%") +
	       fact("Knockdown outdoors, if flying", std::to_string(flying) + "%") +
	       fact("Knockdown outdoors, otherwise",
		    grounded > 0 ? std::to_string(grounded) + "%" : "never") +
	       "  One roll sets the damage for the whole cast.\n"
	       "  Globes and spirit wards do not stop it.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void spell_hurricane_hit(P_char ch, P_char victim, int dam)
{
	int chance, affchance;
	struct damage_messages messages = {
		"&+WHurricane&n winds sweep through the room tearing at $N!.",
		"&+WHurricane&n winds sweep through the room tearing at you.",
		"&+WHurricane&n winds sweep through the room tearing at $N!.",
		"&+WHurricane winds lift $N up into the air only to send $M tumbling to $S death.",
		"Strong &+Wwinds&n lift you skyward only to send you tumbling to your doom!",
		"&+WHurricane winds lift $N up into the air only to send $M tumbling to $S death."
	};

	if (hurricane_miss_roll(live_rolls) < hurricane_miss_below())
		return;

	// Read the spec before GET_LEVEL, whose NULL check makes GCC 15 warn here.
	const bool tempest = GET_SPEC(ch, CLASS_ETHERMANCER, SPEC_TEMPESTMAGUS);
	chance = hurricane_knockdown_chance(IS_AFFECTED(victim, AFF_FLY), GET_LEVEL(ch));
	if (tempest)
		chance += IS_AFFECTED(victim, AFF_FLY) ? 5 : 3;

	affchance = hurricane_knockdown_roll(live_rolls);
	if (OUTSIDE(ch))
	{
		if (affchance <= chance)
		{
			act("The gail force of your spell sends $N crashing to the ground!", FALSE,
			    ch, 0, victim, TO_CHAR);
			act("The gail force of $n's spell sends you crashing to the ground!", FALSE,
			    ch, 0, victim, TO_VICT);
			act("The gail force of $n's spell sends $N crashing to the ground!", FALSE,
			    ch, 0, victim, TO_NOTVICT);
			SET_POS(victim, POS_SITTING + GET_STAT(victim));
		}
	}
	spell_damage(ch, victim, dam, SPLDAM_GENERIC, 0, &messages);
}

void cast_hurricane(int level, P_char ch, char * /*arg*/, int /*type*/, P_char /*tar_ch*/,
		    P_obj /*tar_obj*/)
{
	int dam = hurricane_damage(live_rolls, level);
	if (GET_SPEC(ch, CLASS_ETHERMANCER, SPEC_TEMPESTMAGUS))
		dam = dam * 110 / 100;
	P_char next;
	for (P_char target = world[ch->in_room].people; target; target = next)
	{
		next = target->next_in_room;
		if (target == ch || !should_area_hit(ch, target))
			continue;
		spell_hurricane_hit(ch, target, dam);
	}
}

static int storm_shield_duration(int level)
{
	return level / 5;
}

// fight.c: a roll of 0 makes a blocking storm shield discharge.
int storm_shield_discharge_roll(const Rolls &rolls)
{
	return rolls.number(0, 2);
}

std::string storm_shield_facts(P_char ch)
{
	const int outcomes = storm_shield_discharge_roll(highest_rolls) -
			     storm_shield_discharge_roll(lowest_rolls) + 1;
	return fact("Duration",
		    game_hours(storm_shield_duration(GET_LEVEL(ch))) + " at your level") +
	       fact("Chance of a lightning bolt when you block",
		    "1 in " + std::to_string(outcomes)) +
	       "  The bolt goes at your attacker, at your level.\n" + lightning_bolt_facts(ch) +
	       "  You must wear a shield to cast it.\n";
}

void cast_storm_shield(int level, P_char ch, char * /*arg*/, [[maybe_unused]] int type,
		       P_char tar_ch, P_obj /*tar_obj*/)
{
	struct affected_type af;

	if (affected_by_spell(ch, SPELL_STORMSHIELD))
		return;

	if (!tar_ch->equipment[WEAR_SHIELD])
	{
		send_to_char("But you do not wear any shield!\r\n", ch);
		return;
	}

	bzero(&af, sizeof(af));
	af.type = SPELL_STORMSHIELD;
	af.duration = storm_shield_duration(level);
	affect_to_char(ch, &af);

	act("&+bYour $q &+bstarts to crackle with energy, as small &+Wbolts &+bof &+Wlightning &+brun along its surface.&n",
	    FALSE, ch, ch->equipment[WEAR_SHIELD], 0, TO_CHAR);

	act("&+b$n&+b's $q &+bstarts to crackle with energy, as small &+Wbolts &+bof &+Wlightning &+brun along its surface.&n",
	    FALSE, ch, ch->equipment[WEAR_SHIELD], 0, TO_ROOM);
}

// A positive save modifier makes the save harder.
static int blood_to_stone_save()
{
	return 5;
}

static int blood_to_stone_saved(int dur)
{
	return dur / 2;
}

static int blood_to_stone_vitality()
{
	return 3;
}

// `dur` seconds of blood to stone, in pulses.
static int blood_to_stone_duration(int dur)
{
	return MAX(WAIT_SEC, dur * WAIT_SEC);
}

// actmove.c: each step costs a target this many more moves.
int blood_to_stone_move_cost(const Rolls &rolls)
{
	return rolls.number(1, 4);
}

std::string blood_to_stone_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	return fact("Lasts", seconds(blood_to_stone_duration(level)) +
				     ", or its missing health % in seconds if more") +
	       fact("If it passes a paralysis save, " + std::to_string(blood_to_stone_save()) +
			    " harder",
		    "half that") +
	       fact("Vitality lost", std::to_string(blood_to_stone_vitality())) +
	       fact("Extra moves per step", show({ blood_to_stone_move_cost(lowest_rolls),
						   blood_to_stone_move_cost(highest_rolls) })) +
	       "  It cannot be dispelled. Innate magic resistance can shrug it.\n";
}

void cast_bloodstone(int level, P_char ch, char * /*arg*/, [[maybe_unused]] int type, P_char victim,
		     P_obj /*tar_obj*/)
{
	struct affected_type af;

	if (!IS_ALIVE(ch) || !IS_ALIVE(victim))
	{
		return;
	}

	if (resists_spell(ch, victim))
	{
		return;
	}

	if (affected_by_spell(victim, SPELL_BLOODTOSTONE))
	{
		send_to_char("Their blood is already made of stone!\n", ch);
		return;
	}

	// Calculate % health missing.
	float duration = GET_HIT(victim) * 1.0 / GET_MAX_HIT(victim);
	debug("blood to stone: duration %f", duration);
	duration = 1 - duration;
	duration *= 100;
	duration = MAX(level, duration);
	// Lasts % health missing seconds, or level seconds, whichever is more.
	int dur = duration;
	if (NewSaves(victim, SAVING_PARA, blood_to_stone_save()))
	{
		dur = blood_to_stone_saved(dur);
	}
	debug("blood to stone: duration: %f, dur: %d", duration, dur);

	GET_VITALITY(victim) -= blood_to_stone_vitality();
	StartRegen(victim, regen_resource::vitality);

	bzero(&af, sizeof(af));
	af.type = SPELL_BLOODTOSTONE;
	af.duration = blood_to_stone_duration(dur);
	af.flags = AFFTYPE_SHORT | AFFTYPE_NODISPEL;
	affect_to_char(victim, &af);

	act("You feel as if though your blood starts to flow slower in your veins.", FALSE, victim,
	    0, 0, TO_CHAR);
	act("$n grimaces and clutches $s chest.", FALSE, victim, 0, 0, TO_NOTVICT);
}

/*
 * room - starting room
 * exit - direction to be walled
 * ch - who created the wall, can go past it or hit down
 * level - wall level
 * type - wall type
 * power - basic damage dealt by fire wall, ice wall etc
 * decay - how long until the wall drops, in 1/4 second pulses
 * short_descr - wall name as seen in room, use %s to include direction this wall blocks
 * desc - wall name as seen when walking into wall ie. bumps into <desc>.
 * flags - extra flags to be set on wall, like ITEM_INVISIBLE, ITEM_SECRET
 *
 * returns true if direction was walled succesfully, will always happen unless zone files are broken etc.
 */
bool create_walls(int room, int exit, P_char ch, int level, int type, int power, int decay,
		  const char *short_desc, const char *desc, ulong flags)
{
	P_obj wall_inside;
	P_obj wall_outside;
	int dir_room;
	int reverse_exit;
	char buf1[1024];
	char buf2[1024];

	dir_room = (world[room].dir_option[exit])->to_room;
	reverse_exit = rev_dir[exit];

	// If there's no exit back to the room we're in.
	if ((world[dir_room].dir_option[reverse_exit] == NULL) ||
	    (world[dir_room].dir_option[reverse_exit])->to_room != room)
	{
		return FALSE;
	}

	wall_inside = read_object(VOBJ_WALLS, VIRTUAL);
	wall_outside = read_object(VOBJ_WALLS, VIRTUAL);

	if (!wall_inside || !wall_outside)
	{
		return FALSE;
	}

	SET_BIT(wall_inside->str_mask, STRUNG_DESC1 | STRUNG_DESC2);
	SET_BIT(wall_outside->str_mask, STRUNG_DESC1 | STRUNG_DESC2);

	checked_snprintf_runtime(buf1, 1024, desc, dirs[exit]);
	checked_snprintf_runtime(buf2, 1024, desc, dirs[reverse_exit]);

	wall_inside->description = str_dup(buf1);
	wall_outside->description = str_dup(buf2);
	wall_inside->short_description = str_dup(short_desc);
	wall_outside->short_description = str_dup(short_desc);
	wall_inside->extra_flags |= flags;
	wall_outside->extra_flags |= flags;

	wall_inside->value[0] = world[dir_room].number;
	wall_inside->value[1] = exit;
	wall_inside->value[2] = power;
	wall_inside->value[3] = type;
	wall_inside->value[4] = level;
	if (ch != NULL)
	{
		if (IS_PC(ch))
			wall_inside->value[5] = GET_PID(ch);
		else
			wall_inside->value[5] = GET_RNUM(ch);
	}

	wall_outside->value[0] = world[room].number;
	wall_outside->value[1] = reverse_exit;
	wall_outside->value[2] = power;
	wall_outside->value[3] = type;
	wall_outside->value[4] = level;
	if (ch != NULL)
	{
		if (IS_PC(ch))
			wall_outside->value[5] = GET_PID(ch);
		else
			wall_outside->value[5] = GET_RNUM(ch);
	}

	SET_BIT(world[room].dir_option[exit]->exit_info, EX_WALLED);
	SET_BIT(world[dir_room].dir_option[reverse_exit]->exit_info, EX_WALLED);

	if (decay != -1)
	{
		set_obj_affected(wall_inside, decay, TAG_OBJ_DECAY, 0);
		set_obj_affected(wall_outside, decay, TAG_OBJ_DECAY, 0);
	}

	obj_to_room(wall_inside, room);
	obj_to_room(wall_outside, dir_room);

	return TRUE;
}

bool exit_wallable(int room, int dir, P_char ch)
{
	struct room_direction_data *exit;
	int dir_room, reverse_exit;

	if (dir == -1)
	{
		if (ch != NULL)
			send_to_char(
				"You can only cast this spell to the north, east, west, south, northwest,\r\n"
				"southwest, northeast, or southeast!\r\n",
				ch);
		return FALSE;
	}

	if (check_wall(room, dir))
	{
		if (ch != NULL)
			send_to_char("There's already a magical wall there!\r\n", ch);
		return FALSE;
	}

	exit = world[room].dir_option[dir];

	if (exit == NULL)
	{
		if (ch != NULL)
			send_to_char("You see no exit in that direction!\r\n", ch);
		return FALSE;
	}

	if (IS_SET(exit->exit_info, EX_ISDOOR) && !IS_SET(exit->exit_info, EX_SECRET))
	{
		if (ch != NULL)
			send_to_char("You cannot cast the spell on doors!\r\n", ch);
		return FALSE;
	}

	if (IS_SET(exit->exit_info, EX_BLOCKED) || IS_SET(exit->exit_info, EX_SECRET))
	{
		if (ch != NULL)
			send_to_char("You see no exit in that direction!\r\n", ch);
		return FALSE;
	}

	P_obj obj, next_obj;
	for (obj = world[room].contents; obj; obj = next_obj)
	{
		next_obj = obj->next_content;
		if (obj->R_num == real_object(500054))
		{
			send_to_char("The magic attempts to take hold, but disperses suddenly...",
				     ch);
			return FALSE;
		}
	}

	dir_room = (world[room].dir_option[dir])->to_room;
	reverse_exit = rev_dir[dir];

	if (!VIRTUAL_EXIT(dir_room, reverse_exit) ||
	    world[dir_room].dir_option[reverse_exit]->to_room != room)
	{
		if (ch != NULL)
			send_to_char(
				"There is something strange about this exit, you cannot wall it.\r\n",
				ch);
		return FALSE;
	}

	return TRUE;
}

static int mirage_duration()
{
	return 3;
}

std::string mirage_facts(P_char /*ch*/)
{
	return fact("Duration", game_hours(mirage_duration())) +
	       "  It disguises each player in your group here as a random race of their side.\n"
	       "  It ends when they leave the room or take damage.\n"
	       "  It needs a group and is refused while anyone here is fighting.\n";
}

void spell_mirage([[maybe_unused]] int level, P_char ch, char * /*arg*/, [[maybe_unused]] int type,
		  P_char /*victim*/, P_obj /*obj*/)
{
	P_char gm, fm;
	struct group_list *gl;
	struct affected_type af;
	int race;
	char buff[MAX_STRING_LENGTH];

	if (!ch->group)
	{
		send_to_char("You need a group to cast this!\r\n", ch);
		return;
	}

	for (fm = world[ch->in_room].people; fm; fm = fm->next_in_room)
	{
		if (fm && IS_FIGHTING(fm))
		{
			send_to_char(
				"Your mirage swirls briefly before dissapearing from a disturence in the area.\r\n",
				ch);
			return;
		}
	}

	act("&+LAs $n spreads $s hands out wide, bright &+rp&+Rr&+Yi&+Gs&+ym&+Ca&+ct&+Bi&+bc &+wm&+Wote&+ws&+L of &+ma&+Mr&+Lca&+Mn&+me\n"
	    "&+Lpower appear before $m in mid air.  The &+wm&+Wote&+ws&+L pul&+wse a&+Wnd be&+wgin t&+Lo abs&+worb al&+Wl\n"
	    "&+wra&+Wys of li&+wght&+L into i&+wtself g&+Wrowing b&+wright&+Ler and m&+wore num&+Werous m&+woment b&+Ly mome&+wnt.\n"
	    "&+LWith another &+ma&+Mr&+Lca&+Mn&+me&+L gesture $n scatters the &+rp&+Rr&+Yi&+Gs&+ym&+Ca&+ct&+Bi&+bc &+wm&+Wote&+ws&+L across\n"
	    "&+La great wide arc before $s companions.&n\r\n",
	    TRUE, ch, 0, 0, TO_ROOM);
	act("&+LAs a &+rp&+Rr&+Yi&+Gs&+ym&+Ca&+ct&+Bi&+bc &+wm&+Wot&+we&+L settles before you $n speaks an &+ma&+Mr&+Lca&+Mn&+me&+L word of &+Wpower&+L!&n",
	    TRUE, ch, 0, 0, TO_ROOM);

	act("&+LAs you spread your hands out wide, bright &+rp&+Rr&+Yi&+Gs&+ym&+Ca&+ct&+Bi&+bc &+wm&+Wote&+ws&+L of &+ma&+Mr&+Lca&+Mn&+me\n"
	    "&+Lpower appear before you in mid air.  The &+wm&+Wote&+ws&+L pul&+wse a&+Wnd be&+wgin t&+Lo abs&+worb al&+Wl\n"
	    "&+wra&+Wys of li&+wght&+L into i&+wtself g&+Wrowing b&+wright&+Ler and m&+wore num&+Werous m&+woment b&+Ly mome&+wnt.\n"
	    "&+LWith another &+ma&+Mr&+Lca&+Mn&+me&+L gesture you scatter the &+rp&+Rr&+Yi&+Gs&+ym&+Ca&+ct&+Bi&+bc &+wm&+Wote&+ws&+L across\n"
	    "&+La great wide arc before your companions.&n\r\n",
	    TRUE, ch, 0, 0, TO_CHAR);
	act("&+LAs a &+rp&+Rr&+Yi&+Gs&+ym&+Ca&+ct&+Bi&+bc &+wm&+Wot&+we&+L settles before you, you speak an &+ma&+Mr&+Lca&+Mn&+me&+L word of &+Wpower&+L!&n",
	    TRUE, ch, 0, 0, TO_CHAR);

	memset(&af, 0, sizeof(af));
	af.type = SPELL_MIRAGE;
	af.duration = mirage_duration();
	af.modifier = ch->in_room;

	for (gl = ch->group; gl; gl = gl->next)
	{
		if (ch->in_room == gl->ch->in_room)
		{
			gm = gl->ch;
			// Error handling
			if (!gm)
				continue;
			// Not affecting npc's
			if (IS_NPC(gm))
				continue;
			// So we don't mess up an assassin's disguise
			if (is_illusion_char(gm))
				continue;

			if (get_spell_from_char(gm, SPELL_MIRAGE))
				if (!is_illusion_char(gm))
					affect_from_char(gm, SPELL_MIRAGE);

			if (IS_RACEWAR_GOOD(gm))
			{
				do
				{
					race = number(1, LAST_RACE);
				} while (race != RACE_HUMAN && race != RACE_GREY &&
					 race != RACE_MOUNTAIN && race != RACE_BARBARIAN &&
					 race != RACE_GNOME && race != RACE_HALFLING &&
					 race != RACE_HALFELF && race != RACE_CENTAUR &&
					 race != RACE_GITHZERAI && race != RACE_AGATHINON &&
					 race != RACE_THRIKREEN && race != RACE_MINOTAUR &&
					 race != RACE_FIRBOLG && race != RACE_WOODELF);
			}
			else if (IS_RACEWAR_EVIL(gm))
			{
				do
				{
					race = number(0, LAST_RACE);
				} while (race != RACE_DROW && race != RACE_DUERGAR &&
					 race != RACE_GITHYANKI && race != RACE_OGRE &&
					 race != RACE_GOBLIN && race != RACE_ORC &&
					 race != RACE_OROG && race != RACE_TROLL &&
					 race != RACE_THRIKREEN && race != RACE_MINOTAUR &&
					 race != RACE_DRIDER && race != RACE_PILLITHID &&
					 race != RACE_KUOTOA);
			}
			else if (IS_RACEWAR_UNDEAD(gm))
			{
				do
				{
					race = number(0, LAST_RACE);
				} while (race != RACE_LICH && race != RACE_PVAMPIRE &&
					 race != RACE_PDKNIGHT && race != RACE_SHADE &&
					 race != RACE_REVENANT && race != RACE_PSBEAST &&
					 race != RACE_WIGHT && race != RACE_GARGOYLE &&
					 race != RACE_PHANTOM);
			}
			else
			{
				race = number(0, LAST_RACE);
			}

			// Setting the disguise
			IS_DISGUISE_NPC(gm) = FALSE;
			IS_DISGUISE_PC(gm) = TRUE;
			IS_DISGUISE_ILLUSION(gm) = TRUE;
			IS_DISGUISE_SHAPE(gm) = FALSE;
			gm->disguise.name = str_dup(GET_NAME(gm));
			gm->disguise.m_class = gm->player.m_class;
			gm->disguise.race = race;
			gm->disguise.level = GET_LEVEL(gm);
			gm->disguise.hit = 100;
			gm->disguise.racewar = GET_RACEWAR(gm);
			if (GET_TITLE(gm))
				gm->disguise.title = str_dup(GET_TITLE(gm));

			affect_to_char(gm, &af);
			add_event(event_mirage, 0, gm, NULL, NULL, 0, 0, 0);

			snprintf(
				buff, MAX_STRING_LENGTH,
				"&+LYour &+wi&+Wmag&+we &+ms&+Mh&+Lif&+Mt&+ms &+Land &+bb&+Blur&+bs &+Linto %s %s.&n",
				VOWEL(race_names_table[race].normal[0]) ? "an" : "a",
				race_names_table[race].ansi);
			act(buff, TRUE, gm, 0, ch, TO_CHAR);
			snprintf(
				buff, MAX_STRING_LENGTH,
				"&+LThe &+wi&+Wmag&+we &+Lof $n &+ms&+Mh&+Lif&+Mt&+ms &+Land &+bb&+Blur&+bs &+Linto %s %s.&n",
				VOWEL(race_names_table[race].normal[0]) ? "an" : "a",
				race_names_table[race].ansi);
			act(buff, FALSE, gm, 0, ch, TO_ROOM);
			// snprintf(buff, MAX_STRING_LENGTH, "$N's arcane magic forms an illusion about $n turning $m into %s %s.&n", VOWEL(race_names_table[race].normal[0]) ? "an" : "a",
			// race_names_table[race].ansi); act(buff, TRUE, gm, 0, ch, TO_NOTVICTROOM);
		}
	}
}

void event_mirage(P_char ch, P_char /*vict*/, P_obj /*obj*/, void * /*data*/)
{
	struct affected_type *afp;

	if ((afp = get_spell_from_char(ch, SPELL_MIRAGE)))
	{
		if (afp->modifier != ch->in_room)
		{
			remove_disguise(ch, TRUE);
			affect_from_char(ch, SPELL_MIRAGE);
			return;
		}
		if (!IS_DISGUISE_ILLUSION(ch))
		{
			affect_from_char(ch, SPELL_MIRAGE);
			return;
		}
	}
	else
	{
		remove_disguise(ch, TRUE);
		return;
	}

	add_event(event_mirage, 0, ch, NULL, NULL, 0, 0, 0);
}

#define NUM_YZARS 10
// Curse of the Yzar... changes his race randomly every mud-night at 3am.
void event_change_yzar_race(P_char ch, P_char victim, P_obj /*obj*/, void * /*data*/)
{
	int time_to_witching_hour, hps;
	struct affected_type *paf, af;
	int yzar_races[NUM_YZARS] = { RACE_SHADE,    RACE_REVENANT, RACE_LICH,	RACE_PVAMPIRE,
				      RACE_PDKNIGHT, RACE_PSBEAST,  RACE_WIGHT, RACE_PHANTOM,
				      RACE_PARASITE, RACE_SLIME };
	if (!IS_ALIVE(ch))
	{
		return;
	}

	hps = GET_HIT(ch);

	if ((paf = get_spell_from_char(ch, TAG_RACE_CHANGE)) != NULL)
	{
		send_to_char(
			"You feel &+Yho&+yrr&+Yible&n as &+Wbones&n shift and &+wsnap&n, and your &+rf&+yles&+rh&n falls to the ground.\n",
			ch);
		act("$n slowly twists and shifts into A &+wSkeleton&n.", TRUE, ch, 0, 0, TO_ROOM);
		paf->duration = 25;
	}
	else
	{
		memset(&af, 0, sizeof(af));
		af.type = TAG_RACE_CHANGE;
		af.flags = AFFTYPE_PERM | AFFTYPE_NODISPEL | AFFTYPE_OFFLINE;
		af.duration = 25;
		// Yzar will always have a 'base' race of skeleton.
		af.modifier = RACE_SKELETON;

		affect_to_char(ch, &af);
	}

	GET_RACE(ch) = yzar_races[number(0, NUM_YZARS - 1)];
	// We need to adjust for the change in racial maxhps.
	all_affects(ch, FALSE);
	all_affects(ch, TRUE);
	GET_HIT(ch) = (hps < 1) ? 1 : hps;
	if (GET_MAX_VITALITY(ch) > 175)
	{
		GET_MAX_VITALITY(ch) = 175;
	}
	GET_SIZE(ch) = race_size(GET_RACE(ch));

	act("A &+wSkeleton&n continues to change into $n.", TRUE, ch, 0, 0, TO_ROOM);

	if (has_innate(ch, INNATE_AMORPHOUS_BODY))
	{
		send_to_char(
			"The &+Rpain&n is almost unbearable as your &+Wbones&n dissolve into a pile of &+ggoo&n.\n",
			ch);
	}
	else if (IS_UNDEADRACE(ch))
	{
		send_to_char(
			"The sense of &+Ldeath&n and &+ydecay&n fills your nostrils, your throat, and your lungs.\n",
			ch);
	}
	else if (IS_ELEMENTAL(ch))
	{
		send_to_char("Your engulfed in agony as your &+Wbones&n dissolve into ", ch);
		switch (GET_RACE(ch))
		{
		case RACE_F_ELEMENTAL:
			send_to_char("&+rflames&n.\n", ch);
			break;
		case RACE_A_ELEMENTAL:
			send_to_char("&+wthin air&n.\n", ch);
			break;
		case RACE_W_ELEMENTAL:
			send_to_char("&+Bchilly water&n.\n", ch);
			break;
		case RACE_V_ELEMENTAL:
			send_to_char("&+Lnothingness&n.\n", ch);
			break;
		case RACE_I_ELEMENTAL:
			send_to_char("&+Csolid ice&n.\n", ch);
			break;
		case RACE_E_ELEMENTAL:
			send_to_char("&+ycold earth&n.\n", ch);
			break;
		}
	}
	else if (GET_RACE(ch) == RACE_PLANT)
	{
		send_to_char(
			"As your &+Wbones&n collapse into &+Lashe&n, you feel &+gregrowth&n and somehow &+Ysticky&n.\n",
			ch);
	}
	else
	{
		send_to_char(
			"Your &+Wbones&n &+wcrack&n even more, twisting, &+Rtormenting&n you, as your body reforms.\n",
			ch);
		send_to_char(
			"Your &+rblood&n congeals quickly forming a mass of &+Rmuscle&n and &+yskin&n.\n",
			ch);
	}

	// Amount of mud-hours until 3am.
	time_to_witching_hour = (time_info.hour >= 3) ? (27 - time_info.hour) :
							(3 - time_info.hour);
	// Convert to seconds.
	time_to_witching_hour = time_to_witching_hour * PULSES_IN_TICK;
	// Subtract time passed in current mud hour.
	time_to_witching_hour -= (300 - ne_event_time(get_scheduled(event_another_hour)));

	// Add 3 sec after 3am to change.
	add_event(event_change_yzar_race, time_to_witching_hour + 12, victim, victim, NULL, 0, NULL,
		  0);
}

void spell_curse_of_yzar(int /*level*/, P_char ch, char * /*arg*/, [[maybe_unused]] int type,
			 P_char victim, P_obj /*obj*/)
{
	struct affected_type af;

	if (!IS_ALIVE(victim))
	{
		send_to_char("Try a living target.\n", ch);
		return;
	}

	if (strcmp(GET_NAME(victim), "Yzar"))
	{
		act("Your spell is ineffective against $N, since $E is not Yzar.", FALSE, ch, 0,
		    victim, TO_CHAR);
		return;
	}

	memset(&af, 0, sizeof(af));
	af.type = SPELL_CURSE_OF_YZAR;
	af.flags = AFFTYPE_PERM | AFFTYPE_NODISPEL | AFFTYPE_NOAPPLY;
	af.duration = -1;

	affect_to_char(victim, &af);
	// First race change in 5 sec.
	add_event(event_change_yzar_race, 5 * WAIT_SEC, victim, victim, NULL, 0, NULL, 0);

	send_to_char("You feel absolutely exhausted all of a sudden.  You begin to sweat.\n",
		     victim);
	send_to_char("Your spell has taken hold of poor Yzar.\n", ch);
}

void spell_rest(int /*level*/, P_char ch, char * /*arg*/, [[maybe_unused]] int type, P_char victim,
		P_obj /*obj*/)
{
	struct affected_type af, *afp;

	if (!IS_ALIVE(victim))
	{
		send_to_char("Your target seems to have died.\n", ch);
		return;
	}

	// Every living target is granted, upgraded or refreshed below.
	if (IS_PC(victim) && GET_PID(victim) > 0)
		mark_player_dirty_components(GET_PID(victim), PLAYER_COMPONENT_AFFECTS);

	if ((afp = get_spell_from_char(victim, TAG_WELLRESTED)) != NULL)
	{
		afp->duration = 150;
		act("You refresh $N's well-rested bonus.", FALSE, ch, NULL, victim, TO_CHAR);
		debug("%s refreshed %s's well-rested bonus!", J_NAME(ch), J_NAME(victim));
		return;
	}

	if ((afp = get_spell_from_char(victim, TAG_RESTED)) != NULL)
	{
		afp->duration = 150;

		afp->type = TAG_WELLRESTED;
		act("You refresh $N's rested bonus and upgrade it to well-rested.", FALSE, ch, NULL,
		    victim, TO_CHAR);
		debug("%s refreshed %s's rested bonus and upgrades it to well-rested!", J_NAME(ch),
		      J_NAME(victim));

		return;
	}

	memset(&af, 0, sizeof(struct affected_type));
	af.type = TAG_RESTED;
	af.duration = 150;
	af.flags = AFFTYPE_PERM | AFFTYPE_NODISPEL | AFFTYPE_OFFLINE;
	affect_to_char(victim, &af);

	act("You give $N a rested bonus.", FALSE, ch, NULL, victim, TO_CHAR);
	debug("%s gives %s a rested bonus!", J_NAME(ch), J_NAME(victim));
}
