/****************************************************************************
 *
 *  File: world_recovery_pipeline.c                             Part of Duris
 *  Usage: world recovery pipeline: capture, publish, and health
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#include "combat/trap_legacy.h"
#include "classes/necromancy.h"
#include "guild/artifact_admission.h"
#include "guild/artifact_population_repository.h"
#include "world/world_recovery_pipeline.h"

#include "persistence/copyover.h"
#include "combat/training_dummy.h"
#include "world/generated_npc_state.h"
#include "world/db.h"
#include "item/item_ownership_runtime.h"
#include "core/prototypes.h"
#include "redis/redis_floor_runtime.h"
#include "ships/ships.h"
#include "core/utils.h"
#include "world/world_recovery_codec.h"
#include "world/world_recovery_npc_items.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <map>
#include <optional>
#include <tuple>
#include <new>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <zlib.h>

extern struct zone_data *zone_table;
extern struct room_data *world;
extern P_char character_list;
extern P_obj object_list;
extern int top_of_world;
extern int top_of_zone_table;
extern bool sql_persistence_reconcile_world_recovery_items(
	const world_recovery_authority_item *items, size_t count,
	item_ownership_runtime_entry *authoritative, size_t authoritative_capacity);
extern bool
sql_persistence_world_recovery_items_owned(const std::vector<world_recovery_authority_item> &items,
					   std::unordered_set<uint64_t> *owned);
namespace
{
/* Recovery fixtures are intentionally linkable without the gameplay module;
 * inspect the persisted runtime marker locally at this low-level boundary. */
bool recovery_training_dummy_is(P_char ch)
{
	return ch && IS_NPC(ch) && ch->only.npc && ch->only.npc->training_dummy;
}

enum class capture_stage : uint8_t
{
	idle,
	mobs,
	objects,
	doors,
	zones,
};

struct record_header
{
	uint32_t size;
	uint8_t type;
	uint8_t reserved[3];
};

struct recovery_generation
{
	uint64_t sequence = 0;
	int64_t timestamp = 0;
	uint32_t mob_count = 0;
	uint32_t object_count = 0;
	uint32_t door_count = 0;
	uint32_t zone_count = 0;
	std::vector<unsigned char> blob;
};

struct capture_state
{
	capture_stage stage = capture_stage::idle;
	recovery_generation generation;
	P_char next_character = nullptr;
	P_obj next_object = nullptr;
	// Every item written so far.
	std::unordered_set<uint64_t> item_uids;
	int room = 0;
	int direction = 0;
	int zone = 0;
	std::chrono::steady_clock::time_point started = {};
};

std::mutex recovery_mutex;
std::condition_variable generation_available;
std::deque<recovery_generation> queued;
std::deque<world_recovery_completion> completions;
std::thread publisher_worker;
world_recovery_publish_fn publish_callback = nullptr;
void *publish_context = nullptr;
world_recovery_health health = {};
capture_state active_capture;
uint64_t next_sequence = 1;
bool stop_requested = false;
bool worker_busy = false;
bool capture_failure_pending = false;
world_recovery_completion capture_failure_completion = {};
std::array<unsigned char, WORLD_RECOVERY_MAX_RECORD_BYTES> capture_buffer = {};
// One object record's items as they are captured. Every capture is on the game thread.
std::array<world_recovery_item_snapshot, WORLD_RECOVERY_MAX_ITEM_TREE> capture_items = {};

struct planned_mob
{
	std::vector<unsigned char> record;
	int room_rnum = NOWHERE;
};

struct planned_object
{
	artifact_payload_domain source_domain = artifact_payload_domain::redis_generation;
	uint64_t source_context = 0;
	int room_rnum = NOWHERE;
	int room_vnum = 0;
	std::vector<world_recovery_item_snapshot> items;
	P_obj existing_root = nullptr;
	std::optional<size_t> roamer;
	int wear_slot = -1;
	bool detached = false;
};

struct recovery_plan
{
	world_recovery_header header = {};
	std::vector<planned_mob> mobs;
	std::vector<planned_object> objects;
	std::vector<planned_object> roamer_items;
	std::vector<copyover_room> doors;
	std::vector<zone_age_entry> zones;
	std::vector<world_recovery_authority_item> authority_items;
	std::unordered_set<uint64_t> item_uids;
};

uint64_t elapsed_msec(std::chrono::steady_clock::time_point started)
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
					     std::chrono::steady_clock::now() - started)
					     .count());
}

bool append_record(recovery_generation &generation, world_recovery_record_type type,
		   const void *data, size_t size)
{
	if (!data || !size || size > WORLD_RECOVERY_MAX_RECORD_BYTES)
		return false;
	const size_t added = sizeof(record_header) + size;
	if (generation.blob.size() > WORLD_RECOVERY_MAX_BYTES - added)
		return false;
	try
	{
		const size_t offset = generation.blob.size();
		generation.blob.resize(offset + added);
		record_header header = {};
		header.size = static_cast<uint32_t>(size);
		header.type = static_cast<uint8_t>(type);
		memcpy(generation.blob.data() + offset, &header, sizeof(header));
		memcpy(generation.blob.data() + offset + sizeof(header), data, size);
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	return true;
}

bool encode_generation(recovery_generation *generation, world_recovery_header *header)
{
	if (!generation || !header || generation->blob.size() < sizeof(world_recovery_header))
		return false;
	size_t source_offset = sizeof(world_recovery_header);
	size_t destination_offset = WORLD_RECOVERY_WIRE_HEADER_BYTES;
	std::array<unsigned char, WORLD_RECOVERY_MAX_RECORD_BYTES> encoded = {};
	while (source_offset < generation->blob.size())
	{
		if (generation->blob.size() - source_offset < sizeof(record_header))
			return false;
		record_header native_header = {};
		memcpy(&native_header, generation->blob.data() + source_offset,
		       sizeof(native_header));
		source_offset += sizeof(native_header);
		if (!native_header.size || native_header.size > WORLD_RECOVERY_MAX_RECORD_BYTES ||
		    native_header.size > generation->blob.size() - source_offset)
			return false;
		size_t encoded_size = 0;
		const auto type = static_cast<world_recovery_record_type>(native_header.type);
		if (!world_recovery_encode_record(type, generation->blob.data() + source_offset,
						  native_header.size, encoded.data(),
						  encoded.size(), &encoded_size) ||
		    encoded_size > UINT32_MAX ||
		    destination_offset + WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES + encoded_size >
			    source_offset + native_header.size ||
		    destination_offset >
			    generation->blob.size() - WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES ||
		    encoded_size > generation->blob.size() - destination_offset -
					   WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES)
			return false;
		if (!world_recovery_encode_record_header(
			    type, static_cast<uint32_t>(encoded_size),
			    generation->blob.data() + destination_offset,
			    generation->blob.size() - destination_offset))
			return false;
		destination_offset += WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES;
		memcpy(generation->blob.data() + destination_offset, encoded.data(), encoded_size);
		destination_offset += encoded_size;
		source_offset += native_header.size;
	}
	generation->blob.resize(destination_offset);
	memcpy(header->magic, "WR12", 4);
	header->schema_version = WORLD_RECOVERY_SCHEMA_VERSION;
	header->header_size = WORLD_RECOVERY_WIRE_HEADER_BYTES;
	header->sequence = generation->sequence;
	header->timestamp = generation->timestamp;
	header->payload_size = generation->blob.size() - WORLD_RECOVERY_WIRE_HEADER_BYTES;
	header->checksum = crc32(0, generation->blob.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES,
				 generation->blob.size() - WORLD_RECOVERY_WIRE_HEADER_BYTES);
	header->mob_count = generation->mob_count;
	header->object_count = generation->object_count;
	header->door_count = generation->door_count;
	header->zone_count = generation->zone_count;
	header->complete = 1;
	return world_recovery_encode_header(header, generation->blob.data(),
					    generation->blob.size());
}

void fail_capture(bool expired)
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	logit(LOG_SYS,
	      "redis: world recovery capture %s stage=%u bytes=%zu mobs=%u objs=%u doors=%u zones=%u",
	      expired ? "expired" : "failed", static_cast<unsigned int>(active_capture.stage),
	      active_capture.generation.blob.size(), active_capture.generation.mob_count,
	      active_capture.generation.object_count, active_capture.generation.door_count,
	      active_capture.generation.zone_count);
	capture_failure_completion = { active_capture.generation.sequence, false, 0, expired,
				       active_capture.generation.timestamp };
	capture_failure_pending = true;
	++health.capture_failures;
	if (expired)
		++health.capture_expirations;
	health.last_capture_duration_msec = elapsed_msec(active_capture.started);
	health.capture_active = false;
	active_capture = {};
}

bool submit_capture()
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	if (queued.size() >= WORLD_RECOVERY_QUEUE_CAPACITY)
		return false;
	const size_t bytes = active_capture.generation.blob.size();
	const uint64_t sequence = active_capture.generation.sequence;
	try
	{
		queued.push_back(std::move(active_capture.generation));
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	++health.submitted;
	health.last_submitted_sequence = sequence;
	health.queued_generations = queued.size();
	health.captured_bytes += bytes;
	health.high_water_bytes = std::max(health.high_water_bytes, static_cast<uint64_t>(bytes));
	health.capture_age_msec = elapsed_msec(active_capture.started);
	health.last_capture_duration_msec = health.capture_age_msec;
	health.capture_active = false;
	active_capture = {};
	generation_available.notify_one();
	return true;
}

