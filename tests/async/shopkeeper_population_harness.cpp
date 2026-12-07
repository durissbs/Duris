// The Python runner inserts production code; these doubles model only its I/O.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_set>
#include <cerrno>
#include <cstdint>

#include "economy/shopkeeper_save_policy.h"

constexpr int MAX_WEAR = 4, MAX_OBJ_AFFECT = 4, NOWHERE = -1;
constexpr int VIRTUAL = 0, REAL = 1, LOG_DEBUG = 0, LOG_MOB = 1;
constexpr int LOC_CARRIED = 1, LOC_INSIDE = 2;
#define REMOVE_BIT(var, bit) ((var) = (var) & ~((unsigned long)(bit)))
#define SET_BIT(var, bit) ((var) |= (bit))
constexpr uint32_t ITEM2_UNIQUE_EQUIPPED = 1u << 20;
constexpr int STRUNG_KEYS = 1, STRUNG_DESC2 = 2, STRUNG_DESC1 = 4, STRUNG_DESC3 = 8;
struct Character;
struct Object;
using P_char = Character *;
using P_obj = Object *;
struct object_affect
{
	int location, modifier;
};
struct Object
{
	unsigned long obj_uid = 0;
	uint32_t extra2_flags = 0, anti_flags = 0, anti2_flags = 0;
	bool prototype_unique_equipped = false;
	int craftsmanship = 0;
	int R_num = 0, weight = 0, cost = 0, value[8] = {}, str_mask = 0, loc_p = 0, wear_flags = 0,
	    type = 0, material = 0, db_item_id = 0;
	unsigned char runtime_flags = 0;
	long timer[1] = {};
	unsigned long extra_flags = 0, bitvector = 0, bitvector2 = 0, bitvector3 = 0,
		      bitvector4 = 0, bitvector5 = 0;
	char *name = nullptr, *short_description = nullptr, *description = nullptr,
	     *action_description = nullptr;
	object_affect affected[MAX_OBJ_AFFECT] = {};
	P_obj next_content = nullptr, contains = nullptr;
	struct
	{
		P_obj inside = nullptr;
		P_char carrying = nullptr;
	} loc;
};
struct Character
{
	int rnum = 0, in_room = NOWHERE, birthplace = 0, affects = 0;
	bool npc = true, shopkeeper = true;
	P_char next = nullptr, next_in_room = nullptr, master = nullptr;
	struct npc_data
	{
		int shopkeeper_shop_id = -1;
	} npc_storage;
	struct
	{
		npc_data *npc;
	} only;
	P_obj carrying = nullptr, equipment[MAX_WEAR] = {};
	Character()
		: only{ &npc_storage }
	{
	}
};
struct affected_type
{
	int type, duration, modifier, location;
	unsigned long bitvector, bitvector2, bitvector3, bitvector4, bitvector5;
};
struct
{
	int virtual_number = 100, number = 0, limit = 0;
} mob_index[3];
struct
{
	int number = 200;
	P_char people = nullptr;
} world[3];
struct ShopIndex
{
	int keeper = 0, in_room = 0, shop_is_roaming = 0, dirty = 0, number_items_produced = 0,
	    producing[4] = {};
	shopkeeper_save_retry_state dirty_save_retry = {};
};
ShopIndex shop_indexes[4];
ShopIndex *shop_index = shop_indexes;
int number_of_shops = 4, top_of_world = 2;
P_char character_list = nullptr;
std::vector<P_obj> objects;
int births = 0;
void extract_obj(P_obj obj, int = 0);
#define GET_RNUM(ch) ((ch)->rnum)
#define GET_BIRTHPLACE(ch) ((ch)->birthplace)
#define GET_MASTER(ch) ((ch)->master)
#define IS_NPC(ch) ((ch)->npc)
#define IS_SHOPKEEPER(ch) ((ch)->npc && (ch)->shopkeeper)
int singleton_shop_id(P_char keeper)
{
	if (!keeper || !IS_NPC(keeper) || GET_MASTER(keeper))
		return -1;
	const int bound = keeper->only.npc ? keeper->only.npc->shopkeeper_shop_id : -1;
	if (bound >= 0)
		return bound < number_of_shops && shop_index[bound].keeper == GET_RNUM(keeper) ?
			       bound :
			       -1;
	const int room = keeper->in_room >= 0 && keeper->in_room <= top_of_world ?
				 world[keeper->in_room].number :
				 -1;
	int room_match = -1, home = -1, roaming = -1;
	for (int shop = 0; shop < number_of_shops; ++shop)
	{
		if (shop_index[shop].keeper != GET_RNUM(keeper))
			continue;
		if (!shop_index[shop].shop_is_roaming && shop_index[shop].in_room == room)
		{
			if (room_match >= 0)
				return -1;
			room_match = shop;
		}
		if (!shop_index[shop].shop_is_roaming &&
		    shop_index[shop].in_room == GET_BIRTHPLACE(keeper))
			home = shop;
		if (shop_index[shop].shop_is_roaming)
			roaming = roaming == -1 ? shop : -2;
	}
	return room_match >= 0 ? room_match : (home >= 0 ? home : (roaming >= 0 ? roaming : -1));
}
// The production set holds exactly what a walk with singleton_shop_id() names
// (world_singletons_harness.cpp checks that); the walk stands in for it here.
std::vector<P_char> live_shopkeepers(int shop)
{
	std::vector<P_char> keepers;
	for (P_char ch = character_list; ch; ch = ch->next)
		if (singleton_shop_id(ch) == shop)
			keepers.push_back(ch);
	return keepers;
}
void bind_shopkeeper(P_char keeper, int shop_nr)
{
	if (keeper && IS_NPC(keeper) && !GET_MASTER(keeper) && keeper->only.npc && shop_nr >= 0 &&
	    shop_nr < number_of_shops && shop_index[shop_nr].keeper == GET_RNUM(keeper))
		keeper->only.npc->shopkeeper_shop_id = shop_nr;
}
void logit(int, const char *, ...) {}
bool persistence_trace_enabled()
{
	return true;
}
int real_mobile(int vnum)
{
	return vnum >= 100 && vnum <= 102 ? vnum - 100 : -1;
}
int real_room(int vnum)
{
	return vnum >= 200 && vnum <= 202 ? vnum - 200 : NOWHERE;
}
int real_object(int vnum)
{
	return vnum;
}
P_char read_mobile(int id, int type)
{
	const int rnum = type == VIRTUAL ? real_mobile(id) : id;
	if (rnum < 0)
		return nullptr;
	P_char ch = new Character;
	ch->rnum = rnum;
	ch->next = character_list;
	character_list = ch;
	++mob_index[rnum].number;
	++births;
	return ch;
}
void unlink_room(P_char ch)
{
	if (ch->in_room == NOWHERE)
		return;
	P_char *link = &world[ch->in_room].people;
	while (*link != ch)
	{
		assert(*link);
		link = &(*link)->next_in_room;
	}
	*link = ch->next_in_room;
	ch->in_room = NOWHERE;
}
void extract_char(P_char ch)
{
	while (ch->carrying)
	{
		P_obj obj = ch->carrying;
		ch->carrying = obj->next_content;
		obj->next_content = nullptr;
		extract_obj(obj);
	}
	for (P_obj &obj : ch->equipment)
		if (obj)
		{
			P_obj owned = obj;
			obj = nullptr;
			extract_obj(owned);
		}
	unlink_room(ch);
	P_char *link = &character_list;
	while (*link != ch)
	{
		assert(*link);
		link = &(*link)->next;
	}
	*link = ch->next;
	--mob_index[ch->rnum].number;
	delete ch;
}
void char_to_room(P_char ch, int room, int)
{
	assert(ch->in_room == NOWHERE);
	ch->next_in_room = world[room].people;
	world[room].people = ch;
	ch->in_room = room;
}
int read_object_fail_rnum = -1;
P_obj read_object(int rnum, int)
{
	if (rnum == read_object_fail_rnum)
		return nullptr;
	P_obj obj = new Object;
	static unsigned long next_uid = 1000000;
	obj->obj_uid = ++next_uid;
	obj->R_num = rnum;
	objects.push_back(obj);
	return obj;
}
void equip_char(P_char ch, P_obj obj, int slot, int)
{
	ch->equipment[slot] = obj;
}
bool obj_to_char(P_obj obj, P_char ch)
{
	obj->next_content = ch->carrying;
	ch->carrying = obj;
	obj->loc_p = LOC_CARRIED;
	obj->loc.carrying = ch;
	return true;
}
void obj_from_char(P_obj obj)
{
	P_obj *link = &obj->loc.carrying->carrying;
	while (*link != obj)
	{
		assert(*link);
		link = &(*link)->next_content;
	}
	*link = obj->next_content;
	obj->next_content = nullptr;
	obj->loc_p = 0;
	obj->loc.carrying = nullptr;
}
int shop_producing(P_obj obj, int shop)
{
	for (int index = 0; index < shop_index[shop].number_items_produced; ++index)
		if (shop_index[shop].producing[index] == obj->R_num)
			return true;
	return false;
}
void extract_obj(P_obj obj, int)
{
	if (!obj)
		return;
	while (obj->contains)
	{
		P_obj child = obj->contains;
		obj->contains = child->next_content;
		child->next_content = nullptr;
		extract_obj(child);
	}
	auto found = std::find(objects.begin(), objects.end(), obj);
	if (found == objects.end())
		return;
	free(obj->name);
	free(obj->short_description);
	free(obj->description);
	free(obj->action_description);
	objects.erase(found);
	delete obj;
}
void affect_to_char(P_char ch, affected_type *)
{
	++ch->affects;
}
bool obj_can_nest(P_obj obj, P_obj parent)
{
	return obj != parent;
}
char *str_dup(const char *str)
{
	return strdup(str);
}
int sql_validate_loaded_item_type(P_obj, int saved_type, const char *)
{
	return saved_type;
}
bool sql_load_item_extra_descr_from_table(int, P_obj, const char *)
{
	return true;
}
std::unordered_set<unsigned long> foreign_uids;
uint64_t matching_shop_owner = 0;
uint64_t item_shopkeeper_owner_id(uint32_t shop)
{
	return uint64_t(shop) + 1;
}
bool sql_persistence_item_owner_matches_identity(unsigned long long uid, const char *type,
						 unsigned long long owner,
						 unsigned long long context, const char *)
{
	assert(!strcmp(type, "shopkeeper") && owner > 0 && context == 0);
	if (matching_shop_owner && uid == 1001)
		return owner == matching_shop_owner;
	return !foreign_uids.count(uid);
}

