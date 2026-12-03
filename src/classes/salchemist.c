/****************************************************************************
 *
 *  File: randomeq.c                                           Part of Duris
 *  Usage: randomboject.c
 *  Copyright  1990, 1991 - see 'license.doc' for complete information.
 *  Copyright 1994 - 2008 - Duris Systems Ltd.
 *  Created by: Kvark                   Date: 2002-04-18
 * ***************************************************************************
 */

#define TROPHY

#include "abilities/abilities.h"
#include "core/prototypes.h"
#include "net/gmcp.h"
#include "core/structs.h"
#include "net/comm.h"
#include "world/db.h"
#include "world/events.h"
#include "cmd/interp.h"
#include "core/utils.h"
#include "classes/salchemist.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <deque>
#include <vector>
#include "combat/damage.h"
#include "core/defines.h"
#include "world/epic.h"
#include "world/epic_transaction.h"
#include "combat/justice.h"
#include "core/mm.h"
#include "item/objmisc.h"
#include "item/random_equipment.h"
#include "kingdom/kingdom_store_piece.h"
#include "world/specs.prototypes.h"
#include "magic/spells.h"
#include "sql/sql.h"
#include "world/vnum.obj.h"
#include "world/object_template.h"
#include "world/weather.h"
#include "combat/chaos_materials.h"

/*
 * external variables
 */
extern char *spells[];
extern Skill skills[];
extern struct material_data materials[];
extern P_char character_list;
extern P_desc descriptor_list;
extern P_index mob_index;
extern P_index obj_index;
extern P_obj object_list;
extern P_room world;
extern char debug_mode;
extern const char *race_types[];

// extern const int material_absorbtion[][];
extern const struct stat_data stat_factor[];
extern float fake_sqrt_table[];
extern int pulse;
extern int arena_hometown_location[];
bool is_neg_good(sbyte location);
int get_id_for(P_obj t_obj);

namespace
{
bool collect_required_objects(P_char ch, const int required[], bool poison,
			      std::vector<P_obj> *objects)
{
	if (!ch || !required || !objects)
		return false;
	int remaining[MAX_INGREDIENTS + 1] = {};
	for (int index = 0; index < MAX_INGREDIENTS + 1; ++index)
		remaining[index] = required[index];
	objects->clear();
	for (P_obj object = ch->carrying; object; object = object->next_content)
	{
		const int object_id = poison ? obj_index[object->R_num].virtual_number :
					       get_id_for(object);
		for (int index = 0; index < MAX_INGREDIENTS + 1; ++index)
			if (remaining[index] == object_id)
			{
				remaining[index] = 0;
				objects->push_back(object);
				break;
			}
	}
	for (int index = 0; index < MAX_INGREDIENTS + 1; ++index)
		if (remaining[index])
		{
			objects->clear();
			return false;
		}
	return !objects->empty();
}

// A failed spellbind's roll of 0 damages the item. A success's roll of 0 damages it, and if
// that roll misses, another's 0 brings strong magic.
static int spellbind_failure_roll(const Rolls &rolls)
{
	return rolls.number(0, 4);
}

static int spellbind_success_damage_roll(const Rolls &rolls)
{
	return rolls.number(0, 2);
}

static int spellbind_strong_roll(const Rolls &rolls)
{
	return rolls.number(0, 40);
}

static int spellbind_condition_loss(const Rolls &rolls)
{
	return rolls.number(1, 20);
}

// What spellbinding adds to an item's affects.
static int spellbind_bonus(int skill)
{
	return MAX(1, skill / 20);
}

// The fine improvement for stat maximums, saves and armor scaling.
static int spellbind_fine_bonus(int skill)
{
	return MAX(1, skill / 50);
}

struct spellbind_context
{
	unsigned long object_uid;
	int skill;
};

P_obj carried_object_by_uid(P_char ch, unsigned long uid)
{
	for (P_obj item = object_list; item; item = item->next)
		if (item->obj_uid == uid && OBJ_CARRIED(item) && item->loc.carrying == ch)
			return item;
	return nullptr;
}

void spellbind_committed(P_char ch, bool committed, const epic_command_result &, unsigned int,
			 const uint8_t *raw_context, size_t context_size)
{
	if (!committed || context_size != sizeof(spellbind_context))
	{
		send_to_char("Your spellbind offering was declined.\n", ch);
		return;
	}
	spellbind_context context = {};
	memcpy(&context, raw_context, sizeof(context));
	P_obj item = carried_object_by_uid(ch, context.object_uid);
	if (!item || IS_SET(item->extra_flags, ITEM_NOREPAIR) || item->condition <= 99)
	{
		send_to_char(
			"The item changed while spellbinding was pending; your epic is being refunded.\n",
			ch);
		epic_transaction_submit(ch, 1, epic_reason_type::epic_skill_refund,
					static_cast<int64_t>(context.object_uid), 0,
					critical_source_site::recovery,
					critical_deadline_class::recovery, nullptr, nullptr, 0);
		return;
	}
	act("You successfully bind some magic to the item...", FALSE, ch, 0, 0, TO_CHAR);
	int strong_bonus = 0;
	if (!spellbind_success_damage_roll(live_rolls) && !IS_TRUSTED(ch))
	{
		set_obj_condition(item, item->condition - (spellbind_condition_loss(live_rolls)));
		act("...however, you damaged it a bit...", FALSE, ch, 0, 0, TO_CHAR);
	}
	else if (!spellbind_strong_roll(live_rolls) || IS_TRUSTED(ch))
	{
		setsuffix_obj_new(item);
		act("...you feel &+YSTRONG&n magic flowing this time...", FALSE, ch, 0, 0, TO_CHAR);
		strong_bonus = 1;
	}
	SET_BIT(item->extra_flags, ITEM_NOREPAIR | ITEM_NOLOCATE);
	for (int index = 0; index < 3; ++index)
	{
		auto &affect = item->affected[index];
		if (affect.location >= APPLY_LUCK_MAX || affect.modifier == 0 ||
		    affect.modifier >= 120 || affect.modifier <= -120)
			continue;
		const int bonus = spellbind_bonus(context.skill);
		int improvement = bonus + strong_bonus;
		if (is_stat_max(affect.location) ||
		    (affect.location >= APPLY_SAVING_PARA && affect.location <= APPLY_SAVING_SPELL))
			improvement = spellbind_fine_bonus(context.skill) + strong_bonus;
		else if (affect.location == APPLY_ARMOR)
			improvement =
				MAX(1, abs(affect.modifier) * (spellbind_fine_bonus(context.skill) +
							       strong_bonus - 1));
		const int total = affect.modifier +
				  (is_neg_good(affect.location) ? -improvement : improvement);
		affect.modifier = BOUNDED(-120, total, 120);
	}
	char description[MAX_STRING_LENGTH];
	snprintf(description, sizeof(description), "%s %s", item->name, GET_NAME(ch));
	set_keywords(item, description);
	snprintf(description, sizeof(description), "%s enchanted by %s", item->short_description,
		 GET_NAME(ch));
	set_short_description(item, description);
}
} // namespace
extern struct arena_data arena;
extern struct agi_app_type agi_app[];
extern struct dex_app_type dex_app[];
extern struct message_list fight_messages[];
extern struct str_app_type str_app[];
extern struct time_info_data time_info;
extern struct zone_data *zone_table;

struct potion potion_data[] = {
	{ SPELL_GREATER_LIVING_STONE,
	  51,
	  { LIVING_STONE, FAERIE_DUST, DRAGONS_BLOOD, BONE },
	  FIRST_POTION_VIRTUAL },
	{ SPELL_STRONG_ACID,
	  41,
	  { BONE, DRAGONS_BLOOD, NIGHTSHADE, GREEN_HERB, LIVING_STONE },
	  FIRST_POTION_VIRTUAL + 3 },
	{ SPELL_ENTANGLE,
	  41,
	  { BONE, GREEN_HERB, GARLIC, MANDRAKE_ROOT },
	  FIRST_POTION_VIRTUAL + 4 },
	{ SPELL_GLASS_BOMB,
	  36,
	  { MANDRAKE_ROOT, GARLIC, GREEN_HERB, DRAGONS_BLOOD, NIGHTSHADE },
	  FIRST_POTION_VIRTUAL + 5 },
	{ SPELL_FLY,
	  36,
	  { MANDRAKE_ROOT, GARLIC, GREEN_HERB, FAERIE_DUST, NIGHTSHADE },
	  FIRST_POTION_VIRTUAL + 6 },
	{ SPELL_NAPALM,
	  31,
	  { GARLIC, DRAGONS_BLOOD, MANDRAKE_ROOT, NIGHTSHADE },
	  FIRST_POTION_VIRTUAL + 7 },
	{ SPELL_FEEBLEMIND,
	  31,
	  { GARLIC, GREEN_HERB, FAERIE_DUST, NIGHTSHADE },
	  FIRST_POTION_VIRTUAL + 8 },
	{ SPELL_GREASE,
	  26,
	  { GARLIC, DRAGONS_BLOOD, GREEN_HERB, NIGHTSHADE },
	  FIRST_POTION_VIRTUAL + 9 },
	{ SPELL_LIVING_STONE,
	  26,
	  { LIVING_STONE, FAERIE_DUST, DRAGONS_BLOOD, MANDRAKE_ROOT },
	  FIRST_POTION_VIRTUAL + 11 },
	{ SPELL_SLOW,
	  21,
	  { DRAGONS_BLOOD, FAERIE_DUST, GREEN_HERB, NIGHTSHADE },
	  FIRST_POTION_VIRTUAL + 13 },
	{ SPELL_WITHER, 16, { NIGHTSHADE, GREEN_HERB, MANDRAKE_ROOT }, FIRST_POTION_VIRTUAL + 15 },
	{ SPELL_DISPEL_MAGIC, 11, { NIGHTSHADE, GARLIC, MANDRAKE_ROOT }, FIRST_POTION_VIRTUAL + 16 },
	{ SPELL_FAERIE_FIRE, 11, { GREEN_HERB, GARLIC, FAERIE_DUST }, FIRST_POTION_VIRTUAL + 17 },
	{ SPELL_NITROGEN, 6, { GREEN_HERB, GARLIC }, FIRST_POTION_VIRTUAL + 18 },
	{}
};

struct poison
{
	int poison_type;
	int level_required;
	int skill_required;
	int ingredients[MAX_INGREDIENTS + 1];
	int vnum;
	const char *effect;
};