bool capture_item_tree(P_obj object, int room_vnum, uint64_t root_uid, uint64_t parent_uid,
		       world_recovery_item_snapshot *items, uint32_t *count,
		       std::vector<item_ownership_runtime_entry> *copyover_custody)
{
	if (!object || !items || !count || *count >= WORLD_RECOVERY_MAX_ITEM_TREE ||
	    !object->obj_uid || OBJ_VNUM(object) <= 0)
		return false;
	const uint64_t item_uid = object->obj_uid;
	if (!root_uid)
		root_uid = item_uid;
	world_recovery_item_snapshot &entry = items[(*count)++];
	entry = {};
	entry.item_uid = item_uid;
	entry.root_item_uid = root_uid;
	entry.parent_item_uid = parent_uid;
	entry.vnum = OBJ_VNUM(object);
	entry.type = object->type;
	if (copyover_custody)
	{
		// The physical tree is authoritative. Native copyover may reuse matching
		// bookkeeping, but must never carry a former holder's custody forward.
		item_owner_identity owner = { item_owner_type::room,
					      static_cast<uint64_t>(room_vnum), 0 };
		uint64_t logical_root = root_uid, logical_parent = parent_uid;
		for (P_obj current = object; OBJ_INSIDE(current) && current->loc.inside;
		     current = current->loc.inside)
		{
			P_obj parent = current->loc.inside;
			if (parent->type == ITEM_CORPSE &&
			    IS_SET(parent->value[CORPSE_FLAGS], PC_CORPSE) &&
			    parent->value[CORPSE_PID] > 0 && parent->value[CORPSE_SAVEID] > 0)
			{
				owner = { item_owner_type::corpse,
					  item_corpse_owner_id(parent->value[CORPSE_PID],
							       parent->value[CORPSE_SAVEID]),
					  0 };
				logical_root = current->obj_uid;
				logical_parent = current == object ? 0 : parent_uid;
				break;
			}
		}
		item_ownership_runtime_entry authority = {};
		if (item_ownership_runtime_lookup(item_uid, &authority) &&
		    item_owner_identity_equal(authority.owner, owner) &&
		    authority.root_item_uid == logical_root &&
		    authority.parent_item_uid == logical_parent && authority.vnum == entry.vnum &&
		    authority.state == item_custody_state::active)
		{
			copyover_custody->push_back(authority);
			entry.flags |= WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED;
		}
	}
	for (int index = 0; index < NUMB_OBJ_VALS; ++index)
		entry.values[index] = object->value[index];
	for (int index = 0; index < 6; ++index)
		entry.timers[index] = static_cast<int64_t>(object->timer[index]);
	auto copy_text = [](char *destination, size_t capacity, const char *source)
	{
		if (!source)
			return true;
		const size_t length = strnlen(source, capacity);
		if (length >= capacity)
			return false;
		memcpy(destination, source, length + 1);
		return true;
	};
	if (!copy_text(entry.name, sizeof(entry.name), object->name) ||
	    !copy_text(entry.short_description, sizeof(entry.short_description),
		       object->short_description) ||
	    !copy_text(entry.description, sizeof(entry.description), object->description) ||
	    !copy_text(entry.action_description, sizeof(entry.action_description),
		       object->action_description))
		return false;
	entry.wear_flags = object->wear_flags;
	entry.extra_flags = object->extra_flags;
	entry.anti_flags = object->anti_flags;
	entry.anti2_flags = object->anti2_flags;
	entry.extra2_flags = object->extra2_flags;
	entry.weight = object->weight;
	entry.material = object->material;
	entry.cost = object->cost;
	entry.trap_eff = object->trap_eff;
	entry.trap_dam = object->trap_dam;
	entry.trap_charge = object->trap_charge;
	entry.trap_level = object->trap_level;
	entry.condition = object->condition;
	entry.craftsmanship = object->craftsmanship;
	entry.z_cord = object->z_cord;
	entry.bitvector = object->bitvector;
	entry.bitvector2 = object->bitvector2;
	entry.bitvector3 = object->bitvector3;
	entry.bitvector4 = object->bitvector4;
	entry.bitvector5 = object->bitvector5;
	for (int index = 0; index < MAX_OBJ_AFFECT; ++index)
	{
		entry.affect_locations[index] = object->affected[index].location;
		entry.affect_modifiers[index] = object->affected[index].modifier;
	}
	for (P_obj child = object->contains; child; child = child->next_content)
		if (!capture_item_tree(child, room_vnum, root_uid, item_uid, items, count,
				       copyover_custody))
			return false;
	return true;
}

int write_object_record(P_obj object, int room_vnum, char *buffer, size_t maximum,
			std::vector<item_ownership_runtime_entry> *copyover_custody = nullptr,
			std::optional<int32_t> roamer_slot = {})
{
	if (!object || !buffer || room_vnum < 0 || (room_vnum == 0 && !roamer_slot) ||
	    maximum < sizeof(world_recovery_object_record))
		return -1;
	uint32_t count = 0;
	if (!capture_item_tree(object, room_vnum, 0, 0, capture_items.data(), &count,
			       copyover_custody) ||
	    !count)
	{
		logit(LOG_SYS,
		      "redis: world recovery object tree rejected vnum=%d captured_items=%u root_uid=%s",
		      OBJ_VNUM(object), count, object->obj_uid ? "set" : "missing");
		return -1;
	}
	const size_t size = sizeof(world_recovery_object_record) +
			    static_cast<size_t>(count) * sizeof(world_recovery_item_snapshot);
	const size_t slot_bytes = roamer_slot ? sizeof(*roamer_slot) : 0;
	if (size + slot_bytes > maximum)
		return -1;
	const world_recovery_object_record record = { room_vnum, count };
	memcpy(buffer, &record, sizeof(record));
	memcpy(buffer + sizeof(record), capture_items.data(),
	       static_cast<size_t>(count) * sizeof(world_recovery_item_snapshot));
	if (roamer_slot)
		memcpy(buffer + size, &*roamer_slot, slot_bytes);
	return static_cast<int>(size + slot_bytes);
}

int write_mob_record(P_char mob, char *buffer, size_t maximum)
{
	if (!mob || recovery_training_dummy_is(mob) || !buffer || maximum < sizeof(copyover_mob))
		return -1;
	copyover_mob entry = {};
	const int mob_rnum = GET_RNUM(mob);
	if (mob_rnum < 0 || mob->in_room < 0 || mob->in_room > top_of_world)
		return -1;
	entry.vnum = mob_index[mob_rnum].virtual_number;
	entry.idnum = GET_IDNUM(mob);
	entry.room = world[mob->in_room].number;
	entry.hit = GET_HIT(mob);
	entry.max_hit = GET_MAX_HIT(mob);
	entry.mana = GET_MANA(mob);
	entry.max_mana = GET_MAX_MANA(mob);
	entry.vitality = GET_VITALITY(mob);
	entry.max_vitality = GET_MAX_VITALITY(mob);
	entry.position = GET_POS(mob);
	entry.birthplace = GET_BIRTHPLACE(mob);
	entry.shopkeeper_shop_id = mob->only.npc ? mob->only.npc->shopkeeper_shop_id : -1;
	transport_capture(mob, &entry.transport);
	// Currency is authoritative player state and must not be replayed from a fuzzy world view.
	entry.gold = 0;
	if (mob->specials.fighting)
	{
		P_char target = mob->specials.fighting;
		if (IS_NPC(target))
		{
			entry.fighting_type = 2;
			entry.fighting_id = GET_IDNUM(target);
		}
		else
		{
			entry.fighting_type = 1;
			if (GET_NAME(target))
				strlcpy(entry.fighting_name, GET_NAME(target),
					sizeof(entry.fighting_name));
		}
	}
	std::fill(std::begin(entry.equipment_vnums), std::end(entry.equipment_vnums), -1);
	entry.num_carrying = 0;
	for (affected_type *affect = mob->affected; affect; affect = affect->next)
	{
		if (sizeof(entry) +
			    (static_cast<size_t>(entry.num_affects) + 1) * sizeof(copyover_affect) >
		    maximum)
			return -1;
		++entry.num_affects;
	}
	memcpy(buffer, &entry, sizeof(entry));
	size_t offset = sizeof(entry);
	for (affected_type *affect = mob->affected; affect; affect = affect->next)
	{
		copyover_affect saved = {};
		saved.type = affect->type;
		saved.wear_off_message_index = affect->wear_off_message_index;
		saved.duration = affect->duration;
		saved.flags = affect->flags;
		saved.modifier = affect->modifier;
		saved.location = affect->location;
		saved.set_skill_selector(affect->loc2);
		saved.level = affect->level;
		saved.bitvector = affect->bitvector;
		saved.bitvector2 = affect->bitvector2;
		saved.bitvector3 = affect->bitvector3;
		saved.bitvector4 = affect->bitvector4;
		saved.bitvector5 = affect->bitvector5;
		memcpy(buffer + offset, &saved, sizeof(saved));
		offset += sizeof(saved);
	}
	std::string generated, extension;
	// Preserve the world snapshot's existing no-currency replay policy.
	if (!generated_npc_capture(mob, &generated, false))
		return -1;
	if (!generated.empty())
	{
		if (!generated_npc_extension_encode(entry.vnum, generated, &extension) ||
		    extension.size() > maximum - offset)
			return -1;
		memcpy(buffer + offset, extension.data(), extension.size());
		offset += extension.size();
	}
	return static_cast<int>(offset);
}