// Fake MySQL results own strings until mysql_free_result(), as the real API does.
using Rows = std::vector<std::vector<std::string>>;
Rows saved_keepers, saved_items, saved_affects, saved_item_affects;
bool fail_affects_query = false;
bool legacy_resale = false, fail_owner_query = false;
struct MYSQL_RES
{
	Rows rows;
	size_t index = 0;
	std::vector<char *> cells;
};
using MYSQL_ROW = char **;
bool DB = true;
MYSQL_RES *db_query(const char *query, ...)
{
	if (fail_owner_query && strstr(query, "FROM item_current_owner own"))
		return nullptr;
	if (fail_affects_query && strstr(query, "FROM shopkeeper_affects sa"))
		return nullptr;
	Rows rows;
	if (strstr(query, "FROM item_current_owner own"))
		rows = legacy_resale ? Rows{ { "1" } } : Rows{};
	else if (strstr(query, "SELECT shop_id"))
		rows = saved_keepers;
	else if (strstr(query, "FROM shopkeeper_item_affects sia"))
		rows = saved_item_affects;
	else if (strstr(query, "FROM shopkeeper_items si"))
		rows = saved_items;
	else if (strstr(query, "FROM shopkeeper_affects sa"))
		rows = saved_affects;
	return new MYSQL_RES{ rows, 0, {} };
}
MYSQL_ROW mysql_fetch_row(MYSQL_RES *result)
{
	if (result->index == result->rows.size())
		return nullptr;
	result->cells.clear();
	for (auto &value : result->rows[result->index++])
		result->cells.push_back(value.data());
	return result->cells.data();
}
void mysql_free_result(MYSQL_RES *result)
{
	delete result;
}
bool sql_run_query(const char *)
{
	assert(false && "restore must not delete the durable snapshots");
	return false;
}