struct poison poison_data[] = {
	{ POISON_MADNESS,
	  51,
	  100,
	  { VOBJ_FORAGE_STRANGE_STONE, VOBJ_FORAGE_DRAGON_BLOOD, VOBJ_FORAGE_MANDRAKE,
	    VOBJ_FORAGE_MANGROVE_ROOT, VOBJ_FORAGE_PURPLE_MUSHROOMS, VOBJ_FORAGE_PINK_MUSHROOMS },
	  VOBJ_POISON_VIAL_MADNESS,
	  "Causes recurring short berserk episodes." },
	{ POISON_SLOWNESS,
	  41,
	  70,
	  { VOBJ_FORAGE_FAERIE_DUST, VOBJ_FORAGE_MANDRAKE, VOBJ_FORAGE_DRAGON_BLOOD,
	    VOBJ_FORAGE_BLUE_MUSHROOMS },
	  VOBJ_POISON_VIAL_SLOWNESS,
	  "Slows the victim for one minute." },
	{ POISON_MOVELEAK,
	  36,
	  50,
	  { VOBJ_FORAGE_WIREGRASS, VOBJ_FORAGE_GREEN_MUSHROOMS, VOBJ_FORAGE_TREEROOT_MOSS },
	  VOBJ_POISON_VIAL_MOVELEAK,
	  "Periodically drains vitality." },
	{ POISON_HEART_TOXIN,
	  46,
	  80,
	  { VOBJ_FORAGE_NIGHTSHADE, VOBJ_FORAGE_MANDRAKE, VOBJ_FORAGE_DRAGON_BLOOD,
	    VOBJ_FORAGE_FAERIE_DUST },
	  VOBJ_POISON_VIAL_HEART_TOXIN,
	  "Deals delayed damage that can kill." },
	{ POISON_NEUROTOXIN,
	  46,
	  80,
	  { VOBJ_FORAGE_MANGROVE_ROOT, VOBJ_FORAGE_MANDRAKE, VOBJ_FORAGE_CRABAPPLES },
	  VOBJ_POISON_VIAL_NEUROTOXIN,
	  "Causes recurring muscle spasms that delay actions." },
	{ POISON_WEAKNESS,
	  30,
	  1,
	  { VOBJ_FORAGE_STRANGE_STONE, VOBJ_FORAGE_LICHEN, VOBJ_FORAGE_BLUEBERRIES },
	  VOBJ_POISON_VIAL_WEAKNESS,
	  "Temporarily reduces Strength." },
	{ POISON_LIFELEAK,
	  30,
	  1,
	  { VOBJ_FORAGE_FOREST_TOADSTOOL, VOBJ_FORAGE_RASPBERRIES },
	  VOBJ_POISON_VIAL_LIFELEAK,
	  "Periodically drains hitpoints, without reducing them below 1." },
	{}
};

int basic_ingredients[] = { VOBJ_FORAGE_NIGHTSHADE,    VOBJ_FORAGE_MANDRAKE,
			    VOBJ_FORAGE_GARLIC,	       VOBJ_FORAGE_FAERIE_DUST,
			    VOBJ_FORAGE_DRAGON_BLOOD,  VOBJ_FORAGE_GREEN_HERB,
			    VOBJ_FORAGE_STRANGE_STONE, VOBJ_FORAGE_HUMAN_BONE };

const char *encrust_color_list[] = { "",    "&+G", "&+R", "&+Y", "&+B", "&+L",
				     "&+M", "&+r", "&+b", "&+m", " " };

#define MAX_COMPONENTS_FOR_WEAPON 5
#define MAX_MATERIAL_QUALITY 5
#define WEAPON_QUALITY_DESCRIPTIONS_NUMBER 7
#define MIN_WEAPON_HARDINESS 3
#define MAX_BASE_POWER 12
// this is the main parameter to tweak the dice power of forged weapons
// 12 == 4d5, the base power is increased by weapon type modifiers and
// forging the best weapon for the given material type

#define NO_WEAPON 1
#define LONGSWORD 2
#define SHORTSWORD 4
#define MACE 8
#define DAGGER 16
#define STAFF 32
#define HAMMER 64
#define AXE 128

#define WHIP 512
#define MIN_ELASTIC_WEAPON WHIP

extern P_index obj_index;

struct weapon_type
{
	const char *name;
	int type;
	int number_of_components;
	int preferred_dice;
	int power_mod;
	int magic_mod;
	int damage_type;
};

struct weapon_type crafted_weapon_types[] = {
	{ "longsword", LONGSWORD, 3, 6, 4, 0, WEAPON_LONGSWORD },
	{ "shortsword", SHORTSWORD, 2, 5, 2, 1, WEAPON_SHORTSWORD },
	{ "axe", AXE, 3, 10, 5, 0, WEAPON_AXE },
	{ "mace", MACE, 2, 4, 1, 2, WEAPON_MACE },
	{ "dagger", DAGGER, 2, 4, 2, 2, WEAPON_DAGGER },
	{ "staff", STAFF, 2, 4, -4, 4, WEAPON_STAFF },
	{ "hammer", HAMMER, 2, 10, 3, 1, WEAPON_HAMMER },
	{ "whip", WHIP, 2, 6, 1, 3, WEAPON_WHIP },
	{}
};

/* Rows stop as soon as the remaining fields are the defaults: no preferred
   weapon (0 == NO_WEAPON) and no material adjective. */
struct material
{
	int hardiness = 0;
	int magic_power = 0;
	int preferred_weapon = 0;
	const char *adjective = nullptr;
};

const char *weapon_quality[WEAPON_QUALITY_DESCRIPTIONS_NUMBER] = {
	"a broken", "a cracked", "a primitive", "a plain", "a decent", "a fine", "an excellent"
};

struct material material_parameters[NUMB_MATERIALS] = {
	{ 0, 0 }, //"UNDEFINED",
	{ 0, 0, NO_WEAPON }, //"NONSUBSTANTIAL",
	{ 0, 1, WHIP }, //"FLESH",
	{ -2, 1, WHIP }, //"CLOTH",
	{ -4, 1 }, //"BARK",
	{ 0, 1, 0, "&+ywooden&n" }, //"SOFTWOOD",
	{ 1, 1, STAFF, "&+ywooden&n" }, //"HARDWOOD",
	{ -2, 1, NO_WEAPON }, //"SILICON",
	{ 2, 2, DAGGER }, //"CRYSTAL",
	{ -4, 1, NO_WEAPON }, //"CERAMIC",
	{ 0, 1, MACE }, //"BONE",
	{ 1, 1, HAMMER }, //"STONE",
	{ 0, 1, WHIP }, //"HIDE",
	{ 1, 1, WHIP }, //"LEATHER",
	{ 2, 1, WHIP }, //"CURED_LEATHER",
	{ 1, 1, MACE }, //"IRON",
	{ 2, 1, LONGSWORD }, //"STEEL",
	{ 1, 1, MACE }, //"BRASS",
	{ 3, 3, LONGSWORD | SHORTSWORD }, //"MITHRIL",
	{ 3, 2, LONGSWORD | SHORTSWORD }, //"ADAMANTIUM",
	{ 1, 1, MACE }, //"BRONZE",
	{ 0, 1, MACE }, //"COPPER",
	{ 0, 2, SHORTSWORD }, //"SILVER",
	{ 0, 2, SHORTSWORD }, //"ELECTRUM",
	{ 0, 2, SHORTSWORD, "&+Ygolden&n" }, //"GOLD",
	{ 1, 2, SHORTSWORD }, //"PLATINUM",
	{ 1, 2, DAGGER }, //"GEM",
	{ 3, 2, LONGSWORD | SHORTSWORD }, //"DIAMOND",
	{ -10, 1, WHIP }, //"PAPER",
	{ -10, 1, NO_WEAPON }, //"PARCHMENT",
	{ 0, 1, NO_WEAPON }, //"LEAVES",
	{ 1, 2, DAGGER | SHORTSWORD }, //"RUBY",
	{ 1, 3, DAGGER | SHORTSWORD }, //"EMERALD",
	{ 1, 2, DAGGER | SHORTSWORD }, //"SAPPHIRE",
	{ -4, 3 }, //"IVORY",
	{ 3, 4, NO_WEAPON }, //"DRAGONSCALE",
	{ 1, 2, DAGGER }, //"OBSIDIAN",
	{ 1, 2, HAMMER }, //"GRANITE",
	{ -2, 2 }, //"MARBLE",
	{ -2, 2 }, //"LIMESTONE",
	{ 0, 0, NO_WEAPON }, //"LIQUID",
	{ -5, 1 }, //"BAMBOO",
	{ -6, 2, NO_WEAPON }, //"REEDS",
	{ -4, 2, WHIP }, //"HEMP",
	{ 0, 0, NO_WEAPON }, //"GLASSTEEL",
	{ 0, 1, NO_WEAPON }, //"EGGSHELL",
	{ 0, 1, NO_WEAPON }, //"CHITINOUS",
	{ 0, 0, NO_WEAPON }, //"REPTILESCALE",
	{ 0, 0, NO_WEAPON }, //"GENERICFOOD",
	{ -4, 0 }, //"RUBBER",
	{ 0, 2, NO_WEAPON }, //"FEATHER",
	{ 0, 2, NO_WEAPON }, //"WAX",
	{ -8, 4 }, //"PEARL",
	{ 2, 1, LONGSWORD } //"TIN"
};

struct weapon_type *lookup_weapon(char *name)
{
	int i;

	for (i = 0; crafted_weapon_types[i].name; i++)
	{
		if (strstr(name, crafted_weapon_types[i].name))
		{
			return &(crafted_weapon_types[i]);
		}
	}

	return NULL;
}

int get_components(P_char ch, P_obj buffer[], int vnum, int max_components)
{
	P_obj t_obj, next_obj;
	int found = 0;

	for (t_obj = ch->carrying; t_obj && found < max_components; t_obj = next_obj)
	{
		next_obj = t_obj->next_content;
		if (obj_index[t_obj->R_num].virtual_number == vnum && isname("piece", t_obj->name))
		{
			buffer[found++] = t_obj;
		}
	}

	return found;
}

int get_piece_quality(P_obj t_obj)
{
	if (strstr(t_obj->name, "cracked"))
		return 1;
	if (strstr(t_obj->name, "crude"))
		return 2;
	if (strstr(t_obj->name, "decent"))
		return 3;
	if (strstr(t_obj->name, "Fine"))
		return 4;
	if (strstr(t_obj->name, "Superior"))
		return 5;

	return 0;
}

void set_keywords(P_obj t_obj, const char *newKeys)
{
	if ((t_obj->str_mask & STRUNG_KEYS) && t_obj->name)
	{
		FREE(t_obj->name);
	}
	t_obj->name = NULL;
	t_obj->str_mask |= STRUNG_KEYS;
	t_obj->name = str_dup(newKeys);
	gmcp_item_changed(t_obj);
}