void publisher_main()
{
	{
		std::lock_guard<std::mutex> lock(recovery_mutex);
		health.worker_running = true;
	}
	for (;;)
	{
		recovery_generation generation;
		{
			std::unique_lock<std::mutex> lock(recovery_mutex);
			generation_available.wait(lock,
						  [] { return stop_requested || !queued.empty(); });
			if (stop_requested && queued.empty())
				break;
			generation = std::move(queued.front());
			queued.pop_front();
			worker_busy = true;
			health.worker_busy = true;
			health.queued_generations = queued.size();
		}

		world_recovery_header header = {};
		bool published = false;
		unsigned int attempts = 0;
		const auto started = std::chrono::steady_clock::now();
		if (encode_generation(&generation, &header))
		{
			for (; attempts < WORLD_RECOVERY_MAX_RETRIES && !published; ++attempts)
			{
				redis_shared_command_outcome outcome =
					REDIS_SHARED_OUTCOME_UNAVAILABLE;
				const uint64_t operation_started = redis_observability_now_usec();
				published = publish_callback &&
					    publish_callback(generation.blob.data(),
							     generation.blob.size(), &header,
							     &outcome, publish_context);
				if (published)
					outcome = REDIS_SHARED_OUTCOME_SUCCESS;
				const uint64_t operation_finished = redis_observability_now_usec();
				{
					std::lock_guard<std::mutex> lock(recovery_mutex);
					redis_worker_operation_record(
						&health.publish_operations, outcome,
						operation_finished >= operation_started ?
							operation_finished - operation_started :
							0);
				}
				if (!published)
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
		}

		std::lock_guard<std::mutex> lock(recovery_mutex);
		health.worker_runtime_msec = elapsed_msec(started);
		health.last_published_bytes = generation.blob.size();
		if (published)
			++health.published;
		else
			++health.publish_failures;
		if (completions.size() < WORLD_RECOVERY_QUEUE_CAPACITY * 2)
			completions.push_back({ generation.sequence, published, attempts, false,
						generation.timestamp });
		worker_busy = false;
		health.worker_busy = false;
	}
	std::lock_guard<std::mutex> lock(recovery_mutex);
	health.worker_running = false;
}

// An object that changes places while a capture runs can be met twice, in a container and
// then by itself, and boot refuses a generation that holds an item twice. The capture
// rejects the inconsistent generation rather than dropping an overlapping tree.
bool capture_tree_is_new(int record_size)
{
	const size_t count = (record_size - sizeof(world_recovery_object_record)) /
			     sizeof(world_recovery_item_snapshot);
	for (size_t index = 0; index < count; ++index)
		if (active_capture.item_uids.count(capture_items[index].item_uid))
		{
			logit(LOG_SYS,
			      "redis: world recovery capture rejected duplicate item uid=%llu vnum=%d",
			      static_cast<unsigned long long>(capture_items[index].item_uid),
			      capture_items[index].vnum);
			return false;
		}
	for (size_t index = 0; index < count; ++index)
		active_capture.item_uids.insert(capture_items[index].item_uid);
	return true;
}

bool capture_roamer_items(P_char mob)
{
	const int room = world[mob->in_room].number;
	size_t item_count = 0;
	auto capture = [&](P_obj item, int32_t slot)
	{
		const int size = write_object_record(
			item, room, reinterpret_cast<char *>(capture_buffer.data()),
			capture_buffer.size(), nullptr, slot);
		if (size <= 0)
			return false;
		const int tree_size = size - sizeof(slot);
		item_count += (tree_size - sizeof(world_recovery_object_record)) /
			      sizeof(world_recovery_item_snapshot);
		if (item_count > WORLD_RECOVERY_MAX_ITEM_TREE || !capture_tree_is_new(tree_size))
			return false;
		if (!append_record(active_capture.generation,
				   world_recovery_record_type::roamer_item, capture_buffer.data(),
				   size))
			return false;
		++active_capture.generation.object_count;
		return true;
	};
	try
	{
		for (int slot = 0; slot < MAX_WEAR; ++slot)
			if (mob->equipment[slot] && !capture(mob->equipment[slot], slot))
				return false;
		for (P_obj item = mob->carrying; item; item = item->next_content)
			if (!capture(item, -1))
				return false;
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	return true;
}

bool capture_one_record()
{
	switch (active_capture.stage)
	{
	case capture_stage::mobs:
		while (active_capture.next_character)
		{
			P_char ch = active_capture.next_character;
			active_capture.next_character = ch->next;
			// Dummies are deterministic boot fixtures, not durable world NPCs.
			// Replaying the prototype would drop their safety marker/profile.
			if (!IS_NPC(ch) || ch->in_room < 0 || GET_MASTER(ch) ||
			    ch->only.npc->summoned_instance || recovery_training_dummy_is(ch))
				return true;
			const int size = write_mob_record(
				ch, reinterpret_cast<char *>(capture_buffer.data()),
				capture_buffer.size());
			if (size <= 0 || !append_record(active_capture.generation,
							world_recovery_record_type::mob,
							capture_buffer.data(), size))
				return false;
			++active_capture.generation.mob_count;
			// Item trees immediately follow their owning ordinary 1255 record.
			return GET_VNUM(ch) != 1255 || capture_roamer_items(ch);
		}
		active_capture.stage = capture_stage::objects;
		active_capture.next_object = object_list;
		return true;
	case capture_stage::objects:
		while (active_capture.next_object)
		{
			P_obj obj = active_capture.next_object;
			active_capture.next_object = obj->next;
			if (!OBJ_ROOM(obj))
				return true;
			const int vnum = OBJ_VNUM(obj);
			if (world_recovery_restored_elsewhere(obj))
				return true;
			// Taking coins credits a wallet at once, so a captured pile could come
			// back after the coins were spent. Floor piles live in floor records.
			if (obj->type == ITEM_MONEY)
				return true;
			if (vnum == 2 && obj->value[6] > 0 &&
			    time(NULL) - static_cast<time_t>(obj->value[6]) > 86400)
				return true;
			const int size =
				write_object_record(obj, world[obj->loc.room].number,
						    reinterpret_cast<char *>(capture_buffer.data()),
						    capture_buffer.size());
			if (!size)
				return true;
			try
			{
				if (size > 0 && !capture_tree_is_new(size))
					return false;
			}
			catch (const std::bad_alloc &)
			{
				return false;
			}
			if (size < 0 || !append_record(active_capture.generation,
						       world_recovery_record_type::object,
						       capture_buffer.data(), size))
				return false;
			++active_capture.generation.object_count;
			return true;
		}
		active_capture.stage = capture_stage::doors;
		return true;
	case capture_stage::doors:
		while (active_capture.room <= top_of_world)
		{
			while (active_capture.direction < NUM_EXITS)
			{
				const int direction = active_capture.direction++;
				if (!world[active_capture.room].dir_option[direction] ||
				    !IS_SET(world[active_capture.room]
						    .dir_option[direction]
						    ->exit_info,
					    EX_ISDOOR))
					continue;
				const int size = copyover_write_door_to_buffer(
					active_capture.room, direction,
					reinterpret_cast<char *>(capture_buffer.data()),
					capture_buffer.size());
				if (size <= 0 || !append_record(active_capture.generation,
								world_recovery_record_type::door,
								capture_buffer.data(), size))
					return false;
				++active_capture.generation.door_count;
				return true;
			}
			++active_capture.room;
			active_capture.direction = 0;
			return true;
		}
		active_capture.stage = capture_stage::zones;
		return true;
	case capture_stage::zones:
		if (active_capture.zone <= top_of_zone_table)
		{
			const int size = copyover_write_zone_age_to_buffer(
				active_capture.zone++,
				reinterpret_cast<char *>(capture_buffer.data()),
				capture_buffer.size());
			if (size <= 0 || !append_record(active_capture.generation,
							world_recovery_record_type::zone,
							capture_buffer.data(), size))
				return false;
			++active_capture.generation.zone_count;
			return true;
		}
		return submit_capture();
	case capture_stage::idle:
		return true;
	}
	return false;
}
} // namespace

bool world_recovery_pipeline_init(world_recovery_publish_fn publish, void *context)
{
	if (!publish)
		return false;
	{
		std::lock_guard<std::mutex> lock(recovery_mutex);
		if (health.initialized)
			return false;
		health = {};
		health.initialized = true;
		publish_callback = publish;
		publish_context = context;
		stop_requested = false;
		worker_busy = false;
		capture_failure_pending = false;
		capture_failure_completion = {};
	}
	try
	{
		publisher_worker = std::thread(publisher_main);
	}
	catch (const std::system_error &)
	{
		std::lock_guard<std::mutex> lock(recovery_mutex);
		health.initialized = false;
		return false;
	}
	return true;
}

bool world_recovery_pipeline_set_sequence_floor(uint64_t durable_sequence)
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	if (!health.initialized || health.capture_active || !queued.empty() || worker_busy ||
	    !completions.empty() || capture_failure_pending || durable_sequence == UINT64_MAX)
		return false;
	next_sequence = std::max(next_sequence, durable_sequence + 1);
	health.last_acknowledged_sequence =
		std::max(health.last_acknowledged_sequence, durable_sequence);
	return true;
}

