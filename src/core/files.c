/*
 * ***************************************************************************
 * *  File: files.c                                            Part of Duris *
 * *  Usage: save/restore player and ecorpse information to/from disk
 * * *  Written by: Andrew Choi,  Modified by: John Bashaw
 *  * *  Copyright 1994 - 2008 - Duris Systems Ltd.
 * *
 * ***************************************************************************
 */

#include "combat/trap_legacy.h"
#include "account/kept_character_recovery.h"
#include <optional>
#include "core/prototypes.h"
#include "world/difficulty.h"
#include "core/structs.h"
#include "core/utils.h"
#include "core/files.h"
#include <algorithm>
#include <dirent.h>
#include <iostream>
#include <netinet/in.h>
#include <sys/types.h>
#include <unistd.h>
#include "guild/assocs.h"
#include "core/config.h"
#include "persistence/deferred_save_policy.h"
#include "item/item_ownership_runtime.h"
#include "item/encumbrance_policy.h"
#include "combat/justice.h"
#include "core/mm.h"
#include "classes/necromancy.h"
#include "economy/collector_death_enrollment.h"
#include "economy/collector_service.h"
#include "economy/shopkeeper_boot.h"
#include "player/player_save_pipeline.h"
#include "player/player_revision_state.h"
#include "player/player_snapshot_capture.h"
#include "player/player_snapshot_repository.h"
#include "world/handler.h"
#include "world/random.zone.h"
#ifndef _PFILE_
#include "world/zone_story_quest_runtime.h"
#endif
#include "ships/ships.h"
#include "magic/spells.h"
#include "sql/item_extra_descr_codec.h"
#include "sql/sql.h"
#include "sql/sql_async.h"
#include "kingdom/kingdom.h"
#include "sql/sql_player.h"
#include "item/storage_lockers.h"
#include "item/trophy.h"
#include "world/vnum.obj.h"
#include <array>
#include <limits>
#include <new>
#include <string>
#include <vector>
using namespace std;

extern P_char character_list;
extern int mini_mode;
extern P_index mob_index;
extern P_desc descriptor_list;
extern int spl_table[TOTALLVLS][MAX_CIRCLE];
char *ibuf;
[[maybe_unused]] static int corpse_room;
static int int_size = sizeof(int);
static int long_size = sizeof(long);
[[maybe_unused]] static int save_count;
static int short_size = sizeof(short);
static int stat_vers, obj_vers, skill_vers;
[[maybe_unused]] static int aff_vers, witness_vers;
extern struct shop_data *shop_index;
extern int number_of_shops;

// flag to skip corpse saves during boot (loading from db)
int skip_corpse_save = 0;
extern struct hold_data TmpAffs;
extern struct mm_ds *dead_mob_pool;
extern struct mm_ds *dead_trophy_pool;
extern struct mm_ds *dead_house_pool;
extern int LOADED_RANDOM_ZONES;

extern P_index obj_index;
extern P_room world;
extern const char *class_types[];
extern const int min_stats_for_class[][8];
extern const struct racial_data_type racial_data[];
extern int pulse;
extern int innate_abilities[];
extern int class_innates[][5];
extern int innate2_abilities[];
extern int class_innates2[][5];
extern const int top_of_world;

extern Skill skills[];

/*
 * Crash recovery should not punish a player for reboot time.  Keep this
 * multiplier easy to tune if production needs a wider or tighter window.
 */
#define PERSISTENCE_CORPSE_RESTORE_TIMER_MULTIPLIER 3

#ifdef _PFILE_
char buff[SAV_MAXSIZE];
char *buf = buff;
int skill_off, affect_off, item_off;
#endif

/* local globals */
P_obj save_equip[MAX_WEAR];

int anchor_room(int room);
int calculate_mana(P_char ch);
P_nevent get_scheduled(P_obj obj, event_func func);
void proclib_obj_event(P_char, P_char, P_obj obj, void *);
void event_poison(P_char, P_char, P_obj obj, void *);
void event_short_affect(P_char, P_char, P_obj, void *);

/*
 * current save file method, all character data is written to a string,
 * which is then written in one operation.  Pluses:  Only one disk access
 * per save so it's damn fast.  Minuses: if string gets too long, boom!
 * Max size is found in SAV_MAXSIZE define.  Data format for save files is
 * found below after the #if 0. -JAB
 */

/*
 * save file structure, if you change it, change this as well, so we know
 * what the hell it's doing.
 *
 * key: b - ::byte, c - string, i - int, l - long, s - short.
 *
 * comments preceded by **.
 *
 * b SAV_SAVEVERS b sizeof(short) b sizeof(int) b sizeof(long) b save type
 *
 * i skill_offset i affect_offset i item_offset i size_offset
 *
 * i save room l save time
 *
 * ** unequip everything and remove all affects before saving char_data
 *
 * b SAV_STATVERS (stat_vers) c GET_NAME b only.pc->screen_length c
 * only.pc->pwd c player.short_descr c player.long_descr c
 * player.description c GET_TITLE b GET_CLASS b GET_RACE b GET_LEVEL b
 * GET_SEX s GET_WEIGHT s GET_HEIGHT (b GET_SIZE, if stat_vers 8+) i GET_HOME i GET_BIRTHPLACE
 * (stat_vers 6+)
 *
 * l player.time.birth i playing time (secs) l save time (again??) s
 * perm_aging (stat_vers 15+)
 *
 * b TROPHYCOUNT,  b * (i vnum, i kills)
 *
 * s MAX_TONGUE b*MAX_TONGUE only.pc->talks[]
 *
 * b GET_STR  (stat_ver < 13) b GET_ADD  (stat_ver < 13) b GET_INT
 * (stat_ver < 13) b GET_WIS  (stat_ver < 13) b GET_DEX  (stat_ver < 13) b
 * GET_CON  (stat_ver < 13)
 *
 * b STR    (stat_ver > 12) b DEX    (stat_ver > 12) b AGI    (stat_ver >
 * 12) b CON    (stat_ver > 12) b POW    (stat_ver > 12) b INT
 * (stat_ver > 12) b WIS    (stat_ver > 12) b CHA    (stat_ver > 12) b
 * KARMA  (stat_ver > 12) b LUCK   (stat_ver > 12)
 *
 * s GET_MANA s points.max_mana s GET_HIT s points.max_hit s GET_VITALITY s
 * points.max_vitality
 *
 * s 100  AC       (stat_vers < 11) b 0    hitroll  (stat_vers < 11) b 0
 *  damroll  (stat_vers < 11)
 *
 * i GET_COPPER i GET_SILVER i GET_GOLD i GET_PLATINUM i GET_EXP i max_exp
 * (stat_vers 15+)
 *
 * b ch->specials.position  (stat_vers < 11) b default position
 * (stat_vers < 11)
 *
 * i specials.act i specials.act2 i only.pc->spells_to_learn
 * i specials.alignment i prestige
 *
 * b 5  # of conditions     (stat_vers < 11) b*3 specials.conditions[]
 *
 * c only.pc->poofIn c only.pc->poofOut
 *
 * b 5  # of saving throws  (stat_vers < 11) s*5
 * specials.apply_saving_throw[]  (stat_vers < 11)
 *
 * b only.pc->echo_toggle s only.pc->prompt l only.pc->wiz_invis l
 * only.pc->law_flags  (pflags in stat_vers < 11) s only.pc->wimpy s
 * only.pc->aggressive
 *
 * i GET_BALANCE_COPPER i GET_BALANCE_SILVER i GET_BALANCE_GOLD i
 * GET_BALANCE_PLATINUM
 *
 *
 * b SAV_SKILLVERS (skill_vers)
 *
 * i number of skills { b skills[].learned b skills[].memorized }*number
 * of skills
 *
 * s MAX_SKILL_USAGE { l char_skill_usage[].time_of_first_use b
 * char_skill_usage[].times_used }*MAX_SKILL_USAGE
 *
 * ** save witness record   (TASFALEN)
 *
 * b SAVE_WTNSVERS (witness_vers)
 *
 * i number of record { s attacker s victim i time i crime i room }
 *
 * b SAV_AFFVERS (aff_vers)
 *
 * s number of affects
 *
 * { b type s duration s modifier b location l bitvector l bitvector2
 * }*number of affects
 *
 * ** add back affects and reequip char if we are not extracting them
 *
 * b SAV_ITEMVERS (obj_vers)
 *
 * i number of items being saved
 *
 * ** equip first, then inven
 *
 * ** New method(s) of saving objects: ** note that order is NOT
 * preserved, as it's arbitrary in the first place.
 *
 * { ** all objects have these first two values:
 *
 * b storage_type_flag i Vnum
 *
 * ** utility bytes, how many and meaning based on storage_type_flag
 *
 * ** if was worn: b location
 *
 * ** if has 'count': s count
 *
 * ** if item is non-stock: s unique_flags
 *
 * ** only the values that varied from 'stock' are saved, as follows: { c
 * name c short_description c description c action_description i*4
 * value[0-3] b type i wear_flags i extra_flags i weight i cost l
 * bitvector l bitvector2 { b obj->affected[0].location b
 * obj->affected[0].modifier b obj->affected[1].location b
 * obj->affected[1].modifier } }
 *
 * ** if type == ITEM_SPELLBOOK & has some spells in it.. b array length
 * if 0, no stuff. just in case. byte_array [MAX_SKILLS/8+1] spells
 *
 * ** if an object contained other objects, the contained objects will
 * follow the container, and the list will be terminated with a flag ::byte.
 * Nested containers are not a problem, as the routines are recursive.
 *
 * ** greatest savings are found with large numbers of the same 'stock'
 * object (like iron rations), old system required 56 bytes for each, new
 * system only needs 7 bytes for the lot of them.
 *
 * ** restore reads 'flag' and Vnum, loads one if possible, then alters
 * just loaded object (if needed) and puts in it container or adds it to
 * the equip list (equipping items is done last, so that worn containers
 * have correct weight, etc).  If an item can no longer be worn (it
 * changed flags since it was saved, etc), it stays in inventory.  If a
 * container has changed it's holding capacity, or some of it's contents
 * have changed weight, they also load in inventory, rather than
 * overloading the container.
 *
 * ** FUTURE: If an item can't be loaded (it's been removed for game, it's
 * zone isn't loaded, etc) a new object 'missing item token' is created and
 * the saved data is written into it's long_description, this item itself
 * can be saved, and used to restore the item later (if the zone is
 * missing, an error was made, etc), the token weighs 0, is transient, and
 * may not be altered in any way (except to be destroyed), is hidden, and
 * may not be found, and does not count against number of items in inven.
 * Basically, the player won't know it's there, but an immortal will see it
 * if they look at the player (they load in inven)
 *
 * ** under old system, strung objects reverted and there was a 292 object
 * limit.  under new system, limit is more like 2500+, but having lots of
 * 'strung' items will shrink that number alot.
 *
 * ** For most players, the save files will be much smaller (not to mention
 * that containers now restore with contents intact.)
 *
 */

// bv6 would be in here, but there's no unique flag for it yet

#define ObjectsMatch(obj, control)                                                               \
	(((obj)->str_mask == (control)->str_mask) &&                                             \
	 ((obj)->affected[0].location == (control)->affected[0].location) &&                     \
	 ((obj)->affected[0].modifier == (control)->affected[0].modifier) &&                     \
	 ((obj)->affected[1].location == (control)->affected[1].location) &&                     \
	 ((obj)->affected[1].modifier == (control)->affected[1].modifier) &&                     \
	 ((obj)->extra_flags == (control)->extra_flags) &&                                       \
	 ((obj)->extra2_flags == (control)->extra2_flags) &&                                     \
	 ((obj)->anti_flags == (control)->anti_flags) &&                                         \
	 ((obj)->anti2_flags == (control)->anti2_flags) &&                                       \
	 ((obj)->bitvector == (control)->bitvector) &&                                           \
	 ((obj)->bitvector2 == (control)->bitvector2) &&                                         \
	 ((obj)->bitvector3 == (control)->bitvector3) &&                                         \
	 ((obj)->bitvector4 == (control)->bitvector4) &&                                         \
	 ((obj)->value[0] == (control)->value[0]) && ((obj)->value[1] == (control)->value[1]) && \
	 ((obj)->value[2] == (control)->value[2]) && ((obj)->value[3] == (control)->value[3]) && \
	 ((obj)->value[4] == (control)->value[4]) && ((obj)->value[5] == (control)->value[5]) && \
	 ((obj)->value[6] == (control)->value[6]) && ((obj)->value[7] == (control)->value[7]) && \
	 ((obj)->timer[0] == (control)->timer[0]) && ((obj)->timer[1] == (control)->timer[1]) && \
	 ((obj)->timer[2] == (control)->timer[2]) && ((obj)->timer[3] == (control)->timer[3]) && \
	 ((obj)->wear_flags == (control)->wear_flags) && ((obj)->weight == (control)->weight) && \
	 ((obj)->material == (control)->material) && ((obj)->cost == (control)->cost) &&         \
	 ((obj)->type == (control)->type) && ((obj)->trap_eff == (control)->trap_eff) &&         \
	 ((obj)->trap_dam == (control)->trap_dam) &&                                             \
	 ((obj)->trap_charge == (control)->trap_charge) &&                                       \
	 ((obj)->trap_level == (control)->trap_level))

/*
 * following are functions that write data to disk (or prepare data for
 * writing).  JAB
 */

// This function updates ch's short affect durations for saving purposes.
//   When called, it walks through ch's affects and finds the corresponding
//   event for each short affect.  It then updates the duration of the affect
//   with the time left on the event.
void updateShortAffects(P_char ch)
{
	affected_type *paf = ch->affected;
	P_nevent pnev;

	// Look through each of ch's affects.
	while (paf != NULL)
	{
		// If it's a short affect,
		if (IS_SET(paf->flags, AFFTYPE_SHORT))
		{
			// Find the corresponding event.
			LOOP_EVENTS_CH(pnev, ch->nevents)
			{
				// If the event is a short affect wear-off event and it corresponds to paf.
				if (pnev->func == event_short_affect && pnev->data != NULL &&
				    ((struct event_short_affect_data *)pnev->data)->af == paf)
				{
					break;
				}
			}
			if (pnev)
			{
				// Update the duration (in pulses).
				paf->duration = ne_event_time(pnev);
			}
			else
			{
				debug("updateShortAffects: Couldn't find event for short affect '%s', timer %d, on '%s'.",
				      (paf->type > 0) ? skills[paf->type].name : "Unknown",
				      paf->duration, J_NAME(ch));
			}
		}
		paf = paf->next;
	}
}

// Writes the list of affects starting with af to the string buf.
// af->duration updated with updateShortAffects(ch); please make sure this is called,
//   or you will have timers being reset each time a player rents out / re enters game.
int writeAffects(char *buf, struct affected_type *af)
{
	struct affected_type *first = af;
	char *start = buf;
	signed short count = 0;

	ADD_BYTE(buf, (char)SAV_AFFVERS);

	while (af)
	{
		if (!IS_SET(af->flags, AFFTYPE_NOSAVE))
		{
			count++;
		}
		af = af->next;
	}
	ADD_SHORT(buf, count);

	for (af = first; af; af = af->next)
	{
		::byte custom_messages = 0; /* 0 - none, 1 - to_char, 2 - to_room, 3 - both */

		if (IS_SET(af->flags, AFFTYPE_NOSAVE))
		{
			continue;
		}

#ifndef _PFILE_
		if (af->wear_off_message_index > 0 &&
		    af->wear_off_message_index < MAX_WEAR_OFF_MESSAGES)
		{
			if (skills[af->type].wear_off_char[af->wear_off_message_index])
				custom_messages = 1;
			if (skills[af->type].wear_off_room[af->wear_off_message_index])
				custom_messages |= 2;
		}
#endif

		ADD_BYTE(buf, custom_messages);

#ifndef _PFILE_
		if (custom_messages & 1)
			ADD_STRING(buf, skills[af->type].wear_off_char[af->wear_off_message_index]);
		if (custom_messages & 2)
			ADD_STRING(buf, skills[af->type].wear_off_room[af->wear_off_message_index]);
#endif

		ADD_SHORT(buf, af->type);
		if (IS_SET(af->flags, AFFTYPE_SHORT))
		{
			// af->duration updated with updateShortAffects(ch), but we want secs to save not pulses.
			ADD_INT(buf, af->duration / WAIT_SEC);
		}
		else
		{
			ADD_INT(buf, af->duration);
		}

		ADD_SHORT(buf, af->flags);
		ADD_INT(buf, af->modifier);
		ADD_BYTE(buf, af->location);
		ADD_LONG(buf, af->bitvector);
		ADD_LONG(buf, af->bitvector2);
		ADD_LONG(buf, af->bitvector3);
		ADD_LONG(buf, af->bitvector4);
		ADD_LONG(buf, af->bitvector5);
		ADD_LONG(buf, 0); // af->bitvector6);
		ADD_SHORT(buf, af->level);
	}

	return (int)(buf - start);
}

/* recursive count of all objects in inventory */
#ifndef _PFILE_

int countInven(P_obj obj)
{
	int count = 0;

	while (obj)
	{
		if (!IS_SET(obj->extra_flags, ITEM_NORENT))
			count++;
		if (obj->contains)
			count += countInven(obj->contains);
		obj = obj->next_content;
	}

	return count;
}

int countEquip(P_char ch)
{
	int i, count = 0;

	for (i = 0; i < MAX_WEAR; i++)
		if (ch->equipment[i])
		{
			if (!IS_SET(ch->equipment[i]->extra_flags, ITEM_NORENT))
				count++;
			if (ch->equipment[i]->contains)
				count += countInven(ch->equipment[i]->contains);
		}
		else if (save_equip[i])
		{
			if (!IS_SET(save_equip[i]->extra_flags, ITEM_NORENT))
				count++;
			if (save_equip[i]->contains)
				count += countInven(save_equip[i]->contains);
		}
	return count;
}

/*
 * compares obj to control and sets flag bits for differences, returns 32
 * bit flag value.  JAB
 */

static bool has_serializable_extra_description(P_obj obj)
{
	if (!obj)
		return false;

	for (struct extra_descr_data *ed = obj->ex_description; ed; ed = ed->next)
	{
		// Native spellbook bitmaps are written by O_F_SPELLBOOK below. They are
		// binary data and must never pass through ADD_STRING/GET_STRING.
		if (ed->keyword && !sql_item_extra_descr_is_spellbook_marker(ed->keyword))
			return true;
	}
	return false;
}