void set_short_description(P_obj t_obj, const char *newShort)
{
	if ((t_obj->str_mask & STRUNG_DESC2) && t_obj->short_description)
	{
		FREE(t_obj->short_description);
	}
	t_obj->short_description = NULL;
	t_obj->str_mask |= STRUNG_DESC2;
	t_obj->short_description = str_dup(newShort);
	gmcp_item_changed(t_obj);
}

void set_long_description(P_obj t_obj, const char *newDescription)
{
	if ((t_obj->str_mask & STRUNG_DESC1) && t_obj->description)
	{
		FREE(t_obj->description);
	}
	t_obj->description = NULL;
	t_obj->str_mask |= STRUNG_DESC1;
	t_obj->description = str_dup(newDescription);
}

int get_id_for(P_obj t_obj)
{
	int i;

	for (i = 0; i < LAST_BASIC_INGREDIENT; i++)
	{
		if (basic_ingredients[i] == obj_index[t_obj->R_num].virtual_number)
		{
			return i + 1;
		}
	}
	if (obj_index[t_obj->R_num].virtual_number != 8)
	{
		return WRONG_INGREDIENT;
	}

	if (strstr(t_obj->name, "bowels"))
	{
		return BOWELS;
	}
	else if (strstr(t_obj->name, "face"))
	{
		return FACE;
	}
	else if (strstr(t_obj->name, "eyes"))
	{
		return EYES;
	}
	else if (strstr(t_obj->name, "legs"))
	{
		return LEGS;
	}
	else if (strstr(t_obj->name, "arms"))
	{
		return ARMS;
	}
	else if (strstr(t_obj->name, "tongue"))
	{
		return TONGUE;
	}
	else if (strstr(t_obj->name, "scalp"))
	{
		return SCALP;
	}
	else if (strstr(t_obj->name, "skull"))
	{
		return SKULL;
	}
	else if (strstr(t_obj->name, "ears"))
	{
		return EARS;
	}

	return WRONG_INGREDIENT;
}

int got_all_poison_ingredients(P_char ch, int required[])
{
	int found[MAX_INGREDIENTS + 1];
	int i;
	P_obj t_obj, next_obj;
	int object_id;

	for (i = 0; i < MAX_INGREDIENTS + 1; i++)
	{
		found[i] = required[i];
	}

	for (t_obj = ch->carrying; t_obj; t_obj = next_obj)
	{
		next_obj = t_obj->next_content;
		object_id = obj_index[t_obj->R_num].virtual_number;

		for (i = 0; i < MAX_INGREDIENTS + 1; i++)
		{
			if (found[i] == object_id)
			{
				found[i] = 0;
				break;
			}
		}
	}

	for (i = 0; i < MAX_INGREDIENTS + 1; i++)
	{
		if (found[i])
		{
			return 0;
		}
	}

	return 1;
}

void extract_used_poison_ingredients(P_char ch, int ingredients[])
{
	int found[MAX_INGREDIENTS + 1];
	P_obj used_objs[MAX_INGREDIENTS + 1];
	P_obj t_obj, next_obj;
	int object_id;
	int i;

	for (i = 0; i < MAX_INGREDIENTS + 1; i++)
	{
		found[i] = ingredients[i];
		used_objs[i] = NULL;
	}

	for (t_obj = ch->carrying; t_obj; t_obj = next_obj)
	{
		next_obj = t_obj->next_content;

		object_id = obj_index[t_obj->R_num].virtual_number;

		for (i = 0; i < MAX_INGREDIENTS + 1; i++)
		{
			if (found[i] == object_id)
			{
				found[i] = 0;
				used_objs[i] = t_obj;
				break;
			}
		}
	}

	for (i = 0; i < MAX_INGREDIENTS + 1; i++)
	{
		if (used_objs[i])
		{
			extract_obj(used_objs[i]);
		}
	}
}

P_obj get_bottle(P_char ch)
{
	P_obj t_obj, next_obj;

	for (t_obj = ch->carrying; t_obj; t_obj = next_obj)
	{
		next_obj = t_obj->next_content;
		if (OBJ_VNUM(t_obj) == VOBJ_POTION_BOTTLES && strstr(t_obj->name, "bottle"))
		{
			return t_obj;
		}
	}

	return NULL;
}

P_obj get_vial(P_char ch)
{
	P_obj t_obj, next_obj;

	for (t_obj = ch->carrying; t_obj; t_obj = next_obj)
	{
		next_obj = t_obj->next_content;
		if (OBJ_VNUM(t_obj) == VOBJ_POISON_VIALS && strstr(t_obj->name, "vial"))
		{
			return t_obj;
		}
	}

	return NULL;
}

std::string print_poison_ingredients(const int ingredients[])
{
	std::string result;
	for (int i = 0; i < MAX_INGREDIENTS && ingredients[i]; ++i)
	{
		const auto *ingredient = find_object_template(ingredients[i]);
		if (!ingredient)
			continue;
		if (!result.empty())
			result += ", ";
		result += ingredient->short_description;
	}
	return result;
}

static int mixpoison_lag()
{
	return PULSE_VIOLENCE;
}

std::string mixpoison_facts(P_char ch)
{
	const int rating = GET_CHAR_SKILL(ch, SKILL_MIXPOISON);
	if (!rating)
		return "  You have not learned to mix poison.\n";
	int known = 0, all = 0;
	for (int i = 0; poison_data[i].poison_type; i++)
	{
		all++;
		if (GET_LEVEL(ch) >= poison_data[i].level_required &&
		    rating >= poison_data[i].skill_required)
			known++;
	}
	std::string result = fact("Poisons your level and rating can mix",
				  std::to_string(known) + " of " + std::to_string(all)) +
			     fact("Your lag", seconds(mixpoison_lag())) +
			     "  Mixing takes a poison vial and the listed ingredients.\n"
			     "  Using a prepared poison requires Apply Poison, not Mixpoison.\n";
	for (const auto &recipe : poison_data)
	{
		if (!recipe.poison_type)
			break;
		if (GET_LEVEL(ch) < recipe.level_required || rating < recipe.skill_required)
			continue;
		const auto *vial = find_object_template(recipe.vnum);
		if (!vial)
			continue;
		result += "\n  " + vial->short_description + "&n\n";
		result += fact("Ingredients", print_poison_ingredients(recipe.ingredients));
		result += fact("Effect", recipe.effect);
	}
	return result;
}