bool world_recovery_restored_elsewhere(P_obj obj)
{
	const int vnum = OBJ_VNUM(obj);
	return vnum == VOBJ_PANEL || vnum == VOBJ_ALL_SHIPS || vnum == VOBJ_CARGO_CRATE ||
	       (obj->type == ITEM_CORPSE && IS_SET(obj->value[1], PC_CORPSE));
}

uint64_t world_recovery_pipeline_floor_sequence(void)
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	return next_sequence - 1;
}

void world_recovery_pipeline_shutdown(void)
{
	{
		std::lock_guard<std::mutex> lock(recovery_mutex);
		stop_requested = true;
		generation_available.notify_all();
	}
	if (publisher_worker.joinable())
		publisher_worker.join();
	std::lock_guard<std::mutex> lock(recovery_mutex);
	queued.clear();
	completions.clear();
	capture_failure_pending = false;
	capture_failure_completion = {};
	active_capture = {};
	health.initialized = false;
	health.capture_active = false;
	health.worker_busy = false;
	publish_callback = nullptr;
	publish_context = nullptr;
}

void world_recovery_pipeline_cancel(void)
{
	{
		std::lock_guard<std::mutex> lock(recovery_mutex);
		stop_requested = true;
		queued.clear();
		completions.clear();
		capture_failure_pending = false;
		capture_failure_completion = {};
		active_capture = {};
		health.capture_active = false;
		health.queued_generations = 0;
		generation_available.notify_all();
	}
	if (publisher_worker.joinable())
		publisher_worker.join();
	std::lock_guard<std::mutex> lock(recovery_mutex);
	health.initialized = false;
	health.worker_busy = false;
	publish_callback = nullptr;
	publish_context = nullptr;
}

bool world_recovery_pipeline_request(void)
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	if (!health.initialized || stop_requested)
		return false;
	++health.requested;
	if (active_capture.stage != capture_stage::idle || !queued.empty() || worker_busy ||
	    !completions.empty() || capture_failure_pending)
	{
		++health.coalesced;
		return true;
	}
	active_capture = {};
	active_capture.stage = capture_stage::mobs;
	active_capture.generation.sequence = next_sequence++;
	active_capture.generation.timestamp = time(NULL);
	try
	{
		// Reserved whole, so that appending a record never moves what is captured.
		active_capture.generation.blob.reserve(WORLD_RECOVERY_MAX_BYTES);
		active_capture.generation.blob.resize(sizeof(world_recovery_header));
	}
	catch (const std::bad_alloc &)
	{
		active_capture = {};
		++health.capture_failures;
		return false;
	}
	active_capture.next_character = character_list;
	active_capture.started = std::chrono::steady_clock::now();
	health.capture_active = true;
	return true;
}

void world_recovery_pipeline_pulse(void)
{
	{
		std::lock_guard<std::mutex> lock(recovery_mutex);
		if (!health.capture_active)
			return;
	}
	if (world_recovery_capture_age_expired(elapsed_msec(active_capture.started)))
	{
		fail_capture(true);
		return;
	}
	// Time is the only limit: a step is as little as one room looked at.
	const auto deadline = std::chrono::steady_clock::now() +
			      std::chrono::microseconds(WORLD_RECOVERY_CAPTURE_TIME_BUDGET_USEC);
	while (std::chrono::steady_clock::now() < deadline)
	{
		if (!capture_one_record())
		{
			fail_capture(false);
			return;
		}
		std::lock_guard<std::mutex> lock(recovery_mutex);
		++health.captured_records;
		if (!health.capture_active)
			return;
	}
}

bool world_recovery_pipeline_take_completion(world_recovery_completion *completion)
{
	if (!completion)
		return false;
	std::lock_guard<std::mutex> lock(recovery_mutex);
	if (capture_failure_pending)
	{
		*completion = capture_failure_completion;
		capture_failure_pending = false;
		capture_failure_completion = {};
		return true;
	}
	if (completions.empty())
		return false;
	*completion = completions.front();
	completions.pop_front();
	if (completion->published && completion->sequence == health.last_submitted_sequence &&
	    completion->sequence > health.last_acknowledged_sequence)
	{
		health.last_acknowledged_sequence = completion->sequence;
		health.last_acknowledged_timestamp = completion->timestamp;
	}
	else if (completion->published)
		++health.stale_completions;
	return true;
}

bool world_recovery_pipeline_drain(uint64_t timeout_msec)
{
	if (!timeout_msec)
		return false;
	const auto deadline =
		std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_msec);
	while (std::chrono::steady_clock::now() < deadline)
	{
		world_recovery_pipeline_pulse();
		{
			std::lock_guard<std::mutex> lock(recovery_mutex);
			if (!health.capture_active && queued.empty() && !worker_busy &&
			    completions.empty() && !capture_failure_pending)
				return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return false;
}

bool world_recovery_pipeline_busy(void)
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	return health.capture_active || !queued.empty() || worker_busy || !completions.empty() ||
	       capture_failure_pending;
}

bool world_recovery_capture_age_expired(uint64_t age_msec)
{
	return age_msec >= WORLD_RECOVERY_CAPTURE_MAX_AGE_MSEC;
}

world_recovery_health world_recovery_pipeline_health_copy(void)
{
	std::lock_guard<std::mutex> lock(recovery_mutex);
	world_recovery_health snapshot = health;
	redis_worker_operation_prepare_snapshot(&snapshot.publish_operations);
	snapshot.queued_generations = queued.size();
	if (health.capture_active)
		snapshot.capture_age_msec = elapsed_msec(active_capture.started);
	snapshot.last_acknowledged_age_sec =
		health.last_acknowledged_timestamp ?
			time(NULL) - health.last_acknowledged_timestamp :
			-1;
	return snapshot;
}

bool world_recovery_validate(const unsigned char *data, size_t size, int max_age_seconds,
			     uint64_t minimum_sequence, world_recovery_header *header_out)
{
	if (!data || size < WORLD_RECOVERY_WIRE_HEADER_BYTES || size > WORLD_RECOVERY_MAX_BYTES ||
	    max_age_seconds <= 0)
		return false;
	world_recovery_header header = {};
	if (!world_recovery_decode_header(data, size, &header) || memcmp(header.magic, "WR12", 4) ||
	    header.schema_version != WORLD_RECOVERY_SCHEMA_VERSION ||
	    header.header_size != WORLD_RECOVERY_WIRE_HEADER_BYTES || !header.complete ||
	    header.sequence < minimum_sequence ||
	    header.payload_size != size - WORLD_RECOVERY_WIRE_HEADER_BYTES)
		return false;
	const time_t now = time(NULL);
	if (static_cast<int64_t>(static_cast<time_t>(header.timestamp)) != header.timestamp ||
	    header.timestamp <= 0 || header.timestamp > static_cast<int64_t>(now) + 60 ||
	    static_cast<int64_t>(now) - header.timestamp > max_age_seconds)
		return false;
	if (crc32(0, data + WORLD_RECOVERY_WIRE_HEADER_BYTES, header.payload_size) !=
	    header.checksum)
		return false;
	size_t offset = WORLD_RECOVERY_WIRE_HEADER_BYTES;
	uint32_t mobs = 0, objects = 0, doors = 0, zones = 0;
	while (offset < size)
	{
		if (size - offset < WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES)
			return false;
		world_recovery_record_type type = {};
		uint32_t record_size = 0;
		if (!world_recovery_decode_record_header(data + offset, size - offset, &type,
							 &record_size))
			return false;
		offset += WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES;
		if (record_size > size - offset)
			return false;
		size_t native_size = 0;
		if (!world_recovery_record_native_size(type, data + offset, record_size,
						       &native_size))
			return false;
		switch (type)
		{
		case world_recovery_record_type::mob:
			++mobs;
			break;
		case world_recovery_record_type::object:
		case world_recovery_record_type::roamer_item:
			++objects;
			break;
		case world_recovery_record_type::door:
			++doors;
			break;
		case world_recovery_record_type::zone:
			++zones;
			break;
		}
		offset += record_size;
	}
	if (mobs != header.mob_count || objects != header.object_count ||
	    doors != header.door_count || zones != header.zone_count)
		return false;
	if (header_out)
		*header_out = header;
	return true;
}