bool is_replicated_shop(int shop)
{
	if (shop < 0 || shop >= number_of_shops || shop_index[shop].in_room <= 0)
		return false;
	for (int candidate = 0; candidate < number_of_shops; ++candidate)
		if (candidate != shop && shop_index[candidate].keeper == shop_index[shop].keeper &&
		    shop_index[candidate].in_room > 0 &&
		    shop_index[candidate].in_room != shop_index[shop].in_room &&
		    (!shop_index[shop].shop_is_roaming || !shop_index[candidate].shop_is_roaming))
			return true;
	return false;
}

bool sql_restore_shopkeepers(bool refill = false);
// PRODUCTION_RESTOCK
// PRODUCTION_RESTORE
// PRODUCTION_HELPER

struct
{
	char command = 'M';
	int arg1 = 0, arg2 = 1, arg3 = 0, arg4 = 100;
} command;
#define ZCMD command
int number(int low, int)
{
	return low;
}
void apply_zone_modifier(P_char) {}
void reset_mobile(int force_item_repop, bool expect_skip)
{
	int zone = 0, last_cmd = 1, last_mob_load = 1, configured_shop = -1, replicated_shop = -1;
	P_char mob = character_list, last_mob = mob, tmp_mob = mob, last_mob_followable = mob;
	(void)zone;
	(void)last_cmd;
	(void)last_mob_load;
	(void)last_mob;
	(void)tmp_mob;
	(void)last_mob_followable;
	switch (ZCMD.command)
	{
		// PRODUCTION_RESET
	}
	if (expect_skip)
	{
		assert(!last_cmd && !last_mob_load);
		assert(!mob && !last_mob && !tmp_mob && !last_mob_followable);
	}
}
P_char spawn(int room, int rnum = 0)
{
	P_char ch = read_mobile(rnum, REAL);
	char_to_room(ch, room, 0);
	return ch;
}
void add_item(int keeper, int vnum, int slot = 0)
{
	std::vector<std::string> row(34, "0");
	row[0] = std::to_string(saved_items.size() + 1);
	row[29] = std::to_string(1000 + saved_items.size() + 1);
	row[1] = std::to_string(keeper);
	row[2] = std::to_string(vnum);
	row[3] = std::to_string(slot);
	for (int i = 16; i <= 19; ++i)
		row[i] = "";
	saved_items.push_back(row);
}
bool has_item(P_char ch, int rnum)
{
	for (P_obj obj = ch->carrying; obj; obj = obj->next_content)
		if (obj->R_num == rnum)
			return true;
	return false;
}
int main(int argc, char **argv)
{
	// Old saved flags must not remove a prototype-owned restriction.
	Object unique{};
	unique.prototype_unique_equipped = true;
	sql_restore_item_instance_fields(&unique, "4", nullptr, nullptr, nullptr);
	assert(unique.extra2_flags == (ITEM2_UNIQUE_EQUIPPED | 4));

	assert(argc == 2);
	const std::string scenario = argv[1];
	for (int i = 0; i < 3; ++i)
	{
		world[i].number = 200 + i;
		mob_index[i].virtual_number = 100 + i;
	}
	for (int i = 0; i < 4; ++i)
	{
		shop_index[i].keeper = 0;
		shop_index[i].in_room = 200 + (i % 3);
		shop_index[i].shop_is_roaming = 0;
	}
	if (scenario == "reset")
	{
		// The original durable identity remains roaming for restore compatibility,
		// but its configured anchor still receives a room-scoped reset.
		shop_index[0].shop_is_roaming = 1;
		P_char incumbent = spawn(0);
		obj_to_char(read_object(90, REAL), incumbent);
		for (int force : { 1, 2, 0 })
		{
			// Ordinary resets also must respect room occupancy below the global limit.
			command.arg2 = force ? 1 : 10;
			reset_mobile(force, true);
			assert(births == 1 && world[0].people == incumbent &&
			       has_item(incumbent, 90));
		}
		command.arg3 = 1;
		command.arg2 = 1;
		reset_mobile(0,
			     false); // Fixed shop identity is room-scoped, not global-vnum scoped.
		assert(births == 2 && world[1].people &&
		       world[1].people->only.npc->shopkeeper_shop_id == 1);
		extract_char(world[1].people);
		command.arg2 = 10;
		reset_mobile(0, false); // A killed keeper can respawn.
		assert(births == 3);
		world[1].people->shopkeeper = false;
		reset_mobile(1, false); // Non-shop NPC population behavior is unchanged.
		assert(births == 4);

		// Reconciliation can preserve a fixed keeper that walked away from its
		// configured room. The initial zone reset must not create a second identity.
		shop_index[3].keeper = 1;
		shop_index[3].in_room = 202;
		command.arg1 = 1;
		command.arg2 = 10;
		command.arg3 = 2;
		P_char moved = spawn(2, 1);
		GET_BIRTHPLACE(moved) = 202;
		bind_shopkeeper(moved, 3);
		unlink_room(moved);
		char_to_room(moved, 1, 0);
		const int births_before_moved_reset = births;
		reset_mobile(2, true);
		assert(births == births_before_moved_reset && !world[2].people &&
		       world[1].people == moved);

		command.arg3 = NOWHERE;
		reset_mobile(1, false); // Existing invalid-room handling still rejects placement.
	}
	else if (scenario == "refill" || scenario == "unsold" || scenario == "excess" ||
		 scenario == "recovery" || scenario == "refill-failure")
	{
		P_char fresh = spawn(0);
		bind_shopkeeper(fresh, 0);
		P_obj bag = read_object(83185, REAL);
		bag->contains = read_object(91, REAL);
		bag->contains->loc_p = LOC_INSIDE;
		bag->contains->loc.inside = bag;
		obj_to_char(bag, fresh);
		obj_to_char(read_object(3102, REAL), fresh);
		obj_to_char(read_object(3102, REAL), fresh);
		obj_to_char(read_object(80, REAL), fresh);
		saved_keepers = { { "0", "10", "100", "200" } };
		add_item(10, 90); // Unrelated player-sold goods.
		add_item(10, 3102); // Partially sold stock.
		add_item(10, 83185, 1); // Equipment never counts as sale stock.
		if (scenario == "unsold" || scenario == "excess")
			add_item(10, 83185);
		if (scenario == "unsold")
		{
			add_item(10, 92);
			saved_items.back()[20] = "4";
			saved_items.back()[5] = "777";
		}
		if (scenario == "excess")
			add_item(10, 83185);
		shop_index[0].number_items_produced = 1;
		shop_index[0].producing[0] = 80;
		if (scenario == "refill-failure")
		{
			read_object_fail_rnum = 80;
			assert(!sql_restore_shopkeepers(true));
			assert(world[0].people == fresh && !fresh->next_in_room);
			assert(has_item(fresh, 83185) && has_item(fresh, 3102));
		}
		else
		{
			assert(sql_restore_shopkeepers(scenario != "recovery"));
			P_char keeper = world[0].people;
			int bags = 0, potions = 0;
			bool retained_bag = false;
			for (P_obj item = keeper->carrying; item; item = item->next_content)
			{
				bags += item->R_num == 83185;
				potions += item->R_num == 3102;
				if (scenario == "unsold" && item->R_num == 83185)
					assert(item->contains && item->contains->R_num == 92 &&
					       item->contains->cost == 777);
				if (item == bag)
				{
					retained_bag = true;
					assert(item->contains && item->contains->R_num == 91);
					assert(item->contains->loc.inside == item);
				}
			}
			assert(bags == (scenario == "recovery" ? 0 : scenario == "excess" ? 2 : 1));
			assert(potions == (scenario == "recovery" ? 1 : 2));
			assert(retained_bag == (scenario == "refill"));
			assert(has_item(keeper, 90) && has_item(keeper, 80));
			assert(keeper->equipment[0] && keeper->equipment[0]->R_num == 83185);
			assert(!keeper->next_in_room);
			reset_mobile(0, true); // An ordinary reset cannot add any more stock.
		}
	}
	else if (scenario == "refill-new")
	{
		P_char fresh = spawn(0);
		bind_shopkeeper(fresh, 0);
		obj_to_char(read_object(90, REAL), fresh);
		assert(sql_restore_shopkeepers(true));
		assert(world[0].people == fresh && !fresh->next_in_room && has_item(fresh, 90));
	}
	else if (scenario == "shared" || scenario == "refill-shared")
	{
		P_char ambiguous = spawn(0);
		obj_to_char(read_object(90, REAL), ambiguous);
		spawn(0);
		P_char bound = spawn(1);
		obj_to_char(read_object(91, REAL), bound);
		P_char elsewhere = spawn(2);
		P_char player = spawn(0);
		player->npc = false;
		saved_keepers = { { "0", "10", "100", "200" }, { "1", "11", "100", "201" } };
		add_item(10, 70);
		add_item(11, 71);
		add_item(11, 72, 1);
		saved_affects = { { "11", "1", "2", "3", "4", "0", "0", "0", "0", "0" } };
		saved_item_affects = { { "2", "3", "4", "2" } };
		shop_index[0].number_items_produced = shop_index[1].number_items_produced = 1;
		shop_index[0].producing[0] = 80;
		shop_index[1].producing[0] = 81;
		assert(sql_restore_shopkeepers(scenario == "refill-shared"));
		P_char first = world[0].people, second = world[1].people;
		assert(first->next_in_room == player && player->next_in_room);
		assert(!second->next_in_room && world[2].people == elsewhere);
		assert(has_item(first, 70) && has_item(first, 80) && !has_item(first, 81));
		assert(has_item(second, 71) && has_item(second, 81) && !has_item(second, 80));
		assert(second->equipment[0]->R_num == 72 && second->affects == 1);
		for (P_obj stock = second->carrying; stock; stock = stock->next_content)
			if (stock->R_num == 71)
				assert(stock->affected[2].location == 3 &&
				       stock->affected[2].modifier == 4);
		assert(has_item(ambiguous, 90) && !has_item(first, 90));
		assert(has_item(second, 91) == (scenario == "refill-shared"));
		assert(shop_index[0].dirty && shop_index[1].dirty);
		assert(mob_index[0].number == 6);
	}
	else if (scenario == "stale-root" || scenario == "stale-tree" || scenario == "stale-child")
	{
		saved_keepers = { { "0", "10", "100", "200" } };
		add_item(10, 70);
		add_item(10, 71);
		saved_items[1][20] = "1";
		add_item(10, 72, 1);
		foreign_uids.insert(scenario == "stale-child" ? 1002 : 1001);
		if (scenario == "stale-tree")
			foreign_uids.insert(1002);
		assert(sql_restore_shopkeepers());
		P_char keeper = world[0].people;
		assert(keeper && keeper->equipment[0]->obj_uid == 1003);
		if (scenario == "stale-tree")
			assert(!keeper->carrying);
		else if (scenario == "stale-root")
			assert(keeper->carrying->obj_uid == 1002 && !keeper->carrying->contains);
		else
			assert(keeper->carrying->obj_uid == 1001 && !keeper->carrying->contains);
	}
	else if (scenario == "stale-duplicate")
	{
		saved_keepers = { { "0", "10", "100", "200" }, { "1", "11", "100", "201" } };
		add_item(10, 70);
		add_item(11, 70);
		saved_items[1][29] = saved_items[0][29];
		matching_shop_owner = 1;
		assert(sql_restore_shopkeepers());
		assert(world[0].people->carrying->obj_uid == 1001 && !world[1].people->carrying);
	}
	else if (scenario == "resale-legacy" || scenario == "ownership-failure")
	{
		saved_keepers = { { "0", "10", "100", "200" } };
		add_item(10, 70);
		foreign_uids.insert(1001);
		legacy_resale = scenario == "resale-legacy";
		fail_owner_query = !legacy_resale;
		assert(sql_restore_shopkeepers() == legacy_resale);
		if (legacy_resale)
			assert(world[0].people->carrying->obj_uid == 1001);
		else
			assert(!character_list && objects.empty() && !world[0].people);
	}
	else if (scenario == "uid-legacy")
	{
		saved_keepers = { { "0", "10", "100", "200" } };
		add_item(10, 70);
		saved_items[0][29].clear();
		assert(sql_restore_shopkeepers());
		assert(world[0].people->carrying->obj_uid != 0);
	}
	else if (scenario == "uid-duplicate" || scenario == "uid-invalid")
	{
		saved_keepers = { { "0", "10", "100", "200" } };
		add_item(10, 70);
		add_item(10, 71);
		saved_items[1][29] = scenario == "uid-duplicate" ? saved_items[0][29] : "0";
		assert(!sql_restore_shopkeepers());
		assert(!character_list && objects.empty() && !world[0].people);
	}
	else if (scenario == "duplicate")
	{
		// DB orders newest snapshot first; only its stock should materialize.
		saved_keepers = { { "1", "11", "100", "201" }, { "1", "12", "100", "201" } };
		add_item(11, 71);
		assert(sql_restore_shopkeepers());
		assert(births == 1 && objects.size() == 1 && world[1].people &&
		       !world[1].people->next_in_room);
		assert(has_item(world[1].people, 71) && !has_item(world[1].people, 72));
		assert(shop_index[1].dirty && !shop_index[0].dirty);
	}
	else if (scenario == "cleanup")
	{
		saved_keepers = { { "0", "10", "100", "200" } };
		add_item(10, 60);
		fail_affects_query = true;
		assert(!sql_restore_shopkeepers());
		assert(!character_list && objects.empty() && !world[0].people &&
		       mob_index[0].number == 0);
	}
	else if (scenario == "invalid")
	{
		saved_keepers = { { "0", "10", "100", "200" }, { "-1", "11", "100", "201" },
				  { "4", "12", "100", "201" }, { "1", "13", "101", "201" },
				  { "2", "14", "100", "999" }, { "3", "15", "999", "201" } };
		for (int id = 10; id <= 15; ++id)
			add_item(id, id + 50);
		assert(!sql_restore_shopkeepers());
		assert(!character_list && objects.empty() && !world[0].people && !world[1].people &&
		       !world[2].people && mob_index[0].number == 0);
	}
	else
		assert(false);
	for (P_obj item : objects)
		if (item->db_item_id && !saved_items[item->db_item_id - 1][29].empty())
			assert(item->obj_uid == std::stoul(saved_items[item->db_item_id - 1][29]));
	while (character_list)
		extract_char(character_list);
	for (P_obj obj : objects)
	{
		free(obj->name);
		free(obj->short_description);
		free(obj->description);
		free(obj->action_description);
		delete obj;
	}
}