ulong ObjUniqueFlags(P_obj obj, P_obj control)
{
	// mask the flag to ONLY see the O_U_ flags which corrospond directly to STRUNG_* bits
	ulong flag = (ulong)(obj->str_mask & (O_U_KEYS | O_U_DESC1 | O_U_DESC2 | O_U_DESC3));
	int i;

	if ((obj->str_mask & STRUNG_EDESC) && has_serializable_extra_description(obj))
		flag |= O_U_EDESC;

	for (i = 0; i < 4; i++)
		if (obj->value[i] != control->value[i])
			flag |= 1 << (i + 4);

	if (obj->value[4] != control->value[4])
		flag |= O_U_VAL4;

	if (obj->value[5] != control->value[5])
		flag |= O_U_VAL5;

	if (obj->value[6] != control->value[6])
		flag |= O_U_VAL6;

	if (obj->value[7] != control->value[7])
		flag |= O_U_VAL7;

	for (i = 0; i < 4; i++)
		if (obj->timer[i] != control->timer[i])
			flag |= O_U_TIMER;

	if (obj->type != control->type)
		flag |= O_U_TYPE;

	if (obj->trap_eff != control->trap_eff || obj->trap_dam != control->trap_dam ||
	    obj->trap_charge != control->trap_charge || obj->trap_level != control->trap_level)
		flag |= O_U_TRAP;

	if (obj->wear_flags != control->wear_flags)
		flag |= O_U_WEAR;

	if (obj->extra_flags != control->extra_flags)
		flag |= O_U_EXTRA;

	if (obj->anti_flags != control->anti_flags)
		flag |= O_U_ANTI;

	if (obj->anti2_flags != control->anti2_flags)
		flag |= O_U_ANTI2;

	if (obj->extra2_flags != control->extra2_flags)
		flag |= O_U_EXTRA2;

	if (obj->weight != control->weight)
		flag |= O_U_WEIGHT;

	if (obj->material != control->material)
		flag |= O_U_MATERIAL;

	//  if (obj->space != control->space)
	//    flag |= O_U_SPACE;

	if (obj->cost != control->cost)
		flag |= O_U_COST;

	if (obj->bitvector != control->bitvector)
		flag |= O_U_BV1;

	if (obj->bitvector2 != control->bitvector2)
		flag |= O_U_BV2;

	if (obj->bitvector3 != control->bitvector3)
		flag |= O_U_BV3;

	if (obj->bitvector4 != control->bitvector4)
		flag |= O_U_BV4;

	if (obj->bitvector5 != control->bitvector5)
		flag |= O_U_BV5;

	for (i = 0; i < MAX_OBJ_AFFECT; i++)
	{
		if ((obj->affected[i].location != control->affected[i].location) ||
		    (obj->affected[i].modifier != control->affected[i].modifier))
		{
			flag |= O_U_AFFS;
			break;
		}
	}

	return flag;
}

/* write a list of objects (and recursively it's contents...)  JAB */

bool writeObjectlist(P_obj obj, int loc)
{
	int i, done[4000], done_num = 0, cont_wgt, count;
	P_obj t_obj = NULL, obj2 = NULL, obj_c = NULL, t_obj2 = NULL, w_obj;
	::byte o_f_flag;
	ulong o_u_flag;
	bool skip;

	for (w_obj = obj; w_obj; w_obj = obj2)
	{
		obj2 = w_obj->next_content;
		obj_c = w_obj->contains;
		o_f_flag = 0;
		o_u_flag = 0;
		cont_wgt = 0;
		count = 1;

		if (t_obj && (t_obj->R_num != w_obj->R_num))
		{
			extract_obj(t_obj);
			t_obj = NULL;
		}
		if (!t_obj)
			if (!(t_obj = read_object(w_obj->R_num, REAL)))
			{
				logit(LOG_DEBUG, "writeObjectlist(): obj %d [%d] not loadable",
				      w_obj->R_num, obj_index[w_obj->R_num].virtual_number);
				continue;
			}
		if (OBJ_WORN(w_obj) || (loc && (save_equip[loc - 1] == w_obj)))
			o_f_flag |= O_F_WORN;

		if (obj_c)
		{
			o_f_flag |= O_F_CONTAINS;
			for (t_obj2 = obj_c; t_obj2; t_obj2 = t_obj2->next_content)
				cont_wgt += GET_OBJ_WEIGHT(t_obj2);
			w_obj->weight -= cont_wgt;
		}
		if (w_obj->type == ITEM_SPELLBOOK && find_spell_description(w_obj))
			o_f_flag |= O_F_SPELLBOOK;

		if (w_obj->affects)
			o_f_flag |= O_F_AFFECTS;

		persistence_assign_item_uid(w_obj, "writeObjectlist");
		if (w_obj->obj_uid)
			o_f_flag |= O_F_UID;

		if ((o_u_flag = ObjUniqueFlags(w_obj, t_obj)))
			o_f_flag |= O_F_UNIQUE;

		// temoprary for fixing messed items
		if (t_obj->extra_flags & ITEM_ALLOWED_CLASSES)
			w_obj->extra_flags |= ITEM_ALLOWED_CLASSES;

		if (t_obj->extra_flags & ITEM_ALLOWED_RACES)
			w_obj->extra_flags |= ITEM_ALLOWED_RACES;

		/*
		 * ok, to make this work properly, we need to check for stock
		 * (only) items at each level (main carried list, and each
		 * container count as a seperate 'level' of storage) and store
		 * them all together, thus common things like rations, don't take
		 * up inordinate space.  But, to avoid huge cpu overhead, we have
		 * to keep track, since this is a recursive routine, we store
		 * Rnums of already counted objects, to avoid duplication.
		 */

		if (o_f_flag)
		{
			/*
			 * by definition, if this flag is set, COUNT cannot apply
			 * without going to absurd lengths, so we just write it out,
			 * call to write it's contents (if any), and move on.
			 */

			if (!IS_SET(w_obj->extra_flags, ITEM_NORENT))
				ibuf += writeObject(w_obj, o_f_flag, o_u_flag, (ush_int)1, loc,
						    ibuf);

			if (obj_c)
				w_obj->weight += cont_wgt;

			if (obj_c)
				if (!writeObjectlist(obj_c, (::byte)0))
					return FALSE;

			continue;
		}
		else
		{
			/*
			 * ok, to keep things sane cpu-wise, but allow us to reduce
			 * duplicate items to minimal storage requirements, we do
			 * this:
			 *
			 * the done[] array holds R_nums of non-unique items already
			 * counted and stored, if the current object is on this list,
			 * it skips it and doesn't store it again.  If current object
			 * is NOT already in the array, it adds it to the list, then
			 * scans the rest of the list for duplicates, counts them, and
			 * if they are contiguous, advances the object pointer so we
			 * don't have to look at it ever again.  This should
			 * (theoretically anyway) be lots faster than writing every
			 * object without checking. Unfortunately, the need to check
			 * each item for uniqueness as well, can slow things down
			 * quite a bit.
			 *
			 * Note: count only applies to current 'level' of objects, if
			 * a player has 10 rations in inven and 12 more in a bag,
			 * there will be two entries for rations, one for 10 and
			 * another for 12.  Have to do it this way to avoid having to
			 * store pointers, etc.
			 */

			for (i = done_num - 1; i >= 0; i--)
				if (done[i] == w_obj->R_num)
					break;

			/* found it, it's already been counted, so skip it */

			if ((i >= 0) && (done[i] == w_obj->R_num))
				continue;

			/* not in done[], so add to done[], then count copies after it.  */

			done[done_num++] = w_obj->R_num;
			t_obj2 = obj2;
			skip = TRUE;

			while (t_obj2)
			{
				if ((t_obj2->R_num == w_obj->R_num) && !t_obj2->contains &&
				    ObjectsMatch(t_obj2, t_obj) &&
				    (t_obj2->type != ITEM_SPELLBOOK ||
				     !find_spell_description(t_obj2)))
				{
					count++;
					if (count > 32000)
					{
						statuslog(
							AVATAR,
							"Some feeb has > 32,000 %s, find him and kill him, he is too clueless to live.",
							w_obj->short_description);
						return FALSE;
					}
				}
				else
					skip = FALSE;

				t_obj2 = t_obj2->next_content;

				if (skip)
					obj2 = t_obj2;
			}

			if (count > 1)
				o_f_flag |= O_F_COUNT;
		}

		/* okie, we have all data, let's write it out */

		if (!IS_SET(w_obj->extra_flags, ITEM_NORENT))
			ibuf += writeObject(w_obj, o_f_flag, o_u_flag, (ush_int)count, loc, ibuf);

		if (obj_c)
			w_obj->weight += cont_wgt;
	}

	/*
	 * end of a list, need the marker ::byte
	 */

	if (!loc)
		ADD_BYTE(ibuf, O_F_EOL);

	if (t_obj)
		extract_obj(t_obj);

	return TRUE;
}

/*
 * actually add the data for an object(s) to the buffer
 */

int writeObject(P_obj obj, int o_f_flag, ulong o_u_flag, int count, int loc, char *dest_buff)
{
	char *start = dest_buff;
	char *ibuf = dest_buff;
	int i;
	struct extra_descr_data *tmp;
	struct obj_affect *af;

	if (!obj)
		return FALSE;

	save_count += count;

	ADD_BYTE(ibuf, o_f_flag);
	ADD_INT(ibuf, obj_index[obj->R_num].virtual_number);
	ADD_SHORT(ibuf, obj->craftsmanship);
	ADD_SHORT(ibuf, obj->condition);

	if (o_f_flag & O_F_UID)
		ADD_ULL(ibuf, obj->obj_uid);

	if (o_f_flag & O_F_WORN)
		ADD_BYTE(ibuf, loc);

	if (o_f_flag & O_F_COUNT)
		ADD_SHORT(ibuf, (ush_int)count);

	if (o_f_flag & O_F_AFFECTS)
	{
		for (i = 0, af = obj->affects; af; af = af->next)
			i++;
		ADD_BYTE(ibuf, i);
		for (af = obj->affects; af; af = af->next)
		{
			ADD_INT(ibuf, obj_affect_time(obj, af));
			ADD_SHORT(ibuf, af->type);
			ADD_SHORT(ibuf, af->data);
			ADD_INT(ibuf, af->extra2);
		}
	}
	if (o_u_flag)
	{
		ADD_INT(ibuf, o_u_flag);

		if (o_u_flag & O_U_KEYS)
			ADD_STRING(ibuf, obj->name);

		if (o_u_flag & O_U_DESC1)
			ADD_STRING(ibuf, obj->description);

		if (o_u_flag & O_U_DESC2)
			ADD_STRING(ibuf, obj->short_description);

		if (o_u_flag & O_U_DESC3)
			ADD_STRING(ibuf, obj->action_description);

		if (o_u_flag & O_U_EDESC)
		{
			int nDescs = 0;
			struct extra_descr_data *ed = obj->ex_description;
			while (ed)
			{
				if (ed->keyword &&
				    !sql_item_extra_descr_is_spellbook_marker(ed->keyword))
					nDescs++;
				ed = ed->next;
			}
			// count.  foreach: keyword + desc
			ADD_SHORT(ibuf, nDescs);
			ed = obj->ex_description;
			while (ed)
			{
				if (ed->keyword &&
				    !sql_item_extra_descr_is_spellbook_marker(ed->keyword))
				{
					ADD_STRING(ibuf, ed->keyword);
					if (ed->description)
						ADD_STRING(ibuf, ed->description)
					else
						ADD_STRING(ibuf, "");
				}
				ed = ed->next;
			}
		}

		for (i = 0; i < 4; i++)
			if (o_u_flag & (1 << (i + 4)))
				ADD_INT(ibuf, obj->value[i]);

		if (o_u_flag & O_U_VAL4)
			ADD_INT(ibuf, obj->value[4]);

		if (o_u_flag & O_U_VAL5)
			ADD_INT(ibuf, obj->value[5]);

		if (o_u_flag & O_U_VAL6)
			ADD_INT(ibuf, obj->value[6]);

		if (o_u_flag & O_U_VAL7)
			ADD_INT(ibuf, obj->value[7]);

		if (o_u_flag & O_U_TIMER)
			for (i = 0; i < 4; i++)
				ADD_INT(ibuf, obj->timer[i]);

		if (o_u_flag & O_U_TRAP)
		{
			ADD_SHORT(ibuf, obj->trap_eff);
			ADD_SHORT(ibuf, obj->trap_dam);
			ADD_SHORT(ibuf, obj->trap_charge);
			ADD_SHORT(ibuf, obj->trap_level);
		}
		if (o_u_flag & O_U_TYPE)
			ADD_BYTE(ibuf, obj->type);

		if (o_u_flag & O_U_WEAR)
			ADD_INT(ibuf, obj->wear_flags);

		if (o_u_flag & O_U_EXTRA)
			ADD_INT(ibuf, obj->extra_flags);

		if (o_u_flag & O_U_ANTI)
			ADD_INT(ibuf, obj->anti_flags);

		if (o_u_flag & O_U_ANTI2)
			ADD_INT(ibuf, obj->anti2_flags);

		if (o_u_flag & O_U_EXTRA2)
			ADD_INT(ibuf, obj->extra2_flags);

		if (o_u_flag & O_U_WEIGHT)
			ADD_INT(ibuf, obj->weight);

		if (o_u_flag & O_U_MATERIAL)
			ADD_BYTE(ibuf, obj->material);

		/*    if (o_u_flag & O_U_SPACE)
		      ADD_BYTE(ibuf, obj->space);
		*/
		if (o_u_flag & O_U_COST)
			ADD_INT(ibuf, obj->cost);

		if (o_u_flag & O_U_BV1)
			ADD_LONG(ibuf, obj->bitvector);

		if (o_u_flag & O_U_BV2)
			ADD_LONG(ibuf, obj->bitvector2);

		if (o_u_flag & O_U_BV3)
			ADD_LONG(ibuf, obj->bitvector3);

		if (o_u_flag & O_U_BV4)
			ADD_LONG(ibuf, obj->bitvector4);

		if (o_u_flag & O_U_BV5)
			ADD_LONG(ibuf, obj->bitvector5);

		if (o_u_flag & O_U_AFFS)
			for (i = 0; i < MAX_OBJ_AFFECT; i++)
			{
				ADD_BYTE(ibuf, obj->affected[i].location);
				ADD_BYTE(ibuf, obj->affected[i].modifier);
			}
	}
	if (o_f_flag & O_F_SPELLBOOK)
	{
		if (!(tmp = find_spell_description(obj)))
		{ /*
		   * this _SHOULD_
		   * not happen..
		   * but will it? we
		   * shall see.
		   */
			ADD_INT(ibuf, 0);
		}
		else
		{
			ADD_INT(ibuf, (MAX_SKILLS / 8) + 1);
			for (i = 0; i < (MAX_SKILLS / 8) + 1; i++)
			{
				ADD_BYTE(ibuf, tmp->description[i]);
			}
		}
	}

	return (int)(ibuf - start);
}

// This function writes one object to a char buffer, and returns the total number of bytes written.
// This will *not* write the contents of a container object.
int write_one_object(P_obj obj, char *dest_buff, int include_persistent_uid)
{
	char *start = dest_buff;
	char *buff = dest_buff;

	::byte o_f_flag = 0;
	ulong o_u_flag = 0;

	if (!obj)
	{
		logit(LOG_DEBUG, "write_one_object(): invalid object\n");
		return 0;
	}

	if (!buff)
	{
		logit(LOG_DEBUG, "write_one_object(): invalid buffer\n");
		return 0;
	}

	P_obj t_obj = read_object(obj->R_num, REAL);

	if (!t_obj)
	{
		logit(LOG_DEBUG, "write_one_object(): obj %d [%d] not loadable\n", obj->R_num,
		      obj_index[obj->R_num].virtual_number);
		extract_obj(t_obj);
		return 0;
	}

	ADD_BYTE(buff, (char)SAV_ITEMVERS); // object version
	ADD_INT(buff, 1); // just one item

	if (obj->type == ITEM_SPELLBOOK && find_spell_description(obj))
		o_f_flag |= O_F_SPELLBOOK;

	if (obj->affects)
		o_f_flag |= O_F_AFFECTS;

	if (include_persistent_uid)
	{
		persistence_assign_item_uid(obj, "write_one_object");
		if (obj->obj_uid)
			o_f_flag |= O_F_UID;
	}

	if ((o_u_flag = ObjUniqueFlags(obj, t_obj)))
		o_f_flag |= O_F_UNIQUE;

	int len = writeObject(obj, o_f_flag, o_u_flag, (ush_int)1, 0, buff);

	buff += len;

	ADD_BYTE(buff, O_F_EOL); // end of items

	extract_obj(t_obj);
	return (buff - start);
}

/*
 * this is a combo of writeCharacter and writeItems, stores the corpse,
 * plus its contents in a seperate dir to allow it to be reloaded in the
 * event of a crash.
 */

namespace
{
// The corpse save goes to the one writer, behind any save already queued there, so an
// older save of its player cannot claim the items back after it. False leaves the
// caller to write it the old way.
bool queue_corpse_save(P_obj corpse, bool remove)
{
	if (!corpse->action_description || corpse->value[CORPSE_PID] <= 0 ||
	    corpse->value[CORPSE_SAVEID] <= 0)
		return false;
	corpse_snapshot snapshot;
	snapshot.owner = { item_owner_type::corpse,
			   item_corpse_owner_id(static_cast<uint32_t>(corpse->value[CORPSE_PID]),
						static_cast<uint32_t>(corpse->value[CORPSE_SAVEID])),
			   0 };
	snapshot.save_id = corpse->value[CORPSE_SAVEID];
	snapshot.player_name = corpse->action_description;
	snapshot.remove = remove;
	if (!remove)
	{
		if (OBJ_ROOM(corpse) && corpse->loc.room > NOWHERE &&
		    corpse->loc.room <= top_of_world)
			snapshot.room_vnum = world[corpse->loc.room].number;
		else if (OBJ_CARRIED(corpse) && corpse->loc.carrying)
			snapshot.room_vnum = world[corpse->loc.carrying->in_room].number;
		snapshot.short_description = corpse->short_description ? corpse->short_description :
									 "";
		snapshot.description = corpse->description ? corpse->description : "";
		snapshot.keywords = corpse->name ? corpse->name : "";
		snapshot.weight = corpse->weight;
		for (size_t index = 0; index < snapshot.values.size(); ++index)
			snapshot.values[index] = corpse->value[index];
		if (player_item_snapshot_contents_capture(corpse, &snapshot.items) !=
		    player_snapshot_capture_result::ok)
			return false;
		collector_death_enrollment_for(corpse, &snapshot.collector_death);
	}
	persistence_job_write_fn write = [snapshot]()
	{ return corpse_snapshot_repository_apply_from_pool(snapshot); };
	const size_t bytes =
		sizeof(snapshot) + snapshot.items.size() * sizeof(player_item_snapshot);
	const player_save_submit_result submitted = persistence_writer_submit(
		persistence_job_kind::corpse, snapshot.owner.id, bytes, std::move(write));
	return submitted == player_save_submit_result::accepted ||
	       submitted == player_save_submit_result::replaced;
}
} // namespace

void writeCorpse(P_obj corpse)
{
	extern int skip_corpse_save;
	if (skip_corpse_save)
		return;

	if (!corpse || (corpse->type != ITEM_CORPSE) || !IS_SET(corpse->value[1], PC_CORPSE))
	{
		logit(LOG_DEBUG, "item wasn't a corpse in writeCorpse!");
		return;
	}
	// The one writer saves the corpse, or deletes it once it is neither on the ground nor
	// carried.
	const bool present = OBJ_ROOM(corpse) ||
			     (OBJ_CARRIED(corpse) && corpse->loc.carrying != NULL);
	if (present && corpse->value[CORPSE_SAVEID] == 0)
		corpse->value[CORPSE_SAVEID] = time(NULL);
	if ((!present && !corpse->value[CORPSE_SAVEID]) || queue_corpse_save(corpse, !present))
		return;
	persistence_alert(AVATAR, "corpse", present ? "save" : "remove", "none", "none",
			  "queue_failed", "save_id=%d", corpse->value[CORPSE_SAVEID]);
}