namespace
{
P_obj find_object_uid(uint64_t item_uid)
{
	for (P_obj object = object_list; object; object = object->next)
		if (object->obj_uid == item_uid)
			return object;
	return nullptr;
}

bool existing_tree_matches(const planned_object &planned)
{
	if (!planned.existing_root || planned.items.empty() || !OBJ_ROOM(planned.existing_root) ||
	    world[planned.existing_root->loc.room].number != planned.room_vnum)
		return false;
	for (const world_recovery_item_snapshot &item : planned.items)
	{
		P_obj object = find_object_uid(item.item_uid);
		if (!object || OBJ_VNUM(object) != item.vnum)
			return false;
		if (!item.parent_item_uid)
		{
			if (object != planned.existing_root)
				return false;
		}
		else if (!OBJ_INSIDE(object) || !object->loc.inside ||
			 object->loc.inside->obj_uid != item.parent_item_uid)
			return false;
	}
	size_t live_count = 0;
	std::array<P_obj, WORLD_RECOVERY_MAX_ITEM_TREE> pending = {};
	size_t pending_count = 1;
	pending[0] = planned.existing_root;
	while (pending_count)
	{
		P_obj object = pending[--pending_count];
		if (++live_count > planned.items.size())
			return false;
		for (P_obj child = object->contains; child; child = child->next_content)
		{
			if (pending_count >= pending.size())
				return false;
			pending[pending_count++] = child;
		}
	}
	return live_count == planned.items.size();
}

bool add_object_tree(recovery_plan *plan, int room_vnum,
		     std::vector<world_recovery_item_snapshot> items,
		     artifact_payload_domain domain, uint64_t context,
		     std::optional<size_t> roamer = {}, int wear_slot = -1)
{
	if (!plan || items.empty())
		return false;
	planned_object planned;
	planned.source_domain = domain;
	planned.source_context = context;
	planned.roamer = roamer;
	planned.wear_slot = wear_slot;
	planned.detached = roamer.has_value();
	planned.items = std::move(items);
	planned.room_vnum = room_vnum;
	planned.room_rnum = real_room(room_vnum);
	if (planned.room_rnum < 0 || planned.room_rnum > top_of_world)
		return false;
	if (roamer)
	{
		copyover_mob owner{};
		memcpy(&owner, plan->mobs[*roamer].record.data(), sizeof(owner));
		if (owner.room != room_vnum)
			return false;
	}
	const auto root_uid = planned.items[0].item_uid;
	for (const auto &item : planned.items)
	{
		if (real_object(item.vnum) < 0 ||
		    (roamer && (item.flags & WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED)))
			return false;
		try
		{
			if (!plan->item_uids.insert(item.item_uid).second)
				return false;
			if (item.flags & WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED)
				plan->authority_items.push_back({ item.item_uid, item.root_item_uid,
								  item.parent_item_uid,
								  planned.room_vnum, item.vnum });
		}
		catch (const std::bad_alloc &)
		{
			return false;
		}
	}
	planned.existing_root = find_object_uid(root_uid);
	for (const world_recovery_item_snapshot &item : planned.items)
		if (find_object_uid(item.item_uid) &&
		    (roamer || !planned.existing_root || !existing_tree_matches(planned)))
			return false;
	try
	{
		auto &objects = roamer ? plan->roamer_items : plan->objects;
		objects.push_back(std::move(planned));
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	return true;
}

bool add_object_record(recovery_plan *plan, const unsigned char *data, size_t size,
		       artifact_payload_domain domain, uint64_t context,
		       std::optional<size_t> roamer = {}, int wear_slot = -1)
{
	world_recovery_object_record record = {};
	std::vector<world_recovery_item_snapshot> items;
	return plan && world_recovery_read_object_record(data, size, &record, &items) &&
	       add_object_tree(plan, record.room_vnum, std::move(items), domain, context, roamer,
			       wear_slot);
}

// Remove the items `gone` selects from a tree, with everything inside them, and
// return their uids. Removing the root empties the tree.
template <typename Selector> std::unordered_set<uint64_t>
prune_items(std::vector<world_recovery_item_snapshot> *items, Selector gone)
{
	std::unordered_set<uint64_t> removed;
	for (bool grew = true; grew;)
	{
		grew = false;
		for (const world_recovery_item_snapshot &item : *items)
			if (!removed.count(item.item_uid) &&
			    (gone(item.item_uid) || removed.count(item.parent_item_uid)))
			{
				removed.insert(item.item_uid);
				grew = true;
			}
	}
	std::erase_if(*items, [&](const world_recovery_item_snapshot &item)
		      { return removed.count(item.item_uid) != 0; });
	return removed;
}

bool build_recovery_plan(const unsigned char *data, size_t size, int max_age_seconds,
			 uint64_t minimum_sequence, recovery_plan *plan, bool boot_preflight)
{
	if (!plan ||
	    !world_recovery_validate(data, size, max_age_seconds, minimum_sequence, &plan->header))
		return false;
	size_t offset = WORLD_RECOVERY_WIRE_HEADER_BYTES;
	size_t record_index = 0;
	bool follows_roamer = false;
	std::array<bool, MAX_WEAR> slots{};
	size_t roamer_item_count = 0;
	while (offset < size)
	{
		world_recovery_record_type type = {};
		uint32_t record_size = 0;
		if (!world_recovery_decode_record_header(data + offset, size - offset, &type,
							 &record_size))
		{
			logit(LOG_SYS, "redis: world recovery record header rejected index=%zu",
			      record_index);
			return false;
		}
		offset += WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES;
		std::vector<unsigned char> native_record;
		if (record_size > size - offset ||
		    !world_recovery_decode_record(type, data + offset, record_size, &native_record))
		{
			logit(LOG_SYS,
			      "redis: world recovery record decode rejected index=%zu type=%u",
			      record_index, static_cast<unsigned int>(type));
			return false;
		}
		const unsigned char *record_data = native_record.data();
		if (type != world_recovery_record_type::roamer_item)
			follows_roamer = false;
		switch (type)
		{
		case world_recovery_record_type::mob:
		{
			copyover_mob entry = {};
			memcpy(&entry, record_data, sizeof(entry));
			planned_mob planned;
			planned.room_rnum = real_room(entry.room);
			if (real_mobile(entry.vnum) < 0 || planned.room_rnum < 0 ||
			    planned.room_rnum > top_of_world || entry.max_hit <= 0 ||
			    entry.max_mana < 0 || entry.max_vitality < 0 || entry.gold < 0)
			{
				logit(LOG_SYS,
				      "redis: world recovery mob rejected index=%zu vnum=%d room=%d max_hit=%d max_mana=%d max_vitality=%d gold=%d",
				      record_index, entry.vnum, entry.room, entry.max_hit,
				      entry.max_mana, entry.max_vitality, entry.gold);
				return false;
			}
			const unsigned char *affect_data = record_data + sizeof(entry);
			for (int index = 0; index < entry.num_affects; ++index)
			{
				copyover_affect affect = {};
				memcpy(&affect,
				       affect_data + static_cast<size_t>(index) * sizeof(affect),
				       sizeof(affect));
				if (affect.location > APPLY_LAST)
				{
					logit(LOG_SYS,
					      "redis: world recovery mob affect rejected index=%zu vnum=%d location=%u",
					      record_index, entry.vnum,
					      static_cast<unsigned int>(affect.location));
					return false;
				}
			}
			try
			{
				planned.record = std::move(native_record);
				plan->mobs.push_back(std::move(planned));
				follows_roamer = entry.vnum == 1255;
				slots.fill(false);
				roamer_item_count = 0;
			}
			catch (const std::bad_alloc &)
			{
				return false;
			}
			break;
		}
		case world_recovery_record_type::roamer_item:
		{
			if (!follows_roamer)
				return false;
			int32_t slot;
			const size_t tree_bytes = native_record.size() - sizeof(slot);
			memcpy(&slot, record_data + tree_bytes, sizeof(slot));
			if (slot >= 0 && std::exchange(slots[slot], true))
				return false;
			roamer_item_count += (tree_bytes - sizeof(world_recovery_object_record)) /
					     sizeof(world_recovery_item_snapshot);
			if (roamer_item_count > WORLD_RECOVERY_MAX_ITEM_TREE ||
			    !add_object_record(plan, record_data, tree_bytes,
					       artifact_payload_domain::redis_generation,
					       plan->header.sequence, plan->mobs.size() - 1, slot))
				return false;
			break;
		}
		case world_recovery_record_type::object:
			if (!add_object_record(plan, record_data, native_record.size(),
					       artifact_payload_domain::redis_generation,
					       plan->header.sequence))
			{
				logit(LOG_SYS, "redis: world recovery object rejected index=%zu",
				      record_index);
				return false;
			}
			break;
		case world_recovery_record_type::door:
		{
			copyover_room door = {};
			memcpy(&door, record_data, sizeof(door));
			const int room = real_room(door.vnum);
			constexpr int ALLOWED_DOOR_FLAGS =
				EX_ISDOOR | EX_CLOSED | EX_LOCKED | EX_RSCLOSED | EX_RSLOCKED |
				EX_PICKABLE | EX_SECRET | EX_BLOCKED | EX_PICKPROOF | EX_WALLED |
				EX_SPIKED | EX_ILLUSION | EX_BREAKABLE;
			if (room < 0 || room > top_of_world || door.dir < 0 ||
			    door.dir >= NUM_EXITS ||
			    ((!world[room].dir_option[door.dir] ||
			      !IS_SET(world[room].dir_option[door.dir]->exit_info, EX_ISDOOR)) &&
			     !(boot_preflight && IS_SHIP_ROOM(room))) ||
			    !IS_SET(door.state, EX_ISDOOR) || (door.state & ~ALLOWED_DOOR_FLAGS))
			{
				logit(LOG_SYS,
				      "redis: world recovery door rejected index=%zu room=%d dir=%d state=%d",
				      record_index, door.vnum, door.dir, door.state);
				return false;
			}
			try
			{
				plan->doors.push_back(door);
			}
			catch (const std::bad_alloc &)
			{
				return false;
			}
			break;
		}
		case world_recovery_record_type::zone:
		{
			zone_age_entry zone = {};
			memcpy(&zone, record_data, sizeof(zone));
			if (zone.zone_rnum < 0 || zone.zone_rnum > top_of_zone_table ||
			    zone.age < 0 || zone.lifespan < 0 || zone.fullreset_age < 0 ||
			    zone.fullreset_lifespan < 0)
			{
				logit(LOG_SYS,
				      "redis: world recovery zone rejected index=%zu zone=%d age=%d lifespan=%d",
				      record_index, zone.zone_rnum, zone.age, zone.lifespan);
				return false;
			}
			try
			{
				plan->zones.push_back(zone);
			}
			catch (const std::bad_alloc &)
			{
				return false;
			}
			break;
		}
		}
		offset += record_size;
		++record_index;
	}
	const bool counts_match = plan->mobs.size() == plan->header.mob_count &&
				  plan->objects.size() + plan->roamer_items.size() ==
					  plan->header.object_count &&
				  plan->doors.size() == plan->header.door_count &&
				  plan->zones.size() == plan->header.zone_count;
	if (!counts_match)
		logit(LOG_SYS,
		      "redis: world recovery semantic counts rejected mobs=%zu/%u objs=%zu/%u doors=%zu/%u zones=%zu/%u",
		      plan->mobs.size(), plan->header.mob_count,
		      plan->objects.size() + plan->roamer_items.size(), plan->header.object_count,
		      plan->doors.size(), plan->header.door_count, plan->zones.size(),
		      plan->header.zone_count);
	return counts_match;
}

// A journaled tree is redundant only when every valid item UID is already held.
// A partial overlap contains unseen payload: let normal duplicate rejection stop
// recovery before reconciliation/materialization instead of silently discarding it.
bool floor_record_repeats(const recovery_plan &plan, const std::vector<unsigned char> &record)
{
	world_recovery_object_record header = {};
	std::vector<world_recovery_item_snapshot> items;
	if (!world_recovery_read_object_record(record.data(), record.size(), &header, &items))
		return false;
	return std::all_of(items.begin(), items.end(), [&](const auto &item)
			   { return plan.item_uids.count(item.item_uid) != 0; });
}

// An item the capture saw on the floor without an owner is held once its taker's save, or
// a command of the economy, has recorded it. The holder has the item, so it is left out
// of the tree it was captured in; put back, the next taker's save would claim the uid and
// the first holder would lose the item.
bool leave_out_owned_trees(recovery_plan *plan)
{
	std::vector<world_recovery_authority_item> items;
	std::unordered_set<uint64_t> owned, left_out;
	try
	{
		// A roamer has no room custody. Even a SQL claim in the same
		// room supersedes its captured copy.
		for (const planned_object &object : plan->objects)
			for (const world_recovery_item_snapshot &item : object.items)
				if (!(item.flags & WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED))
					items.push_back({ item.item_uid, item.root_item_uid,
							  item.parent_item_uid,
							  object.roamer ? 0 : object.room_vnum,
							  item.vnum });
		if (items.empty())
			return true;
		if (!sql_persistence_world_recovery_items_owned(items, &owned))
			return false;
		// Only the owned items leave, with whatever is inside them: the rest of
		// the tree has no other body and stays where it was captured.
		for (planned_object &object : plan->objects)
			left_out.merge(prune_items(&object.items, [&](uint64_t uid)
						   { return owned.count(uid) != 0; }));
		std::erase_if(plan->objects,
			      [](const planned_object &object) { return object.items.empty(); });
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	std::erase_if(plan->authority_items, [&](const world_recovery_authority_item &item)
		      { return left_out.count(item.item_uid) != 0; });
	if (!left_out.empty())
		logit(LOG_SYS, "redis: world recovery left out %zu items that have an owner",
		      left_out.size());
	return true;
}

void replace_object_text(P_obj object, const world_recovery_item_snapshot &item)
{
	if (item.name[0])
	{
		if ((object->str_mask & STRUNG_KEYS) && object->name)
			str_free(object->name);
		object->name = str_dup(item.name);
		object->str_mask |= STRUNG_KEYS;
	}
	if (item.short_description[0])
	{
		if ((object->str_mask & STRUNG_DESC2) && object->short_description)
			str_free(object->short_description);
		object->short_description = str_dup(item.short_description);
		object->str_mask |= STRUNG_DESC2;
	}
	if (item.description[0])
	{
		if ((object->str_mask & STRUNG_DESC1) && object->description)
			str_free(object->description);
		object->description = str_dup(item.description);
		object->str_mask |= STRUNG_DESC1;
	}
	if (item.action_description[0])
	{
		if ((object->str_mask & STRUNG_DESC3) && object->action_description)
			str_free(object->action_description);
		object->action_description = str_dup(item.action_description);
		object->str_mask |= STRUNG_DESC3;
	}
}

P_obj materialize_object(const planned_object &planned)
{
	const auto source_for = [&](const world_recovery_item_snapshot &item)
	{
		artifact_payload_projection source = {};
		source.domain = planned.source_domain;
		source.owner_reference = planned.room_vnum;
		source.owner_context = planned.source_context;
		source.item_uid = item.item_uid;
		source.payload_root_item_uid = item.root_item_uid;
		source.parent_item_uid = item.parent_item_uid;
		source.vnum = item.vnum;
		source.extra_flags = item.extra_flags;
		source.extra_flags_present = true;
		source.quantity = 1;
		return source;
	};
	if (planned.existing_root)
	{
		for (const auto &item : planned.items)
			if (!artifact_begin_recovery(find_object_uid(item.item_uid),
						     source_for(item)))
				return nullptr;
		for (const auto &item : planned.items)
			artifact_object_placed(find_object_uid(item.item_uid));
		return planned.existing_root;
	}
	std::unordered_map<uint64_t, P_obj> objects;
	P_obj root = nullptr;
	try
	{
		objects.reserve(planned.items.size());
	}
	catch (const std::bad_alloc &)
	{
		return nullptr;
	}
	for (const world_recovery_item_snapshot &item : planned.items)
	{
		P_obj object = read_object_for_recovery(source_for(item));
		if (!object)
		{
			if (root)
				extract_obj(root, FALSE);
			return nullptr;
		}
		object->type = item.type;
		for (int index = 0; index < NUMB_OBJ_VALS; ++index)
			object->value[index] = item.values[index];
		for (int index = 0; index < 6; ++index)
			object->timer[index] = static_cast<time_t>(item.timers[index]);
		object->wear_flags = item.wear_flags;
		object->extra_flags = item.extra_flags;
		object->anti_flags = item.anti_flags;
		object->anti2_flags = item.anti2_flags;
		object->extra2_flags = item.extra2_flags;
		if (object->prototype_unique_equipped)
			SET_BIT(object->extra2_flags, ITEM2_UNIQUE_EQUIPPED);
		// Restore aggregate weights after linking; obj_to_obj adds descendant weight.
		object->weight = 0;
		object->material = item.material;
		object->cost = item.cost;
		object->trap_eff = item.trap_eff;
		object->trap_dam = item.trap_dam;
		object->trap_charge = item.trap_charge;
		object->trap_level = item.trap_level;
		object->condition = item.condition;
		object->craftsmanship = item.craftsmanship;
		object->z_cord = item.z_cord;
		object->bitvector = item.bitvector;
		object->bitvector2 = item.bitvector2;
		object->bitvector3 = item.bitvector3;
		object->bitvector4 = item.bitvector4;
		object->bitvector5 = item.bitvector5;
		for (int index = 0; index < MAX_OBJ_AFFECT; ++index)
		{
			object->affected[index].location = item.affect_locations[index];
			object->affected[index].modifier = item.affect_modifiers[index];
		}
		replace_object_text(object, item);
		if (!item.parent_item_uid)
			root = object;
		else
		{
			const auto parent = objects.find(item.parent_item_uid);
			if (parent == objects.end())
			{
				extract_obj(object, FALSE);
				if (root)
					extract_obj(root, FALSE);
				return nullptr;
			}
			obj_to_obj(object, parent->second);
		}
		try
		{
			objects.emplace(item.item_uid, object);
		}
		catch (const std::bad_alloc &)
		{
			if (!item.parent_item_uid)
				extract_obj(object, FALSE);
			else if (root)
				extract_obj(root, FALSE);
			return nullptr;
		}
	}
	if (!root)
		return nullptr;
	for (const world_recovery_item_snapshot &item : planned.items)
	{
		P_obj object = objects.at(item.item_uid);
		object->weight = item.weight;
		for (int index = 0; index < NUMB_OBJ_VALS; ++index)
			object->value[index] = item.values[index];
		normalize_legacy_trap(object, item.vnum);
		// The previous stock red book was already normalized, but unlimited.
		// Repair only the authored floor switch, not other copies or spent traps.
		if (!planned.detached && object == root && planned.room_vnum == 43601 &&
		    item.vnum == 43503 && object->type == ITEM_SWITCH && object->trap_eff == 257 &&
		    object->trap_dam == 16 && object->trap_level == 50 && object->trap_charge == -1)
			object->trap_charge = 1;
	}
	if (!planned.detached)
		obj_to_room(root, planned.room_rnum);
	return root;
}

void rollback_materialized(std::vector<P_char> *mobs, std::vector<P_obj> *objects)
{
	if (objects)
		for (auto item = objects->rbegin(); item != objects->rend(); ++item)
			extract_obj(*item, FALSE);
	if (mobs)
		for (auto mob = mobs->rbegin(); mob != mobs->rend(); ++mob)
			world_recovery_discard_mob(*mob);
}

bool materialize_plan(const recovery_plan &plan,
		      const std::vector<item_ownership_runtime_entry> &authoritative)
{
	std::vector<P_char> created_mobs;
	std::vector<P_obj> created_objects;
	size_t applied_objects = 0;
	try
	{
		created_mobs.reserve(plan.mobs.size());
		created_objects.reserve(plan.objects.size());
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	for (size_t index = 0; index < plan.mobs.size(); ++index)
	{
		const planned_mob &planned = plan.mobs[index];
		size_t consumed = 0;
		P_char mob = copyover_restore_mob_from_buffer(
			reinterpret_cast<const char *>(planned.record.data()),
			planned.record.size(), &consumed);
		if (!mob || consumed != planned.record.size())
		{
			copyover_mob entry = {};
			if (planned.record.size() >= sizeof(entry))
				memcpy(&entry, planned.record.data(), sizeof(entry));
			logit(LOG_SYS,
			      "redis: world recovery mob materialization failed index=%zu vnum=%d room=%d",
			      index, entry.vnum, entry.room);
			rollback_materialized(&created_mobs, &created_objects);
			return false;
		}
		created_mobs.push_back(mob);
	}
	for (size_t index = 0; index < plan.objects.size(); ++index)
	{
		const planned_object &planned = plan.objects[index];
		P_obj object = materialize_object(planned);
		if (!object)
		{
			logit(LOG_SYS,
			      "redis: world recovery object materialization failed index=%zu vnum=%d room=%d",
			      index, planned.items.empty() ? 0 : planned.items[0].vnum,
			      planned.room_vnum);
			rollback_materialized(&created_mobs, &created_objects);
			return false;
		}
		if (!planned.existing_root)
			created_objects.push_back(object);
		if (planned.roamer)
		{
			P_char mob = created_mobs[*planned.roamer];
			if (planned.wear_slot >= 0)
				equip_char(mob, object, planned.wear_slot, 9);
			else
				obj_to_char_at_end(object, mob);
			const bool attached = planned.wear_slot >= 0 ?
						      mob->equipment[planned.wear_slot] == object :
						      OBJ_CARRIED(object) &&
							      object->loc.carrying == mob;
			if (!attached)
			{
				rollback_materialized(&created_mobs, &created_objects);
				return false;
			}
		}
		++applied_objects;
	}
	if (created_mobs.size() != plan.mobs.size() || applied_objects != plan.objects.size())
	{
		rollback_materialized(&created_mobs, &created_objects);
		return false;
	}
	if (!created_mobs.empty() &&
	    !world_recovery_rehydrate_npc_items(created_mobs.data(), created_mobs.size()))
	{
		rollback_materialized(&created_mobs, &created_objects);
		return false;
	}
	// Item records are grouped by their owner. Recompute once after the
	// last attachment and restore resources against the recovered gear.
	std::optional<size_t> last_roamer;
	for (const auto &object : plan.objects)
	{
		if (!object.roamer || object.roamer == last_roamer)
			continue;
		last_roamer = object.roamer;
		P_char mob = created_mobs[*object.roamer];
		copyover_mob saved{};
		memcpy(&saved, plan.mobs[*object.roamer].record.data(), sizeof(saved));
		affect_total(mob, FALSE);
		GET_MAX_HIT(mob) = saved.max_hit;
		GET_HIT(mob) = saved.hit;
		GET_MAX_MANA(mob) = saved.max_mana;
		GET_MANA(mob) = saved.mana;
		GET_MAX_VITALITY(mob) = saved.max_vitality;
		GET_VITALITY(mob) = saved.vitality;
	}
	if (!item_ownership_runtime_hydrate_many_atomic(authoritative.data(), authoritative.size()))
	{
		logit(LOG_SYS, "redis: world recovery custody hydration failed items=%zu",
		      authoritative.size());
		rollback_materialized(&created_mobs, &created_objects);
		return false;
	}
	for (const copyover_room &door : plan.doors)
	{
		const int room = real_room(door.vnum);
		world[room].dir_option[door.dir]->exit_info = door.state;
	}
	for (const zone_age_entry &zone : plan.zones)
	{
		zone_table[zone.zone_rnum].age = zone.age;
		zone_table[zone.zone_rnum].lifespan = zone.lifespan;
		zone_table[zone.zone_rnum].fullreset_age = zone.fullreset_age;
		zone_table[zone.zone_rnum].fullreset_lifespan = zone.fullreset_lifespan;
	}
	return true;
}
} // namespace

void world_recovery_discard_mob(P_char mob)
{
	for (int slot = 0; slot < MAX_WEAR; ++slot)
		if (mob->equipment[slot])
			extract_obj(unequip_char(mob, slot), FALSE);
	while (mob->carrying)
		extract_obj(mob->carrying, FALSE);
	extract_char(mob);
}

static bool prepare_recovery_plan(const unsigned char *data, size_t size, int max_age_seconds,
				  uint64_t minimum_sequence,
				  const unsigned char *const *floor_records,
				  const size_t *floor_record_sizes, size_t floor_record_count,
				  const uint64_t *floor_record_sequences, recovery_plan *plan,
				  bool boot_preflight)
{
	if ((!floor_records || !floor_record_sizes) && floor_record_count)
		return false;
	if (!build_recovery_plan(data, size, max_age_seconds, minimum_sequence, plan,
				 boot_preflight))
	{
		logit(LOG_SYS, "redis: world recovery semantic plan validation failed");
		return false;
	}
	// A later floor delta wins over the fuzzy snapshot of a roamer's item.
	// Temporarily remove roamer trees from the generation's overlap index.
	for (const auto &tree : plan->roamer_items)
		for (const auto &item : tree.items)
			plan->item_uids.erase(item.item_uid);

	// A floor record is rewritten whenever its tree changes on the floor. One stamped
	// at or after this generation's capture began is the newer copy of every item it
	// holds; one stamped before is older than the generation's copies. Unstamped
	// records are of unknown age and keep the conservative rules below.
	struct floor_tree
	{
		size_t index;
		uint64_t sequence;
		int room_vnum;
		std::vector<world_recovery_item_snapshot> items;
	};
	std::vector<floor_tree> stamped;
	std::vector<std::pair<size_t, std::vector<unsigned char>>> unstamped;
	std::unordered_set<uint64_t> newer_uids;
	size_t repeated = 0;
	auto reject = [](size_t index)
	{
		logit(LOG_SYS, "redis: world recovery floor record rejected index=%zu", index);
		return false;
	};
	try
	{
		for (size_t index = 0; index < floor_record_count; ++index)
		{
			std::vector<unsigned char> native_record;
			if (!world_recovery_decode_record(
				    world_recovery_record_type::object, floor_records[index],
				    floor_record_sizes[index], &native_record))
				return reject(index);
			const uint64_t sequence =
				floor_record_sequences ? floor_record_sequences[index] : 0;
			if (!sequence)
			{
				unstamped.emplace_back(index, std::move(native_record));
				continue;
			}
			world_recovery_object_record record = {};
			floor_tree tree = { index, sequence, 0, {} };
			if (!world_recovery_read_object_record(native_record.data(),
							       native_record.size(), &record,
							       &tree.items))
				return reject(index);
			tree.room_vnum = record.room_vnum;
			if (sequence >= plan->header.sequence)
				for (const auto &item : tree.items)
					newer_uids.insert(item.item_uid);
			stamped.push_back(std::move(tree));
		}

		// Newer floor trees supersede the generation's copies of their items.
		std::unordered_set<uint64_t> superseded;
		for (planned_object &object : plan->objects)
			superseded.merge(prune_items(&object.items, [&](uint64_t uid)
						     { return newer_uids.count(uid) != 0; }));
		std::erase_if(plan->objects,
			      [](const planned_object &object) { return object.items.empty(); });
		std::erase_if(plan->authority_items, [&](const world_recovery_authority_item &item)
			      { return superseded.count(item.item_uid) != 0; });
		for (uint64_t uid : superseded)
			plan->item_uids.erase(uid);
		for (floor_tree &tree : stamped)
			if (tree.sequence >= plan->header.sequence &&
			    !add_object_tree(plan, tree.room_vnum, std::move(tree.items),
					     artifact_payload_domain::redis_floor,
					     plan->header.sequence))
				return reject(tree.index);

		// Older floor trees give way to every copy already planned.
		for (floor_tree &tree : stamped)
		{
			if (tree.sequence >= plan->header.sequence)
				continue;
			prune_items(&tree.items,
				    [&](uint64_t uid) { return plan->item_uids.count(uid) != 0; });
			if (tree.items.empty())
				++repeated;
			else if (!add_object_tree(plan, tree.room_vnum, std::move(tree.items),
						  artifact_payload_domain::redis_floor,
						  plan->header.sequence))
				return reject(tree.index);
		}
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}

	for (const auto &[index, native_record] : unstamped)
	{
		if (floor_record_repeats(*plan, native_record))
		{
			++repeated;
			continue;
		}
		if (!add_object_record(plan, native_record.data(), native_record.size(),
				       artifact_payload_domain::redis_floor, plan->header.sequence))
			return reject(index);
	}
	try
	{
		for (auto &tree : plan->roamer_items)
		{
			const bool moved_to_floor = std::any_of(
				tree.items.begin(), tree.items.end(), [&](const auto &item)
				{ return plan->item_uids.count(item.item_uid) != 0; });
			if (!moved_to_floor)
				plan->objects.push_back(std::move(tree));
		}
		plan->roamer_items.clear();
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	if (repeated)
		logit(LOG_SYS, "redis: world recovery left out %zu floor records of items it holds",
		      repeated);
	return true;
}

bool world_recovery_validate_with_floor(const unsigned char *data, size_t size, int max_age_seconds,
					uint64_t minimum_sequence,
					const unsigned char *const *floor_records,
					const size_t *floor_record_sizes, size_t floor_record_count,
					const uint64_t *floor_record_sequences)
{
	recovery_plan plan;
	// Artifact preflight precedes initialize_ships(), which creates ship hatches.
	// Restore builds the plan again and requires every live door before mutation.
	return prepare_recovery_plan(data, size, max_age_seconds, minimum_sequence, floor_records,
				     floor_record_sizes, floor_record_count, floor_record_sequences,
				     &plan, true);
}

bool world_recovery_restore_with_floor(const unsigned char *data, size_t size, int max_age_seconds,
				       uint64_t minimum_sequence,
				       const unsigned char *const *floor_records,
				       const size_t *floor_record_sizes, size_t floor_record_count,
				       world_recovery_header *header_out,
				       const uint64_t *floor_record_sequences)
{
	recovery_plan plan;
	if (!prepare_recovery_plan(data, size, max_age_seconds, minimum_sequence, floor_records,
				   floor_record_sizes, floor_record_count, floor_record_sequences,
				   &plan, false))
		return false;
	if (!leave_out_owned_trees(&plan))
	{
		logit(LOG_SYS, "redis: world recovery ownership lookup failed");
		return false;
	}
	std::vector<item_ownership_runtime_entry> authoritative;
	try
	{
		authoritative.assign(plan.authority_items.size(), {});
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	if (!sql_persistence_reconcile_world_recovery_items(
		    plan.authority_items.data(), plan.authority_items.size(), authoritative.data(),
		    authoritative.size()))
	{
		logit(LOG_SYS, "redis: world recovery custody reconciliation failed items=%zu",
		      plan.authority_items.size());
		return false;
	}
	artifact_restore_scope artifacts;
	if (!artifacts)
	{
		logit(LOG_SYS, "redis: artifact recovery checkpoint unavailable");
		return false;
	}
	redis_floor_runtime_set_materializing(true);
	const bool materialized = materialize_plan(plan, authoritative);
	redis_floor_runtime_set_materializing(false);
	if (!materialized)
	{
		logit(LOG_SYS, "redis: world recovery materialization failed mobs=%zu objs=%zu",
		      plan.mobs.size(), plan.objects.size());
		return false;
	}
	artifacts.commit();
	if (header_out)
		*header_out = plan.header;
	return true;
}

bool world_recovery_restore(const unsigned char *data, size_t size, int max_age_seconds,
			    uint64_t minimum_sequence, world_recovery_header *header_out)
{
	return world_recovery_restore_with_floor(data, size, max_age_seconds, minimum_sequence,
						 nullptr, nullptr, 0, header_out);
}

int world_recovery_write_object_to_buffer(P_obj obj, int room_vnum, char *buf, size_t max_len)
{
	return write_object_record(obj, room_vnum, buf, max_len);
}

int world_recovery_write_copyover_object_to_buffer(P_obj obj, int room_vnum, char *buf,
						   size_t max_len)
{
	std::vector<item_ownership_runtime_entry> custody;
	static_assert(sizeof(world_recovery_object_record) +
			      WORLD_RECOVERY_MAX_ITEM_TREE *
				      (sizeof(world_recovery_item_snapshot) +
				       sizeof(item_ownership_runtime_entry)) <=
		      WORLD_RECOVERY_MAX_RECORD_BYTES);
	const int tree_size = write_object_record(obj, room_vnum, buf, max_len, &custody);
	if (tree_size <= 0)
		return -1;
	const size_t custody_bytes = custody.size() * sizeof(item_ownership_runtime_entry);
	if (custody_bytes > max_len - tree_size)
		return -1;
	if (custody_bytes)
		memcpy(buf + tree_size, custody.data(), custody_bytes);
	return static_cast<int>(tree_size + custody_bytes);
}

// File copyover hands off the live ledger without a SQL round trip.
bool world_recovery_read_copyover_object_record(const char *buf, size_t len,
						world_recovery_copyover_tree *tree)
{
	if (!buf || !tree || len < sizeof(world_recovery_object_record) ||
	    len > WORLD_RECOVERY_MAX_RECORD_BYTES)
		return false;
	world_recovery_object_record record = {};
	memcpy(&record, buf, sizeof(record));
	if (!record.item_count || record.item_count > WORLD_RECOVERY_MAX_ITEM_TREE)
		return false;
	const size_t tree_size = sizeof(record) + static_cast<size_t>(record.item_count) *
							  sizeof(world_recovery_item_snapshot);
	if (tree_size > len)
		return false;
	try
	{
		world_recovery_copyover_tree staged;
		if (!world_recovery_read_object_record(reinterpret_cast<const unsigned char *>(buf),
						       tree_size, &staged.record, &staged.items))
			return false;
		const size_t count = std::count_if(
			staged.items.begin(), staged.items.end(), [](const auto &item)
			{ return item.flags & WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED; });
		if (len - tree_size != count * sizeof(item_ownership_runtime_entry))
			return false;
		staged.custody.resize(count);
		if (count)
			memcpy(staged.custody.data(), buf + tree_size,
			       count * sizeof(staged.custody[0]));
		size_t index = 0;
		for (const auto &item : staged.items)
			if (item.flags & WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED)
			{
				const auto &entry = staged.custody[index++];
				if (entry.item_uid != item.item_uid || entry.vnum != item.vnum ||
				    !entry.root_item_uid ||
				    !item_owner_identity_valid(entry.owner) ||
				    entry.state != item_custody_state::active)
					return false;
			}
		*tree = std::move(staged);
		return true;
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
}

P_obj world_recovery_restore_copyover_object_from_buffer(const char *buf, size_t len,
							 uint64_t source_context, bool detached)
{
	world_recovery_copyover_tree tree;
	if (!world_recovery_read_copyover_object_record(buf, len, &tree))
		return nullptr;
	try
	{
		// Per-item cache entries can predate later saves of their shared owner.
		// Reconcile only the aggregate fence; the atomic ledger hydration below
		// still rejects newer/conflicting per-item identity, state or topology.
		const auto key = [](const item_owner_identity &owner)
		{ return std::tuple{ owner.type, owner.id, owner.context_id }; };
		std::map<std::tuple<item_owner_type, uint64_t, uint64_t>, uint64_t> revisions;
		for (const auto &entry : tree.custody)
		{
			uint64_t current = 0;
			item_ownership_runtime_owner_revision(entry.owner, &current);
			auto &revision = revisions[key(entry.owner)];
			revision = std::max({ revision, current, entry.owner_revision });
		}
		for (auto &entry : tree.custody)
			entry.owner_revision = revisions.at(key(entry.owner));
	}
	catch (const std::bad_alloc &)
	{
		return nullptr;
	}
	recovery_plan plan;
	const size_t tree_size = sizeof(tree.record) + tree.items.size() * sizeof(tree.items[0]);
	if (!add_object_record(&plan, reinterpret_cast<const unsigned char *>(buf), tree_size,
			       artifact_payload_domain::copyover_ground, source_context))
		return nullptr;
	plan.objects.front().detached = detached;
	std::optional<artifact_restore_scope> artifacts;
	if (plan.objects.front().existing_root)
	{
		// Fresh trees unwind their newly constructed bodies on failure. Existing
		// bodies need their earlier admission state restored without extraction.
		artifacts.emplace();
		if (!*artifacts)
		{
			if (errno != EBUSY)
				return nullptr;
			// copyover_recover already owns the transaction and will roll it
			// back on failure. Do not commit or destroy that outer checkpoint.
			artifacts.reset();
		}
	}
	redis_floor_runtime_set_materializing(true);
	const bool restored = materialize_plan(plan, tree.custody);
	redis_floor_runtime_set_materializing(false);
	P_obj root = restored ? find_object_uid(plan.objects.front().items.front().item_uid) :
				nullptr;
	if (root && detached && plan.objects.front().existing_root)
		obj_from_room(root);
	if (root && artifacts)
		artifacts->commit();
	return root;
}

void world_recovery_capture_forget_character(P_char ch)
{
	if (ch && active_capture.next_character == ch)
		active_capture.next_character = ch->next;
}

void world_recovery_capture_forget_object(P_obj obj)
{
	if (obj && active_capture.next_object == obj)
		active_capture.next_object = obj->next;
}

void world_recovery_pipeline_reset_for_tests(void)
{
	world_recovery_pipeline_shutdown();
	std::lock_guard<std::mutex> lock(recovery_mutex);
	health = {};
	next_sequence = 1;
	stop_requested = false;
	worker_busy = false;
	capture_failure_pending = false;
	capture_failure_completion = {};
}