void do_mixpoison(P_char ch, char *argument, int /*cmd*/)
{
	P_obj vial;
	char arg[MAX_STRING_LENGTH];
	int i;
	int skl_lvl;

	if (!(skl_lvl = GET_CHAR_SKILL(ch, SKILL_MIXPOISON)))
	{
		act("You wouldn't have the first clue.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	CharWait(ch, mixpoison_lag());
	one_argument(argument, arg);
	if (*arg)
	{
		send_to_char(
			"Get a poison vial, and have the ingredients and stuff in inventory and type mixpoison!\r\n\r\n",
			ch);
		send_to_char("Poisons you can make:\r\n", ch);
		send_to_char("---------------------\r\n\r\n", ch);
		for (i = 0; poison_data[i].poison_type; i++)
		{
			if (GET_LEVEL(ch) >= poison_data[i].level_required &&
			    skl_lvl >= poison_data[i].skill_required)
			{
				char buffer[MAX_STRING_LENGTH];
				P_obj poison_vial = read_object(poison_data[i].vnum, VIRTUAL);
				if (!poison_vial)
					continue;
				snprintf(buffer, MAX_STRING_LENGTH, " %-40s - %s\r\n",
					 poison_vial->short_description,
					 print_poison_ingredients(poison_data[i].ingredients)
						 .c_str());
				extract_obj(poison_vial);
				send_to_char(buffer, ch);
			}
		}
		return;
	}

	vial = get_vial(ch);

	if (!vial)
	{
		act("You need to have a poison vial in your inventory.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	for (i = 0; poison_data[i].poison_type; i++)
	{
		if (GET_LEVEL(ch) >= poison_data[i].level_required &&
		    skl_lvl >= poison_data[i].skill_required)
		{
			std::vector<P_obj> ingredients;
			if (!collect_required_objects(ch, poison_data[i].ingredients, true,
						      &ingredients))
				continue;
			P_obj poison_vial = read_object(poison_data[i].vnum, VIRTUAL);
			if (!poison_vial)
				continue;
			char gbuf2[MAX_STRING_LENGTH], buffer[MAX_STRING_LENGTH];
			snprintf(gbuf2, MAX_STRING_LENGTH, "%s %s", GET_NAME(ch),
				 poison_vial->name);
			set_keywords(poison_vial, gbuf2);
			snprintf(buffer, MAX_STRING_LENGTH, "%s mixed by %s",
				 poison_vial->short_description, GET_NAME(ch));
			set_short_description(poison_vial, buffer);
			std::vector<P_obj> inputs;
			inputs.reserve(ingredients.size() + 1);
			inputs.push_back(vial);
			inputs.insert(inputs.end(), ingredients.begin(), ingredients.end());
			for (P_obj input : inputs)
				extract_obj(input);
			obj_to_char(poison_vial, ch);
			notch_skill(ch, SKILL_MIXPOISON, 6.25);
			send_to_char("You finish mixing the poison.\r\n", ch);
			CharWait(ch, mixpoison_lag());
			return;
		}
	}

	act("No poison created in the vial!", FALSE, ch, 0, 0, TO_CHAR);
	return;
}

static int mix_start_lag()
{
	return PULSE_VIOLENCE * 1;
}

static int mix_lag()
{
	return PULSE_VIOLENCE * 2;
}

// A roll of 1-160 below this makes a potion from the bottle.
static int mix_potion_threshold(P_char ch)
{
	return ((GET_C_WIS(ch) + GET_C_DEX(ch)) / 2);
}

// Unless this comes out zero, the bottle goes back for another try.
static int mix_bottle_roll(const Rolls &rolls)
{
	return rolls.number(0, 5);
}

// A roll from zero to this ends the mixing when it comes out zero.
static int mix_ingredients_top(const Rolls &rolls, P_char ch)
{
	return GET_CHAR_SKILL(ch, SKILL_MIX) / 10 + rolls.number(1, 2);
}

std::string mix_facts(P_char ch)
{
	if (!GET_CHAR_SKILL(ch, SKILL_MIX))
		return "  You have not learned to mix.\n";
	int known = 0, all = 0;
	for (int i = 0; potion_data[i].spell_type; i++)
	{
		all++;
		if (GET_LEVEL(ch) >= potion_data[i].spell_level)
			known++;
	}
	return fact("Potions your level can mix",
		    std::to_string(known) + " of " + std::to_string(all)) +
	       fact("Chance each bottle makes one",
		    chance_under(mix_potion_threshold(ch), 1, 160)) +
	       "    (from your wisdom and dexterity)\n" +
	       fact("Chance a bottle is used up", one_in(mix_bottle_roll)) +
	       fact("Chance the ingredients run out after each bottle",
		    "1 in " + show({ mix_ingredients_top(lowest_rolls, ch) + 1,
				     mix_ingredients_top(highest_rolls, ch) + 1 })) +
	       fact("Your lag", seconds(mix_lag())) +
	       fact("Your lag if you have nothing to mix", seconds(mix_start_lag())) +
	       "  It takes a potion bottle and the ingredients.\n";
}

void do_mix(P_char ch, char *argument, int /*cmd*/)
{
	P_obj bottle;
	char arg[MAX_STRING_LENGTH];
	int i;

	if (!GET_CHAR_SKILL(ch, SKILL_MIX))
	{
		act("Well trying might not hurt, but dont.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	CharWait(ch, mix_start_lag());
	one_argument(argument, arg);
	if (*arg)
	{
		act("Get a potion bottle, and have the garlic and stuff in inventory and type mix!",
		    FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	bottle = get_bottle(ch);
	if (!bottle)
	{
		act("You need to have a potion bottle in your inventory.", FALSE, ch, 0, 0,
		    TO_CHAR);
		return;
	}
	for (i = 0; potion_data[i].spell_type; i++)
	{
		if (GET_LEVEL(ch) < potion_data[i].spell_level)
			continue;
		std::vector<P_obj> ingredients;
		if (!collect_required_objects(ch, potion_data[i].ingredients, false, &ingredients))
			continue;

		struct alchemy_bottle_candidate
		{
			P_obj object;
			bool generated;
		};
		std::deque<alchemy_bottle_candidate> available_bottles;
		for (P_obj object = ch->carrying; object; object = object->next_content)
			if (OBJ_VNUM(object) == VOBJ_POTION_BOTTLES &&
			    strstr(object->name, "bottle"))
				available_bottles.push_back({ object, false });

		std::vector<P_obj> consumed_bottles;
		std::vector<P_obj> outputs;
		bool ingredients_consumed = false;
		bool produced_potion = false;
		while (!available_bottles.empty())
		{
			const alchemy_bottle_candidate current = available_bottles.front();
			available_bottles.pop_front();
			if (!current.generated)
				consumed_bottles.push_back(current.object);

			if (number(1, 160) < mix_potion_threshold(ch))
			{
				P_obj potion = read_object(potion_data[i].vnum, VIRTUAL);
				if (!potion)
				{
					for (P_obj output : outputs)
						extract_obj(output);
					return;
				}
				potion->value[0] = GET_LEVEL(ch);
				char gbuf2[MAX_STRING_LENGTH], buffer[MAX_STRING_LENGTH];
				snprintf(gbuf2, MAX_STRING_LENGTH, "%s %s", GET_NAME(ch),
					 potion->name);
				set_keywords(potion, gbuf2);
				snprintf(buffer, MAX_STRING_LENGTH, "%s mixed by %s",
					 potion->short_description, GET_NAME(ch));
				set_short_description(potion, buffer);
				outputs.push_back(potion);
				produced_potion = true;
			}

			if (mix_bottle_roll(live_rolls))
				available_bottles.push_front({ nullptr, true });

			if (number(0, mix_ingredients_top(live_rolls, ch)))
			{
				if (available_bottles.empty())
					break;
				continue;
			}
			ingredients_consumed = true;
			break;
		}

		for (const alchemy_bottle_candidate &candidate : available_bottles)
		{
			if (!candidate.generated)
				continue;
			P_obj replacement = read_object(VOBJ_POTION_BOTTLES, VIRTUAL);
			if (!replacement)
			{
				for (P_obj output : outputs)
					extract_obj(output);
				return;
			}
			outputs.push_back(replacement);
		}

		std::vector<P_obj> inputs = consumed_bottles;
		if (ingredients_consumed)
			inputs.insert(inputs.end(), ingredients.begin(), ingredients.end());
		for (P_obj input : inputs)
			extract_obj(input);
		for (P_obj output : outputs)
			obj_to_char(output, ch);
		notch_skill(ch, SKILL_MIX, 6.25);
		if (produced_potion)
			send_to_char("You finish mixing the potion.\r\n", ch);
		else if (ingredients_consumed)
			send_to_char(
				"The mixture consumes the ingredients without producing a potion.\r\n",
				ch);
		else
			send_to_char(
				"You ran out of bottles before the ingredients were consumed.\r\n",
				ch);
		CharWait(ch, mix_lag());
		return;
	}

	act("No potion created in the bottle!\r\n", FALSE, ch, 0, 0, TO_CHAR);
}

bool is_neg_good(sbyte location)
{
	switch (location)
	{
	case APPLY_SAVING_PARA:
	case APPLY_SAVING_ROD:
	case APPLY_SAVING_FEAR:
	case APPLY_SAVING_BREATH:
	case APPLY_SAVING_SPELL:
	case APPLY_ARMOR:
		return TRUE;
	default:
		return FALSE;
	}
}

std::string spellbind_facts(P_char ch)
{
	const int skill = GET_CHAR_SKILL(ch, SKILL_SPELLBIND);
	if (!skill)
		return "  You have not learned to spellbind.\n";
	const std::string loss = show({ spellbind_condition_loss(lowest_rolls),
					spellbind_condition_loss(highest_rolls) });
	return fact("Chance", chance_under(skill + 1, 10, 140)) + "  A failure has a " +
	       one_in(spellbind_failure_roll) + " chance to cost " + loss +
	       " condition and stop repairs.\n"
	       "  A success spends 1 epic point and stops repairs; " +
	       one_in(spellbind_success_damage_roll) + " also costs " + loss +
	       "\n  condition, and otherwise " + one_in(spellbind_strong_roll) +
	       " brings strong magic.\n" +
	       fact("Each of its first 3 affects improves by",
		    std::to_string(spellbind_bonus(skill))) +
	       fact("Stat maximums and saving throws improve by",
		    std::to_string(spellbind_fine_bonus(skill))) +
	       "  Armor always improves, with larger gains at high skill.\n"
	       "  Each affect improves independently, up to its limit of -120 or +120.\n"
	       "  It takes a repairable item in perfect condition, and no artifacts.\n";
}

void do_spellbind(P_char ch, char *argument, int /*cmd*/)
{
	char arg[MAX_STRING_LENGTH];
	char buf[MAX_STRING_LENGTH];
	P_obj item;
	int total_epic_points = GET_EPIC_POINTS(ch);
	int skill = GET_CHAR_SKILL(ch, SKILL_SPELLBIND);

	if (!IS_ALIVE(ch))
		return;

	if (!GET_CHAR_SKILL(ch, SKILL_SPELLBIND))
	{
		act("You do not have the epic skill to spellbind.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	snprintf(buf, MAX_STRING_LENGTH, "You have %d spellbinds left...\n",
		 (int)(total_epic_points));

	send_to_char(buf, ch);

	if (total_epic_points < 1)
	{
		act("You do not have enough power...", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	argument = one_argument(argument, arg);

	if (!*arg)
	{
		act("What item do you want to to spellbind?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	if (!(item = get_obj_in_list_vis(ch, arg, ch->carrying)))
	{
		act("What item do you do you want to spellbind?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	if (IS_SET(item->extra_flags, ITEM_NOREPAIR))
	{
		act("You don't seem able to affect that item...", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	if (item->condition <= 0)
		return; // Bad!

	if (item->condition <= 99)
	{
		send_to_char(
			"This item is &=LRnot&n in perfect condition. Please fix it, first.\r\n",
			ch);
		return;
	}

	if (IS_ARTIFACT(item) && !IS_TRUSTED(ch))
	{
		send_to_char(
			"Enchanting this item is far beyond the abilities of any mere mortal!\r\n",
			ch);
		return;
	}

	if (skill < number(10, 140))
	{
		act("You failed to spellbind this item ...", FALSE, ch, 0, 0, TO_CHAR);
		if (!spellbind_failure_roll(live_rolls))
		{
			act("... and severely damage it.", FALSE, ch, 0, 0, TO_CHAR);
			SET_BIT(item->extra_flags, ITEM_NOREPAIR);
			set_obj_condition(item,
					  item->condition - spellbind_condition_loss(live_rolls));
		}
		return;
	}

	persistence_assign_item_uid(item, "spellbind pending continuation");
	if (!item->obj_uid)
	{
		send_to_char("The item has no persistent identity; spellbinding was cancelled.\n",
			     ch);
		return;
	}
	const spellbind_context context = { item->obj_uid, skill };
	if (!epic_transaction_submit(ch, -1, epic_reason_type::epic_skill_purchase,
				     static_cast<int64_t>(item->obj_uid),
				     EPIC_COMMAND_REQUIRE_FUNDS, critical_source_site::command,
				     critical_deadline_class::interactive, spellbind_committed,
				     &context, sizeof(context)))
		send_to_char("The epic transaction service is busy. Please try again.\n", ch);
}

static int encrust_lag()
{
	return PULSE_VIOLENCE;
}

// A roll of 0 casts the jewel's spell.
static int encrust_proc_roll(const Rolls &rolls)
{
	return rolls.number(0, 29);
}

std::string encrust_facts(P_char ch)
{
	const int skill = GET_CHAR_SKILL(ch, SKILL_ENCRUST);
	if (!skill)
		return "  You have not learned to encrust.\n";
	return fact("Chance", chance_under(skill + 1, 1, 110)) +
	       "  A failure destroys the item and the jewel.\n" +
	       fact("Your lag", seconds(encrust_lag())) +
	       fact("Chance the worn item casts the jewel's spell",
		    one_in(encrust_proc_roll) + " on each trigger") +
	       "    (at your level when you encrusted it; it can't then be repaired)\n"
	       "  Weapons, armor, shields, lights, instruments and worn gear, once each.\n";
}

void do_encrust(P_char ch, char *argument, int /*cmd*/)
{
	char arg[MAX_STRING_LENGTH];
	char arg2[MAX_STRING_LENGTH];
	char buf1[MAX_STRING_LENGTH];
	int skill = 0;
	int craftsmanship;

	P_obj item;
	P_obj jewel;
	bool virtual_jewel = false;

	if (!GET_CHAR_SKILL(ch, SKILL_ENCRUST))
	{
		act("Leave this to a real artisan.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	skill = GET_CHAR_SKILL(ch, SKILL_ENCRUST);

	argument = one_argument(argument, arg);
	if (!*arg)
	{
		act("What item do you wish to encrust?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	item = get_obj_in_list_vis(ch, arg, ch->carrying);

	if (!item)
	{
		act("What item do you wish to encrust?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (chaos_material_pouch_is(item))
	{
		send_to_char(
			"The Chaos craft pouch is a material source, not an encrust target.\r\n",
			ch);
		return;
	}

	if (IS_SET(item->extra_flags, ITEM_NOREPAIR))
	{
		send_to_char("You cannot encrust an item that cannot be repaired.", ch);
		return;
	}

	if (OBJ_VNUM(item) == 98)
	{
		send_to_char("The winds will not let you encrust their blade.\r\n", ch);
		return;
	}
	if (IS_ARTIFACT(item))
	{
		act("You are unable to encrust an artifact.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (kingdom_store_piece(item) && !kingdom_craft_binding_present(item->action_description))
	{
		send_to_char(
			"This guild-store item's buyer mark is missing; it cannot be encrusted.\r\n",
			ch);
		return;
	}

	if (IS_MONK_PROC_GLOVE(item))
	{
		send_to_char("A jewel would disrupt the magic bound into these gloves.\r\n", ch);
		return;
	}

	if (item->type != ITEM_WEAPON && item->type != ITEM_ARMOR && item->type != ITEM_SHIELD &&
	    item->type != ITEM_WORN && item->type != ITEM_LIGHT && item->type != ITEM_INSTRUMENT)
	{
		act("You can only encrust weapons, armor, shields, instruments, and worn equipment.",
		    FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	if (isname("encrust", item->name))
	{
		act("You may not further encrust this item.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	one_argument(argument, arg2);

	if (!*arg2)
	{
		act("With what jewel?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	jewel = get_obj_in_list_vis(ch, arg2, ch->carrying);
	if (!jewel && chaos_material_pouch_available(ch))
	{
		char *end = NULL;
		errno = 0;
		const long jewel_vnum = strtol(arg2, &end, 10);
		if (errno != ERANGE && end != arg2 && end && !*end &&
		    jewel_vnum >= ENCRUST_VNUM_BEGIN && jewel_vnum <= ENCRUST_VNUM_END)
		{
			jewel = read_object(static_cast<int>(jewel_vnum), VIRTUAL);
			virtual_jewel = jewel != NULL;
		}
	}

	// Add a check if this is a encrustable item...
	if (!jewel)
	{
		if (chaos_material_pouch_available(ch))
			act("Use an encrust jewel VNUM from 400291 through 400299 with the Chaos craft pouch.",
			    FALSE, ch, 0, 0, TO_CHAR);
		else
			act("What item do you wish to encrust?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (chaos_material_pouch_is(jewel))
	{
		act("Use an encrust jewel VNUM from 400291 through 400299 with the Chaos craft pouch.",
		    FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (!IS_ENCRUSTABLE(jewel))
	{
		if (virtual_jewel)
			extract_obj(jewel);
		act("Is THAT a jewel?!?!?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (jewel->value[6] == 0)
	{
		if (virtual_jewel)
			extract_obj(jewel);
		return send_to_char("This jewel no workie, go tell a god.\n", ch);
	}

	if (jewel == item)
	{
		if (virtual_jewel)
			extract_obj(jewel);
		act("Try finding a suitable item to encrust with, bub.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (virtual_jewel)
	{
		const chaos_material_pouch_usage generated = { OBJ_VNUM(jewel), 1 };
		if (!chaos_material_pouch_record_generated(ch, &generated, 1))
		{
			chaos_material_pouch_report_generated_failure(ch, "encrust");
			extract_obj(jewel);
			return;
		}
	}

	craftsmanship = item->craftsmanship;
	const bool succeeded = number(1, 110) <= skill;
	if (!succeeded)
	{
		extract_obj(item);
		extract_obj(jewel);
		act("You broke your item in the process.", FALSE, ch, 0, 0, TO_CHAR);
		act("...and breaks it in the process.", TRUE, ch, 0, 0, TO_ROOM);
		wizlog(56, "%s ruined an encrust attempt.", GET_NAME(ch));
		CharWait(ch, encrust_lag());
		return;
	}

	P_obj new_item = read_object(1251, VIRTUAL);

	if (!new_item)
	{
		if (virtual_jewel)
			extract_obj(jewel);
		return;
	}

	new_item->material = item->material;
	new_item->type = item->type;
	new_item->weight = item->weight + 1;
	for (int i = 0; i < MAX_OBJ_AFFECT; i++)
	{
		new_item->affected[i].location = item->affected[i].location;
		new_item->affected[i].modifier = item->affected[i].modifier;
	}

	SET_BIT(new_item->wear_flags, ITEM_TAKE);
	SET_BIT(new_item->wear_flags, item->wear_flags);

	SET_BIT(new_item->bitvector, item->bitvector | jewel->bitvector);
	SET_BIT(new_item->bitvector2, item->bitvector2 | jewel->bitvector2);
	SET_BIT(new_item->bitvector3, item->bitvector3 | jewel->bitvector3);
	SET_BIT(new_item->bitvector4, item->bitvector4 | jewel->bitvector4);
	SET_BIT(new_item->bitvector5, item->bitvector5 | jewel->bitvector5);
	new_item->anti_flags |= item->anti_flags;
	new_item->anti2_flags |= item->anti2_flags;
	SET_BIT(new_item->extra_flags, item->extra_flags | jewel->extra_flags);
	SET_BIT(new_item->extra2_flags, item->extra2_flags | item->extra2_flags);

	new_item->craftsmanship = MIN(craftsmanship + 1, OBJCRAFT_HIGHEST);

	int i = 0;
	for (i = 0; i < NUMB_OBJ_VALS; i++)
	{
		new_item->value[i] = item->value[i];
	}

	new_item->value[5] = jewel->value[6];
	new_item->value[6] = GET_LEVEL(ch);
	new_item->value[7] = 30;

	new_item->cost = item->cost;
	new_item->condition = item->condition;
	new_item->trap_eff = item->trap_eff;
	new_item->trap_dam = item->trap_dam;
	new_item->trap_charge = item->trap_charge;
	new_item->trap_level = item->trap_level;
	for (i = 0; i < 6; i++)
	{
		new_item->timer[i] = item->timer[i];
	}

	SET_BIT(new_item->extra_flags, ITEM_ENCRUSTED | ITEM_NOREPAIR);

	snprintf(buf1, MAX_STRING_LENGTH, "%s with %s", item->short_description,
		 jewel->short_description);
	set_short_description(new_item, buf1);
	snprintf(buf1, MAX_STRING_LENGTH, "%s", item->description);
	set_long_description(new_item, buf1);
	snprintf(buf1, MAX_STRING_LENGTH, "%s %s", item->name, "encrust");
	set_keywords(new_item, buf1);
	/* Guild-store gear stays wearable only by its buyer (#677). The binding is
	 * the token in its action description, so the replacement carries it on. */
	if (kingdom_craft_binding_present(item->action_description))
	{
		new_item->action_description = str_dup(item->action_description);
		SET_BIT(new_item->str_mask, STRUNG_DESC3);
	}

	if (OBJ_VNUM(jewel) == RANDOM_OBJ_VNUM) // old encrustables
		set_encrust_affect(new_item, jewel->value[6]);
	if (IS_SET(new_item->extra2_flags, ITEM2_ENHANCED))
		describe_encrusted_enhanced(new_item);
	extract_obj(item);
	extract_obj(jewel);
	obj_to_char(new_item, ch);
	act("...creating a real masterpiece!", TRUE, ch, 0, 0, TO_ROOM);
	act("Hurrah! Hurrah!", FALSE, ch, 0, 0, TO_CHAR);
	wizlog(56, "Encrust committed for %s.", GET_NAME(ch));
	CharWait(ch, encrust_lag());
	return;
}

int encrusted_eq_proc(P_obj obj, P_char ch, int cmd, char *arg)
{
	P_char kala;
	int j, dam;

	if (cmd == CMD_SET_PERIODIC)
	{
		return FALSE;
	}

	if (cmd != CMD_MELEE_HIT)
	{
		return FALSE;
	}

	if (!IS_ALIVE(ch) || IS_IMMOBILE(ch) || !OBJ_WORN_BY(obj, ch))
	{
		return FALSE;
	}

	kala = legacy_proc_arg<P_char>(arg);
	if (!IS_ALIVE(kala))
	{
		return FALSE;
	}

	j = obj->value[5];

	// 1/30 chance.
	if (!encrust_proc_roll(live_rolls))
	{
		if (j != SPELL_ENERGY_DRAIN && j != 0)
		{
			// validation
			if (j < 0 || j >= MAX_AFFECT_TYPES || *skills[j].spell_pointer == 0)
			{
				return FALSE;
			}

			act("$n's&N $q &n&+Lmurmurs some strange incantations...&N", TRUE, ch, obj,
			    kala, TO_NOTVICT);
			act("Your&N $q &n&+Lmurmurs some strange incantations...&N", TRUE, ch, obj,
			    kala, TO_CHAR);
			act("$n's&N $q &n&+Lmurmurs some strange incantations...&N", TRUE, ch, obj,
			    kala, TO_VICT);
			((*skills[j].spell_pointer)((int)obj->value[6], ch, 0, SPELL_TYPE_SPELL,
						    kala, obj));
		}
		else if (j == SPELL_ENERGY_DRAIN && GET_HIT(ch) < GET_MAX_HIT(ch) &&
			 !IS_UNDEADRACE(kala) && !IS_AFFECTED4(kala, AFF4_NEG_SHIELD) &&
			 !resists_spell(ch, kala))
		{
			act("&+LYour encrusted &+rbloodstone &+Rglows brightly&+L, and your vision is &+rbathed in &+Rred&+L.&n",
			    FALSE, ch, 0, 0, TO_CHAR);
			act("$n&+L's encrusted &+rbloodstone &+Rglows&+L, and $s &+reyes &+Lare &+rbathed in &+Rred&+L.&n",
			    FALSE, ch, 0, 0, TO_ROOM);
			dam = number(10, 30);
			vamp(ch, dam, GET_MAX_HIT(ch));
			melee_damage(ch, kala, dam, 0, 0);
		}
	}
	return TRUE;
}

static int fix_repaired_condition(const Rolls &rolls)
{
	return 100 - rolls.number(0, 10);
}

static int fix_failed_damage(const Rolls &rolls)
{
	return rolls.number(2, 30);
}

std::string fix_facts(P_char ch)
{
	const int skill = GET_CHAR_SKILL(ch, SKILL_FIX);
	if (!skill)
		return "  You have not learned to fix things.\n";
	return fact("Chance", chance_under(skill, 0, 105)) +
	       fact("Condition afterward", show({ fix_repaired_condition(highest_rolls),
						  fix_repaired_condition(lowest_rolls) })) +
	       fact("Condition lost if you fail",
		    show({ fix_failed_damage(lowest_rolls), fix_failed_damage(highest_rolls) })) +
	       "  An item at 0 condition is destroyed.\n"
	       "  Only at condition 20-90, and it uses up a piece of the item's material.\n";
}

void do_fix(P_char ch, char *argument, int /*cmd*/)
{
	char arg[MAX_STRING_LENGTH];
	int skill = 0;

	P_obj item;

	if (!GET_CHAR_SKILL(ch, SKILL_FIX))
	{
		act("Leave this to a real artisan.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	skill = GET_CHAR_SKILL(ch, SKILL_FIX);

	argument = one_argument(argument, arg);
	if (!*arg)
	{
		act("What item do you wish to fix?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	item = get_obj_in_list_vis(ch, arg, ch->carrying);

	if (!item)
	{
		act("What item do you wish to fix?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (IS_SET(item->extra_flags, ITEM_NOREPAIR))
	{
		act("The power within this item is far beyond your ability", FALSE, ch, 0, 0,
		    TO_CHAR);
		return;
	}

	if (item->condition > 90)
	{
		act("That item seems good enough already!", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (item->condition < 20)
	{
		act("That item seems to be destroyed, not even you can fix that!", FALSE, ch, 0, 0,
		    TO_CHAR);
		return;
	}

	// fix now requires a salvaged material piece from same material to fix
	P_obj t_obj, nextobj;
	char gbuf1[MAX_STRING_LENGTH];
	int i = 0;
	int imat = get_matstart(item);
	for (t_obj = ch->carrying; t_obj; t_obj = nextobj)
	{
		nextobj = t_obj->next_content;

		if (OBJ_VNUM(t_obj) == imat)
		{
			i++;
		}
	}
	P_obj needed = read_object(imat, VIRTUAL);
	if (i < 1)
	{
		snprintf(gbuf1, MAX_STRING_LENGTH,
			 "You must have %s in your inventory to repair that item.\r\n",
			 needed->short_description);
		send_to_char(gbuf1, ch);
		extract_obj(needed);
		return;
	}
	extract_obj(needed);
	// endmaterial check

	if (skill > number(0, 105))
	{
		act("$N fiddles with $p, fixing it quickly!", TRUE, ch, item, ch, TO_ROOM);
		act("You fiddle with $p, fixing it quickly!", TRUE, ch, item, 0, TO_CHAR);
		set_obj_condition(item, fix_repaired_condition(live_rolls));
	}
	else
	{
		set_obj_condition(item, item->condition - fix_failed_damage(live_rolls));
		if (item->condition < 1)
		{
			act("$N fiddles with $p, but fails, destroying it!", TRUE, ch, item, ch,
			    TO_ROOM);
			act("You fiddle with $p, but you fail, destroying it!", TRUE, ch, item, 0,
			    TO_CHAR);
			item = NULL;
		}
		else
		{
			act("$N fiddles with $p, but fails, breaking it even more!", TRUE, ch, item,
			    ch, TO_ROOM);
			act("You fiddle with $p, but you fail, breaking it even more!", TRUE, ch,
			    item, 0, TO_CHAR);
		}
	}
	int done = 0;
	while (done < 1)
	{
		for (t_obj = ch->carrying; t_obj; t_obj = nextobj)
		{
			nextobj = t_obj->next_content;
			if (OBJ_VNUM(t_obj) == imat)
			{
				obj_from_char(t_obj);
				extract_obj(t_obj);
				done++;
			}
		}
	}
}

P_obj check_furnace(P_char ch)
{
	P_obj t_obj;

	for (t_obj = world[ch->in_room].contents; t_obj; t_obj = t_obj->next_content)
	{
		if (obj_index[t_obj->R_num].virtual_number == 361)
		{
			return t_obj;
		}
	}

	return NULL;
}

// Smelting two things risks a mishap when this comes out zero.
static int smelt_risk_roll(const Rolls &rolls)
{
	return rolls.number(0, 2);
}

std::string smelt_facts(P_char ch)
{
	const int rating = GET_CHAR_SKILL(ch, SKILL_SMELT);
	if (!rating)
		return "  You have not learned to smelt.\n";
	return fact("Chance a smelt risks a mishap", one_in(smelt_risk_roll)) +
	       fact("Chance you then avoid it", chance_under(rating + 1, 0, 99)) +
	       "    (a mishap leaves alloy)\n"
	       "  It takes a furnace in the room, holding one or two things. One is destroyed.\n";
}

void do_smelt(P_char ch, char * /*arg*/, int /*cmd*/)
{
	P_obj furnace, first_obj, second_obj, ash, new_obj;

	if (!GET_CHAR_SKILL(ch, SKILL_SMELT))
	{
		act("&+LWell trying might not hurt, but dont.&n", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	furnace = check_furnace(ch);

	if (!furnace)
	{ // No furnace in room
		act("&+LYou seem to be missing a vital part, wonder what it can be...&n", FALSE, ch,
		    0, 0, TO_CHAR);
		return;
	}

	first_obj = furnace->contains;

	// Nothing inside!
	if (!first_obj || IS_ARTIFACT(first_obj))
	{
		act("&+LNothing seems to happen!&n", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	second_obj = first_obj->next_content;

	// There is only 1 items inside, destroy it!
	if (!second_obj)
	{
		extract_obj(first_obj);
		act("&+LThe furnace roars with activity!&n", FALSE, ch, 0, 0, TO_CHAR);
		act("&+LYou destroy everything in the furnace!&n", FALSE, ch, 0, 0, TO_CHAR);
		act("&+L$p &+Lmakes a roaring sound!&n", FALSE, 0, furnace, 0, TO_ROOM);
		ash = read_object(2670, VIRTUAL);
		obj_to_obj(ash, furnace);
		return;
	}
	// There is more than 2 items inside
	else if (second_obj->next_content)
	{
		act("&+LThe furnace is too full to operate.&n", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	else if (IS_ARTIFACT(second_obj))
	{
		act("&+LNothing seems to happen!&n", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	// 2 items inside
	else
	{
		new_obj = NULL;

		if (first_obj->R_num == second_obj->R_num)
		{ // 2 identical items
			switch (obj_index[first_obj->R_num].virtual_number)
			{
			case 400260: // small iron
				new_obj = read_object(400261, VIRTUAL); // medium iron
				break;
			case 400261: // medium iron
				new_obj = read_object(400262, VIRTUAL); // large iron
				break;
			case 400263: // small TIN
				new_obj = read_object(400264, VIRTUAL); // medium steel
				break;
			case 400264: // medium TIN
				new_obj = read_object(400265, VIRTUAL); // large steel
				break;
			case 400266: // small copper
				new_obj = read_object(400267, VIRTUAL); // medium copper
				break;
			case 400267: // medium copper
				new_obj = read_object(400268, VIRTUAL); // large copper
				break;
			case 400269: // small silver
				new_obj = read_object(400270, VIRTUAL); // medium silver
				break;
			case 400270: // medium silver
				new_obj = read_object(400271, VIRTUAL); // large silver
				break;
			case 400272: // small gold
				new_obj = read_object(400273, VIRTUAL); // medium gold
				break;
			case 400273: // medium gold
				new_obj = read_object(400274, VIRTUAL); // large gold
				break;
			case 400275: // small platinum
				new_obj = read_object(400276, VIRTUAL); // medium platinum
				break;
			case 400276: // medium platinum
				new_obj = read_object(400277, VIRTUAL); // large platinum
				break;
			case 400278: // small mithril
				new_obj = read_object(400279, VIRTUAL); // medium mithril
				break;
			case 400279: // medium mithril
				new_obj = read_object(400280, VIRTUAL); // large mithril
				break;
			case 400281: // small adamantium
				new_obj = read_object(400282, VIRTUAL); // medium adamantium
				break;
			case 400282: // medium adamantium
				new_obj = read_object(400283, VIRTUAL); // large adamantium
				break;
			}
		}

		if (!new_obj)
		{
			if (strstr(first_obj->name, "_ore_") || strstr(second_obj->name, "_ore_"))
			{ // at least one item is ore
				new_obj = read_object(362, VIRTUAL); // Alloy
			}
			else
			{
				new_obj = read_object(2670, VIRTUAL); // Ash
			}
		}

		if (!smelt_risk_roll(live_rolls))
		{
			if (GET_CHAR_SKILL(ch, SKILL_SMELT) < number(0, 99))
			{
				send_to_char(
					"&+LYou decide you shoulda been a carpenter, because you mess up while smelting!&n",
					ch);
				new_obj = read_object(362, VIRTUAL); // Alloy
			}
		}

		extract_obj(first_obj);
		extract_obj(second_obj);
		obj_to_obj(new_obj, furnace);

		act("&+LThe furnace hums with activity!&n", FALSE, ch, 0, 0, TO_CHAR);
		act("&+LYou have created $p!", FALSE, ch, new_obj, 0, TO_CHAR);
		act("&+L$p &+Lmakes a roaring sound!&n", FALSE, 0, furnace, 0, TO_ROOM);
		// notch_skill(ch, SKILL_SMELT, 50);
	}
}

bool MobAlchemistGetPotions(P_char ch, int type, int number)
{
	P_obj bottle;
	int i = 0;

	while (i++ < number)
	{
		bottle = read_object(potion_data[type].vnum, VIRTUAL);
		bottle->value[0] = MIN(50, GET_LEVEL(ch));
		obj_to_char(bottle, ch);
	}
	CharWait(ch, PULSE_VIOLENCE);

	return TRUE;
}

int spl2potion(int spl)
{
	int i;

	for (i = 0; potion_data[i].spell_type; i++)
		if (potion_data[i].spell_type == spl)
			return i;

	return 0;
}

int count_potions(P_char ch)
{
	P_obj t_obj;
	int level;
	int potions = 0;

	level = GET_LEVEL(ch);
	for (t_obj = ch->carrying; t_obj; t_obj = t_obj->next_content)
	{
		if (obj_index[t_obj->R_num].virtual_number >= FIRST_POTION_VIRTUAL &&
		    obj_index[t_obj->R_num].virtual_number <= FIRST_POTION_VIRTUAL + 21 &&
		    t_obj->value[0] <= level)
			potions++;
	}

	return potions;
}

P_obj get_potion(P_char ch)
{
	P_obj t_obj, next_obj;
	int count = count_potions(ch);
	int pick = number(0, count - 1);

	for (t_obj = ch->carrying; t_obj; t_obj = next_obj)
	{
		next_obj = t_obj->next_content;
		if (obj_index[t_obj->R_num].virtual_number >= FIRST_POTION_VIRTUAL &&
		    obj_index[t_obj->R_num].virtual_number <= FIRST_POTION_VIRTUAL + 21 &&
		    t_obj->value[0] <= GET_LEVEL(ch) && pick-- == 0)
		{
			return t_obj;
		}
	}

	return NULL;
}

#define LAST_HARMFUL_SPELL_TO_ADD 11

bool randomize_potion_non_damage(P_obj potion, int slot)
{
	int random_spell_for_potion[LAST_HARMFUL_SPELL_TO_ADD + 1] = { SPELL_CURSE,
								       SPELL_BLINDNESS,
								       SPELL_WITHER,
								       SPELL_STORNOGS_LOWERED_RES,
								       SPELL_RAY_OF_ENFEEBLEMENT,
								       SPELL_FEEBLEMIND,
								       SPELL_DISPEL_LIFEFORCE,
								       SPELL_DISEASE,
								       SPELL_POISON,
								       SPELL_MALISON,
								       SPELL_MOUSESTRENGTH,
								       SPELL_DISPEL_MAGIC };

	int i;

	if (potion && (slot > 0) && (slot < 4))
	{
		i = number(0, LAST_HARMFUL_SPELL_TO_ADD);
		potion->value[slot] = random_spell_for_potion[i];
		return TRUE;
	}

	return FALSE;
}

// Random eq enchant proc (cure crit).
int thrusted_eq_proc(P_obj obj, P_char /*ch*/, int cmd, char * /*arg*/)
{
	P_char i;
	bool found;

	if (cmd == CMD_SET_PERIODIC)
	{
		return TRUE;
	}

	if (cmd != CMD_PERIODIC)
	{
		return FALSE;
	}

	if (OBJ_ROOM(obj))
	{
		found = FALSE;
		for (i = world[obj->loc.room].people; i; i = i->next_in_room)
		{
			if (IS_PC(i) && GET_PID(i) == obj->value[5])
			{
				found = TRUE;
				break;
			}
		}

		if (!found)
		{
			act("$p's &+Gmagical &+Yaura&+G slowly dissipates away", FALSE, 0, obj, 0,
			    TO_ROOM);
			extract_obj(obj, TRUE); // A random eq arti?
			return FALSE;
		}
		act("$p &+Wwhispers softly...", FALSE, i, obj, 0, TO_CHAR);

		for (i = world[obj->loc.room].people; i; i = i->next_in_room)
		{
			switch (obj->value[6])
			{
			case 0:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 1:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 2:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 3:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 4:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 5:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 6:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 7:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			case 8:
				act("$p's &+Wsoft &+Gmagical &+Yaura&+G surrounds you!", FALSE, i,
				    obj, 0, TO_CHAR);
				GET_HIT(i) =
					BOUNDED(0, (GET_HIT(i) + number(20, 35)), GET_MAX_HIT(i));
				break;
			default:
				break;
			}
		}
	}
	return FALSE;
}

struct spell_target_data common_target_data;

#define spl common_target_data.ttype
#define tar_obj common_target_data.t_obj
#define tar_char common_target_data.t_char
#define tar_arg common_target_data.arg
extern const struct class_names class_names_table[];
extern const char *class_names[];

static int enchant_circle_limit(int skill)
{
	return (skill / 10);
}

static int enchant_platinum(int circle)
{
	return (circle * 10);
}

static int enchant_min_condition()
{
	return get_property("skill.enchant.minItemCondition", 30);
}

static int enchant_lag()
{
	return PULSE_VIOLENCE * 1;
}

// Zero spoils the enchantment.
static int enchant_fumble_roll(const Rolls &rolls, int skill)
{
	return rolls.number(0, skill - 10);
}

static int enchant_fumble_damage(const Rolls &rolls)
{
	return rolls.number(5, 10);
}

// A roll of 0 stops an enchanted item being repaired.
static int enchant_norepair_roll(const Rolls &rolls)
{
	return rolls.number(0, 5);
}

static int enchant_duration(int skill)
{
	return (skill / 2) * WAIT_MIN;
}

std::string enchant_facts(P_char ch)
{
	const int skill = GET_CHAR_SKILL(ch, SKILL_ENCHANT);
	if (!skill)
		return "  You have not learned to enchant.\n";
	if (!enchant_circle_limit(skill))
		return "  Your rating is too low to enchant with any spell.\n";
	return fact("Highest spell circle you can bind",
		    std::to_string(enchant_circle_limit(skill))) +
	       fact("Platinum it costs per circle", std::to_string(enchant_platinum(1))) +
	       fact("Lowest item condition", std::to_string(enchant_min_condition())) +
	       fact("Duration", real_time(enchant_duration(skill))) +
	       fact("Chance it spoils",
		    "1 in " + std::to_string(enchant_fumble_roll(highest_rolls, skill) -
					     enchant_fumble_roll(lowest_rolls, skill) + 1)) +
	       fact("Condition that costs", show({ enchant_fumble_damage(lowest_rolls),
						   enchant_fumble_damage(highest_rolls) })) +
	       "    (and " + one_in(enchant_norepair_roll) + " stops repairs)\n" +
	       fact("Your lag, and the wait for it to take", seconds(enchant_lag())) +
	       "  The spell must be on you, harmless, and castable on others, and\n"
	       "  wearing the item casts it at your level. No artifacts.\n";
}

void do_enchant(P_char ch, char *argument, int /*cmd*/)
{
	char arg[MAX_STRING_LENGTH];
	int skill = 0, qend, circle = 0, t_circle = 0, i = 0;
	P_obj item;

	common_target_data.ttype = 0;
	common_target_data.t_obj = 0;
	common_target_data.t_char = 0;

	if (!IS_ALIVE(ch))
	{
		if (ch)
			act("The dead do not enchant things!", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (!GET_CHAR_SKILL(ch, SKILL_ENCHANT))
	{
		act("Leave this to a real artisan.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	skill = GET_CHAR_SKILL(ch, SKILL_ENCHANT);
	argument = one_argument(argument, arg);

	if (!*arg)
	{
		act("Which item do you want to enchant?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	item = get_obj_in_list_vis(ch, arg, ch->carrying);
	// Add a check if this is a encrustable item...
	if (!item)
	{
		act("Which item do you want to enchant?", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	if (IS_ARTIFACT(item))
	{
		act("You are unable to enchant an artifact.", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	if (!*argument)
	{
		act("Syntax is 'enchant sword 'bless'", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}

	argument = skip_spaces(argument);

	if (*argument != '\'')
	{
		send_to_char("Don't forget 'apostrophes'.\r\n", ch);
		return;
	}

	// Locate the last quote && lowercase the magic words (if any)
	for (qend = 1; *(argument + qend) && (*(argument + qend) != '\''); qend++)
		*(argument + qend) = LOWER(*(argument + qend));

	if (*(argument + qend) != '\'')
	{
		send_to_char("Don't forget 'apostrophes'.\r\n", ch);
		return;
	}
	spl = old_search_block(argument, 1, (uint)(MAX(0, (qend - 1))), (const char **)spells, 0);

	if (spl != -1)
	{
		spl--;
	}
	if (spl == -1 || skills[spl].spell_pointer == 0)
	{
		send_to_char("Sorry, this magic has not yet been implemented.\r\n", ch);
		return;
	}
	if (IS_AGG_SPELL(spl))
	{
		send_to_char("A harmful spell is not a good idea.\r\n", ch);
		return;
	}
	if (!affected_by_spell(ch, spl))
	{
		send_to_char("You are not affected by that spell are you? \r\n", ch);
		return;
	}

	if (!IS_SET(skills[spl].targets, TAR_CHAR_ROOM) ||
	    IS_SET(skills[spl].targets, TAR_SELF_ONLY))
	{
		send_to_char("Sorry, this item cannot be enchanted with a spell such as this. \r\n",
			     ch);
		return;
	}

	while (i < CLASS_COUNT)
	{
		t_circle = skills[(spl)].m_class[i].rlevel[0];
		if (t_circle > circle)
		{
			circle = t_circle;
		}
		i++;
	}
	if (circle > enchant_circle_limit(skill) || circle == 0)
	{
		send_to_char("That spell is too complicated for you! \r\n", ch);
		return;
	}
	if (GET_PLATINUM(ch) < enchant_platinum(circle))
	{
		send_to_char("You do not have enough platinum on you.! \r\n", ch);
		return;
	}
	if (item->condition < enchant_min_condition())
	{
		send_to_char(
			"No true alchemist would do something with a weapon in that condition. Repair it!! \r\n",
			ch);
		return;
	}

	if (SUB_MONEY(ch, circle * 10000, 0) != 0)
	{
		send_to_char("Your payment could not be completed.\r\n", ch);
		return;
	}
	// notch_skill(ch, SKILL_ENCHANT, 7.7);

	act("&+L$n melts some &+Wplatinum &+Lcoins in a vial of &+gacid &+Land then&n\n"
	    "&+Lproceeds to carefully pour it over $s $q.&n",
	    TRUE, ch, item, 0, TO_ROOM);
	act("&+LYou melt some &+Wplatinum &+Lcoins in a vial of &+gacid &+Land then&n\n"
	    "&+Lproceed to carefully pour it over your $q.&n",
	    TRUE, ch, item, 0, TO_CHAR);

	// cant add_event with both ch and item so item/spell has to be passed in data
	// add_event(event_enchant, 1 * PULSE_VIOLENCE, ch, 0, item, 0, &spl, sizeof(spl));

	common_target_data.ttype = spl;
	common_target_data.t_obj = item;
	add_event(event_enchant, enchant_lag(), ch, 0, 0, 0, &common_target_data,
		  sizeof(common_target_data));
	CharWait(ch, enchant_lag());
}

void event_enchant(P_char ch, P_char /*victim*/, P_obj item, void *data)
{
	int spll = 0;
	;
	int skill = 0;
	struct spell_target_data tmp;

	tmp = *((spell_target_data *)data);
	spll = tmp.ttype;
	item = tmp.t_obj;

	if (!IS_ALIVE(ch))
	{
		if (ch)
			act("The dead do not enchant things!", FALSE, ch, 0, 0, TO_CHAR);
		return;
	}
	if (!item || ch != item->loc.carrying)
	{
		act("You lost the item! Where is it?", FALSE, ch, 0, 0, TO_CHAR);
		act("$n suddenly stops abruptly, looking around in anger.", TRUE, ch, 0, 0,
		    TO_ROOM);
		CharWait(ch, PULSE_VIOLENCE * 1);
		return;
	}
	if (IS_ARTIFACT(item))
	{
		act("Your attempt to enchant an artifact fails!!!", FALSE, ch, 0, 0, TO_CHAR);
		act("$n sighs and mutters about something under $s breathe.", TRUE, ch, 0, 0,
		    TO_ROOM);
		CharWait(ch, PULSE_VIOLENCE * 1);
		return;
	}
	skill = GET_CHAR_SKILL(ch, SKILL_ENCHANT);
	if (!enchant_fumble_roll(live_rolls, skill))
	{
		act("$n utters a foul curse as $e pours too much acid on $q.\n"
		    "$n's $q was damaged as the acid eats into it!",
		    FALSE, ch, item, 0, TO_ROOM);
		act("You utter a foul curse as you pour too much acid on the $q.\n"
		    "Your $q was damaged as the acid eats into it!",
		    FALSE, ch, item, 0, TO_CHAR);
		set_obj_condition(item, item->condition - enchant_fumble_damage(live_rolls));

		if (item->condition < 1)
		{
			act("$n has destroyed $p!", TRUE, ch, item, 0, TO_ROOM);
			act("You have destroyed $p!", TRUE, ch, item, 0, TO_CHAR);
			extract_obj(item, TRUE); // Not an arti, but ok.
			item = NULL;
			return;
		}

		if (!enchant_norepair_roll(live_rolls))
		{
			act("$q &+yglows bright and eerie!&n", FALSE, ch, item, 0, TO_ROOM);
			act("$q &+yglows bright and eerie!&n", FALSE, ch, item, 0, TO_CHAR);
			SET_BIT(item->extra_flags, ITEM_NOREPAIR);
		}
		return;
	}
	act("$n's $q starts to heat up and then turns &+Wwhite hot before&n\n"
	    "slowly &+bcooling down&n and turning back to normal.&n",
	    FALSE, ch, item, 0, TO_ROOM);
	act("Your $q starts to heat up and then turns &+Wwhite hot&n before&n\n"
	    "slowly &+bcooling down&n and turning back to normal.",
	    TRUE, ch, item, 0, TO_CHAR);

	logit(LOG_DEBUG, "%s enchanted %s with %s.", GET_NAME(ch), item->short_description,
	      skills[spll].name);

	if (get_obj_affect(item, SKILL_ENCHANT))
	{
		affect_from_obj(item, SKILL_ENCHANT);
	}

	if (CAN_WEAR(item, ITEM_ATTACH_BELT))
	{
		REMOVE_BIT(item->wear_flags, ITEM_ATTACH_BELT);
	}

	if (CAN_WEAR(item, ITEM_WEAR_BACK))
	{
		REMOVE_BIT(item->wear_flags, ITEM_WEAR_BACK);
	}

	if (ch && item)
	{
		set_obj_affected(item, enchant_duration(skill), SKILL_ENCHANT, spll);
	}
}

// Thrown flasks work at the level they were mixed at, so a page shows the viewer's own.
static int napalm_damage(const Rolls &rolls, int level)
{
	return MIN(40, level) * 4 + rolls.number(0, level);
}

std::string napalm_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	return fact("Fire damage", show({ napalm_damage(lowest_rolls, level),
					  napalm_damage(highest_rolls, level) }) +
					   " from a flask mixed at your level, " +
					   std::to_string(level)) +
	       "  Globes and spirit wards do not stop it.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void spell_napalm(int level, P_char ch, char * /*arg*/, int /*type*/, P_char victim, P_obj /*obj*/)
{
	int dam;
	struct damage_messages messages = {
		"&+RYou smirk as the sticky substance coating $N &+Rerupts in flames.&n",
		"&+WPain is all you know as the world around you turns into an inferno.&n",
		"&+RThe sticky substance coating $N &+Rerupts in flames as it comes into contact with air.&n",
		"&+L$N &+Lthrashes wildly as $E erupts in &+rflames &+Land soon all that remains is a pile of ash.&n",
		"&+LThe world becomes &+rfire &+Land &+ragony&+L, both following you into oblivion.&n",
		"&+L$N &+Lthrashes wildly as $E erupts in &+rflames &+Land soon all that remains is a pile of ash.&n",
		0
	};

	dam = napalm_damage(live_rolls, level);

	spell_damage(ch, victim, dam, SPLDAM_FIRE, SPLDAM_NODEFLECT, &messages);
}

static int strong_acid_damage(const Rolls &rolls, int level)
{
	return (int)(10.5 * MIN(level, 50)) + rolls.number(1, 25);
}

std::string strong_acid_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	return fact("Acid damage", show({ strong_acid_damage(lowest_rolls, level),
					  strong_acid_damage(highest_rolls, level) }) +
					   " from a flask mixed at your level, " +
					   std::to_string(level)) +
	       "  Globes and spirit wards do not stop it.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void spell_strong_acid(int level, P_char ch, char * /*arg*/, int /*type*/, P_char victim,
		       P_obj /*obj*/)
{
	int dam;
	struct damage_messages messages = {
		"$N screams in pain as the &+Gacid&n trickles down $S body.",
		"You scream in agony as the &+Gacid&n eats into your flesh.",
		"$N screams in pain as the &+Gacid&n trickles down $S body.",
		"You watch with disgust as $N is dissolved into a pile of smoking flesh.",
		"The sight of &+Gmelting flesh&n is the last you will ever see...",
		"The &+Gacid&n quickly dissolves $N into a pool of smoking flesh.",
		0
	};

	dam = strong_acid_damage(live_rolls, level);

	spell_damage(ch, victim, dam, SPLDAM_ACID, SPLDAM_NODEFLECT, &messages);
}

static int glass_bomb_damage(const Rolls &rolls, int level)
{
	return 6 * MIN(level, 45) + rolls.number(1, 25);
}

std::string glass_bomb_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	return fact("Damage", show({ glass_bomb_damage(lowest_rolls, level),
				     glass_bomb_damage(highest_rolls, level) }) +
				      " from a flask mixed at your level, " +
				      std::to_string(level)) +
	       "  It cannot be shrugged, and globes and spirit wards do not stop it.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void spell_glass_bomb(int level, P_char ch, char * /*arg*/, int /*type*/, P_char victim,
		      P_obj /*obj*/)
{
	int dam;
	struct damage_messages messages = {
		"The flask &+Yexplodes&n showering $N with sharp pieces of glass.",
		"The flask &+Yexplodes&n showering you with sharp pieces of glass.",
		"The flask &+Yexplodes&n showering $N with sharp pieces of glass.",
		"The fury of the exploding glass reduces $N to a pile of &+rbleeding flesh&n.",
		"The fury of the exploding glass reduces you to a pile of &+rbleeding flesh&n.",
		"The fury of the exploding glass reduces $N to a pile of &+rbleeding flesh&n.",
		0
	};

	dam = glass_bomb_damage(live_rolls, level);

	spell_damage(ch, victim, dam, SPLDAM_GENERIC, SPLDAM_NODEFLECT | SPLDAM_NOSHRUG, &messages);
}

static int nitrogen_damage(const Rolls &rolls, int level)
{
	return 4 * MIN(26, level) + rolls.number(0, 9);
}

std::string nitrogen_facts(P_char ch)
{
	const int level = GET_LEVEL(ch);
	return fact("Cold damage", show({ nitrogen_damage(lowest_rolls, level),
					  nitrogen_damage(highest_rolls, level) }) +
					   " from a flask mixed at your level, " +
					   std::to_string(level)) +
	       "  It cannot be shrugged, and globes and spirit wards do not stop it.\n"
	       "  Spell damage modifiers and the target's defenses apply after.\n";
}

void spell_nitrogen(int level, P_char ch, char * /*arg*/, int /*type*/, P_char victim,
		    P_obj /*obj*/)
{
	int dam;
	struct damage_messages messages = {
		"The &+Cnitrogen&n splashes $N freezing everything it touches.",
		"The &+Cintense cold&n of the liquid burns your body.",
		"The &+Cnitrogen&n splashes $N freezing everything it touches.",
		"$N &+Cis turned into a &+Wfrost-rimmed statue &+Cas $E is frozen solid by the liquid nitrogen.&n",
		"&+CFrost instantly covers you as the searing cold turns you into a &+Wfrozen statue.&n",
		"$N &+Cis turned into a &+Wfrost-rimmed statue &+Cas $E is frozen solid by the liquid nitrogen.&n",
		0
	};

	dam = nitrogen_damage(live_rolls, level);

	spell_damage(ch, victim, dam, SPLDAM_COLD, SPLDAM_NODEFLECT | SPLDAM_NOSHRUG, &messages);
}

static int grease_duration()
{
	return 1;
}

// Slips left after the next; the grease comes off on the slip that finds none.
static int grease_slips(const Rolls &rolls)
{
	return rolls.number(1, 4);
}

// A move can slip when the first roll is 0 and agility is below the second.
static int grease_slip_roll(const Rolls &rolls)
{
	return rolls.number(0, 2);
}

static int grease_agility_roll(const Rolls &rolls)
{
	return rolls.number(0, 115);
}

std::string grease_facts(P_char /*ch*/)
{
	const int outcomes = grease_slip_roll(highest_rolls) - grease_slip_roll(lowest_rolls) + 1;
	return fact("Duration", game_hours(grease_duration())) +
	       fact("Slips before it comes off",
		    show({ grease_slips(lowest_rolls) + 1, grease_slips(highest_rolls) + 1 })) +
	       fact("Chance each move slips",
		    "1 in " + std::to_string(outcomes) + ", if the target's agility is below") +
	       fact("Agility check", "a roll of " + show({ grease_agility_roll(lowest_rolls),
							   grease_agility_roll(highest_rolls) })) +
	       "  A slip stops the move and sits the target down.\n"
	       "  Recasting restarts the duration and rerolls the slips.\n";
}

bool grease_check(P_char ch)
{
	struct affected_type *af;

	if ((af = get_spell_from_char(ch, SPELL_GREASE)) && !grease_slip_roll(live_rolls) &&
	    GET_C_AGI(ch) < grease_agility_roll(live_rolls))
	{
		act("$n tries to run but slips on a greasy substance dripping off $s cloths!",
		    FALSE, ch, 0, 0, TO_ROOM);
		send_to_char(
			"You try to run but alas! You slip on the damned grease covering your feet!\n",
			ch);
		if (af->modifier-- == 0)
		{
			send_to_char("Fortunately you got rid of this thing this time!\n", ch);
			affect_from_char(ch, SPELL_GREASE);
		}
		SET_POS(ch, POS_SITTING + GET_STAT(ch));
		return TRUE;
	}

	return FALSE;
}

void spell_grease(int /*level*/, P_char ch, char * /*arg*/, [[maybe_unused]] int type,
		  P_char victim, P_obj /*obj*/)
{
	struct affected_type af, *afp;

	act("&+LA black oily substance&n spreads all over $N's clothes, yuck!", FALSE, victim, 0,
	    ch, TO_ROOM);
	act("&+LA black oily substance&n spreads all over your clothes, yuck!", FALSE, victim, 0, 0,
	    TO_CHAR);

	if ((afp = get_spell_from_char(victim, SPELL_GREASE)))
	{
		afp->duration = grease_duration();
		afp->modifier = grease_slips(live_rolls);
	}
	else
	{
		memset(&af, 0, sizeof(af));
		af.type = SPELL_GREASE;
		af.duration = grease_duration();
		af.modifier = grease_slips(live_rolls);

		affect_to_char(victim, &af);
	}
}