void persistence_refresh_restored_corpse(P_obj corpse, const char *source)
{
	char target[128];
	int base_decay;
	int restored_decay;

	if (!corpse || (corpse->type != ITEM_CORPSE) ||
	    !IS_SET(corpse->value[CORPSE_FLAGS], PC_CORPSE))
		return;

	base_decay = difficulty_pc_corpse_decay_minutes() * WAIT_MIN;
	restored_decay = base_decay * PERSISTENCE_CORPSE_RESTORE_TIMER_MULTIPLIER;

	affect_from_obj(corpse, TAG_OBJ_DECAY);
	set_obj_affected(corpse, restored_decay, TAG_OBJ_DECAY, 0);

	snprintf(target, sizeof(target), "corpse:%d", corpse->value[CORPSE_SAVEID]);
	logit(LOG_CORPSE, "Restored corpse custody from typed owner state: %s", target);
	logit(LOG_CORPSE,
	      "Restored player corpse %s from %s with decay timer refreshed to %d pulses.",
	      OBJ_SHORT(corpse) ? OBJ_SHORT(corpse) : "unknown corpse",
	      source ? source : "unknown source", restored_decay);
	logit(LOG_WIZ, "Persistence restored player corpse %s with refreshed crash recovery timer.",
	      target);
}

int writeItems(char *buf, P_char ch)
{
	char *start = buf;
	int count, i;
	int a, b; /*
	             * Added for easier debugging via GDB
	             * -Torm
	             */

	ibuf = buf;

	ADD_BYTE(ibuf, (char)SAV_ITEMVERS);
	a = countEquip(ch); /*
	                     * including contents of worn containers
	                     */
	b = countInven(ch->carrying);
	count = a + b;
	save_count = 0;

	ADD_INT(ibuf, count); /* total number of items being saved */

	/*
	 * writeObjectlist() writes the entire list, with recursive calls to
	 * handle containers in the list.  We call it for each piece of equip
	 * as a list of 1, because it's neater that way.
	 */

	for (i = 0; i < MAX_WEAR; i++)
		if (save_equip[i])
			if (!writeObjectlist(save_equip[i], (::byte)(i + 1)))
				return 0;

	if (!writeObjectlist(ch->carrying, (::byte)0))
		return 0;

	if (!(save_count == count))
	{
		logit(LOG_DEBUG, "save counts don't match in writeItems!");
		return 0;
	}
	return (int)(ibuf - start);
}

void delete_knownShapes(P_char ch)
{
	struct char_shapechange_data *curShape = ch->only.pc->knownShapes;
	struct char_shapechange_data *pShape;

	while (NULL != (pShape = curShape))
	{
		curShape = pShape->next;
		FREE(pShape);
	}
	ch->only.pc->knownShapes = NULL;
}

void readShapechangeData(P_char ch)
{
	if (IS_PC(ch) && has_innate(ch, INNATE_SHAPECHANGE))
	{
		sql_load_player_shapechanges(ch);
	}
}

int calculate_save_room(P_char ch, int type, int room)
{
	/* type 7 save char in room, so if crash it will reload there */
	if ((type == RENT_CRASH2) && (room != NOWHERE))
		ch->specials.was_in_room = world[room].number;

	/*
	 * ok, room given to this func, is real room number, to prevent mass
	 * confusion, xlate to virtual number before writing it to file.  JAB
	 *   the ugliest switch statement ever. Tharkun
	 */

	if (room == ch->in_room)
	{
	}
	switch ((room == ch->in_room) ? 1 : (room == real_room(ch->specials.was_in_room)) ? 2 : 0)
	{
	case 0:
		/*
			 * mystery room, make it NOWHERE
			 */
		room = NOWHERE;
		break;

	case 1:
		if ((ch->in_room > 1) && (ch->in_room <= top_of_world))
			break;
		room = real_room(ch->specials.was_in_room);
		[[fallthrough]];
	case 2:
		if ((room > 1) && (room <= top_of_world))
			break;
		else if ((ch->in_room > 1) && (ch->in_room <= top_of_world))
		{
			room = ch->in_room;
			break;
		}
		break;
	}

	if (room == NOWHERE)
		room = real_room(GET_BIRTHPLACE(ch) ? GET_BIRTHPLACE(ch) : GET_HOME(ch));
	/*
	 * GET_HOME(ch) is now last rent spot
	 */
	/*
	 * special case, 4 is death, no items, and they come back in
	 * birthplace
	 */
	if (type == RENT_DEATH)
	{
		room = real_room(GET_BIRTHPLACE(ch));
		GET_HOME(ch) = GET_BIRTHPLACE(ch);
	}
	/*
	 * ok, unless I REALLY screwed up, at this point we have a valid
	 * 'real' room number to save in, or room == NOWHERE.  If it's real,
	 * we have to convert it to virtual number to save it properly.  JAB
	 */

	if (room != NOWHERE)
		room = world[room].number;

	return room;
}

void locker_post_save_hook(P_char ch)
{
	if (ch && ch->in_room != NOWHERE && IS_ROOM(ch->in_room, ROOM_LOCKER) &&
	    world[ch->in_room].funct)
		(*world[ch->in_room].funct)(ch->in_room, ch, (-81), NULL);
}

bool publish_initial_character_baseline(P_char ch)
{
	if (!ch || IS_NPC(ch) || !ch->desc || !ch->desc->account)
		return false;
	if (!find_char_in_list(ch->desc->account->acct_character_list, GET_NAME(ch)))
		add_char_to_account(ch->desc);
	const auto *membership =
		find_char_in_list(ch->desc->account->acct_character_list, GET_NAME(ch));
	if (!membership || membership->pid != GET_PID(ch))
		return false;
	return true;
}

int writeCharacter(P_char ch, int type, int room)
{
	if (!ch || !GET_NAME(ch))
		return 0;

	if (IS_MORPH(ch))
	{
		ch = MORPH_ORIG(ch);
		if (!ch || !GET_NAME(ch))
			return 0;
	}

	if (IS_NPC(ch))
		return 0;

	const bool is_locker_char = (strstr(GET_NAME(ch), ".locker") != NULL);
	if (!is_locker_char && GET_PID(ch) > 0 && !collector_service_recover_player(ch))
	{
		persistence_alert(AVATAR, "collector", "player", "redacted", "purchase_publish",
				  "save_deferred", "live_materialization_pending=1");
		return 0;
	}

	// locker hook (pre-save)
	if (ch->in_room != NOWHERE && IS_ROOM(ch->in_room, ROOM_LOCKER) &&
	    (world[ch->in_room].funct))
		room = (*world[ch->in_room].funct)(ch->in_room, ch, (-80), NULL);

	// A terminal save is queued like any other; the caller disposes of the
	// character (persistence_save_character_terminal() does the same).
	if (!is_locker_char && GET_PID(ch) > 0)
	{
		room = calculate_save_room(ch, type, room);
		const player_save_pipeline_result queued = player_save_pipeline_request(
			ch, PLAYER_CHECKPOINT_COMPONENT_ALL, type, room);
		locker_post_save_hook(ch);
		return queued == player_save_pipeline_result::queued ||
		       queued == player_save_pipeline_result::coalesced;
	}

	logit(LOG_DEBUG, "writeCharacter: nothing saves %s (locker or no pid)", GET_NAME(ch));
	return 0;
}

#endif

#ifndef _PFILE_
namespace
{
// What a deleted character leaves in memory, captured when its deletion starts: the
// character itself may leave the game before the deletion commits.
struct deleted_character
{
	int pid;
	std::string name;
	int guild_id;
	long frags;
};

// The deletion committed: memory lets go of the character.
character_delete_result forget_deleted_character(const deleted_character &deleted)
{
	player_revision_forget(deleted.pid);
	sql_player_names_forget(deleted.pid);
	artifacts_forget_deleted_character(deleted.pid);
	if (Guild *guild = deleted.guild_id ? get_guild_from_id(deleted.guild_id) : nullptr)
		guild->forget_deleted_member(deleted.name.c_str(), deleted.frags);
#ifdef USE_ACCOUNT
	// Names are unique: only the live sessions of the character's account list it.
	for (P_desc d = descriptor_list; d; d = d->next)
		if (d->account)
			for (auto *member = d->account->acct_character_list; member;
			     member = member->next)
				if (member->pid == deleted.pid &&
				    !strcasecmp(member->charname, deleted.name.c_str()))
				{
					remove_char_from_list(d->account, deleted.name.c_str(),
							      false);
					break;
				}
#endif
	delete_ship_runtime(deleted.name.c_str());
	std::string zone_story_error;
	if (!zone_story_quest_runtime::erase_character(static_cast<uint32_t>(deleted.pid),
						       &zone_story_error))
	{
		logit(LOG_DEBUG,
		      "delete_character(): zone-story state cleanup requires reconciliation pid=%d: %s",
		      deleted.pid,
		      zone_story_error.empty() ? "unspecified persistence failure" :
						 zone_story_error.c_str());
		return character_delete_result::reconciliation_required;
	}
	return character_delete_result::deleted;
}
} // namespace

static void
delete_character_identity(const deleted_character &deleted, bool delete_locker,
			  [[maybe_unused]] sql_work guild_work,
			  std::function<void(character_delete_result)> done,
			  std::optional<kept_character_recovery_record> recovery = std::nullopt)
{
	// One writer job, so one transaction: a failure anywhere leaves the character's
	// rows, mapping and memory as they were, and loadable for a retry.
	std::vector<std::string> statements = {
		sql_format("UPDATE account_characters SET deleted_at = NOW() WHERE pid = %d AND "
			   "deleted_at IS NULL",
			   deleted.pid),
		sql_format("UPDATE frag_leaderboard SET deleted_at = NOW() WHERE pid = %d AND "
			   "deleted_at IS NULL",
			   deleted.pid),
		remove_all_locker_access_statement(deleted.name.c_str()),
	};
	if (recovery)
		statements.insert(
			statements.begin(),
			sql_format(
				"INSERT IGNORE INTO account_characters(account_name,pid,char_name,deleted_at) VALUES('%s',%d,'%s',NOW())",
				escape_str(recovery->owner.c_str()).c_str(), deleted.pid,
				escape_str(deleted.name.c_str()).c_str()));
	for (std::string &statement : remove_all_artifacts_sql(deleted.pid))
		statements.push_back(std::move(statement));

	if (delete_locker)
		statements.push_back(sql_delete_locker_statement(deleted.pid, 0));
	statements.push_back(sql_delete_ship_statement(deleted.name.c_str()));
	statements.push_back(sql_format("DELETE FROM player_data WHERE pid=%d", deleted.pid));
	if (!sql_read_work(
		    [statements, recovery, guild_work = std::move(guild_work)](
			    MYSQL *connection, sql_rows *) -> unsigned int
		    {
			    if (recovery)
				    if (const auto error = kept_character_recovery_release_guard(
						connection, *recovery))
					    return error;
			    if (guild_work)
				    if (const unsigned int error = guild_work(connection))
					    return error;
			    for (const std::string &statement : statements)
				    if (const unsigned int error =
						sql_execute(connection, statement))
					    return error;
			    return 0;
		    },
		    [deleted, done](bool ok, const sql_rows &)
		    {
			    if (!ok)
			    {
				    logit(LOG_DEBUG, "delete_character(): refused pid=%d",
					  deleted.pid);
				    done(character_delete_result::refused);
				    return;
			    }
			    // Runtime cleanup also forgets unplaced rows and their proof/snapshot.
			    done(forget_deleted_character(deleted));
		    },
		    recovery.has_value()))
		done(character_delete_result::refused);
}
void delete_character(P_char ch, bool delete_locker,
		      std::function<void(character_delete_result)> done)
{
	if (!done)
		done = [](character_delete_result) {};
	if (!ch || !GET_NAME(ch) || GET_PID(ch) <= 0)
	{
		done(character_delete_result::refused);
		return;
	}
	const deleted_character deleted{ GET_PID(ch), GET_NAME(ch),
					 GET_ASSOC(ch) ? static_cast<int>(GET_ASSOC(ch)->get_id()) :
							 0,
					 GET_FRAGS(ch) };
	sql_work guild_work;
	if (GET_ASSOC(ch))
	{
		auto guild_statements = GET_ASSOC(ch)->statements_without_member(ch);
		if (!guild_statements.empty())
		{
			guild_work =
				kingdom_guild_save_work(static_cast<int>(GET_ASSOC(ch)->get_id()),
							std::move(guild_statements));
			if (!guild_work)
			{
				done(character_delete_result::refused);
				return;
			}
		}
	}
	delete_character_identity(deleted, delete_locker, std::move(guild_work), std::move(done));
}

void delete_kept_character(const kept_character_recovery_record &record,
			   std::function<void(character_delete_result)> done)
{
	if (!kept_character_recovery_releasable(record))
	{
		done(character_delete_result::refused);
		return;
	}
	delete_character_identity({ record.pid, record.name, 0, 0 }, true, {}, std::move(done),
				  record);
}

#endif

void PurgeCorpseFile(P_obj corpse)
{
	if (!corpse || (corpse->type != ITEM_CORPSE) || !IS_SET(corpse->value[1], PC_CORPSE))
	{
		logit(LOG_DEBUG, "item not a corpse in PurgeCorpseFile");
		return;
	}

#ifndef _PFILE_
	// A corpse leaving the world during the boot restore keeps its saved row.
	if (!skip_corpse_save && corpse->action_description && corpse->value[CORPSE_SAVEID] &&
	    !queue_corpse_save(corpse, true))
		persistence_alert(AVATAR, "corpse", "remove", "none", "none", "queue_failed",
				  "save_id=%d", corpse->value[CORPSE_SAVEID]);
#endif
}

/*
 * following are functions that read data from disk (or process data read
 * from disk).  JAB
 */

ush_int getShort(char **buf)
{
	ush_int s;

	bcopy(*buf, &s, short_size);

	s = ((ush_int)s);
	*buf += short_size;

	return s;
}

uint getInt(char **buf)
{
	uint i;

	bcopy(*buf, &i, int_size);

	i = (i);
	*buf += int_size;

	return i;
}

long getLong(char **buf)
{
	long l;

	bcopy(*buf, &l, long_size);

	l = (l);
	*buf += long_size;

	return l;
}

unsigned long long getUnsignedLongLong(char **buf)
{
	unsigned long long l;

	bcopy(*buf, &l, sizeof(l));
	*buf += sizeof(l);

	return l;
}

char *getString(char **buf)
{
	int len;
	char *s;

	len = (int)GET_SHORT(*buf);
	if (len == 0)
		return 0;
	else
	{
		CREATE(s, char, (unsigned)(len + 1), MEM_TAG_STRING);
		// ADD_STRING stores a length and exactly that many bytes; it does not
		// append a terminator. Copy the framed payload rather than relying on an
		// unrelated zero byte after it (which is especially unsafe for old binary
		// spellbook markers that passed through the text-extra-description path).
		memcpy(s, *buf, (size_t)len);
		s[len] = '\0';
		*buf += len;
	}
	return s;
}

int restoreStatus(char *buf, P_char ch)
{
	/* Deprecated pfile fields.  The reads must stay: they advance the
	   save-file cursor for the fields that follow. */
	[[maybe_unused]] ::byte dummy_byte;
	[[maybe_unused]] long dummy_long;
	[[maybe_unused]] int dummy_int;
	char *start = buf, *str;
	int tmp, tmp2, i;
	unsigned short s; /*, dummy_short; */

	stat_vers = GET_BYTE(buf);

	if (stat_vers > (char)SAV_STATVERS)
	{
		logit(LOG_FILE, "Save file for %s status restore failed.", GET_NAME(ch));
		send_to_char(
			"Your character file is in a format which the game doesn't know how\r\n"
			"to load. Please log on with another character and talk to a God.\r\n",
			ch);
		return 0;
	}
	GET_NAME(ch) = GET_STRING(buf);

	ch->only.pc->pid = GET_INTE(buf);

	ch->only.pc->screen_length = (ubyte)GET_BYTE(buf);
	str = GET_STRING(buf);
#ifndef _PFILE_
	if (!str)
	{
		send_to_char(
			"How did you manage to nullify your password!??\r\nPlease contact a GOD!\r\n",
			ch);
		fprintf(stderr, "%s somehow managed to clear out his/her password field!\n",
			GET_NAME(ch));
		logit(LOG_FILE, "%s somehow managed to clear out his/her password field!",
		      GET_NAME(ch));
		return 0;
	}
#endif
	strcpy(ch->only.pc->pwd, str);
	FREE(str);
	ch->player.short_descr = GET_STRING(buf);
	ch->player.long_descr = GET_STRING(buf);
	ch->player.description = GET_STRING(buf);
	GET_TITLE(ch) = GET_STRING(buf);
	if (stat_vers < 33)
	{
		ch->player.m_class = 1 << (GET_INTE(buf) - 1);
		GET_INTE(buf);
	}
	else
		ch->player.m_class = GET_INTE(buf);
	if (stat_vers > 36)
		ch->player.secondary_class = GET_INTE(buf);
	if (stat_vers > 38)
		ch->player.spec = GET_BYTE(buf);

	if (IS_MULTICLASS_PC(ch) || ch->player.spec > MAX_SPEC)
	{
		ch->player.spec = 0;
	}

	GET_RACE(ch) = GET_BYTE(buf);
	GET_RACEWAR(ch) = GET_BYTE(buf);
	ch->player.level = GET_BYTE(buf);
	if (ch->player.level > MAXLVL)
		ch->player.level = 1;

	if (stat_vers < 33)
	{
		GET_BYTE(buf);
	}

	GET_SEX(ch) = GET_BYTE(buf);
	ch->player.weight = GET_SHORT(buf);
	ch->player.height = GET_SHORT(buf);
	GET_SIZE(ch) = GET_BYTE(buf);

	GET_HOME(ch) = GET_INTE(buf);
	GET_BIRTHPLACE(ch) = GET_INTE(buf);
	GET_ORIG_BIRTHPLACE(ch) = GET_INTE(buf);

	ch->player.time.birth = GET_LONG(buf);
	ch->player.time.played = GET_INTE(buf);
	ch->player.time.saved = GET_LONG(buf); /* last save time */
	ch->player.time.logon = time(0); /* set it */
	GET_SHORT(buf); //!!! oerm_aging
	for (i = 0; i < MAX_CIRCLE + 1; i++)
		ch->specials.undead_spell_slots[i] = GET_BYTE(buf);
	GET_INTE(buf); //!!! last_level

	for (i = 0; i < NUMB_PC_TIMERS; i++)
		ch->only.pc->pc_timer[i] = GET_LONG(buf);

	/* trophy stuff */
	//  ch->only.pc->trophy = NULL;
	//  if (!dead_trophy_pool)
	//    dead_trophy_pool = mm_create("TROPHY",
	//                                 sizeof(struct trophy_data),
	//                                 offsetof(struct trophy_data, next), 3);
	ZONE_TROPHY(ch) = NULL;

	if (stat_vers < 45)
	{
		// old trophy data
		tmp = GET_BYTE(buf);
		for (tmp2 = 0; tmp2 < tmp; tmp2++)
		{
			GET_INTE(buf);
			GET_INTE(buf);
			//    tr = (struct trophy_data *) mm_get(dead_trophy_pool);
			//    tr->vnum = GET_INTE(buf);
			//    tr->kills = GET_INTE(buf);
			//    tr->next = NULL;
			//    /* add it to the END */
			//    if (!ch->only.pc->trophy)
			//    {
			//      ch->only.pc->trophy = tr;
			//    }
			//    else
			//    {
			//      tr2 = ch->only.pc->trophy;
			//      while (tr2->next)
			//        tr2 = tr2->next;
			//      tr2->next = tr;
			//
		}
	}

	s = GET_SHORT(buf); /* number of tongues */
	for (tmp = 0; tmp < MAX(s, MAX_TONGUE); tmp++)
		if ((tmp < s) && (tmp < MAX_TONGUE))
		{
			/* valid language number was stored */
			GET_LANGUAGE(ch, tmp) = GET_BYTE(buf);
		}
		else
		{
			if (tmp < s)
			{
				/*
				 * MAX_TONGUE is smaller than saved version, so read and
				 * discard the extra bytes
				 */
				dummy_byte = GET_BYTE(buf);
			}
			else
			{
				/* number of languages has grown, make sure new ones are 0% */
				GET_LANGUAGE(ch, tmp) = 0;
			}
		}
	/* intro stuff */
	s = GET_SHORT(buf);
	for (tmp = 0; tmp < MAX(s, MAX_INTRO); tmp++)
	{
		if ((tmp < s) && (tmp < MAX_INTRO))
		{
			ch->only.pc->introd_list[tmp] = GET_INTE(buf);
			ch->only.pc->introd_times[tmp] = GET_LONG(buf);
		}
		else
		{
			if (tmp < s)
			{
				dummy_int = GET_INTE(buf);
				dummy_long = GET_LONG(buf);
			}
			else
			{
				ch->only.pc->introd_list[tmp] = 0;
				ch->only.pc->introd_times[tmp] = 0;
			}
		}
	}

	if (stat_vers > 37 && stat_vers < 40)
		for (tmp = 0; tmp < 100; tmp++)
		{
			ch->only.pc->learned_forged_list[tmp] = GET_INTE(buf);
		}
	if (stat_vers > 39)
		for (tmp = 0; tmp < MAX_FORGE_ITEMS; tmp++)
		{
			ch->only.pc->learned_forged_list[tmp] = GET_INTE(buf);
		}

	ch->base_stats.Str = (ubyte)GET_BYTE(buf);
	ch->base_stats.Dex = (ubyte)GET_BYTE(buf);
	ch->base_stats.Agi = (ubyte)GET_BYTE(buf);
	ch->base_stats.Con = (ubyte)GET_BYTE(buf);
	ch->base_stats.Pow = (ubyte)GET_BYTE(buf);
	ch->base_stats.Int = (ubyte)GET_BYTE(buf);
	ch->base_stats.Wis = (ubyte)GET_BYTE(buf);
	ch->base_stats.Cha = (ubyte)GET_BYTE(buf);
	ch->base_stats.Kar = (ubyte)GET_BYTE(buf);
	ch->base_stats.Luk = (ubyte)GET_BYTE(buf);
	ch->curr_stats = ch->base_stats;

	GET_MANA(ch) = GET_SHORT(buf);
	ch->points.base_mana = GET_SHORT(buf);
	GET_HIT(ch) = GET_SHORT(buf);
	if (GET_HIT(ch) < 0)
		GET_HIT(ch) = 0;
	ch->only.pc->spells_memmed[MAX_CIRCLE] = GET_BYTE(buf);
	ch->points.base_hit = GET_SHORT(buf);
	if (ch->points.base_hit < 1)
		ch->points.base_hit = 1;
	GET_VITALITY(ch) = GET_SHORT(buf);
	ch->points.base_vitality = GET_SHORT(buf);
	ch->points.base_ward = 0;
	ch->points.hit_reg = 0;
	ch->points.move_reg = 0;
	ch->points.mana_reg = 0;
	ch->points.ward_reg = 0;

	GET_COPPER(ch) = GET_INTE(buf);
	GET_SILVER(ch) = GET_INTE(buf);
	GET_GOLD(ch) = GET_INTE(buf);
	GET_PLATINUM(ch) = GET_INTE(buf);

	GET_EXP(ch) = GET_INTE(buf);
	//  ch->points.max_exp =
	GET_INTE(buf);
	GET_INTE(
		buf); // Legacy flat-file epic balance is parsed but SQL ledger state is authoritative.

	if (stat_vers >= 44)
	{
		ch->only.pc->epic_skill_points = GET_INTE(buf);
	}
	else
	{
		ch->only.pc->epic_skill_points = 0;
	}

	if (stat_vers > 46)
		ch->only.pc->skillpoints = GET_INTE(buf);

	if (stat_vers > 40)
		ch->only.pc->spell_bind_used = GET_INTE(buf);

	// quaffed_level
	if (stat_vers < 43)
		GET_INTE(buf);

	SET_POS(ch, POS_STANDING + STAT_NORMAL);
	ch->specials.act = GET_INTE(buf);
	ch->specials.act2 = GET_INTE(buf);
	REMOVE_BIT(ch->specials.act2, PLR2_WAIT);
	if (stat_vers < 35)
	{
		GET_INTE(buf);
		GET_INTE(buf);
	}
	ch->only.pc->vote = GET_INTE(buf);
	ch->specials.alignment = GET_INTE(buf);

	GET_INTE(buf); // orig_align field, not used anymore

	ch->only.pc->prestige = GET_SHORT(buf);
	if ((tmp = GET_SHORT(buf)) > 0)
	{
		ch->specials.guild = get_guild_from_id(tmp);
		if (GET_ASSOC(ch) == NULL)
		{
			clear_title(ch);
			send_to_char("\n&+CYour guild no longer seems to exist.&n\n\n", ch);
			// Reset guild bits.
			GET_A_BITS(ch) = 0;
			GET_INTE(buf);
			// Set time left guild to now
			GET_TIME_LEFT_GUILD(ch) = time(0);
			GET_LONG(buf);
			// Increment number of times left guild.
			GET_NB_LEFT_GUILD(ch) = GET_BYTE(buf) + 1;
		}
		// Load guild info
		else
		{
			GET_A_BITS(ch) = GET_INTE(buf);
			GET_TIME_LEFT_GUILD(ch) = GET_LONG(buf);
			GET_NB_LEFT_GUILD(ch) = GET_BYTE(buf);
		}
	}
	// Not in a guild.
	else
	{
		GET_ASSOC(ch) = NULL;
		GET_A_BITS(ch) = GET_INTE(buf);
		GET_TIME_LEFT_GUILD(ch) = GET_LONG(buf);
		GET_NB_LEFT_GUILD(ch) = GET_BYTE(buf);
	}

	if (stat_vers > 31)
		ch->only.pc->time_unspecced = GET_LONG(buf);
	else
		ch->only.pc->time_unspecced = 0;

	if (stat_vers <= 35)
		for (tmp = 0; tmp < 5; tmp++)
		{
			GET_BYTE(buf);
			GET_BYTE(buf);
		}

	if (stat_vers < 46)
	{
		ch->only.pc->frags = 0;
		GET_LONG(buf);
		ch->only.pc->oldfrags = 0;
		GET_LONG(buf);
	}
	else
	{
		ch->only.pc->frags = GET_LONG(buf);
		ch->only.pc->oldfrags = GET_LONG(buf);
	}

	if (stat_vers < 35)
	{
		GET_SHORT(buf);
		GET_SHORT(buf);
	}
	if (stat_vers < 34)
		GET_INTE(buf);
	if (stat_vers < 35)
		GET_INTE(buf);

	ch->only.pc->numb_gcmd = GET_INTE(buf);
	if (ch->only.pc->numb_gcmd)
	{
		CREATE(ch->only.pc->gcmd_arr, int, ch->only.pc->numb_gcmd, MEM_TAG_ARRAY);

		for (tmp = 0; tmp < ch->only.pc->numb_gcmd; tmp++)
			ch->only.pc->gcmd_arr[tmp] = GET_INTE(buf);
	}

	for (tmp = 0; tmp < MAX_COND; tmp++)
	{
		ch->specials.conditions[tmp] = GET_BYTE(buf);
		if ((ch->specials.conditions[tmp] < 0) && !IS_TRUSTED(ch))
			ch->specials.conditions[tmp] = 0;
	}

	// -Foo Remove hunger/thirst
	GET_COND(ch, FULL) = -1;
	GET_COND(ch, THIRST) = -1;
	if (stat_vers < 35)
		for (tmp = 0; tmp < MAX_PETS; tmp++)
			GET_INTE(buf);
	ch->only.pc->poofIn = GET_STRING(buf);
	ch->only.pc->poofOut = GET_STRING(buf);
	if (stat_vers > 10)
	{
		free(GET_STRING(buf));
		free(GET_STRING(buf));
	}
	ch->only.pc->echo_toggle = GET_BYTE(buf);
	ch->only.pc->prompt = GET_SHORT(buf);
	ch->only.pc->wiz_invis = GET_LONG(buf);
	GET_LONG(buf);
	ch->only.pc->wimpy = GET_SHORT(buf);
	ch->only.pc->aggressive = GET_SHORT(buf);

	ch->only.pc->highest_level = GET_BYTE(buf);

	/* Legacy bank values are parsed for format compatibility but are not authoritative. */
	GET_INTE(buf);
	GET_INTE(buf);
	GET_INTE(buf);
	GET_INTE(buf);

	ch->only.pc->numb_deaths = GET_LONG(buf);

	ch->specials.carry_weight = 0;
	ch->specials.carry_items = 0;

	ch->points.max_hit = 0;
	ch->points.max_mana = ch->points.base_mana + calculate_mana(ch);
	ch->points.max_vitality = vitality_limit(ch);

	// Legacy pfiles contain no accepted origin or replacement entitlement.
	ch->only.pc->quest_origin_room = 0;
	ch->only.pc->quest_replacement_due = 0;
	ch->only.pc->quest_reward_item_count = 0;
	if (stat_vers > 41)
	{
		ch->only.pc->quest_active = GET_INTE(buf);
		ch->only.pc->quest_mob_vnum = GET_INTE(buf);
		ch->only.pc->quest_type = GET_INTE(buf);
		ch->only.pc->quest_accomplished = GET_INTE(buf);
		ch->only.pc->quest_started = GET_INTE(buf);
		ch->only.pc->quest_zone_number = GET_INTE(buf);
		ch->only.pc->quest_giver = GET_INTE(buf);
		ch->only.pc->quest_level = GET_INTE(buf);
		ch->only.pc->quest_receiver = GET_INTE(buf);
		ch->only.pc->quest_shares_left = GET_INTE(buf);
		ch->only.pc->quest_kill_how_many = GET_INTE(buf);
		ch->only.pc->quest_kill_original = GET_INTE(buf);
		ch->only.pc->quest_map_room = GET_INTE(buf);
		ch->only.pc->quest_map_bought = GET_INTE(buf);
	}

	return (int)(buf - start);
}

#ifndef _PFILE_
int restoreAffects(char *buf, P_char ch)
{
	struct affected_type af;
	struct affected_type *previous_affects = ch->affected;
	char *start = buf;
	short count;
	long short_duration;
	::byte custom_messages = 0;
	char *wear_off_char = NULL;
	char *wear_off_room = NULL;

	if ((aff_vers = GET_BYTE(buf)) > (char)SAV_AFFVERS)
	{
		logit(LOG_FILE, "Save file for %s affects restore failed.", GET_NAME(ch));
		send_to_char(
			"Your character file is in a format which the game doesn't know how\r\n"
			"to load. Please log on with another character and talk to a God.\r\n",
			ch);
		return 0;
	}
	for (count = GET_SHORT(buf); count > 0; count--)
	{
		if (aff_vers > 4)
		{
			if (aff_vers > 5)
			{
				custom_messages = GET_BYTE(buf);
				if (custom_messages & 1)
					wear_off_char = GET_STRING(buf);
				if (custom_messages & 2)
					wear_off_room = GET_STRING(buf);
				af.type = GET_SHORT(buf);
			}
			else
			{
				af.type = GET_INTE(buf);
			}
			af.duration = GET_INTE(buf);
			af.flags = GET_SHORT(buf);
			af.modifier = GET_INTE(buf);
			af.location = GET_BYTE(buf);
			af.bitvector = GET_LONG(buf);
			af.bitvector2 = GET_LONG(buf);
			af.bitvector3 = GET_LONG(buf);
			af.bitvector4 = GET_LONG(buf);
			af.bitvector5 = GET_LONG(buf);
			/*af.bitvector6 = */ GET_LONG(buf);
			af.wear_off_message_index = 0;
			if (af.type == SKILL_DIAMOND_SOUL && af.location == APPLY_SAVING_PARA)
				af.wear_off_message_index = 1;

			if (aff_vers > 7)
			{
				af.level = GET_SHORT(buf);
			}
			else
			{
				af.level = GET_LEVEL(ch);
			}

			// Duration saved as seconds for short affects, but we want to store duration as pulses in game.
			if (aff_vers > 6 && IS_SET(af.flags, AFFTYPE_SHORT))
			{
				af.duration *= WAIT_SEC;
			}
		}
		else
		{
			af.type = GET_INTE(buf);
			af.duration = GET_SHORT(buf);
			af.modifier = GET_INTE(buf);
			af.location = GET_BYTE(buf);
			GET_INTE(buf); // loc2
			af.bitvector = GET_LONG(buf);
			af.bitvector2 = GET_LONG(buf);
			af.bitvector3 = GET_LONG(buf);
			af.bitvector4 = GET_LONG(buf);
			af.bitvector5 = GET_LONG(buf);
			af.wear_off_message_index = 0;
			af.flags = 0;
			if (aff_vers == 4)
			{
				/*af.bitvector6 = */ GET_LONG(buf);
				short_duration = GET_LONG(buf);
				if (short_duration > 0)
				{
					af.flags = AFFTYPE_SHORT;
					af.duration = short_duration;
				}
			}
		}
		if (custom_messages == 0)
		{
			if (af.type != SPELL_ETHEREAL_ALLIANCE)
				affect_to_char(ch, &af);
		}
		else
		{
			if (af.type != SPELL_ETHEREAL_ALLIANCE)
				affect_to_char_with_messages(ch, &af, wear_off_char, wear_off_room);
			if (wear_off_char)
				str_free(wear_off_char);
			if (wear_off_room)
				str_free(wear_off_room);
		}
		if (IS_POISON(af.type))
		{
			add_event(event_poison, PULSE_VIOLENCE * number(1, 5), ch, 0, 0, 0,
				  &af.type, sizeof(af.type));
		}
	}
	/* affect_to_char prepends; restore the saved order within the new prefix. */
	struct affected_type *restored = ch->affected;
	struct affected_type *ordered = previous_affects;
	while (restored != previous_affects)
	{
		struct affected_type *next = restored->next;
		restored->next = ordered;
		ordered = restored;
		restored = next;
	}
	ch->affected = ordered;
	affect_total(ch, FALSE);

	/*
	 * ok, some innate powers just set bits, so we need to reset those
	 */
	if (has_innate(ch, INNATE_INFERNAL_FURY))
		SET_BIT(ch->specials.affected_by, AFF_INFERNAL_FURY);
	if (has_innate(ch, INNATE_SNEAK))
		SET_BIT(ch->specials.affected_by, AFF_SNEAK);
	if (has_innate(ch, INNATE_FARSEE))
		SET_BIT(ch->specials.affected_by, AFF_FARSEE);
	if (has_innate(ch, INNATE_PROT_LIGHTNING))
		SET_BIT(ch->specials.affected_by2, AFF2_PROT_LIGHTNING);
	if (has_innate(ch, INNATE_PROT_FIRE))
		SET_BIT(ch->specials.affected_by, AFF_PROT_FIRE);
	if (has_innate(ch, INNATE_WATERBREATH))
		SET_BIT(ch->specials.affected_by, AFF_WATERBREATH);
	if (has_innate(ch, INNATE_INFRAVISION))
		SET_BIT(ch->specials.affected_by, AFF_INFRAVISION);
	if (has_innate(ch, INNATE_FLY))
		SET_BIT(ch->specials.affected_by, AFF_FLY);
	if (has_innate(ch, INNATE_HASTE))
		SET_BIT(ch->specials.affected_by, AFF_HASTE);
	if (has_innate(ch, INNATE_ULTRAVISION))
		SET_BIT(ch->specials.affected_by2, AFF2_ULTRAVISION);
	if (has_innate(ch, INNATE_ANTI_GOOD))
	{
		SET_BIT(ch->specials.affected_by, AFF_PROTECT_GOOD);
		SET_BIT(ch->specials.affected_by2, AFF2_DETECT_GOOD);
	}
	if (has_innate(ch, INNATE_ANTI_EVIL))
	{
		SET_BIT(ch->specials.affected_by, AFF_PROTECT_EVIL);
		SET_BIT(ch->specials.affected_by2, AFF2_DETECT_EVIL);
		/* paladin innate soulshield at 51st */
#if 0
    if ((GET_CLASS(ch) == CLASS_PALADIN) && (GET_ALIGNMENT(ch) > 950) &&
        (GET_LEVEL(ch) > 50))
      SET_BIT(ch->specials.affected_by2, AFF2_SOULSHIELD);
#endif
	}
	if (has_innate(ch, INNATE_VAMPIRIC_TOUCH))
		SET_BIT(ch->specials.affected_by2, AFF2_VAMPIRIC_TOUCH);
	if (has_innate(ch, INNATE_DAUNTLESS))
		SET_BIT(ch->specials.affected_by4, AFF4_NOFEAR);
	if (has_innate(ch, INNATE_BLUR))
		SET_BIT(ch->specials.affected_by3, AFF3_BLUR);

	return (int)(buf - start);
}
#endif

int restoreSkills(char *buf, P_char ch, int maxnum)
{
	char *start = buf;
	int i, n;

	skill_vers = GET_BYTE(buf);
	if (skill_vers > (char)SAV_SKILLVERS)
	{
		logit(LOG_FILE, "Save file for %s skills restore failed.", GET_NAME(ch));
		send_to_char(
			"Your character file is in a format which the game doesn't know how\r\n"
			"to load. Please log on with another character and talk to a God.\r\n",
			ch);
		return 0;
	}
	n = (int)GET_INTE(buf);
	if (n > maxnum)
	{
		logit(LOG_FILE, "Not all %s skills could be loaded.", GET_NAME(ch));
		send_to_char(
			"Not all your skills could be loaded. Please report this to a God.\r\n",
			ch);
	}
	/*
	 * Allow memorized spells and skill usages to be saved. -DCL
	 */

	for (i = 0; i < maxnum; i++)
	{
		if (i < n)
		{
			ch->only.pc->skills[i].learned = GET_BYTE(buf);
			ch->only.pc->skills[i].taught = GET_BYTE(buf);
			GET_BYTE(buf);
		}
		else
		{
			ch->only.pc->skills[i].learned = 0;
			ch->only.pc->skills[i].taught = 0;
		}
	}

	do
	{
		n = GET_INTE(buf);
	} while (n != 0);

	n = (int)GET_SHORT(buf);
	if (n > MAX_SKILL_USAGE)
	{
		logit(LOG_FILE, "Not all %s skill usages could be loaded.", GET_NAME(ch));
		send_to_char("Not all your skill usages could be loaded. Please report a God.\r\n",
			     ch);
	}
	for (i = 0; i < MAX_SKILL_USAGE; i++)
	{
		if (i < n)
		{
			GET_LONG(buf);
			GET_BYTE(buf);
		}
	}
	return (int)(buf - start);
}

/* Restore witness record  */
#ifndef _PFILE_
int restoreWitness(char *buf, P_char ch)
{
	char *start = buf;
	int count;

	if ((witness_vers = GET_BYTE(buf)) > (char)SAV_WTNSVERS)
	{
witnessed_fail:
		logit(LOG_FILE, "Save file for %s witness restore failed.", GET_NAME(ch));
		send_to_char(
			"Your witness record is munged. Please log on with another character and talk to a God.\r\n",
			ch);
		return 0;
	}
	count = GET_INTE(buf);
	if (count)
		goto witnessed_fail;

	return (int)(buf - start);
}

/*
 * -1 = char doesn't exist -2 = problem reading file other = save type
 */

/*
 * -1 = char doesn't exist -2 = problem reading file other = save type
 */
#endif
int restoreCharOnly(P_char ch, char *name)
{
	FILE *f;

	[[maybe_unused]] struct stat statbuf;

#ifndef _PFILE_
	char buff[SAV_MAXSIZE];
	char *buf;
	int skill_off, affect_off, surname = 0;
	/* Header offset read to advance the cursor; only skill_off is verified. */
	[[maybe_unused]] int item_off;
#else
	int surname = 0;
#endif
	int start, size, csize, type, room;
	int witness_off = 0; /* read, and used, from SAV_WTNSVERS on */
	char Gbuf1[MAX_STRING_LENGTH];
	char b_savevers;

	if (!name || !ch)
	{
		return -1;
	}
	// A loaded character is in no room (see player_load_materialize()), a failed one too:
	// the staff pfile commands take ch from mm_get(), whose zeroed in_room is a real room,
	// and free it either way.
	ch->in_room = NOWHERE;

	strcpy(buff, name);
	for (buf = buff; *buf; buf++)
	{
		*buf = LOWER(*buf);
	}
	buf = buff;
	checked_snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/%c/%s", SAVE_DIR, *buff, buff);
//  logit(LOG_FILE, "%s is the pfile string!", Gbuf1);
#ifndef _PFILE_
	if (stat(Gbuf1, &statbuf) != 0)
	{
		snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/%c/%s", SAVE_DIR, *buff, name);
		if (stat(Gbuf1, &statbuf) != 0)
			return -1;
	}
#endif
	f = fopen(Gbuf1, "r");
	if (!f)
		return -2;
	size = fread(buf, 1, SAV_MAXSIZE, f);
	fclose(f);
	if (size < 4)
	{
		logit(LOG_FILE, "Warning: Save file less than 4 bytes.");
		fprintf(stderr, "Problem restoring save file of: %s\n", name);
		logit(LOG_FILE, "Problem restoring save file of %s.", name);
		send_to_char(
			"There is something wrong with your save file!  Please talk to a God.\r\n",
			ch);
		return -2;
	}
	/* TASFALEN */

	b_savevers = GET_BYTE(buf);

	/*  if (GET_BYTE(buf) != (char) SAV_SAVEVERS) {
	   logit(LOG_FILE, "Save file of %s is in an older format.", name);
	   send_to_char(
	   "Your character file is in an old format which the game doesn't know how\r\n"
	   "to load.  Please log on with another character and talk to a God.\r\n",
	   ch);
	   return -2;
	   }
	 */

	/* end TASFALEN */

	// Read the type sizes from the save file
	int saved_short_size = GET_BYTE(buf);
	int saved_int_size = GET_BYTE(buf);
	int saved_long_size = GET_BYTE(buf);

	logit(LOG_FILE,
	      "restoreCharacter: %s - saved sizes: short=%d int=%d long=%d, current sizes: short=%d int=%d long=%d",
	      name, saved_short_size, saved_int_size, saved_long_size, short_size, int_size,
	      long_size);

	if ((saved_short_size != short_size) || (saved_int_size != int_size) ||
	    (saved_long_size != long_size))
	{
		logit(LOG_FILE, "Save file of %s has mismatched architecture.", name);
		send_to_char(
			"Your character file was created on a machine of a different architecture\r\n"
			"type than the current one; loading such a file is not yet supported.\r\n"
			"Please talk to a God.\r\n",
			ch);
		return -2;
	}
	if (size < static_cast<int>(5 * int_size + 5 * sizeof(char) + long_size))
	{
		logit(LOG_FILE, "Warning: Save file is only %d bytes.", size);
		fprintf(stderr, "Problem restoring save file of: %s\n", name);
		logit(LOG_FILE, "Problem restoring save file of %s.", name);
		send_to_char(
			"There is something wrong with your save file!  Please talk to a God.\r\n",
			ch);
		return -2;
	}
	type = (int)GET_BYTE(buf);
	skill_off = GET_INTE(buf);

	if (b_savevers >= (char)SAV_WTNSVERS) /* no witness record save in file */
		witness_off = GET_INTE(buf); /* TASFALEN */

	affect_off = GET_INTE(buf);
	item_off = GET_INTE(buf);
	csize = GET_INTE(buf);
	if (size != csize)
	{
		logit(LOG_FILE, "Warning: file size %d doesn't match csize %d.", size, csize);
		fprintf(stderr, "Problem restoring save file of: %s\n", name);
		logit(LOG_FILE, "Problem restoring save file of %s.", name);
		send_to_char(
			"There is something wrong with your save file!  Please talk to a God.\r\n",
			ch);
		return -2;
	}
	if (b_savevers > 4)
		surname = GET_INTE(buf);
	ch->specials.act3 = surname;

	room = GET_INTE(buf); /*
	                       * virtual room they saved/rented in
	                       */
	// was_in_room is the room it comes back to. The pfile tool has no world to look the room
	// up in.
	ch->specials.was_in_room = room;
#ifndef _PFILE_
	const int locker_room = real_room(room);
	if (locker_room != NOWHERE && IS_ROOM(locker_room, ROOM_LOCKER))
	{
		int exit_room = NOWHERE;

		if (world[locker_room].dir_option[0] &&
		    world[locker_room].dir_option[0]->to_room != NOWHERE)
			exit_room = world[locker_room].dir_option[0]->to_room;
		else if (GET_HOME(ch))
		{
			int home = real_room(GET_HOME(ch));
			if (home != NOWHERE)
				exit_room = home;
		}

		if (exit_room == NOWHERE && GET_BIRTHPLACE(ch))
		{
			int birth = real_room(GET_BIRTHPLACE(ch));
			if (birth != NOWHERE)
				exit_room = birth;
		}

		if (exit_room != NOWHERE)
		{
			logit(LOG_DEBUG,
			      "restoreCharacter: redirecting %s out of locker room %d(%s) to %d(%s)",
			      name, locker_room,
			      (world[locker_room].name) ? world[locker_room].name : "<unnamed>",
			      exit_room,
			      (world[exit_room].name) ? world[exit_room].name : "<unnamed>");
			ch->specials.was_in_room = world[exit_room].number;
		}
	}
#endif

	GET_LONG(buf);
	start = (int)(buf - buff);
	int bytes_read_by_restoreStatus = restoreStatus(buf, ch);
	int expected_skill_off = start + bytes_read_by_restoreStatus;

	logit(LOG_FILE,
	      "restoreStatus debug: %s - start=%d, bytes_read=%d, expected_skill_off=%d, actual_skill_off=%d",
	      name, start, bytes_read_by_restoreStatus, expected_skill_off, skill_off);

	if (expected_skill_off != skill_off)
	{
		logit(LOG_FILE, "Warning: restoreStatus() not match offset. Difference: %d bytes",
		      skill_off - expected_skill_off);
		fprintf(stderr, "Problem restoring save file of: %s\n", name);
		logit(LOG_FILE, "Problem restoring save file of %s.", name);
		send_to_char(
			"There is something wrong with your save file!  Please talk to a God.\r\n",
			ch);
		return -2;
	}
	if (type == 4) /*
	                * return from death, flaked out. JAB
	                */
		SET_POS(ch, POS_PRONE + STAT_SLEEPING);

	/* TASFALEN */

	if (b_savevers < (char)SAV_WTNSVERS)
	{ /* no witness record save in file */

		if ((restoreSkills(buff + skill_off, ch, MAX_SKILLS) + skill_off) != affect_off)
		{
			logit(LOG_FILE, "Warning: restoreSkills() not match offset.");
			fprintf(stderr, "Problem restoring save file of: %s\n", name);
			logit(LOG_FILE, "Problem restoring save file of %s.", name);
			send_to_char(
				"There is something wrong with your save file!  Please talk to a God.\r\n",
				ch);
			return -2;
		}
	}
	else
	{
		if ((restoreSkills(buff + skill_off, ch, MAX_SKILLS) + skill_off) != witness_off)
		{
			logit(LOG_FILE, "Warning: restoreSkills() not match offset.");
			fprintf(stderr, "Problem restoring save file of: %s\n", name);
			logit(LOG_FILE, "Problem restoring save file of %s.", name);
			send_to_char(
				"There is something wrong with your save file!  Please talk to a God.\r\n",
				ch);
			return -2;
		}
#ifndef _PFILE_
		if ((restoreWitness(buff + witness_off, ch) + witness_off) != affect_off)
		{
			logit(LOG_FILE, "Warning: restoreWitness() not match offset.");
			fprintf(stderr, "Problem restoring save file of: %s\n", name);
			logit(LOG_FILE, "Problem restoring save file of %s.", name);
			send_to_char(
				"There is something wrong with your save file!  Please talk to a God.\r\n",
				ch);
			return -2;
		}
#endif
	}
	/* end TASFALEN */

	return type;
}

P_obj restoreObjects(char *buf, P_char ch, int not_room)
{
	P_obj obj, c_obj = NULL;
	bool dummy_obj;
	::byte o_f_flag;
	/* Deprecated item-format field; the read advances the cursor. */
	[[maybe_unused]] ::byte dummy_byte;
	int tmp, count, i, loc, obj_count = 0, V_num, i_count;
	struct extra_descr_data *t_desc;
	static struct obj_data d_obj; // dummy object
	ulong o_u_flag;
	P_obj root_obj = NULL;
	// Each open list retains its container and nearest surviving parent.
	std::vector<std::pair<P_obj, P_obj>> containers;

	// Place only complete subtrees: cached saved weights must not decide nesting.
	auto place_object = [&](P_obj item, P_obj parent)
	{
#ifdef _PFILE_
		if (parent)
		{
			item->loc_p = LOC_INSIDE;
			item->loc.inside = parent;
		}
		obj_to_char(item, ch);
#else
		if (IS_SET(item->extra_flags, ITEM_PROCLIB) &&
		    (NULL == get_scheduled(item, proclib_obj_event)))
			add_event(proclib_obj_event, PULSE_MOBILE + number(-4, 4), NULL, NULL, item,
				  0, NULL, 0);

		if (parent &&
		    (parent->type == ITEM_QUIVER || !ch ||
		     GET_OBJ_WEIGHT(item) + container_total_weight(parent) <= parent->value[0]))
			obj_to_obj_at_end(item, parent);
		else if (ch)
			obj_to_char_at_end(item, ch);
		else
		{
			obj_to_room(item, corpse_room);
			if (not_room && item->type != ITEM_CORPSE)
				writeSavedItem(item);
		}
#endif
	};

	obj_vers = (int)GET_BYTE(buf);
	if (obj_vers > SAV_ITEMVERS)
	{
		if (ch)
		{
			logit(LOG_FILE, "Item save versions don't match (%d, %d) for %s.", obj_vers,
			      SAV_ITEMVERS, GET_NAME(ch));
			send_to_char(
				"Your objects are in a format which the game doesn't know how\r\n"
				"to load. Please log on with another character and talk to a God.\r\n",
				ch);
		}
		else
		{
			logit(LOG_FILE, "Item save versions don't match (%d, %d) for pcorpse.",
			      obj_vers, SAV_ITEMVERS);
		}
		return 0;
	}

	count = GET_INTE(buf);

	/* hack to show its a saved item. Log for debugging */
	if (!ch && not_room == 2)
		logit(LOG_OBJ, "Count is %d.", count);

	/*
	 * due to vast changes, much easier to start fresh with version 5
	 */

	for (;;)
	{
		dummy_obj = FALSE;
		o_u_flag = 0;
		loc = 0;
		i_count = 1;
		o_f_flag = GET_BYTE(buf);

		if (o_f_flag & O_F_EOL)
		{
			if (containers.empty())
			{ /*
			   * end of the whole list
			   */
				if (obj_count != count)
					return NULL;
				else if (ch)
				{
					/*
					 * ok, simplest hack to make sure carried weight
					 * is correct, have to do this because obj_to_obj
					 * does not correctly updated carried weight (and
					 * would be ugly to fix).  JAB
					 */
					GET_CARRYING_W(ch) = 0;
					for (obj = ch->carrying; obj; obj = obj->next_content)
						GET_CARRYING_W(ch) +=
							encumbrance_weight(GET_OBJ_WEIGHT(obj));
				}
				return root_obj ? root_obj : (P_obj)1;
			}
			obj = containers.back().first;
			c_obj = containers.back().second;
			containers.pop_back();
			if (obj)
			{
				recalc_container_weight(obj);
				place_object(obj, c_obj);
			}

			continue;
		}

		V_num = GET_INTE(buf);

		obj = read_object(V_num, VIRTUAL);

		if (!obj)
		{
			logit(LOG_OBJ, "Could not load object #%d for %s.", V_num,
			      (ch) ? GET_NAME(ch) : "pcorpse");
			obj = &d_obj;
			bzero(obj, sizeof(struct obj_data));
			dummy_obj = TRUE;
		}

		obj->g_key = 1;

		if (!root_obj)
			root_obj = obj;

		obj->craftsmanship = GET_SHORT(buf);
		obj->condition = GET_SHORT(buf);
		if (obj_vers >= 36 && (o_f_flag & O_F_UID))
		{
			unsigned long long saved_uid = GET_ULL(buf);

			obj->obj_uid = (unsigned long)saved_uid;
			if (obj->obj_uid >= next_obj_uid)
				next_obj_uid = obj->obj_uid + 1;
		}
		if (o_f_flag & O_F_WORN)
		{
			loc = GET_BYTE(buf);
			if (!dummy_obj && (loc > 0))
				save_equip[loc - 1] = obj;
		}

		if (o_f_flag & O_F_COUNT)
			i_count = GET_SHORT(buf);

		if (o_f_flag & O_F_AFFECTS)
		{
			tmp = GET_BYTE(buf);
			while (tmp--)
			{
				[[maybe_unused]] int time = GET_INTE(buf);
				sh_int type = GET_SHORT(buf);
				[[maybe_unused]] sh_int data = GET_SHORT(buf);
				[[maybe_unused]] ulong extra2 = GET_INTE(buf);
				if (type == TAG_ALTERED_EXTRA2)
					continue;
#ifndef _PFILE_
				if (extra2)
					set_obj_affected_extra(obj, time, type, data, extra2);
				else
					set_obj_affected(obj, time, type, data);
#endif
			}
		}

		if (o_f_flag & O_F_UNIQUE)
		{
			o_u_flag = GET_INTE(buf);
			obj->str_mask = (o_u_flag & (O_U_KEYS | O_U_DESC1 | O_U_DESC2 | O_U_DESC3));

			if (obj->str_mask)
			{
				if (o_u_flag & O_U_KEYS)
					obj->name = GET_STRING(buf);
				if (o_u_flag & O_U_DESC1)
					obj->description = GET_STRING(buf);
				if (o_u_flag & O_U_DESC2)
					obj->short_description = GET_STRING(buf);
				if (o_u_flag & O_U_DESC3)
					obj->action_description = GET_STRING(buf);
			}
			if (o_u_flag & O_U_EDESC)
			{
				// note:  this mask is ONLY used for writing and restoring the object.
				//   "normal" objects allocate seperate memory for extra descs already
				obj->str_mask |= STRUNG_EDESC;

				struct extra_descr_data *ed, *next_one;
				for (ed = obj->ex_description; ed; ed = next_one)
				{
					next_one = ed->next;
					if (ed->keyword)
						str_free(ed->keyword);
					if (ed->description)
						str_free(ed->description);
					FREE(ed);
				}
				obj->ex_description = NULL;
				int nDescs = GET_SHORT(buf);
				bool origin_seen = false;
				struct extra_descr_data **lastOne = &(obj->ex_description);
				while (*lastOne)
					lastOne = &((*lastOne)->next);
				while (nDescs--)
				{
					CREATE(ed, extra_descr_data, 1, MEM_TAG_EXDESCD);
					ed->next = NULL;
					char *keyword_start = buf;
					ed->keyword = GET_STRING(buf);
					const size_t keyword_bytes =
						buf - keyword_start - short_size;
					char *description_start = buf;
					ed->description = GET_STRING(buf);
					const size_t description_bytes =
						buf - description_start - short_size;
					int origin = 0;
					const auto origin_status = sql_decode_named_set_origin(
						ed->keyword ? std::string_view(ed->keyword,
									       keyword_bytes) :
							      std::string_view(),
						ed->description ?
							std::string_view(ed->description,
									 description_bytes) :
							std::string_view(),
						&origin);
					if (origin_status ==
						    sql_named_set_origin_decode_status::invalid ||
					    (origin_status ==
						     sql_named_set_origin_decode_status::decoded &&
					     origin_seen))
					{
						logit(LOG_FILE,
						      "restoreObjects: invalid named set origin for item %d; restore refused",
						      V_num);
						if (ed->keyword)
							str_free(ed->keyword);
						if (ed->description)
							str_free(ed->description);
						FREE(ed);
						if (!dummy_obj)
							extract_obj(obj, FALSE);
						for (const auto &container : containers)
							if (container.first)
								extract_obj(container.first, FALSE);
						return nullptr;
					}
					origin_seen =
						origin_seen ||
						origin_status ==
							sql_named_set_origin_decode_status::decoded;
					if (sql_item_extra_descr_is_spellbook_marker(ed->keyword))
					{
						// Old flatfiles could put the binary native marker through
						// ADD_STRING. Discard that unsafe/truncated copy; O_F_SPELLBOOK
						// carries the authoritative bitmap when one is available.
						logit(LOG_DEBUG,
						      "restoreObjects: ignored legacy flatfile spellbook marker in O_U_EDESC");
						if (ed->keyword)
							str_free(ed->keyword);
						if (ed->description)
							str_free(ed->description);
						FREE(ed);
						continue;
					}
					*lastOne = ed;
					lastOne = &(ed->next);
				}
			}
			if (o_u_flag & O_U_VAL0)
				obj->value[0] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL1)
				obj->value[1] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL2)
				obj->value[2] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL3)
				obj->value[3] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL4)
				obj->value[4] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL5)
				obj->value[5] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL6)
				obj->value[6] = GET_INTE(buf);
			if (o_u_flag & O_U_VAL7)
				obj->value[7] = GET_INTE(buf);

			if (o_u_flag & O_U_TIMER)
			{
				for (i = 0; i < 4; i++)
				{
					obj->timer[i] = static_cast<int32_t>(GET_INTE(buf));
				}
			}

			if (o_u_flag & O_U_TRAP)
			{
				obj->trap_eff = GET_SHORT(buf);
				obj->trap_dam = GET_SHORT(buf);
				obj->trap_charge = GET_SHORT(buf);
				obj->trap_level = GET_SHORT(buf);
			}
			if (o_u_flag & O_U_TYPE)
			{
				obj->type = GET_BYTE(buf);
			}
			if (o_u_flag & O_U_WEAR)
			{
				obj->wear_flags = GET_INTE(buf);
			}
			if (o_u_flag & O_U_EXTRA)
			{
				obj->extra_flags = GET_INTE(buf);
			}
			if (o_u_flag & O_U_ANTI)
			{
				obj->anti_flags = GET_INTE(buf);
			}
			if (o_u_flag & O_U_ANTI2)
			{
				obj->anti2_flags = GET_INTE(buf);
			}
			if (o_u_flag & O_U_EXTRA2)
			{
				obj->extra2_flags = GET_INTE(buf);
				if (obj->prototype_unique_equipped)
					SET_BIT(obj->extra2_flags, ITEM2_UNIQUE_EQUIPPED);
			}
			if (o_u_flag & O_U_WEIGHT)
			{
				obj->weight = GET_INTE(buf);
			}
			if (o_u_flag & O_U_MATERIAL)
			{
				obj->material = GET_BYTE(buf);
			}
			if (o_u_flag & O_U_COST)
			{
				obj->cost = GET_INTE(buf);
			}
			if (o_u_flag & O_U_BV1)
			{
				obj->bitvector = GET_LONG(buf);
			}
			if (o_u_flag & O_U_BV2)
			{
				obj->bitvector2 = GET_LONG(buf);
			}
			if (o_u_flag & O_U_BV3)
			{
				obj->bitvector3 = GET_LONG(buf);
			}
			if (o_u_flag & O_U_BV4)
			{
				obj->bitvector4 = GET_LONG(buf);
			}
			if (o_u_flag & O_U_BV5)
			{
				obj->bitvector5 = GET_LONG(buf);
			}
			if (o_u_flag & O_U_AFFS)
			{
				for (i = 0; i < MAX_OBJ_AFFECT; i++)
				{
					obj->affected[i].location = GET_BYTE(buf);
					obj->affected[i].modifier = GET_BYTE(buf);
				}
			}
			if (o_f_flag & O_F_SPELLBOOK)
			{
				if (obj->type == ITEM_SPELLBOOK)
				{
					const unsigned int stored_bytes =
						static_cast<unsigned int>(GET_INTE(buf));
					const unsigned int bitmap_bytes =
						static_cast<unsigned int>((MAX_SKILLS / 8) + 1);

					if (stored_bytes)
					{ /*
					   * create fake spell description
					   * thing
					   */
						CREATE(t_desc, extra_descr_data, 1,
						       MEM_TAG_EXDESCD);

						t_desc->next = obj->ex_description;
						obj->ex_description = t_desc;
						t_desc->keyword = str_dup("\03\01\03");
						CREATE(t_desc->description, char,
						       ((MAX_SKILLS / 8) + 1), MEM_TAG_STRING);
						SET_BIT(obj->str_mask, STRUNG_EDESC);

						if (stored_bytes > bitmap_bytes)
							logit(LOG_DEBUG,
							      "restoreObjects: oversized spellbook bitmap (%u); truncating to %u bytes",
							      stored_bytes, bitmap_bytes);
						for (unsigned int offset = 0; offset < stored_bytes;
						     ++offset)
						{
							const char stored_byte = GET_BYTE(buf);
							if (offset < bitmap_bytes)
								t_desc->description[offset] =
									stored_byte;
						}
						for (unsigned int offset = stored_bytes;
						     offset < bitmap_bytes; ++offset)
							t_desc->description[offset] = 0;
					}
				}
				else
				{ /*
				   * was causing some silly things before..
				   * but now fixed: if item _was_ spellbook
				   * and had desc, will have no longer.
				   */
					const unsigned int stored_bytes =
						static_cast<unsigned int>(GET_INTE(buf));
					for (unsigned int offset = 0; offset < stored_bytes;
					     ++offset)
					{
						dummy_byte = GET_BYTE(buf);
					}
				}
			}
		}

		obj_count += i_count;

		/* Auto-fix corrupted spellbooks: pages consumed but no spell data stored. */
		if (obj->type == ITEM_SPELLBOOK && obj->value[3] > 0 &&
		    !find_spell_description(obj))
		{
			logit(LOG_DEBUG,
			      "restoreObjects: auto-fixed corrupted spellbook vnum %d (reset %d used pages)",
			      obj_index[obj->R_num].virtual_number, obj->value[3]);
			obj->value[3] = 0;
		}

		if (!dummy_obj)
		{
			do
			{
				normalize_legacy_trap(obj, OBJ_VNUM(obj));
				if (!(o_f_flag & O_F_CONTAINS))
				{
					recalc_container_weight(obj);
					place_object(obj, c_obj);
				}
				if (--i_count)
					obj = read_object(V_num, VIRTUAL);
			} while (i_count);
		}
		if (o_f_flag & O_F_CONTAINS)
		{
			containers.emplace_back(dummy_obj ? nullptr : obj, c_obj);
			if (!dummy_obj)
				c_obj = obj;
		}
	}

	if (ch)
	{
		/*
		 * ok, simplest hack to make sure carried weight is correct, have
		 * to do this because obj_to_obj does not correctly updated
		 * carried weight (and would be ugly to fix).  JAB
		 */

		GET_CARRYING_W(ch) = 0;
		for (obj = ch->carrying; obj; obj = obj->next_content)
			GET_CARRYING_W(ch) += encumbrance_weight(GET_OBJ_WEIGHT(obj));
	}

	return root_obj ? root_obj : (P_obj)1;
}

/* this function loads *one* object from a char buffer.
  if it is a container, any possible contents will *not* be loaded */
P_obj read_one_object(char *read_buf)
{
	char *buf = read_buf;
	P_obj obj;
	::byte o_f_flag;
	/* Deprecated item-format fields; the reads advance the cursor. */
	[[maybe_unused]] ::byte dummy_byte;
	[[maybe_unused]] int count;
	int tmp, V_num, i_count;
	struct extra_descr_data *t_desc;
	ulong o_u_flag;

	obj_vers = (int)GET_BYTE(buf);
	if (obj_vers > SAV_ITEMVERS)
	{
		logit(LOG_DEBUG, "read_one_object(): invalid item save version! (%d, %d)", obj_vers,
		      SAV_ITEMVERS);
		return NULL;
	}

	count = GET_INTE(buf);

	o_f_flag = GET_BYTE(buf);
	o_u_flag = 0;
	i_count = 1;

	if (o_f_flag & O_F_EOL)
	{
		logit(LOG_DEBUG, "read_one_object(): premature end of object string.");
		return NULL;
	}

	V_num = GET_INTE(buf);
	obj = read_object(V_num, VIRTUAL);

	if (!obj)
	{
		logit(LOG_DEBUG, "read_one_object(): could not load object %d\n", V_num);
		return NULL;
	}

	obj->g_key = 1;
	obj->craftsmanship = GET_SHORT(buf);
	obj->condition = GET_SHORT(buf);

	if (obj_vers >= 36 && (o_f_flag & O_F_UID))
	{
		unsigned long long saved_uid = GET_ULL(buf);

		obj->obj_uid = (unsigned long)saved_uid;
		if (obj->obj_uid >= next_obj_uid)
			next_obj_uid = obj->obj_uid + 1;
	}

	if (o_f_flag & O_F_COUNT)
		i_count = GET_SHORT(buf);

	if (i_count != 1)
	{
		logit(LOG_DEBUG, "read_one_object(): object i_count != 1\n");
		return NULL;
	}

	if (o_f_flag & O_F_AFFECTS)
	{
		tmp = GET_BYTE(buf);
		while (tmp--)
		{
			[[maybe_unused]] int time = GET_INTE(buf);
			sh_int type = GET_SHORT(buf);
			[[maybe_unused]] sh_int data = GET_SHORT(buf);
			[[maybe_unused]] ulong extra2 = GET_INTE(buf);

			if (type == TAG_ALTERED_EXTRA2)
				continue;

#ifndef _PFILE_
			if (extra2)
				set_obj_affected_extra(obj, time, type, data, extra2);
			else
				set_obj_affected(obj, time, type, data);
#endif
		}
	}

	if (o_f_flag & O_F_UNIQUE)
	{
		o_u_flag = GET_INTE(buf);
		obj->str_mask = (o_u_flag & (O_U_KEYS | O_U_DESC1 | O_U_DESC2 | O_U_DESC3));

		if (obj->str_mask)
		{
			if (o_u_flag & O_U_KEYS)
				obj->name = GET_STRING(buf);
			if (o_u_flag & O_U_DESC1)
				obj->description = GET_STRING(buf);
			if (o_u_flag & O_U_DESC2)
				obj->short_description = GET_STRING(buf);
			if (o_u_flag & O_U_DESC3)
				obj->action_description = GET_STRING(buf);
		}
		if (o_u_flag & O_U_EDESC)
		{
			// note:  this mask is ONLY used for writing and restoring the object.
			//   "normal" objects allocate seperate memory for extra descs already
			obj->str_mask |= STRUNG_EDESC;

			struct extra_descr_data *ed, *next_one;
			for (ed = obj->ex_description; ed; ed = next_one)
			{
				next_one = ed->next;
				if (ed->keyword)
					str_free(ed->keyword);
				if (ed->description)
					str_free(ed->description);
				FREE(ed);
			}
			obj->ex_description = NULL;
			int nDescs = GET_SHORT(buf);
			bool origin_seen = false;
			struct extra_descr_data **lastOne = &(obj->ex_description);
			while (*lastOne)
				lastOne = &((*lastOne)->next);
			while (nDescs--)
			{
				CREATE(ed, extra_descr_data, 1, MEM_TAG_EXDESCD);
				ed->next = NULL;
				char *keyword_start = buf;
				ed->keyword = GET_STRING(buf);
				const size_t keyword_bytes = buf - keyword_start - short_size;
				char *description_start = buf;
				ed->description = GET_STRING(buf);
				const size_t description_bytes =
					buf - description_start - short_size;
				int origin = 0;
				const auto origin_status = sql_decode_named_set_origin(
					ed->keyword ? std::string_view(ed->keyword, keyword_bytes) :
						      std::string_view(),
					ed->description ? std::string_view(ed->description,
									   description_bytes) :
							  std::string_view(),
					&origin);
				if (origin_status == sql_named_set_origin_decode_status::invalid ||
				    (origin_status == sql_named_set_origin_decode_status::decoded &&
				     origin_seen))
				{
					logit(LOG_FILE,
					      "read_one_object: invalid named set origin for item %d; restore refused",
					      V_num);
					if (ed->keyword)
						str_free(ed->keyword);
					if (ed->description)
						str_free(ed->description);
					FREE(ed);
					extract_obj(obj, FALSE);
					return nullptr;
				}
				origin_seen = origin_seen ||
					      origin_status ==
						      sql_named_set_origin_decode_status::decoded;
				if (sql_item_extra_descr_is_spellbook_marker(ed->keyword))
				{
					// Old flatfiles could put the binary native marker through
					// ADD_STRING. Discard that unsafe/truncated copy; O_F_SPELLBOOK
					// carries the authoritative bitmap when one is available.
					logit(LOG_DEBUG,
					      "read_one_object: ignored legacy flatfile spellbook marker in O_U_EDESC");
					if (ed->keyword)
						str_free(ed->keyword);
					if (ed->description)
						str_free(ed->description);
					FREE(ed);
					continue;
				}
				*lastOne = ed;
				lastOne = &(ed->next);
			}
		}
		if (o_u_flag & O_U_VAL0)
			obj->value[0] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL1)
			obj->value[1] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL2)
			obj->value[2] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL3)
			obj->value[3] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL4)
			obj->value[4] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL5)
			obj->value[5] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL6)
			obj->value[6] = GET_INTE(buf);
		if (o_u_flag & O_U_VAL7)
			obj->value[7] = GET_INTE(buf);

		if (o_u_flag & O_U_TIMER)
		{
			for (int i = 0; i < 4; i++)
			{
				obj->timer[i] = static_cast<int32_t>(GET_INTE(buf));
			}
		}

		if (o_u_flag & O_U_TRAP)
		{
			obj->trap_eff = GET_SHORT(buf);
			obj->trap_dam = GET_SHORT(buf);
			obj->trap_charge = GET_SHORT(buf);
			obj->trap_level = GET_SHORT(buf);
		}
		if (o_u_flag & O_U_TYPE)
		{
			obj->type = GET_BYTE(buf);
		}
		if (o_u_flag & O_U_WEAR)
		{
			obj->wear_flags = GET_INTE(buf);
		}
		if (o_u_flag & O_U_EXTRA)
		{
			obj->extra_flags = GET_INTE(buf);
		}
		if (o_u_flag & O_U_ANTI)
		{
			obj->anti_flags = GET_INTE(buf);
		}
		if (o_u_flag & O_U_ANTI2)
		{
			obj->anti2_flags = GET_INTE(buf);
		}
		if (o_u_flag & O_U_EXTRA2)
		{
			obj->extra2_flags = GET_INTE(buf);
			if (obj->prototype_unique_equipped)
				SET_BIT(obj->extra2_flags, ITEM2_UNIQUE_EQUIPPED);
		}
		if (o_u_flag & O_U_WEIGHT)
		{
			obj->weight = GET_INTE(buf);
		}
		if (o_u_flag & O_U_MATERIAL)
		{
			obj->material = GET_BYTE(buf);
		}
		if (o_u_flag & O_U_COST)
		{
			obj->cost = GET_INTE(buf);
		}
		if (o_u_flag & O_U_BV1)
		{
			obj->bitvector = GET_LONG(buf);
		}
		if (o_u_flag & O_U_BV2)
		{
			obj->bitvector2 = GET_LONG(buf);
		}
		if (o_u_flag & O_U_BV3)
		{
			obj->bitvector3 = GET_LONG(buf);
		}
		if (o_u_flag & O_U_BV4)
		{
			obj->bitvector4 = GET_LONG(buf);
		}
		if (o_u_flag & O_U_BV5)
		{
			obj->bitvector5 = GET_LONG(buf);
		}
		if (o_u_flag & O_U_AFFS)
		{
			for (int i = 0; i < MAX_OBJ_AFFECT; i++)
			{
				obj->affected[i].location = GET_BYTE(buf);
				obj->affected[i].modifier = GET_BYTE(buf);
			}
		}
		if (o_f_flag & O_F_SPELLBOOK)
		{
			if (obj->type == ITEM_SPELLBOOK)
			{
				const unsigned int stored_bytes =
					static_cast<unsigned int>(GET_INTE(buf));
				const unsigned int bitmap_bytes =
					static_cast<unsigned int>((MAX_SKILLS / 8) + 1);

				if (stored_bytes)
				{ /*
				   * create fake spell description
				   * thing
				   */
					CREATE(t_desc, extra_descr_data, 1, MEM_TAG_EXDESCD);

					t_desc->next = obj->ex_description;
					obj->ex_description = t_desc;
					t_desc->keyword = str_dup("\03\01\03");
					CREATE(t_desc->description, char, ((MAX_SKILLS / 8) + 1),
					       MEM_TAG_STRING);
					SET_BIT(obj->str_mask, STRUNG_EDESC);

					if (stored_bytes > bitmap_bytes)
						logit(LOG_DEBUG,
						      "read_one_object: oversized spellbook bitmap (%u); truncating to %u bytes",
						      stored_bytes, bitmap_bytes);
					for (unsigned int offset = 0; offset < stored_bytes;
					     ++offset)
					{
						const char stored_byte = GET_BYTE(buf);
						if (offset < bitmap_bytes)
							t_desc->description[offset] = stored_byte;
					}
					for (unsigned int offset = stored_bytes;
					     offset < bitmap_bytes; ++offset)
						t_desc->description[offset] = 0;
				}
			}
			else
			{ /*
			   * was causing some silly things before..
			   * but now fixed: if item _was_ spellbook
			   * and had desc, will have no longer.
			   */
				const unsigned int stored_bytes =
					static_cast<unsigned int>(GET_INTE(buf));
				for (unsigned int offset = 0; offset < stored_bytes; ++offset)
				{
					dummy_byte = GET_BYTE(buf);
				}
			}
		}
	}

	normalize_legacy_trap(obj, OBJ_VNUM(obj));
#ifndef _PFILE_
	if (IS_SET(obj->extra_flags, ITEM_PROCLIB) &&
	    (NULL == get_scheduled(obj, proclib_obj_event)))
	{
		add_event(proclib_obj_event, PULSE_MOBILE + number(-4, 4), NULL, NULL, obj, 0, NULL,
			  0);
	}
#endif

	return obj;
}

#ifndef _PFILE_

/*
 * this table relates equipment position to the 'wear()' keyword
 */

#endif

int restore_wear[MAX_WEAR] = {
	-2, /* WEAR_LIGHT */
	1, /* WEAR_FINGER_R */
	1, /* WEAR_FINGER_L */
	2, /* WEAR_NECK_1 */
	2, /* WEAR_NECK_2 */
	3, /* WEAR_BODY */
	4, /* WEAR_HEAD */
	5, /* WEAR_LEGS */
	6, /* WEAR_FEET */
	7, /* WEAR_HANDS */
	8, /* WEAR_ARMS */
	14, /* WEAR_SHIELD */
	9, /* WEAR_ABOUT */
	10, /* WEAR_WAIST */
	11, /* WEAR_WRIST_R */
	11, /* WEAR_WRIST_L */
	12, /* PRIMARY_WEAPON */
	12, /* SECONDARY_WEAPON */
	13, /* HOLD */
	15, /* WEAR_EYES */
	16, /* WEAR_FACE */
	17, /* WEAR_EARRING_R */
	17, /* WEAR_EARRING_L */
	18, /* WEAR_QUIVER */
	19, /* GUILD_INSIGNIA */
	12, /* THIRD_WEAPON */
	12, /* FOURTH_WEAPON */
	20, /* WEAR_BACK */
	21, /* WEAR_ATTACH_BELT_1 */
	21, /* WEAR_ATTACH_BELT_2 */
	21, /* WEAR_ATTACH_BELT_3 */
	8, /* WEAR_ARMS2 */
	7, /* WEAR_HANDS2 */
	11, /* WEAR_WRIST_LR */
	11, /* WEAR_WRIST_LL */
	22, /* WEAR_HORSE_BODY */
	5, /* WEAR_LEGS_REAR */
	23, /* WEAR_TAIL */
	6, /* WEAR_FEET_REAR */
	24, /* WEAR_NOSE */
	25, /* WEAR_HORN */
	26, /* WEAR_IOUN */
	27 /* WEAR_SPIDER_BODY */
};

/*
 * -1 = ran out of rent money -2 = couldn't read file (tried to rename to
 * name.bad) >= 0 = rent amount charged
 */

int restoreItemsOnly(P_char ch, int /*flatrate*/)
{
	int wearSuccess;
#ifndef _PFILE_
	FILE *f;
	char buff[SAV_MAXSIZE];
	char *buf = buff;
	int item_off, affect_off;
	/* Header offsets read to advance the cursor; unused when only the
	   inventory section is restored. */
	[[maybe_unused]] int skill_off;
#endif
	int tmp;
	[[maybe_unused]] int size, csize;
	[[maybe_unused]] int witness_off;
	[[maybe_unused]] ::byte dummy_byte;
	[[maybe_unused]] char Gbuf1[MAX_STRING_LENGTH], Gbuf2[MAX_STRING_LENGTH];
	[[maybe_unused]] char b_savevers;

	if (!ch)
		return -2;

	// sql players already have items loaded from sql_load_player_items
	if (IS_PC(ch) && GET_PID(ch) > 0)
		return 0;

#ifndef _PFILE_

	strcpy(buff, GET_NAME(ch));
	for (; *buf; buf++)
		*buf = LOWER(*buf);
	buf = buff;
	checked_snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/%c/%s", SAVE_DIR, *buff, buff);

	f = fopen(Gbuf1, "r");
	if (!f)
		return -2;

	buf = buff;
	size = fread(buf, 1, SAV_MAXSIZE, f);
	fclose(f);
	if (size < 4)
	{
		fprintf(stderr, "Problem restoring inventory of: %s\n", GET_NAME(ch));
		logit(LOG_FILE, "Problem restoring inventory of %s.", GET_NAME(ch));
		strcpy(Gbuf2, Gbuf1);
		strcat(Gbuf2, ".bad");
		rename(Gbuf1, Gbuf2);
		return -2;
	}

	b_savevers = GET_BYTE(buf);

	if ((GET_BYTE(buf) != short_size) || (GET_BYTE(buf) != int_size) ||
	    (GET_BYTE(buf) != long_size))
	{
		logit(LOG_FILE, "Save file in different machine format.");
		fprintf(stderr, "Problem restoring inventory of: %s\n", GET_NAME(ch));
		logit(LOG_FILE, "Problem restoring inventory of %s.", GET_NAME(ch));
		strcpy(Gbuf2, Gbuf1);
		strcat(Gbuf2, ".bad");
		rename(Gbuf1, Gbuf2);
		return -2;
	}
	if (size < static_cast<int>(5 * int_size + 5 * sizeof(char) + long_size))
	{
		logit(LOG_FILE, "Save file is too small %d.", size);
		fprintf(stderr, "Problem restoring inventory of: %s\n", GET_NAME(ch));
		logit(LOG_FILE, "Problem restoring inventory of %s.", GET_NAME(ch));
		strcpy(Gbuf2, Gbuf1);
		strcat(Gbuf2, ".bad");
		rename(Gbuf1, Gbuf2);
		return -2;
	}
	dummy_byte = GET_BYTE(buf);
	skill_off = GET_INTE(buf);

	if (b_savevers >= (char)SAV_WTNSVERS) /* no witness record save in file */
		witness_off = GET_INTE(buf); /* TASFALEN */

	affect_off = GET_INTE(buf);
	item_off = GET_INTE(buf);
	csize = GET_INTE(buf);
	if (size != csize)
	{
		logit(LOG_FILE, "Save file size %d not match size read %d.", size, csize);
		fprintf(stderr, "Problem restoring inventory of: %s\n", GET_NAME(ch));
		logit(LOG_FILE, "Problem restoring inventory of %s.", GET_NAME(ch));
		strcpy(Gbuf2, Gbuf1);
		strcat(Gbuf2, ".bad");
		rename(Gbuf1, Gbuf2);
		return -2;
	}

	if ((restoreAffects(buff + affect_off, ch) + affect_off) != item_off)
	{
		logit(LOG_FILE, "Warning: restoreAffects() not match offset.");
		fprintf(stderr, "Problem restoring save file of: %s was %d, should be %d\n",
			GET_NAME(ch), affect_off, item_off);
		logit(LOG_FILE, "Problem restoring save file of %s.", GET_NAME(ch));
		send_to_char(
			"There is something wrong with your save file!  Please talk to a God.\r\n",
			ch);
		return -2;
	}

	readShapechangeData(ch);

	for (tmp = 0; tmp < MAX_WEAR; tmp++)
		save_equip[tmp] = NULL;

#endif

	if (!restoreObjects(buff + item_off, ch, 1))
	{
		fprintf(stderr, "Problem restoring inventory of: %s\n", GET_NAME(ch));
		logit(LOG_FILE, "Problem restoring inventory of %s.", GET_NAME(ch));
#ifndef _PFILE_
		strcpy(Gbuf2, Gbuf1);
		strcat(Gbuf2, ".bad");
		rename(Gbuf1, Gbuf2);
#endif
		return -2;
	}
	for (tmp = 0; tmp < MAX_WEAR; tmp++)
	{
		if (save_equip[tmp] != NULL)
		{
			wearSuccess = wear(ch, save_equip[tmp], restore_wear[tmp], FALSE);
			if (!wearSuccess && restore_wear[tmp] == 12)
				wearSuccess = wear(ch, save_equip[tmp], 13, FALSE);
		}
	}
	//  wear(ch, save_equip[tmp], restore_wear[tmp], 0);

	return 0;
}

#ifndef _PFILE_

void restoreCorpses(void)
{
	if (!sql_load_all_corpses())
		fatal_boot_error(
			"corpse",
			"MySQL corpse restore failed; authoritative items were not changed");
}

/** Pet only functions below. Calls some from above. **/

int writePetStatus(char *buf, P_char ch)
{
	char *start = buf;

	ADD_STRING(buf, GET_NAME(ch));
	ADD_STRING(buf, ch->player.short_descr);
	ADD_STRING(buf, ch->player.long_descr);
	ADD_STRING(buf, ch->player.description);
	//  if (!ch->only.npc->owner)
	//    ch->only.npc->owner = str_dup("shop");
	//  ADD_STRING(buf, ch->only.npc->owner);
	ADD_BYTE(buf, ch->player.m_class); // MUST BE UPGRADED TO INT SOMETIME
	// GET_CLASS(ch));
	ADD_BYTE(buf, GET_RACE(ch));
	ADD_BYTE(buf, GET_LEVEL(ch));
	ADD_BYTE(buf, GET_SEX(ch));
	ADD_SHORT(buf, ch->player.weight);
	ADD_SHORT(buf, ch->player.height);
	ADD_BYTE(buf, GET_SIZE(ch));
	ADD_BYTE(buf, GET_HOME(ch));
	ADD_INT(buf, mob_index[GET_RNUM(ch)].virtual_number);
	ADD_INT(buf, world[ch->in_room].number);

	ADD_BYTE(buf, ch->base_stats.Str);
	ADD_BYTE(buf, ch->base_stats.Dex);
	ADD_BYTE(buf, ch->base_stats.Agi);
	ADD_BYTE(buf, ch->base_stats.Con);
	ADD_BYTE(buf, ch->base_stats.Pow);
	ADD_BYTE(buf, ch->base_stats.Int);
	ADD_BYTE(buf, ch->base_stats.Wis);
	ADD_BYTE(buf, ch->base_stats.Cha);
	ADD_BYTE(buf, ch->base_stats.Kar);
	ADD_BYTE(buf, ch->base_stats.Luk);

	ADD_SHORT(buf, GET_MANA(ch));
	ADD_SHORT(buf, ch->points.base_mana);
	ADD_SHORT(buf, GET_HIT(ch));
	ADD_SHORT(buf, ch->points.base_hit);
	ADD_SHORT(buf, GET_VITALITY(ch));
	ADD_SHORT(buf, ch->points.base_vitality);

	ADD_INT(buf, GET_COPPER(ch));
	ADD_INT(buf, GET_SILVER(ch));
	ADD_INT(buf, GET_GOLD(ch));
	ADD_INT(buf, GET_PLATINUM(ch));
	ADD_INT(buf, GET_EXP(ch));

	ADD_INT(buf, ch->specials.act);
	ADD_INT(buf, ch->specials.act2);
	ADD_INT(buf, ch->specials.alignment);

	return (int)(buf - start);
}

int writePet(P_char ch)
{
	FILE *f;
	char *buf, *affect_off, *item_off, *size_off;
	char Gbuf1[MAX_STRING_LENGTH], Gbuf2[MAX_STRING_LENGTH];
	int i, bak;
	static char buff[SAV_MAXSIZE * 2];
	struct stat statbuf;

	if (!ch || !GET_NAME(ch))
	{
		return 0;
	}

	if (IS_NPC(ch) && (!ch->following))
	{
		return 0;
	}
	// DISABLED FOR 64-BIT: sizeof(int)=4, sizeof(long)=8 on 64-bit systems
	// if ((sizeof(char) != 1) || (int_size != long_size))
	// {
	//   logit(LOG_DEBUG,
	//         "sizeof(char) must be 1 and int_size must == long_size for player saves!\n");
	//   return 0;
	// }
	buf = buff;
	ADD_BYTE(buf, (char)(short_size));
	ADD_BYTE(buf, (char)(int_size));
	ADD_BYTE(buf, (char)(long_size));

	affect_off = buf;
	ADD_INT(buf, (int)0);
	item_off = buf;
	ADD_INT(buf, (int)0);
	size_off = buf;
	ADD_INT(buf, (int)0);
	ADD_INT(buf, mob_index[GET_RNUM(ch)].virtual_number);

	ADD_LONG(buf, time(0)); /* save time */

	/* unequip everything and remove affects before saving */

	for (i = 0; i < MAX_WEAR; i++)
		if (ch->equipment[i])
			save_equip[i] = unequip_char(ch, i);
		else
			save_equip[i] = NULL;

	all_affects(ch, FALSE); /* reset to unaffected state */
	buf += writePetStatus(buf, ch);
	ADD_INT(affect_off, (int)(buf - buff));
	updateShortAffects(ch);
	buf += writeAffects(buf, ch->affected);
	ADD_INT(item_off, (int)(buf - buff));
	buf += writeItems(buf, ch);
	ADD_INT(size_off, (int)(buf - buff));
#if 0
  for (i = 0; i < MAX_WEAR; i++)
    if (save_equip[i])
    {
      extract_obj(save_equip[i]);
      save_equip[i] = NULL;
    }
  for (obj = ch->carrying; obj; obj = obj2)
  {
    obj2 = obj->next_content;
    extract_obj(obj);
    obj = NULL;
  }
#endif
	/* might need above if I ever add a type call to this func */
	for (i = 0; i < MAX_WEAR; i++)
		if (save_equip[i])
			equip_char(ch, save_equip[i], i, 1);

	all_affects(ch, TRUE); /* reapply affects (including equip) */

	if ((int)(buf - buff) > SAV_MAXSIZE)
	{
		logit(LOG_PLAYER, "Could not save %s, file too large (%d bytes)", GET_NAME(ch),
		      (int)(buf - buff));
		return 0;
	}
	//  if (!ch->only.npc->owner)
	//    ch->only.npc->owner = str_dup("shop");
	//  snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/Pets/%s%d", SAVE_DIR, ch->only.npc->owner, GET_IDNUM(ch));

	strcpy(Gbuf2, Gbuf1);
	strcat(Gbuf2, ".bak");

	if (stat(Gbuf1, &statbuf) == 0)
	{
		if (rename(Gbuf1, Gbuf2) == -1)
		{
			int tmp_errno;

			tmp_errno = errno;
			logit(LOG_FILE, "Problem with pet save files directory!\n");
			logit(LOG_FILE, "   rename failed, errno = %d\n", tmp_errno);
			wizlog(OVERLORD, "&+R&-LPANIC!&N  Error backing up petfile for %s!",
			       GET_NAME(ch));
			return 0;
		}
		bak = 1;
	}
	else
	{
		if (errno != ENOENT)
		{
			int tmp_errno;

			tmp_errno = errno;

			/*
			 * NOTE: with the stat() function, only two errors are
			 * possible: EBADF   filedes is bad. ENOENT  File does not
			 * exist. Now, EBADF should only occur using fstat().
			 * Therefore, if I fall into here, I have some SERIOUS
			 * problems!
			 */

			logit(LOG_FILE, "Problem with pet save files directory!\n");
			logit(LOG_FILE, "   stat failed, errno = %d\n", tmp_errno);
			wizlog(OVERLORD, "&+R&-LPANIC!&N  Error finding petfile for %s!",
			       GET_NAME(ch));
			return 0;
		}
		/*
		 * in this case, no original pfile existed.  Probably a new
		 * char... so don't panic.
		 */
		bak = 0;
	}

	f = fopen(Gbuf1, "w");

	if (!f)
	{
		int tmp_errno;

		tmp_errno = errno;
		logit(LOG_FILE, "Couldn't create pet save file!\n");
		logit(LOG_FILE, "   fopen failed, errno = %d\n", tmp_errno);
		wizlog(OVERLORD, "&+R&-LPANIC!&N  Error creating petfile for %s!", GET_NAME(ch));
		bak -= 2;
	}
	else
	{
		const size_t bytes_to_write = static_cast<size_t>(buf - buff);
		if (fwrite(buff, 1, bytes_to_write, f) != bytes_to_write)
		{
			int tmp_errno;

			tmp_errno = errno;
			logit(LOG_FILE, "Couldn't write to pet save file!\n");
			logit(LOG_FILE, "   fwrite failed, errno = %d\n", tmp_errno);
			wizlog(OVERLORD, "&+R&-LPANIC!&N  Error writing petfile for %s!",
			       GET_NAME(ch));
			fclose(f);
			bak -= 2;
		}
		else
			fclose(f);
	}

	switch (bak)
	{
	case 1: /* save worked, just get rid of the backup */
		if (unlink(Gbuf2) == -1) /* not a critical error */
			logit(LOG_FILE, "Couldn't delete backup of pet file.\n");
	case 0: /* save worked, no backup was made to begin with */
		break;
	case -1: /* save FAILED, but we have a backup */
		if (rename(Gbuf2, Gbuf1) == -1)
		{
			int tmp_errno;

			tmp_errno = errno;
			logit(LOG_FILE, " Unable to restore backup!  Argh!");
			logit(LOG_FILE, "    rename failed, errno = %d\n", tmp_errno);
			wizlog(OVERLORD, "&+R&-LPANIC!&N  Error restoring backup petfile for %s!",
			       GET_NAME(ch));
			logit(LOG_EXIT, "unable to restore backup petfile for %s", GET_NAME(ch));
		}
		else
			wizlog(OVERLORD, "        Backup restored.");
		/* restored or not, the save still failed, so return 0 */
		return 0;
	case -2: /* save FAILED, and we have NO backup! */
		logit(LOG_FILE, " No restore file was made!");
		wizlog(OVERLORD, "        No backup file available");
		return 0;
	}

	return 1;
}

static bool saved_item_uid_key(P_obj item, char *key, size_t size)
{
	if (!item || !item->obj_uid || !key || size < sizeof "item.uid.18446744073709551615")
		return false;
	const int length = snprintf(key, size, "item.uid.%llu",
				    static_cast<unsigned long long>(item->obj_uid));
	return length > 0 && static_cast<size_t>(length) < size;
}

// A saved room item's write goes to the one writer, like a corpse's. False leaves the
// caller to write it the old way.
static bool queue_saved_item_save(P_obj item, const char *item_key, bool remove)
{
	saved_item_snapshot snapshot;
	snapshot.item_key = item_key;
	snapshot.remove = remove;
	snapshot.owner = { item_owner_type::room, 0, 0 };
	if (!remove)
	{
		snapshot.room_vnum = world[item->loc.room].number;
		snapshot.owner.id = static_cast<uint64_t>(snapshot.room_vnum);
	}
	if (!remove && player_item_snapshot_tree_capture(item, &snapshot.items, nullptr) !=
			       player_snapshot_capture_result::ok)
		return false;
	persistence_job_write_fn write = [snapshot]()
	{ return saved_item_snapshot_repository_apply_from_pool(snapshot); };
	const size_t bytes =
		sizeof(snapshot) + snapshot.items.size() * sizeof(player_item_snapshot);
	const player_save_submit_result submitted = persistence_writer_submit(
		persistence_job_kind::saved_item, item->obj_uid, bytes, std::move(write));
	return submitted == player_save_submit_result::accepted ||
	       submitted == player_save_submit_result::replaced;
}

void writeSavedItem(P_obj item)
{
	if (!item)
		return;

	// A saved record holds a whole tree: nested storage is saved by its outermost owner.
	P_obj root = item;
	while (OBJ_INSIDE(root))
		root = root->loc.inside;
	if (root != item && root->type == ITEM_STORAGE && OBJ_ROOM(root))
	{
		writeSavedItem(root);
		return;
	}
	if (root != item && root->type == ITEM_CORPSE &&
	    IS_SET(root->value[CORPSE_FLAGS], PC_CORPSE))
	{
		writeCorpse(root);
		return;
	}

	if (item->cost < 100 && item->db_item_id <= 0 && item->type != ITEM_STORAGE)
		return;

	char item_key[MAX_STRING_LENGTH];
	if (!saved_item_uid_key(item, item_key, sizeof item_key))
	{
		persistence_alert(AVATAR, "saved_item", "sql_write", "none", "none", "missing_uid",
				  "item_vnum=%d", OBJ_VNUM(item));
		return;
	}

	if (!OBJ_ROOM(item))
	{
		if (!queue_saved_item_save(item, item_key, true))
			logit(LOG_FILE, "saved item delete failed");
		return;
	}

	if ((item->loc.room <= NOWHERE) || (item->loc.room > top_of_world))
		return;

	if (!queue_saved_item_save(item, item_key, false))
		persistence_alert(AVATAR, "saved_item", "write", "none", "none", "queue_failed",
				  "item_uid=%llu", static_cast<unsigned long long>(item->obj_uid));
}

void restoreSavedItems(void)
{
	sql_restore_saved_items();
}

void PurgeSavedItemFile(P_obj item)
{
	char Gbuf1[MAX_STRING_LENGTH], Gbuf2[MAX_STRING_LENGTH];

	if (!item)
		return;
	if (!saved_item_uid_key(item, Gbuf2, sizeof Gbuf2))
	{
		persistence_alert(AVATAR, "saved_item", "sql_purge", "none", "none", "missing_uid",
				  "item_vnum=%d", OBJ_VNUM(item));
		return;
	}
	// A saved item leaving its room is deleted by the one writer.
	if (!queue_saved_item_save(item, Gbuf2, true))
		persistence_alert(AVATAR, "saved_item", "purge", "none", "none", "queue_failed",
				  "item_uid=%llu", static_cast<unsigned long long>(item->obj_uid));

	checked_snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/SavedItems/%s", SAVE_DIR, Gbuf2);
	strcpy(Gbuf2, Gbuf1);
	strcat(Gbuf2, ".bak");

	logit(LOG_FILE, "SAVEDITEM: deleting file %s.", Gbuf1);

	unlink(Gbuf1);
	unlink(Gbuf2);

	return;
}

int writeShopKeeper(P_char ch, int shop_nr)
{
	if (!shop_index || shop_nr < 0 || shop_nr >= number_of_shops)
		return 0;

	if (!ch || !GET_NAME(ch) || IS_PC(GET_PLYR(ch)))
	{
		shop_index[shop_nr].dirty = 1;
		return 0;
	}

	/* The caller already has the authoritative shop identity.  Do not
	 * rediscover it from a room/template pair: roaming templates are shared,
	 * and a failed discovery must not lose the dirty state. */
	if (shop_index[shop_nr].keeper != GET_RNUM(ch))
	{
		shop_index[shop_nr].dirty = 1;
		return 0;
	}

	if (sql_save_shopkeeper(ch, shop_nr))
	{
		shop_index[shop_nr].dirty = 0;
		shopkeeper_save_retry_reset(&shop_index[shop_nr].dirty_save_retry);
		return 1;
	}

	shop_index[shop_nr].dirty = 1;
	shopkeeper_save_retry_reset(&shop_index[shop_nr].dirty_save_retry);
	logit(LOG_DEBUG, "writeShopKeeper: shop=%d outcome=retry leaving_dirty=1", shop_nr);
	return 0;
}

void restore_shopkeepers(void)
{
	if (!sql_restore_shopkeepers(shopkeeper_boot_restock()))
		fatal_boot_error(
			"shopkeeper",
			"SQL shopkeeper restore incomplete; refusing to publish partial stock");
}

bool save_dirty_shopkeepers(bool force)
{
	return sql_save_dirty_shopkeepers(force);
}

// old guildhalls (deprecated) - Torgal 1/2010
///* house construction Q */
// int writeConstructionQ()
//{
//   FILE    *f;
//   char    *buf;
//   static char buff[SAV_MAXSIZE * 2];
//   P_house_upgrade current_job;
//   char     fname[MAX_STRING_LENGTH];
//   int      count = 0;
//
//   buf = buff;
//   current_job = house_upgrade_list;
//
//   while (current_job)
//   {
//     count++;
//     current_job = current_job->next;
//   }
//   current_job = house_upgrade_list;
//
//   ADD_INT(buf, count);
//   while (current_job)
//   {
//     ADD_INT(buf, current_job->vnum);
//     ADD_LONG(buf, current_job->time);
//     ADD_INT(buf, current_job->type);
//     ADD_INT(buf, current_job->location);
//     ADD_INT(buf, current_job->guild);
//     ADD_INT(buf, current_job->exit_dir);
//     ADD_INT(buf, current_job->door);
//     ADD_STRING(buf, current_job->door_keyword);
//     current_job = current_job->next;
//   }
//   if ((int) (buf - buff) > SAV_MAXSIZE)
//   {
//     logit(LOG_HOUSE, "Could not save contruction Q");
//     return 0;
//   }
//   snprintf(fname, MAX_STRING_LENGTH, "%s/House/HouseConstructionQ", SAVE_DIR);
//   if (!(f = fopen(fname, "w")))
//     return 0;
//   fwrite(buff, 1, (unsigned) (buf - buff), f);
//   fclose(f);
//   return 1;
// }
//
// int loadConstructionQ()
//{
//   FILE    *f;
//   char     buff[SAV_MAXSIZE * 2];
//   char    *buf = buff;
//   struct house_upgrade_rec *current_job;
//   char     fname[MAX_STRING_LENGTH];
//   int      size, count;
//
//   house_upgrade_list = NULL;
//   current_job = 0;
//   snprintf(fname, MAX_STRING_LENGTH, "%s/House/HouseConstructionQ", SAVE_DIR);
//   if (!(f = fopen(fname, "r")))
//     return 0;
//   size = fread(buf, 1, SAV_MAXSIZE, f);
//   fclose(f);
//   count = GET_INTE(buf);
//   for (size = 0; size < count; size++)
//   {
//     if (!dead_construction_pool)
//       dead_construction_pool =
//         mm_create("CONSTRUCTION", sizeof(struct house_upgrade_rec),
//                   offsetof(struct house_upgrade_rec, next), 1);
//     current_job = (struct house_upgrade_rec *) mm_get(dead_construction_pool);
//     current_job->vnum = GET_INTE(buf);
//     current_job->time = GET_LONG(buf);
//     current_job->type = GET_INTE(buf);
//     current_job->location = GET_INTE(buf);
//     current_job->guild = GET_INTE(buf);
//     current_job->exit_dir = GET_INTE(buf);
//     current_job->door = GET_INTE(buf);
//     current_job->door_keyword = GET_STRING(buf);
//     if (current_job->type != HCONTROL_DESC_ROOM)
//     {
//       current_job->next = house_upgrade_list;
//       house_upgrade_list = current_job;
//     }
//   };
//   return 1;
// }
//
// int moveHouse(P_house house, int new_vnum)
//{
//   char Gbuf1[256], Gbuf2[256];
//   struct stat statbuf;
//   int      tmp_errno;
//
//   snprintf(Gbuf1, 256, "%s/House/HouseRoom/house.%d", SAVE_DIR, house->vnum);
//   snprintf(Gbuf2, 256, "%s/House/HouseRoom/house.%d", SAVE_DIR, new_vnum);
//
//   if (stat(Gbuf1, &statbuf) == 0)
//   {
//     if (rename(Gbuf1, Gbuf2) == -1)
//     {
//
//       tmp_errno = errno;
//       logit(LOG_HOUSE, "Couldn't rename house!\n");
//       logit(LOG_HOUSE, "   rename failed, errno = %d\n", tmp_errno);
//       wizlog(OVERLORD, "&+R&-LPANIC!&N  Error renaming house file %d!",
//              house->vnum);
//       return 0;
//     }
//   }
//   else
//   {
//     tmp_errno = errno;
//     logit(LOG_HOUSE, "Problem with house save files directory, couldn't find house in rename!\n");
//     logit(LOG_HOUSE, "   stat failed, errno = %d\n", tmp_errno);
//     wizlog(OVERLORD, "&+R&-LPANIC!&N  Error renaming house for %d!",
//            house->vnum);
//     return 0;
//   }
//
//   logit(LOG_HOUSE, "House %d moved to %d", house->vnum, new_vnum);
//   return 1;
// }
//
///*************************************************************/
///* fonction to save and restore house */
// int writeHouse(P_house house)
//{
//   FILE    *f;
//   char    *buf, housefile[MAX_STRING_LENGTH];
//   char     Gbuf1[MAX_STRING_LENGTH], Gbuf2[MAX_STRING_LENGTH];
//   int      bak;
//   static char buff[SAV_MAXSIZE * 2];
//   struct stat statbuf;
//   int      count = 0, tmp, count2 = 0;
//
//   if ((sizeof(char) != 1) || (int_size != long_size))
//   {
//     logit(LOG_HOUSE,
//           "sizeof(char) must be 1 and int_size must == long_size for player saves!\n");
//     return 0;
//   }
//   buf = buff;
//
//   ADD_BYTE(buf, (char) SAV_HOUSEVERS);
//   ADD_BYTE(buf, (char) (short_size));
//   ADD_BYTE(buf, (char) (int_size));
//   ADD_BYTE(buf, (char) (long_size));
//
//   ADD_INT(buf, house->vnum);
//   ADD_INT(buf, house->built_on);
//   ADD_SHORT(buf, house->mode);
//   ADD_SHORT(buf, house->type);
//   ADD_BYTE(buf, house->construction);
//   ADD_STRING(buf, house->owner);
//
//   ADD_INT(buf, house->num_of_guests);
//
//   for (count = 0; count < house->num_of_guests; count++)
//     ADD_STRING(buf, house->guests[count]);
//
//   ADD_INT(buf, MAX_HOUSE_ROOMS);
//   for (count = 0; count < MAX_HOUSE_ROOMS; count++)
//   {
//     ADD_INT(buf, house->room_vnums[count]);
//     if (house->room_vnums[count] != -1)
//       write_guild_room(house->room_vnums[count], house->owner_guild);
//   }
//   ADD_INT(buf, house->owner_guild);
//   ADD_INT(buf, house->last_payment);
//   ADD_SHORT(buf, house->size);
//   ADD_LONG(buf, house->upgrades);
//   ADD_INT(buf, house->exit_num);
//   ADD_STRING(buf, house->entrance_keyword);
//   ADD_INT(buf, house->mouth_vnum);
//   ADD_INT(buf, house->teleporter1_room);
//   ADD_INT(buf, house->teleporter1_dest);
//   ADD_INT(buf, house->teleporter2_room);
//   ADD_INT(buf, house->teleporter2_dest);
//   ADD_INT(buf, house->inn_vnum);
//   ADD_INT(buf, house->fountain_vnum);
//   ADD_INT(buf, house->heal_vnum);
//   ADD_INT(buf, house->board_vnum);
//   ADD_INT(buf, house->wizard_golems);
//   ADD_INT(buf, house->warrior_golems);
//   ADD_INT(buf, house->cleric_golems);
//   ADD_INT(buf, house->guard_golems);
//   ADD_INT(buf, house->shop_vnum);
//   ADD_INT(buf, house->holy_fount_vnum);
//   ADD_INT(buf, house->unholy_fount_vnum);
//   ADD_INT(buf, house->secret_entrance);
//   if (house->type == HCONTROL_CASTLE)
//   {
//     ADD_SHORT(buf, (short) MAX_CONTROLLED_LAND);
//     for (tmp = 0; tmp < MAX_CONTROLLED_LAND; tmp++)
//       ADD_INT(buf, house->controlled_land[tmp]);
//   }
//   if ((int) (buf - buff) > SAV_MAXSIZE)
//   {
//     logit(LOG_HOUSE, "Could not save %d, file too large (%d bytes)",
//           house->vnum, (int) (buf - buff));
//     return 0;
//   }
//   snprintf(housefile, MAX_STRING_LENGTH, "house.%d", house->vnum);
//   snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/House/HouseRoom/%s", SAVE_DIR, housefile);
//
//   strcpy(Gbuf2, Gbuf1);
//   strcat(Gbuf2, ".bak");
//
//   if (stat(Gbuf1, &statbuf) == 0)
//   {
//     if (rename(Gbuf1, Gbuf2) == -1)
//     {
//       int      tmp_errno;
//
//       tmp_errno = errno;
//       logit(LOG_HOUSE, "Problem with house save files directory!\n");
//       logit(LOG_HOUSE, "   rename failed, errno = %d\n", tmp_errno);
//       wizlog(OVERLORD, "&+R&-LPANIC!&N  Error backing up house for %d!",
//              house->vnum);
//       return 0;
//     }
//     bak = 1;
//   }
//   else
//   {
//     if (errno != ENOENT)
//     {
//       int      tmp_errno;
//
//       tmp_errno = errno;
//       logit(LOG_HOUSE, "Problem with house save files directory!\n");
//       logit(LOG_HOUSE, "   stat failed, errno = %d\n", tmp_errno);
//       wizlog(OVERLORD, "&+R&-LPANIC!&N  Error finding house for %d!",
//              house->vnum);
//       return 0;
//     }
//     bak = 0;
//   }
//
//   f = fopen(Gbuf1, "w");
//
//   if (!f)
//   {
//     int      tmp_errno;
//
//     tmp_errno = errno;
//     logit(LOG_HOUSE, "Couldn't create house save file!\n");
//     logit(LOG_HOUSE, "   fopen failed, errno = %d\n", tmp_errno);
//     wizlog(OVERLORD, "&+R&-LPANIC!&N  Error creating house for %d!",
//            house->vnum);
//     bak -= 2;
//   }
//   else
//   {
//     if (fwrite(buff, 1, (unsigned) (buf - buff), f) != (buf - buff))
//     {
//       int      tmp_errno;
//
//       tmp_errno = errno;
//       logit(LOG_HOUSE, "Couldn't write to house save file!\n");
//       logit(LOG_HOUSE, "   fwrite failed, errno = %d\n", tmp_errno);
//       wizlog(OVERLORD, "&+R&-LPANIC!&N  Error writing house for %d!",
//              house->vnum);
//       fclose(f);
//       bak -= 2;
//     }
//     else
//       fclose(f);
//   }
//
//   switch (bak)
//   {
//   case 1:                      /* save worked, just get rid of the backup */
//     if (unlink(Gbuf2) == -1)    /* not a critical error  */
//       logit(LOG_HOUSE, "Couldn't delete backup of house file.\n");
//
//   case 0:                      /* save worked, no backup was made to begin with */
//     break;
//
//   case -1:                     /* save FAILED, but we have a backup */
//     if (rename(Gbuf2, Gbuf1) == -1)
//     {
//       int      tmp_errno;
//
//       tmp_errno = errno;
//       logit(LOG_HOUSE, " Unable to restore backup!  Argh!");
//       logit(LOG_HOUSE, "    rename failed, errno = %d\n", tmp_errno);
//       logit(LOG_EXIT, "unable to restore backup");
//			raise(SIGSEGV);
//     }
//     else
//       wizlog(OVERLORD, "        Backup restored.");
//     /*
//      * restored or not, the save still failed, so return 0
//      */
//     return 0;
//
//   case -2:                     /* save FAILED, and we have NO backup! */
//     logit(LOG_HOUSE, " No restore file was made!");
//     wizlog(OVERLORD, "        No backup file available");
//     return 0;
//   }
//   return 1;
// }
//
// int restoreHouse(char *file_name)
//{
//   FILE    *f;
//   char     buff[SAV_MAXSIZE];
//   char    *buf = buff;
//   int      start, size, count, tmp, s, dummy_int, version;
//   char     Gbuf1[MAX_STRING_LENGTH];
//   P_house  house;
//   P_obj    obj = NULL;
//
//   if (!file_name)
//   {
//     return 0;
//   }
//   snprintf(Gbuf1, MAX_STRING_LENGTH, "%s/House/HouseRoom/%s", SAVE_DIR, file_name);
//
//   f = fopen(Gbuf1, "r");
//   if (!f)
//   {
//     logit(LOG_HOUSE, "House %s savefile does not exist!", file_name);
//     return 0;
//   }
//   size = fread(buf, 1, SAV_MAXSIZE, f);
//   fclose(f);
//   if (size < 4)
//   {
//     logit(LOG_HOUSE, "Warning: Save file less than 4 bytes.");
//   }
//   version = GET_BYTE(buf);
//
//   if ((GET_BYTE(buf) != short_size) || (GET_BYTE(buf) != int_size) ||
//       (GET_BYTE(buf) != long_size))
//   {
//     wizlog(OVERLORD, "Ouch. Bad file sizing for %s", file_name);
//     return 0;
//   }
//   if (size < 5 * int_size + 5 * sizeof(char) + long_size)
//   {
//     logit(LOG_HOUSE, "Warning: Save file is only %d bytes.", size);
//   }
//   if (!dead_house_pool)
//     dead_house_pool = mm_create("HOUSE", sizeof(struct house_control_rec),
//                                 offsetof(struct house_control_rec, next), 1);
//   house = (struct house_control_rec *) mm_get(dead_house_pool);
//   house->vnum = GET_INTE(buf);
//   house->built_on = GET_INTE(buf);
//   house->mode = GET_SHORT(buf);
//   house->type = GET_SHORT(buf);
//   if (version > 4)
//     house->construction = GET_BYTE(buf);
//   else
//     house->construction = 0;
//   house->owner = GET_STRING(buf);
//   house->num_of_guests = GET_INTE(buf);
//
//   for (count = 0; count < house->num_of_guests; count++)
//     house->guests[count] = GET_STRING(buf);
//
//   house->num_of_rooms = GET_INTE(buf);
//   for (count = 0; count < house->num_of_rooms; count++)
//   {
//     house->room_vnums[count] = GET_INTE(buf);
//     if (house->room_vnums[count] == -1)
//       continue;
//     if (house->room_vnums[count] < START_HOUSE_VNUM ||
//         house->room_vnums[count] > END_HOUSE_VNUM)
//     {
//       logit(LOG_HOUSE, "Troubles with room number for house %d.",
//             house->vnum);
//       logit(LOG_HOUSE, "TEST, %d.", house->num_of_rooms);
//       logit(LOG_HOUSE, "TEST, %d.", house->room_vnums[count]);
//       house->room_vnums[count] = -1;
//     }
//   }
//   house->owner_guild = GET_INTE(buf);
//   house->last_payment = GET_INTE(buf);
///*  house->last_payment = 0;                 temp to clear them all */
//  house->size = GET_SHORT(buf);
//  house->upgrades = GET_LONG(buf);
//  house->exit_num = GET_INTE(buf);
//  house->entrance_keyword = GET_STRING(buf);
//  house->mouth_vnum = GET_INTE(buf);
//  house->teleporter1_room = GET_INTE(buf);
//  house->teleporter1_dest = GET_INTE(buf);
//  house->teleporter2_room = GET_INTE(buf);
//  house->teleporter2_dest = GET_INTE(buf);
//  house->inn_vnum = GET_INTE(buf);
//  house->fountain_vnum = GET_INTE(buf);
//  house->heal_vnum = GET_INTE(buf);
//  house->board_vnum = GET_INTE(buf);
//  house->wizard_golems = GET_INTE(buf);
//  house->warrior_golems = GET_INTE(buf);
//  house->cleric_golems = GET_INTE(buf);
//  house->guard_golems = GET_INTE(buf);
//  house->shop_vnum = GET_INTE(buf);
//  house->holy_fount_vnum = GET_INTE(buf);
//  house->unholy_fount_vnum = GET_INTE(buf);
//  if (version > 4)
//    house->secret_entrance = GET_INTE(buf);
//  else
//    house->secret_entrance = 0;
//  if (house->type == HCONTROL_CASTLE)
//  {
//    s = GET_SHORT(buf);         /* number of controlled lands */
//    for (tmp = 0; tmp < MAX(s, MAX_CONTROLLED_LAND); tmp++)
//    {
//      if ((tmp < s) && (tmp < MAX_CONTROLLED_LAND))
//      {
//        house->controlled_land[tmp] = GET_INTE(buf);
//        if ((obj = read_object(HOUSE_FLAG, VIRTUAL))) ;
//        obj_to_room(obj, real_room0(house->controlled_land[tmp]));
//      }
//      else
//      {
//        if (tmp < s)
//        {
//          /* MAX_CONTROLLED_LAND is smaller than saved version, so read and
//           * discard the extra bytes */
//          dummy_int = GET_INTE(buf);
//        }
//        else
//        {
//          /* number has grown, make sure new ones are nulled */
//          house->controlled_land[tmp] = -1;
//        }
//      }
//    }
//  }
//  house->sack_list = 0;
//  house->next = first_house;
//  first_house = house;
//
//  /* fix incomplete houses */
//  if (house->upgrades == -1)
//    house->upgrades = 0;
//  if (house->owner_guild == -1)
//    house->owner_guild = 0;
//
//  /* sets the flags, builds the walls, etc */
//  construct_castle(house);
//
//  return (int) (buf - start);
//}
//
// void restore_houses(void)
//{
//  DIR     *house_dir;
//  struct dirent *house_entry;
//  char     house_dir_name[MAX_STRING_LENGTH];
//
//  snprintf(house_dir_name, MAX_STRING_LENGTH, "%s/House/HouseRoom", SAVE_DIR);
//  house_dir = opendir(house_dir_name);
//  if (!house_dir)
//  {
//    logit(LOG_HOUSE, "House dir");
//    return;
//  }
//
//  while (house_entry = readdir(house_dir))
//  {
//    if (strstr(house_entry->d_name, "house."))
//      restoreHouse(house_entry->d_name);
//  }
//
//  closedir(house_dir);
//}

#endif //_PFILE_

void moveToBackup(char *name)
{
	char lowername[20];
	char filename[512];
	char newname[1024];

	strcpy(lowername, name);
	lowername[0] = LOWER(name[0]);

	snprintf(filename, sizeof filename, "%s/%c/%s", SAVE_DIR, lowername[0], lowername);
	snprintf(newname, sizeof newname, "%s.bak", filename);
	rename(filename, newname);
}
