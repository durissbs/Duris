#!/usr/bin/env python3
"""Runtime framing checks and source contracts for immutable world recovery."""

from _paths import SRC, rel
import subprocess
import tempfile
from pathlib import Path
from _paths import HARNESS_STUBS, extract_function


ROOT = Path(__file__).resolve().parents[2]
PIPELINE = (SRC / "world_recovery_pipeline.c").read_text()
HEADER = (SRC / "world_recovery_pipeline.h").read_text()
REDIS = (SRC / "redis.c").read_text()
WORLD_RUNTIME = (SRC / "redis_world_runtime.c").read_text()
STORE = (SRC / "redis_world_store.c").read_text()
REGISTRY = (SRC / "redis_key_registry.def").read_text()
COMM = (SRC / "comm.c").read_text()
COPYOVER = (SRC / "copyover.c").read_text()
HANDLER = (SRC / "handler.c").read_text()
DB = (SRC / "db.c").read_text()
ARTIFACT = (SRC / "artifact.c").read_text()
WORLD_MOB_CAPTURE = PIPELINE[PIPELINE.index("case capture_stage::mobs:"):
                             PIPELINE.index("case capture_stage::objects:")]
assert "GET_MASTER(ch)" in WORLD_MOB_CAPTURE


def section(text: str, start: str, end: str) -> str:
    """Extract a bounded production source section for the compiled fixture."""
    first = text.index(start)
    return text[first:text.index(end, first)]


HARNESS = r'''
#include "world/world_recovery_pipeline.h"
#include "world/handler.h"
#include "core/utils.h"
#include "item/storage_lockers.h"
#include "core/prototypes.h"
#include "world/vnum.obj.h"
#include <cstdio>
#include "world/world_recovery_codec.h"
#include "world/world_singletons.h"
#include "persistence/copyover.h"
#include "persistence/persistence_mode.h"
#include "guild/artifact_population_repository.h"
#include "item/item_ownership_runtime.h"
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <map>
#include <thread>
#include <unordered_set>
#include <vector>
#include <zlib.h>

zone_data zones[1] = {};
zone_data *zone_table = zones;
room_data rooms[2] = {};
room_data *world = rooms;
P_char character_list = nullptr;
P_char linked_pet = nullptr;
P_char linked_master = nullptr;
P_obj object_list = nullptr;
index_data mob_indexes[1] = {};
index_data object_indexes[1] = {};
P_index mob_index = mob_indexes;
P_index obj_index = object_indexes;
int top_of_world = 1;
int top_of_zone_table = -1;
bool reconcile_succeeds = true;
bool hydrate_succeeds = true;
bool materializing = false;
int objects_read = 0;
int objects_extracted = 0;
bool lookup_succeeds = false;
bool fallback_fixture = false;
item_ownership_runtime_entry lookup_entry = {};
std::vector<item_ownership_runtime_entry> hydrated_entries;

void transport_capture(P_char, transport_snapshot *state) { *state = {}; }
void transport_restore(P_char, const transport_snapshot &) {}
bool snapshot_shopkeepers_for_copyover() { return true; }

P_char get_linked_char(P_char ch, ush_int type)
{
    return ch == linked_pet && type == LNK_PET ? linked_master : nullptr;
}


int real_room(int vnum)
{
    if ((vnum == 60005 || vnum == 0) && rooms[1].number == vnum) return 1;
    if (vnum == 43601 && rooms[0].number == vnum) return 0;
    return vnum == 100 ? 0 : vnum == 200 ? 1 : -1;
}

int real_mobile(int vnum)
{
    return vnum == 2000 || vnum == 1255 ? 0 : -1;
}

int real_object(int vnum)
{
    return vnum == object_indexes[0].virtual_number ? 0 : -1;
}

P_obj read_object(int vnum, int mode)
{
    if (mode == REAL ? vnum != 0 : real_object(vnum) < 0)
        return nullptr;
    P_obj object = new obj_data{};
    object->R_num = 0;
    if (fallback_fixture)
        object->extra_flags |= ITEM_ARTIFACT;
    object->loc_p = LOC_NOWHERE;
    object->next = object_list;
    object_list = object;
    ++objects_read;
    return object;
}

void obj_to_obj(P_obj object, P_obj parent)
{
    object->loc_p = LOC_INSIDE;
    object->loc.inside = parent;
    object->next_content = parent->contains;
    parent->contains = object;
    for (P_obj ancestor = parent; ancestor; ancestor =
             ancestor->loc_p == LOC_INSIDE ? ancestor->loc.inside : nullptr)
        ancestor->weight += object->weight;
}

void obj_to_room(P_obj object, int room)
{
    object->loc_p = LOC_ROOM;
    object->loc.room = room;
}

void obj_from_room(P_obj object) { object->loc_p=LOC_NOWHERE; object->loc.room=NOWHERE; }

void extract_obj(P_obj object, int)
{
    if (OBJ_WORN(object))
        for (auto &slot : object->loc.wearing->equipment)
            if (slot == object)
                slot = nullptr;
    if (OBJ_CARRIED(object))
    {
        P_obj *link = &object->loc.carrying->carrying;
        while (*link && *link != object)
            link = &(*link)->next_content;
        if (*link)
            *link = object->next_content;
    }
    while (object->contains)
    {
        P_obj child = object->contains;
        object->contains = child->next_content;
        extract_obj(child, FALSE);
    }
    if (object_list == object)
        object_list = object->next;
    else
        for (P_obj prior = object_list; prior; prior = prior->next)
            if (prior->next == object)
            {
                prior->next = object->next;
                break;
            }
    std::free(object->name);
    std::free(object->short_description);
    std::free(object->description);
    std::free(object->action_description);
    delete object;
    ++objects_extracted;
}

void extract_char(P_char mob)
{
    assert(character_list == mob && !mob->carrying);
    character_list = mob->next;
    delete mob->only.npc;
    delete mob;
}

P_obj unequip_char(P_char mob, int slot, bool)
{
    P_obj object = mob->equipment[slot];
    mob->equipment[slot] = nullptr;
    object->loc_p = LOC_NOWHERE;
    return object;
}

void equip_char(P_char mob, P_obj object, int slot, int)
{
    assert(!mob->equipment[slot] && OBJ_NOWHERE(object));
    mob->equipment[slot] = object;
    object->loc_p = LOC_WORN;
    object->loc.wearing = mob;
}

void obj_to_char_at_end(P_obj object, P_char mob)
{
    assert(OBJ_NOWHERE(object));
    object->loc_p = LOC_CARRIED;
    object->loc.carrying = mob;
    object->next_content = mob->carrying;
    mob->carrying = object;
}

char affect_total(P_char mob, int)
{
    // Model resource changes from a derived-stat recalculation after equipping.
    GET_MAX_HIT(mob) = 999;
    return 0;
}

P_char copyover_restore_mob_from_buffer(const char *data, size_t size, size_t *consumed)
{
    copyover_mob saved{};
    if (size != sizeof(saved))
        return nullptr;
    memcpy(&saved, data, sizeof(saved));
    if (saved.vnum != 1255)
        return nullptr;
    assert(!character_list);
    P_char mob = new char_data{};
    mob->only.npc = new npc_only_data{};
    mob->specials.act = ACT_ISNPC;
    mob->in_room = real_room(saved.room);
    GET_IDNUM(mob) = saved.idnum;
    GET_HIT(mob) = saved.hit;
    GET_MAX_HIT(mob) = saved.max_hit;
    character_list = mob;
    *consumed = size;
    return mob;
}

char *str_dup(const char *value)
{
    return strdup(value);
}

void str_free(const char *value)
{
    std::free(const_cast<char *>(value));
}

bool sql_persistence_reconcile_world_recovery_items(
    const world_recovery_authority_item *items, size_t count,
    item_ownership_runtime_entry *authoritative, size_t authoritative_capacity)
{
    if (!reconcile_succeeds || count != authoritative_capacity)
        return false;
    for (size_t index = 0; index < count; ++index)
    {
        authoritative[index] = {};
        authoritative[index].item_uid = items[index].item_uid;
        authoritative[index].root_item_uid = items[index].root_item_uid;
        authoritative[index].parent_item_uid = items[index].parent_item_uid;
        authoritative[index].vnum = items[index].vnum;
    }
    return true;
}

std::unordered_set<uint64_t> owned_items;
bool sql_persistence_world_recovery_items_owned(const std::vector<world_recovery_authority_item> &items,
                                                std::unordered_set<uint64_t> *owned)
{
    for (const auto &item : items) {
        assert(item.room_vnum>=0 && item.vnum>0 && item.root_item_uid);
        if (owned_items.count(item.item_uid))
            owned->insert(item.item_uid);
    }
    return reconcile_succeeds;
}

bool item_ownership_runtime_hydrate_many_atomic(const item_ownership_runtime_entry *entries, size_t count)
{
    hydrated_entries.clear();
    if (hydrate_succeeds && count)
        hydrated_entries.assign(entries, entries + count);
    return hydrate_succeeds;
}

bool world_recovery_rehydrate_npc_items(P_char const *, size_t)
{
    return true;
}

bool item_ownership_runtime_lookup(uint64_t item_uid, item_ownership_runtime_entry *entry)
{
    if (!lookup_succeeds || !entry || item_uid != lookup_entry.item_uid)
        return false;
    *entry = lookup_entry;
    return true;
}

bool item_owner_identity_equal(const item_owner_identity &left,
                               const item_owner_identity &right)
{
    return left.type == right.type && left.id == right.id &&
           left.context_id == right.context_id;
}

bool item_owner_identity_valid(const item_owner_identity &owner)
{
    if (owner.type <= item_owner_type::unknown || owner.type > item_owner_type::collector)
        return false;
    if (owner.type == item_owner_type::system || owner.type == item_owner_type::destruction)
        return owner.id == 0 && owner.context_id == 0;
    if (owner.type == item_owner_type::collector)
        return owner.id != 0 && owner.context_id == 0;
    return owner.id != 0;
}

void redis_floor_runtime_set_materializing(bool active)
{
    materializing = active;
}

int copyover_write_door_to_buffer(int, int, char *, size_t)
{
    return 0;
}

int copyover_write_zone_age_to_buffer(int, char *, size_t)
{
    return 0;
}

// The artifact authority is exercised with this pipeline's actual materializer
// in test_artifact_creation_admission; ordinary codec controls use this boundary.
bool artifact_begin_recovery(P_obj object, const artifact_payload_projection &) { return object != nullptr; }
void artifact_object_placed(P_obj) {}
// Ordinary world objects in this fixture do not belong to shopkeepers.
int singleton_shop_id(P_char) { return -1; }
bool flatfile_shopkeeper_bootstrap_new(const std::string &, std::string *) { std::abort(); }
void fatal_boot_error(const char *, const char *, ...) { std::abort(); }
P_obj read_object_for_recovery(const artifact_payload_projection &source)
{
    assert(source.extra_flags_present && source.quantity == 1);
    assert(source.payload_root_item_uid && source.item_uid && source.vnum == object_indexes[0].virtual_number);
    P_obj object = read_object(source.vnum, VIRTUAL);
    if (object) { object->obj_uid = source.item_uid; object->extra_flags = source.extra_flags; }
    return object;
}
__attribute__((weak)) const copyover_boot_snapshot *copyover_boot_evidence() { return nullptr; }
__attribute__((weak)) bool item_ownership_runtime_owner_revision(const item_owner_identity &, uint64_t *revision)
{ *revision = 0; return false; }

struct publish_gate
{
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool release = false;
    world_recovery_header header = {};
};

static bool blocked_publish(const unsigned char *, size_t,
                            const world_recovery_header *header,
                            redis_shared_command_outcome *outcome, void *raw)
{
    auto &gate = *static_cast<publish_gate *>(raw);
    std::unique_lock<std::mutex> lock(gate.mutex);
    gate.header = *header;
    gate.entered = true;
    gate.changed.notify_all();
    gate.changed.wait(lock, [&] { return gate.release; });
    *outcome = REDIS_SHARED_OUTCOME_SUCCESS;
    return true;
}

static bool copying_publish(const unsigned char *data, size_t size,
                            const world_recovery_header *,
                            redis_shared_command_outcome *outcome, void *raw)
{
    static_cast<std::vector<unsigned char> *>(raw)->assign(data, data + size);
    *outcome = REDIS_SHARED_OUTCOME_SUCCESS;
    return true;
}

static void finish(std::vector<unsigned char>& blob, world_recovery_header& header)
{
    header.payload_size = blob.size() - WORLD_RECOVERY_WIRE_HEADER_BYTES;
    header.checksum = crc32(0, blob.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES,
                            header.payload_size);
    assert(world_recovery_encode_header(&header, blob.data(), blob.size()));
}

static std::vector<unsigned char> frame(world_recovery_record_type type,
                                        const unsigned char *native, size_t native_size)
{
    std::array<unsigned char, WORLD_RECOVERY_MAX_RECORD_BYTES> payload = {};
    size_t payload_size = 0;
    assert(world_recovery_encode_record(type, native, native_size, payload.data(),
                                        payload.size(), &payload_size));
    std::vector<unsigned char> framed(WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES + payload_size);
    assert(world_recovery_encode_record_header(type, payload_size, framed.data(), framed.size()));
    memcpy(framed.data() + WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES, payload.data(), payload_size);
    return framed;
}

static std::vector<unsigned char> object_generation(
    const std::vector<std::vector<world_recovery_item_snapshot>>& trees, int room = 100)
{
    world_recovery_header header = {};
    memcpy(header.magic, "WR12", 4);
    header.schema_version = WORLD_RECOVERY_SCHEMA_VERSION;
    header.header_size = WORLD_RECOVERY_WIRE_HEADER_BYTES;
    header.sequence = 77;
    header.timestamp = time(nullptr);
    header.object_count = trees.size();
    header.complete = 1;
    std::vector<unsigned char> blob(WORLD_RECOVERY_WIRE_HEADER_BYTES);
    for (const auto& tree : trees)
    {
        world_recovery_object_record object = {room, static_cast<uint32_t>(tree.size())};
        std::vector<unsigned char> native(sizeof(object) +
                                          tree.size() * sizeof(tree.front()));
        memcpy(native.data(), &object, sizeof(object));
        memcpy(native.data() + sizeof(object), tree.data(),
               tree.size() * sizeof(tree.front()));
        auto record = frame(world_recovery_record_type::object, native.data(), native.size());
        blob.insert(blob.end(), record.begin(), record.end());
    }
    finish(blob, header);
    return blob;
}

static world_recovery_item_snapshot item(uint64_t uid, uint64_t root, uint64_t parent)
{
    world_recovery_item_snapshot value = {};
    value.item_uid = uid;
    value.root_item_uid = root;
    value.parent_item_uid = parent;
    value.vnum = 1000;
    value.type = ITEM_CONTAINER;
    value.flags = WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED;
    if (fallback_fixture) value.extra_flags = ITEM_ARTIFACT;
    strcpy(value.name, "item");
    strcpy(value.short_description, "an item");
    strcpy(value.description, "An item is here.");
    return value;
}

int main()
{
    rooms[0].number = 100;
    rooms[1].number = 200;
    object_indexes[0].virtual_number = 1000;

    obj_data captured = {};
    captured.obj_uid = 800;
    captured.R_num = 0;
    captured.type = ITEM_CONTAINER;
    captured.loc_p = LOC_ROOM; captured.loc.room = 0;
    std::array<unsigned char, WORLD_RECOVERY_MAX_RECORD_BYTES> capture_buffer = {};
    int captured_size = world_recovery_write_object_to_buffer(
        &captured, 100, reinterpret_cast<char *>(capture_buffer.data()),
        capture_buffer.size());
    assert(captured_size > 0);
    std::vector<unsigned char> captured_native;
    std::array<unsigned char, WORLD_RECOVERY_MAX_RECORD_BYTES> captured_wire = {};
    size_t captured_wire_size = 0;
    assert(world_recovery_encode_record(
        world_recovery_record_type::object, capture_buffer.data(), captured_size,
        captured_wire.data(), captured_wire.size(), &captured_wire_size));
    assert(world_recovery_decode_record(world_recovery_record_type::object,
                                        captured_wire.data(), captured_wire_size,
                                        &captured_native));
    world_recovery_item_snapshot captured_item = {};
    memcpy(&captured_item,
           captured_native.data() + sizeof(world_recovery_object_record),
           sizeof(captured_item));
    assert(captured_item.flags == 0);

    lookup_succeeds = true;
    lookup_entry = {800, 800, 0, {item_owner_type::room, 100, 0}, 1, 1, 1000,
                    item_custody_state::active};
    captured_size = world_recovery_write_object_to_buffer(
        &captured, 100, reinterpret_cast<char *>(capture_buffer.data()),
        capture_buffer.size());
    assert(captured_size > 0);
    assert(world_recovery_encode_record(
        world_recovery_record_type::object, capture_buffer.data(), captured_size,
        captured_wire.data(), captured_wire.size(), &captured_wire_size));
    assert(world_recovery_decode_record(world_recovery_record_type::object,
                                        captured_wire.data(), captured_wire_size,
                                        &captured_native));
    memcpy(&captured_item,
           captured_native.data() + sizeof(world_recovery_object_record),
           sizeof(captured_item));
    assert(captured_item.flags == 0);
    // A completed player save may leave the former active ownership row behind
    // after a drop. Capture the physical floor tree; recovery checks saved holdings.
    lookup_entry.owner = {item_owner_type::player, 1, 0};
    captured_size = world_recovery_write_object_to_buffer(
        &captured, 100, reinterpret_cast<char *>(capture_buffer.data()), capture_buffer.size());
    assert(captured_size > 0);
    assert(world_recovery_encode_record(
        world_recovery_record_type::object, capture_buffer.data(), captured_size,
        captured_wire.data(), captured_wire.size(), &captured_wire_size));
    assert(world_recovery_decode_record(world_recovery_record_type::object,
                                        captured_wire.data(), captured_wire_size,
                                        &captured_native));
    memcpy(&captured_item, captured_native.data() + sizeof(world_recovery_object_record),
           sizeof(captured_item));
    assert(captured_item.item_uid == 800 && captured_item.flags == 0);
    for (int conflict = 0; conflict != 7; ++conflict) {
        lookup_entry.owner = {item_owner_type::player, 1, 0};
        lookup_entry.state = item_custody_state::active;
        lookup_entry.vnum = 1000;
        if (conflict == 0) lookup_entry.state = item_custody_state::destroyed;
        if (conflict == 1) lookup_entry.owner = {item_owner_type::auction, 1, 0};
        if (conflict == 2) ++lookup_entry.vnum;
        if (conflict == 3) lookup_entry.owner = {item_owner_type::room, 101, 0};
        if (conflict == 4) lookup_entry.owner = {item_owner_type::corpse, 77, 0};
        if (conflict == 5) lookup_entry.owner = {item_owner_type::locker, 77, 0};
        if (conflict == 6) lookup_entry.owner = {item_owner_type::pet, 77, 42};
        assert(world_recovery_write_object_to_buffer(
                   &captured, 100, reinterpret_cast<char *>(capture_buffer.data()),
                   capture_buffer.size()) > 0);
        int native_size = copyover_write_obj_to_buffer(&captured,
            reinterpret_cast<char *>(capture_buffer.data()), capture_buffer.size());
        assert(native_size > 0);
        world_recovery_copyover_tree native;
        assert(world_recovery_read_copyover_object_record(
            reinterpret_cast<char *>(capture_buffer.data()),native_size,&native));
        assert(native.items.size()==1 && native.items[0].item_uid==800 && native.custody.empty());
    }
    lookup_succeeds = false;

    char_data master = {}, pet = {}, ordinary = {}, unlinked_summon = {};
    npc_only_data pet_npc = {}, ordinary_npc = {}, summon_npc = {};
    pet.only.npc = &pet_npc;
    ordinary.only.npc = &ordinary_npc;
    SET_BIT(pet.specials.act, ACT_ISNPC);
    SET_BIT(ordinary.specials.act, ACT_ISNPC);
    pet_npc.R_num = ordinary_npc.R_num = 0;
    pet.in_room = ordinary.in_room = 0;
    pet.next = &ordinary;
    // Provenance survives charm unlinking. Only the ordinary area NPC is saved.
    ordinary.next = &unlinked_summon;
    unlinked_summon.only.npc = &summon_npc;
    SET_BIT(unlinked_summon.specials.act, ACT_ISNPC);
    unlinked_summon.in_room = 0;
    summon_npc.R_num = 0;
    summon_npc.summoned_instance = true;
    linked_pet = &pet;
    linked_master = &master;
    character_list = &pet;

    world_recovery_header header = {};
    memcpy(header.magic, "WR12", 4);
    header.schema_version = WORLD_RECOVERY_SCHEMA_VERSION;
    header.header_size = WORLD_RECOVERY_WIRE_HEADER_BYTES;
    header.sequence = 42;
    header.timestamp = time(nullptr);
    header.payload_size = 0;
    header.checksum = crc32(0, nullptr, 0);
    header.complete = 1;
    std::vector<unsigned char> blob(WORLD_RECOVERY_WIRE_HEADER_BYTES);
    finish(blob, header);
    world_recovery_header decoded = {};
    assert(world_recovery_validate(blob.data(), blob.size(), 300, 42, &decoded));
    assert(!world_recovery_validate(blob.data(), WORLD_RECOVERY_MAX_BYTES + 1, 300, 42, nullptr));
    assert(decoded.sequence == 42);
    assert(!world_recovery_validate(blob.data(), blob.size(), 300, 43, nullptr));
    header.complete = 0;
    finish(blob, header);
    assert(!world_recovery_validate(blob.data(), blob.size(), 300, 0, nullptr));
    header.complete = 1;
    finish(blob, header);
    blob[4] = 9;
    assert(!world_recovery_validate(blob.data(), blob.size(), 300, 0, nullptr));

    copyover_room door = {100, 1, 2};
    auto record = frame(world_recovery_record_type::door,
                        reinterpret_cast<const unsigned char *>(&door), sizeof(door));
    header.door_count = 1;
    blob.assign(WORLD_RECOVERY_WIRE_HEADER_BYTES + record.size(), 0);
    memcpy(blob.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES, record.data(), record.size());
    finish(blob, header);
    assert(world_recovery_validate(blob.data(), blob.size(), 300, 42, nullptr));
    const auto before_semantic_reads=objects_read;
    assert(!world_recovery_validate_with_floor(blob.data(),blob.size(),300,42,nullptr,nullptr,0));
    assert(objects_read==before_semantic_reads); // the saved door no longer exists

    // Ship hatches do not exist at artifact preflight, but must exist at restore.
    rooms[1].number = 60005;
    copyover_room ship_door = {60005, 5, EX_ISDOOR | EX_CLOSED};
    auto ship_record = frame(world_recovery_record_type::door,
                            reinterpret_cast<const unsigned char *>(&ship_door), sizeof(ship_door));
    std::vector<unsigned char> ship_blob(WORLD_RECOVERY_WIRE_HEADER_BYTES + ship_record.size());
    memcpy(ship_blob.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES, ship_record.data(), ship_record.size());
    finish(ship_blob, header);
    assert(world_recovery_validate_with_floor(ship_blob.data(),ship_blob.size(),300,42,nullptr,nullptr,0));
    assert(!world_recovery_restore(ship_blob.data(),ship_blob.size(),300,42,nullptr));
    assert(objects_read == before_semantic_reads);
    room_direction_data hatch = {};
    hatch.exit_info = EX_ISDOOR;
    rooms[1].dir_option[5] = &hatch;
    assert(world_recovery_restore(ship_blob.data(),ship_blob.size(),300,42,nullptr));
    assert(hatch.exit_info == (EX_ISDOOR | EX_CLOSED));
    rooms[1].dir_option[5] = nullptr;
    rooms[1].number = 200;

    zone_age_entry missing_zone={}; missing_zone.zone_rnum=42;
    const auto zone_record=frame(world_recovery_record_type::zone,reinterpret_cast<const unsigned char *>(&missing_zone),sizeof(missing_zone));
    auto zone_header=header; zone_header.door_count=0; zone_header.zone_count=1;
    std::vector<unsigned char> missing_zone_blob(WORLD_RECOVERY_WIRE_HEADER_BYTES+zone_record.size());
    memcpy(missing_zone_blob.data()+WORLD_RECOVERY_WIRE_HEADER_BYTES,zone_record.data(),zone_record.size());
    finish(missing_zone_blob,zone_header);
    assert(world_recovery_validate(missing_zone_blob.data(),missing_zone_blob.size(),300,42,nullptr));
    assert(!world_recovery_validate_with_floor(missing_zone_blob.data(),missing_zone_blob.size(),300,42,nullptr,nullptr,0));
    assert(objects_read==before_semantic_reads);
    header.door_count = 2;
    finish(blob, header);
    assert(!world_recovery_validate(blob.data(), blob.size(), 300, 42, nullptr));

    world_recovery_object_record object = {100, 2};
    world_recovery_item_snapshot items[2] = {};
    items[0].item_uid = 500;
    items[0].root_item_uid = 500;
    items[0].vnum = 1000;
    items[1].item_uid = 501;
    items[1].root_item_uid = 500;
    items[1].parent_item_uid = 500;
    items[1].vnum = 1001;
    std::vector<unsigned char> native(sizeof(object) + sizeof(items));
    memcpy(native.data(), &object, sizeof(object));
    memcpy(native.data() + sizeof(object), items, sizeof(items));
    record = frame(world_recovery_record_type::object, native.data(), native.size());
    header.door_count = 0;
    header.object_count = 1;
    blob.assign(WORLD_RECOVERY_WIRE_HEADER_BYTES + record.size(), 0);
    memcpy(blob.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES, record.data(), record.size());
    finish(blob, header);
    assert(world_recovery_validate(blob.data(), blob.size(), 300, 42, nullptr));
    const uint32_t oversized_item_count = WORLD_RECOVERY_MAX_ITEM_TREE + 1;
    const size_t item_count_offset =
        WORLD_RECOVERY_WIRE_HEADER_BYTES + WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES + 4;
    for (size_t index = 0; index < sizeof(oversized_item_count); ++index)
        blob[item_count_offset + index] = oversized_item_count >> (index * 8);
    finish(blob, header);
    assert(!world_recovery_validate(blob.data(), blob.size(), 300, 42, nullptr));

    assert(!world_recovery_capture_age_expired(WORLD_RECOVERY_CAPTURE_MAX_AGE_MSEC - 1));
    assert(world_recovery_capture_age_expired(WORLD_RECOVERY_CAPTURE_MAX_AGE_MSEC));
    assert(world_recovery_capture_age_expired(UINT64_MAX));

    publish_gate gate;
    assert(world_recovery_pipeline_init(blocked_publish, &gate));
    assert(world_recovery_pipeline_request());
    for (int pulse = 0; pulse < 8; ++pulse)
        world_recovery_pipeline_pulse();
    {
        std::unique_lock<std::mutex> lock(gate.mutex);
        assert(gate.changed.wait_for(lock, std::chrono::seconds(2),
                                     [&] { return gate.entered; }));
        assert(gate.header.mob_count == 1);
    }
    character_list = nullptr;
    linked_pet = linked_master = nullptr;
    std::atomic<bool> cancel_started = false;
    std::atomic<bool> cancel_returned = false;
    std::thread canceler([&] {
        cancel_started.store(true);
        world_recovery_pipeline_cancel();
        cancel_returned.store(true);
    });
    while (!cancel_started.load())
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    assert(!cancel_returned.load());
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.release = true;
        gate.changed.notify_all();
    }
    canceler.join();
    assert(cancel_returned.load());
    const world_recovery_health canceled = world_recovery_pipeline_health_copy();
    assert(!canceled.initialized && !canceled.worker_running && !canceled.worker_busy);
    world_recovery_pipeline_reset_for_tests();

    // Publish through the production capture path. A dummy sharing the
    // template contributes neither a mob record nor any of its item trees.
    {
        mob_indexes[0].virtual_number = 1255;
        char_data roamer{}, dummy{};
        npc_only_data npc{}, target{};
        roamer.only.npc = &npc;
        dummy.only.npc = &target;
        roamer.specials.act = dummy.specials.act = ACT_ISNPC;
        roamer.points.hit = roamer.points.max_hit = 123;
        roamer.in_room = 1;
        rooms[1].number = 0; // The Void is a valid mobile location.
        npc.idnum = 77;
        npc.shopkeeper_shop_id = -1;
        target.training_dummy = true;
        roamer.next = &dummy;
        character_list = &roamer;
        obj_data worn{}, carried{}, excluded{};
        worn.obj_uid = 900;
        worn.loc_p = LOC_WORN;
        worn.loc.wearing = &roamer;
        roamer.equipment[3] = &worn;
        carried.obj_uid = 901;
        carried.loc_p = LOC_CARRIED;
        carried.loc.carrying = &roamer;
        roamer.carrying = &carried;
        excluded.obj_uid = 902;
        excluded.loc_p = LOC_CARRIED;
        excluded.loc.carrying = &dummy;
        dummy.carrying = &excluded;

        std::vector<unsigned char> published;
        assert(world_recovery_pipeline_init(copying_publish, &published));
        assert(world_recovery_pipeline_request());
        world_recovery_completion completion{};
        while (!world_recovery_pipeline_take_completion(&completion))
        {
            world_recovery_pipeline_pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        character_list = nullptr;
        assert(completion.published);
        world_recovery_header header{};
        assert(world_recovery_validate(published.data(), published.size(), 300, 0, &header));
        assert(header.mob_count == 1 && header.object_count == 2);
        const auto restore = [&]() {
            assert(world_recovery_restore(published.data(), published.size(), 300, 0, nullptr));
            assert(character_list && GET_IDNUM(character_list) == 77 && character_list->in_room == 1);
            assert(GET_HIT(character_list) == 123 && GET_MAX_HIT(character_list) == 123);
        };
        restore();
        assert(character_list->equipment[3]->obj_uid == 900);
        assert(character_list->carrying->obj_uid == 901 && !character_list->carrying->next_content);
        world_recovery_discard_mob(character_list);
        assert(!character_list && !object_list);

        owned_items.insert(901);
        restore();
        assert(character_list->equipment[3]->obj_uid == 900 && !character_list->carrying);
        world_recovery_discard_mob(character_list);
        owned_items.clear();

        // A post-capture floor record owns the moved tree, not the old slot.
        const auto floor_generation = object_generation({{item(900, 900, 0)}});
        const unsigned char *floor = floor_generation.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES
            + WORLD_RECOVERY_WIRE_RECORD_HEADER_BYTES;
        const size_t floor_size = floor_generation.data() + floor_generation.size() - floor;
        assert(world_recovery_restore_with_floor(published.data(), published.size(), 300, 0,
                                                 &floor, &floor_size, 1, nullptr));
        assert(!character_list->equipment[3] && character_list->carrying->obj_uid == 901);
        world_recovery_discard_mob(character_list);
        assert(object_list && OBJ_ROOM(object_list) && object_list->obj_uid == 900 && !object_list->next);
        extract_obj(object_list, FALSE);

        // Rewrite the last framed item to an invalid wear slot and reseal.
        auto malformed = published;
        malformed[malformed.size() - 4] = MAX_WEAR;
        malformed[malformed.size() - 3] = malformed[malformed.size() - 2] = malformed.back() = 0;
        finish(malformed, header);
        assert(!world_recovery_restore(malformed.data(), malformed.size(), 300, 0, nullptr));
        assert(!character_list && !object_list);

        objects_read = objects_extracted = 0;
        mob_indexes[0].virtual_number = 2000;
        rooms[1].number = 200;
        world_recovery_pipeline_reset_for_tests();
    }

    // A world above the old 64 MiB ceiling: its capture publishes, and boot takes it.
    {
        constexpr size_t old_ceiling = 64 * 1024 * 1024;
        std::vector<obj_data> ground(20500);
        for (size_t index = 0; index < ground.size(); ++index)
        {
            ground[index].obj_uid = 100000 + index;
            ground[index].R_num = 0;
            ground[index].loc_p = LOC_ROOM;
            ground[index].loc.room = 0;
            ground[index].next = index + 1 < ground.size() ? &ground[index + 1] : nullptr;
        }
        object_list = ground.data();
        std::vector<unsigned char> published;
        assert(world_recovery_pipeline_init(copying_publish, &published));
        assert(world_recovery_pipeline_health_copy().last_acknowledged_age_sec == -1);
        assert(world_recovery_pipeline_request());
        world_recovery_completion completion = {};
        while (!world_recovery_pipeline_take_completion(&completion))
        {
            world_recovery_pipeline_pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        object_list = nullptr;
        assert(completion.published && published.size() > old_ceiling);
        assert(world_recovery_pipeline_health_copy().high_water_bytes > old_ceiling);
        const int64_t age = world_recovery_pipeline_health_copy().last_acknowledged_age_sec;
        assert(age >= 0 && age < 60);
        world_recovery_header large = {};
        assert(world_recovery_validate(published.data(), published.size(), 300,
                                       completion.sequence, &large));
        assert(large.object_count == ground.size());
        const int read_before = objects_read;
        assert(world_recovery_restore(published.data(), published.size(), 300,
                                      completion.sequence, nullptr));
        assert(objects_read - read_before == static_cast<int>(ground.size()));
        while (object_list)
            extract_obj(object_list, FALSE);
        objects_read = objects_extracted = 0;

        // A capture that fails (an object without a uid) completes as a failure, not as an
        // expiry or a failed publish, and leaves the last published generation's age.
        obj_data broken = {};
        broken.loc_p = LOC_ROOM;
        object_list = &broken;
        assert(world_recovery_pipeline_request());
        while (!world_recovery_pipeline_take_completion(&completion))
        {
            world_recovery_pipeline_pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        object_list = nullptr;
        assert(!completion.published && !completion.attempts && !completion.expired);
        assert(world_recovery_pipeline_health_copy().last_acknowledged_age_sec >= 0);

        // A coin pile on the floor is left to its floor record, since taking coins credits
        // a wallet at once; coins inside a bag stay with the bag. A floor record stamped
        // once the capture has begun is not older than it.
        obj_data pile = {}, purse = {}, purse_coins = {};
        pile.obj_uid = 91000;
        pile.type = ITEM_MONEY;
        pile.loc_p = LOC_ROOM;
        purse.obj_uid = 91001;
        purse.type = ITEM_CONTAINER;
        purse.loc_p = LOC_ROOM;
        purse.contains = &purse_coins;
        purse_coins.obj_uid = 91002;
        purse_coins.type = ITEM_MONEY;
        purse_coins.loc_p = LOC_INSIDE;
        purse_coins.loc.inside = &purse;
        pile.next = &purse;
        purse.next = &purse_coins;
        object_list = &pile;
        const uint64_t before_capture = world_recovery_pipeline_floor_sequence();
        assert(world_recovery_pipeline_request());
        assert(world_recovery_pipeline_floor_sequence() == before_capture + 1);
        while (!world_recovery_pipeline_take_completion(&completion))
        {
            world_recovery_pipeline_pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        object_list = nullptr;
        assert(completion.published && completion.sequence == before_capture + 1);
        world_recovery_header coins = {};
        assert(world_recovery_validate(published.data(), published.size(), 300,
                                       completion.sequence, &coins));
        assert(coins.object_count == 1);

        // Moving a captured child into an unvisited bag must not publish a generation
        // which silently drops that bag and its other contents. Keep the prior generation
        // and let a fresh capture recover both bags and every child.
        obj_data basket = {}, banana = {}, second = {}, orange = {};
        basket.obj_uid = 90000;
        banana.obj_uid = 90001;
        second.obj_uid = 90002;
        orange.obj_uid = 90003;
        basket.loc_p = LOC_ROOM;
        basket.contains = &banana;
        banana.loc_p = LOC_INSIDE;
        banana.loc.inside = &basket;
        second.loc_p = LOC_ROOM;
        second.contains = &orange;
        orange.loc_p = LOC_INSIDE;
        orange.loc.inside = &second;
        basket.next = ground.data();
        ground.back().next = &second;
        object_list = &basket;
        assert(world_recovery_pipeline_request());
        world_recovery_pipeline_pulse();
        assert(world_recovery_pipeline_health_copy().capture_active);
        basket.contains = nullptr;
        second.contains = &banana;
        banana.loc.inside = &second;
        banana.next_content = &orange;
        while (!world_recovery_pipeline_take_completion(&completion))
        {
            world_recovery_pipeline_pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(!completion.published && !completion.attempts && !completion.expired);
        world_recovery_header previous = {};
        assert(world_recovery_validate(published.data(), published.size(), 300, 0, &previous));
        assert(previous.sequence < completion.sequence);
        assert(world_recovery_pipeline_request());
        while (!world_recovery_pipeline_take_completion(&completion))
        {
            world_recovery_pipeline_pulse();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        object_list = nullptr;
        assert(completion.published);
        assert(world_recovery_validate(published.data(), published.size(), 300,
                                       completion.sequence, &large));
        assert(large.object_count == ground.size() + 2);
        assert(world_recovery_restore(published.data(), published.size(), 300,
                                      completion.sequence, nullptr));
        int recovered = 0;
        for (P_obj object = object_list; object; object = object->next)
        {
            if (object->obj_uid == basket.obj_uid || object->obj_uid == second.obj_uid)
            {
                assert(object->loc_p == LOC_ROOM);
                ++recovered;
            }
            if (object->obj_uid == banana.obj_uid || object->obj_uid == orange.obj_uid)
            {
                assert(object->loc_p == LOC_INSIDE &&
                       object->loc.inside->obj_uid == second.obj_uid);
                ++recovered;
            }
        }
        assert(recovered == 4);
        while (P_obj object = object_list)
        {
            while (object->loc_p == LOC_INSIDE)
                object = object->loc.inside;
            extract_obj(object, FALSE);
        }
        objects_read = objects_extracted = 0;
        world_recovery_pipeline_reset_for_tests();
    }

    const auto valid_objects = object_generation({{item(500, 500, 0)}});
    reconcile_succeeds = false;
    assert(!world_recovery_restore(valid_objects.data(), valid_objects.size(), 300, 77,
                                   nullptr));
    assert(objects_read == 0 && objects_extracted == 0 && !materializing);

    reconcile_succeeds = true;
    hydrate_succeeds = false;
    assert(!world_recovery_restore(valid_objects.data(), valid_objects.size(), 300, 77,
                                   nullptr));
    assert(objects_read == 1 && objects_extracted == 1 && object_list == nullptr &&
           !materializing);

    hydrate_succeeds = true;
    assert(world_recovery_restore(valid_objects.data(), valid_objects.size(), 300, 77,
                                  nullptr));
    assert(object_list && object_list->obj_uid == 500 && object_list->next == nullptr);
    assert(object_list->loc_p == LOC_ROOM && world[object_list->loc.room].number == 100);
    extract_obj(object_list, FALSE);

    // A drop made while a capture runs is journaled after it, and the capture may have
    // written the item too. Boot takes the generation's and leaves the floor record out.
    {
        const world_recovery_object_record dropped = {200, 1};
        const world_recovery_item_snapshot dropped_item = item(500, 500, 0);
        std::vector<unsigned char> drop(sizeof(dropped) + sizeof(dropped_item));
        memcpy(drop.data(), &dropped, sizeof(dropped));
        memcpy(drop.data() + sizeof(dropped), &dropped_item, sizeof(dropped_item));
        assert(world_recovery_encode_record(
            world_recovery_record_type::object, drop.data(), drop.size(),
            captured_wire.data(), captured_wire.size(), &captured_wire_size));
        const unsigned char *floor_records[] = {captured_wire.data()};
        assert(world_recovery_restore_with_floor(
            valid_objects.data(), valid_objects.size(), 300, 77, floor_records,
            &captured_wire_size, 1, nullptr));
        assert(object_list && object_list->obj_uid == 500 && object_list->next == nullptr);
        assert(world[object_list->loc.room].number == 100);
        extract_obj(object_list, FALSE);
    }

    // A floor tree can overlap the generation yet contain an unseen child.
    // Ignoring the entire tree would silently consume the child's only body.
    {
        const world_recovery_object_record dropped = {200,2};
        const world_recovery_item_snapshot dropped_items[] = {item(500,500,0),item(501,500,500)};
        std::vector<unsigned char> drop(sizeof(dropped)+sizeof(dropped_items));
        memcpy(drop.data(),&dropped,sizeof(dropped));
        memcpy(drop.data()+sizeof(dropped),dropped_items,sizeof(dropped_items));
        assert(world_recovery_encode_record(world_recovery_record_type::object,
            drop.data(),drop.size(),captured_wire.data(),captured_wire.size(),&captured_wire_size));
        const unsigned char *floor_records[] = {captured_wire.data()};
        const int before = objects_read;
        assert(!world_recovery_restore_with_floor(valid_objects.data(),valid_objects.size(),300,77,
            floor_records,&captured_wire_size,1,nullptr));
        assert(objects_read==before && !object_list && !materializing);
    }

    // A stamped floor record is ordered against the generation (sequence 77): stamped at
    // or after it, the record is the newer copy of every item it holds; before it, older.
    {
        auto floor_wire = [](int room, const std::vector<world_recovery_item_snapshot> &items)
        {
            world_recovery_object_record record = {room, static_cast<uint32_t>(items.size())};
            std::vector<unsigned char> native(sizeof(record) + items.size() * sizeof(items[0]));
            memcpy(native.data(), &record, sizeof(record));
            memcpy(native.data() + sizeof(record), items.data(), items.size() * sizeof(items[0]));
            std::vector<unsigned char> wire(WORLD_RECOVERY_MAX_RECORD_BYTES);
            size_t size = 0;
            assert(world_recovery_encode_record(world_recovery_record_type::object,
                native.data(), native.size(), wire.data(), wire.size(), &size));
            wire.resize(size);
            return wire;
        };
        auto restore = [](const std::vector<unsigned char> &generation,
                          const std::vector<unsigned char> &wire, uint64_t sequence)
        {
            const unsigned char *records[] = {wire.data()};
            const size_t sizes[] = {wire.size()};
            return world_recovery_restore_with_floor(generation.data(), generation.size(), 300,
                                                     77, records, sizes, 1, nullptr, &sequence);
        };
        auto roots = []
        {
            std::vector<P_obj> found;
            for (P_obj object = object_list; object; object = object->next)
                if (OBJ_ROOM(object))
                    found.push_back(object);
            return found;
        };
        auto clear = []
        {
            while (object_list)
            {
                P_obj object = object_list;
                while (OBJ_INSIDE(object))
                    object = object->loc.inside;
                extract_obj(object, FALSE);
            }
        };

        // Something was taken out of a bag after the capture: the newer record wins
        // instead of failing the whole recovery on the overlap.
        const auto filled_bag = object_generation({{item(500, 500, 0), item(501, 500, 500)}});
        assert(restore(filled_bag, floor_wire(200, {item(500, 500, 0)}), 77));
        auto found = roots();
        assert(found.size() == 1 && found[0]->obj_uid == 500 && !found[0]->contains &&
               world[found[0]->loc.room].number == 200);
        clear();

        // Before the capture: the generation's copy is the newer one.
        assert(restore(valid_objects, floor_wire(200, {item(500, 500, 0), item(501, 500, 500)}),
                       76));
        found = roots();
        assert(found.size() == 1 && found[0]->obj_uid == 500 && !found[0]->contains &&
               world[found[0]->loc.room].number == 100);
        clear();

        // An item moved into another tree after the capture leaves its old place.
        const auto two_roots = object_generation({{item(500, 500, 0)}, {item(510, 510, 0)}});
        assert(restore(two_roots, floor_wire(100, {item(510, 510, 0), item(500, 510, 510)}), 78));
        found = roots();
        assert(found.size() == 1 && found[0]->obj_uid == 510 && found[0]->contains &&
               found[0]->contains->obj_uid == 500 && !found[0]->contains->next_content);
        clear();
    }

    // An item a player took after the capture and saved has an ownership record. It is
    // left out of the tree it was captured in; the rest of that tree and the other trees
    // are restored. A failed lookup restores nothing.
    {
        auto loose = item(610, 610, 0), taken = item(621, 620, 620);
        loose.flags = taken.flags = 0;
        const auto floor = object_generation(
            {{loose}, {item(620, 620, 0), taken}, {item(630, 630, 0)}});
        owned_items = {621};
        assert(world_recovery_restore(floor.data(), floor.size(), 300, 77, nullptr));
        assert(hydrated_entries.size() == 2 && hydrated_entries[0].item_uid == 620 &&
               hydrated_entries[1].item_uid == 630);
        assert(object_list && object_list->obj_uid == 630 && object_list->next &&
               object_list->next->obj_uid == 620 && !object_list->next->contains &&
               object_list->next->next && object_list->next->next->obj_uid == 610 &&
               !object_list->next->next->next);
        while (object_list)
            extract_obj(object_list, FALSE);
        owned_items.clear();
        const int read_before = objects_read;
        reconcile_succeeds = false;
        assert(!world_recovery_restore(floor.data(), floor.size(), 300, 77, nullptr));
        reconcile_succeeds = true;
        assert(objects_read == read_before);
    }

    const auto duplicates = object_generation(
        {{item(600, 600, 0)}, {item(600, 600, 0)}});
    assert(!world_recovery_restore(duplicates.data(), duplicates.size(), 300, 77, nullptr));

    auto invalid_flags_item = item(650, 650, 0);
    invalid_flags_item.flags = WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED << 1;
    const auto invalid_flags = object_generation({{invalid_flags_item}});
    assert(!world_recovery_restore(invalid_flags.data(), invalid_flags.size(), 300, 77,
                                   nullptr));
    const auto validation_reads=objects_read;
    assert(!world_recovery_validate_with_floor(invalid_flags.data(),invalid_flags.size(),300,77,nullptr,nullptr,0));
    assert(objects_read==validation_reads);

    auto type_zero_item = item(675, 675, 0);
    type_zero_item.type = 0;
    type_zero_item.flags = 0;
    const auto type_zero_object = object_generation({{type_zero_item}});
    assert(world_recovery_validate_with_floor(type_zero_object.data(),type_zero_object.size(),300,77,nullptr,nullptr,0));
    assert(world_recovery_restore(type_zero_object.data(), type_zero_object.size(), 300, 77,
                                  nullptr));
    assert(object_list && object_list->type == 0);
    extract_obj(object_list, FALSE);

    obj_data live_root = {};
    obj_data moved_child = {};
    live_root.obj_uid = 700;
    live_root.R_num = 0;
    live_root.loc_p = LOC_ROOM;
    live_root.loc.room = 0;
    live_root.next = &moved_child;
    moved_child.obj_uid = 701;
    moved_child.R_num = 0;
    moved_child.loc_p = LOC_ROOM;
    moved_child.loc.room = 0;
    object_list = &live_root;
    const auto moved_descendant = object_generation(
        {{item(700, 700, 0), item(701, 700, 700)}});
    assert(!world_recovery_restore(moved_descendant.data(), moved_descendant.size(), 300, 77,
                                   nullptr));
    object_list = nullptr;

    // Failed Redis materialization rolls back before the forced O reset and
    // tracking report. Failed evidence must not authorize reconstruction of a reserved UID.
    fallback_fixture = true;
    ground_artifact.vnum = 1000;
    ground_artifact.owned = true;
    ground_artifact.locType = ARTIFACT_ONGROUND;
    ground_artifact.location = 100;
    top_of_zone_table = 0;
    hydrate_succeeds = true;
    for (bool clean : {false, true})
    {
        clean_restart = clean;
        recovery_active = true;
        run_artifact_boot();
        assert(!object_list && fallback_loads == 0);
        run_recovery_boot();
        assert(!recovery_active && fallback_resets == 0 && fallback_loads == 0);
        assert(object_list && !object_list->next && object_list->obj_uid == 500);
        assert(IS_ARTIFACT(object_list) && object_list->loc_p == LOC_ROOM);
        assert(world[object_list->loc.room].number == 100);
        extract_obj(object_list, FALSE);
    }
    // Without qualified recovery bytes, tracking metadata alone leaves the UID reserved.
    run_artifact_boot();
    assert(fallback_loads == 1 && !object_list);
    fallback_loads = 0;
    redis_loads = 0;
    recovery_active = true;
    hydrate_succeeds = false;
    run_artifact_boot();
    assert(!object_list && fallback_loads == 0);
    const int reads_before_fallback = objects_read;
    const int extracts_before_fallback = objects_extracted;
    run_recovery_boot();
    assert(redis_loads == 1 && fallback_resets == 1 && fallback_loads == 1);
    assert(!recovery_active && objects_read == reads_before_fallback + 1);
    assert(objects_extracted == extracts_before_fallback + 1);
    assert(!object_list && ground_artifact.canonical_item_uid == 500);

    // Unowned stock artifacts still load through a forced reset.
    ground_artifact.owned = false;
    reset_zone(0, 2);
    assert(!object_list); // unowned does not release a physical reservation
    fallback_reserved = false;
    reset_zone(0, 2);
    assert(object_list && !object_list->next && IS_ARTIFACT(object_list));
    extract_obj(object_list, FALSE);

    fallback_allocation_failed = true;
    reset_zone(0, 2);
    assert(!object_list && fallback_last_command == 'O');
    fallback_allocation_failed = false;

    // File copyover rejects a flagged tree with missing custody records.
    {
        auto owned = item(990, 990, 0);
        world_recovery_object_record record = {100, 1};
        std::vector<char> buffer(sizeof(record) + sizeof(owned));
        std::memcpy(buffer.data(), &record, sizeof(record));
        std::memcpy(buffer.data() + sizeof(record), &owned, sizeof(owned));
        size_t consumed = 0;
        reconcile_succeeds = false;
        assert(!copyover_restore_obj_from_buffer(buffer.data(), buffer.size(), &consumed));
        assert(!object_list && consumed == 0);
        reconcile_succeeds = true;
        hydrate_succeeds = false;
        assert(!copyover_restore_obj_from_buffer(buffer.data(), buffer.size(), &consumed));
        assert(!object_list && consumed == 0);
        hydrate_succeeds = true;
    }

    // Empty snapshots retain prototype text and never claim string ownership.
    {
        obj_data plain = {};
        world_recovery_item_snapshot snapshot = {};
        replace_object_text(&plain, snapshot);
        assert(!plain.action_description && !(plain.str_mask & STRUNG_DESC3));
        plain.action_description = const_cast<char *>("prototype text");
        plain.str_mask = STRUNG_KEYS;
        char *borrowed = plain.action_description;
        replace_object_text(&plain, snapshot);
        assert(plain.action_description == borrowed && plain.str_mask == STRUNG_KEYS);
        std::strcpy(snapshot.action_description, "a cavern snake");
        replace_object_text(&plain, snapshot);
        assert(!std::strcmp(plain.action_description, "a cavern snake"));
        assert((plain.str_mask & (STRUNG_KEYS | STRUNG_DESC3)) == (STRUNG_KEYS | STRUNG_DESC3));
        std::strcpy(snapshot.action_description, "another snake");
        replace_object_text(&plain, snapshot);
        assert(!std::strcmp(plain.action_description, "another snake"));
        str_free(plain.action_description);
    }
    for (int invalid : {-1, 128, 255}) {
        auto snapshot = item(991, 991, 0);
        snapshot.material = invalid;
        auto generation = object_generation({{snapshot}});
        assert(!world_recovery_restore(generation.data(), generation.size(), 300, 77, nullptr));
        snapshot.material = 0;
        snapshot.affect_locations[0] = invalid;
        generation = object_generation({{snapshot}});
        assert(!world_recovery_restore(generation.data(), generation.size(), 300, 77, nullptr));
        assert(!object_list);
    }
    // Issue #198: capture actual runtime overrides, then exercise both adapters.
    fallback_fixture = false;
    hydrate_succeeds = true;
    reconcile_succeeds = true;
    obj_data corpse = {}, bag = {}, gloves = {}, fixed = {}, fresh = {};
    corpse.obj_uid = 900; corpse.type = ITEM_CORPSE; corpse.loc_p = LOC_ROOM;
    corpse.name = const_cast<char *>("corpse snake");
    corpse.short_description = const_cast<char *>("the corpse of a cavern snake");
    corpse.description = const_cast<char *>("The corpse of a cavern snake is lying here.");
    corpse.action_description = const_cast<char *>("a cavern snake");
    corpse.weight = 53;
    bag.obj_uid = 901; bag.type = ITEM_CONTAINER; bag.weight = 13;
    gloves.obj_uid = 902; gloves.type = ITEM_ARMOR; gloves.weight = 3;
    const std::string long_name = "boreal " + std::string(120, 'k') + " gloves";
    const std::string long_short = "some " + std::string(140, 's') + " gloves";
    const std::string long_description = "Some " + std::string(180, 'd') + " gloves are here.";
    gloves.name = const_cast<char *>(long_name.c_str());
    gloves.short_description = const_cast<char *>(long_short.c_str());
    gloves.description = const_cast<char *>(long_description.c_str());
    gloves.wear_flags = ITEM_TAKE | ITEM_WEAR_HANDS;
    gloves.extra_flags = ITEM_GLOW; gloves.anti_flags = 7; gloves.anti2_flags = 9;
    gloves.extra2_flags = 11; gloves.material = 3; gloves.cost = 1234;
    gloves.condition = 42; gloves.craftsmanship = 17; gloves.bitvector = 0x80000000UL;
    gloves.bitvector2 = 13; gloves.bitvector3 = 15; gloves.bitvector4 = 17; gloves.bitvector5 = 19;
    gloves.affected[0].location = APPLY_HIT; gloves.affected[0].modifier = -5;
    gloves.value[0] = 8; gloves.timer[0] = 12345;
    fixed.obj_uid = 903; fixed.type = ITEM_OTHER; fixed.wear_flags = 0;
    corpse.contains = &bag; bag.contains = &gloves; bag.next_content = &fixed;
    bag.loc_p = gloves.loc_p = fixed.loc_p = LOC_INSIDE;
    bag.loc.inside = fixed.loc.inside = &corpse; gloves.loc.inside = &bag;
    char_data mortal = {}; mortal.player.level = 20;
    auto buffer = std::vector<char>(WORLD_RECOVERY_MAX_RECORD_BYTES, static_cast<char>(0xa5));
    const char *scratch_address = buffer.data();
    for (int mode = 0; mode != 7; ++mode) {
        // 0=file copyover; 1=clean restart; 2=crash recovery (same Redis codec).
        assert(buffer.data() == scratch_address);
        const bool file_copyover = mode == 0 || mode >= 3;
        // Exercise both a ground root and nested loot with non-room custody.
        lookup_succeeds = mode >= 3;
        lookup_entry = {};
        lookup_entry.item_uid = mode == 3 ? 900 : 902;
        lookup_entry.root_item_uid = mode == 3 ? 900 : 901;
        lookup_entry.parent_item_uid = mode == 3 ? 0 : 901;
        lookup_entry.vnum = OBJ_VNUM(&corpse);
        lookup_entry.owner = {mode == 5 ? item_owner_type::room : item_owner_type::corpse,
                              mode == 5 ? 100U : 77U, 12};
        lookup_entry.state = item_custody_state::active;
        lookup_entry.item_revision = 29; lookup_entry.owner_revision = 31;
        if(mode==6) {
            // Actual PC corpse contents use logical roots below the wrapper.
            corpse.value[1]=PC_CORPSE; corpse.value[3]=77; corpse.value[6]=12;
            lookup_entry.root_item_uid=901;
            lookup_entry.parent_item_uid=901;
            lookup_entry.owner={item_owner_type::corpse,item_corpse_owner_id(77,12),0};
        }
        reconcile_succeeds = !file_copyover; // Models unavailable SQL/flatfile-primary.
        assert(world_recovery_write_object_to_buffer(&corpse, 100, buffer.data(), buffer.size()) > 0);
        int size = file_copyover ? copyover_write_obj_to_buffer(&corpse, buffer.data(), buffer.size()) :
            world_recovery_write_object_to_buffer(&corpse, 100, buffer.data(), buffer.size());
        assert(size > 0);
        P_obj restored = nullptr;
        if (file_copyover) {
            FILE *file = std::tmpfile(); assert(file);
            assert(write_obj_entry(file, &corpse, buffer)); std::rewind(file);
            size_t consumed = 99;
            assert(!copyover_restore_obj_from_buffer(buffer.data(), size - 1, &consumed));
            assert(consumed == 0 && object_list == nullptr);
            hydrate_succeeds = false;
            assert(!copyover_restore_obj_from_buffer(buffer.data(), size, &consumed));
            assert(consumed == 0 && object_list == nullptr);
            hydrate_succeeds = true;
            if (mode==6) {
                auto bad = lookup_entry;
                bad.item_uid++;
                std::memcpy(buffer.data() + size - sizeof(bad), &bad, sizeof(bad));
                assert(!copyover_restore_obj_from_buffer(buffer.data(), size, &consumed));
                assert(consumed == 0 && object_list == nullptr);
            }
            restored = read_obj_entry(file);
            assert(hydrated_entries.size() == (mode==6 ? 1U : 0U));
            if (mode==6) {
                const auto &entry = hydrated_entries.front();
                assert(entry.item_uid == lookup_entry.item_uid);
                assert(entry.root_item_uid == lookup_entry.root_item_uid);
                assert(entry.parent_item_uid == lookup_entry.parent_item_uid);
                assert(item_owner_identity_equal(entry.owner, lookup_entry.owner));
                assert(entry.item_revision == 29 && entry.owner_revision == 31);
            }
            assert(std::fgetc(file) == EOF); std::fclose(file);
            FILE *truncated = std::tmpfile(); assert(truncated);
            uint32_t length = size;
            assert(std::fwrite(&length, sizeof(length), 1, truncated) == 1);
            assert(std::fwrite(buffer.data(), size - 1, 1, truncated) == 1);
            std::rewind(truncated); assert(!read_obj_entry(truncated)); std::fclose(truncated);
        } else {
            world_recovery_object_record record = {};
            std::memcpy(&record, buffer.data(), sizeof(record));
            std::vector<world_recovery_item_snapshot> tree(record.item_count);
            std::memcpy(tree.data(), buffer.data() + sizeof(record), tree.size() * sizeof(tree.front()));
            auto generation = object_generation({tree});
            clean_restart = mode == 1;
            assert(world_recovery_restore(generation.data(), generation.size(), 300, 77, nullptr));
            for (P_obj obj = object_list; obj; obj = obj->next)
                if (obj->obj_uid == 900) restored = obj;
        }
        assert(restored && restored->obj_uid == 900 && restored->weight == 53);
        assert(!std::strcmp(restored->action_description, "a cavern snake"));
        P_obj restored_bag = nullptr, restored_fixed = nullptr;
        for (P_obj obj = restored->contains; obj; obj = obj->next_content) {
            if (obj->obj_uid == 901) restored_bag = obj;
            if (obj->obj_uid == 903) restored_fixed = obj;
        }
        assert(restored_bag && restored_fixed && restored_bag->weight == 13);
        P_obj gear = restored_bag->contains;
        assert(gear && gear->obj_uid == 902 && gear->loc.inside == restored_bag);
        assert(!std::strcmp(gear->short_description, gloves.short_description));
        assert(!std::strcmp(gear->name, gloves.name));
        assert(!std::strcmp(gear->description, gloves.description));
        assert(gear->wear_flags == gloves.wear_flags &&
               item_command_object_is_takeable(&mortal, gear));
        assert(!item_command_object_is_takeable(&mortal, restored_fixed));
        assert(gear->extra_flags == gloves.extra_flags && gear->anti_flags == 7 && gear->anti2_flags == 9);
        assert(gear->extra2_flags == 11 && gear->material == 3 && gear->cost == 1234);
        assert(gear->condition == 42 && gear->craftsmanship == 17 && gear->weight == 3);
        assert(gear->bitvector == gloves.bitvector && gear->bitvector2 == 13 && gear->bitvector5 == 19);
        assert(gear->affected[0].location == APPLY_HIT && gear->affected[0].modifier == -5);
        assert(gear->value[0] == 8 && gear->timer[0] == 12345);
        fresh.name = corpse.name; fresh.description = corpse.description; fresh.type = ITEM_CORPSE;
        fresh.next_content = restored;
        assert(!std::strcmp(fresh.description, restored->description));
        assert(get_obj_in_list_vis(&mortal, "1.corpse", &fresh, false) == &fresh);
        assert(get_obj_in_list_vis(&mortal, "2.corpse", &fresh, false) == restored);
        assert(!get_obj_in_list_vis(&mortal, "3.corpse", &fresh, false));
        extract_obj(restored, FALSE);
        assert(!object_list);
    }
    reconcile_succeeds=true; hydrate_succeeds=true; lookup_succeeds=false;
    owned_items.clear();
    for (int vnum : {32820,32831,142251,142438}) {
        object_indexes[0].virtual_number=vnum;
        for (int charge : {-1,0,1,5}) {
            auto saved=item(950,950,0); saved.vnum=vnum; saved.type=ITEM_CONTAINER;
            saved.values[3]=7;
            saved.trap_eff=vnum==32831 ? 516 : vnum==142438 ? 512 : 1536;
            saved.trap_dam=vnum==142251 ? 12 : vnum==142438 ? 9 : 11;
            saved.trap_level=vnum==142251 || vnum==142438 ? 60 : 50;
            saved.trap_charge=charge;
            for(int pass=0;pass<2;++pass) {
                const auto generation=object_generation({{saved}});
                assert(world_recovery_restore(generation.data(),generation.size(),300,77,nullptr));
                auto *restored=object_list;
                const int budget=vnum==32831 ? 0 : vnum==32820 && charge!=0 ? 1 : charge;
                assert(restored && restored->trap_charge==budget && restored->value[3]==7);
                assert(restored->trap_eff==(vnum==32831 ? 0 : vnum==32820 ? 512 : saved.trap_eff));
                assert(restored->value[1]==(vnum==142251 || vnum==142438 ? 1 : 0));
                saved.trap_eff=restored->trap_eff; saved.trap_dam=restored->trap_dam;
                saved.trap_charge=restored->trap_charge; saved.trap_level=restored->trap_level;
                saved.values[1]=restored->value[1];
                extract_obj(restored,FALSE);
                assert(!object_list);
            }
        }
    }
    // The previous stock book's mask is already normalized. Capture and restore it
    // through both real world owners, including a second restore of the repaired state.
    object_indexes[0].virtual_number=43503;
    struct book_case { int room, mask, type, charge, level, expected; };
    for (const auto &test : std::array{
             book_case{43601, 257, 16, -1, 50, 1},
             book_case{43601, 257, 16, 0, 50, 0},
             book_case{43601, 257, 16, 1, 50, 1},
             book_case{43601, 257, 16, 5, 50, 5},
             book_case{43601, 257, 16, -1, 51, -1},
             book_case{43601, 257, 15, -1, 50, -1},
             book_case{43601, 259, 16, -1, 50, -1},
             book_case{100, 257, 16, -1, 50, -1},
         }) {
        rooms[0].number=test.room;
        for (bool file_copyover : {false, true}) {
            obj_data book{};
            book.obj_uid=951; book.R_num=0; book.type=ITEM_SWITCH;
            book.loc_p=LOC_ROOM; book.loc.room=0;
            book.value[0]=270; book.value[1]=43601; book.value[2]=DIR_DOWN;
            book.name=const_cast<char *>("book red");
            book.short_description=const_cast<char *>("a red book");
            book.description=const_cast<char *>("A red book protrudes from the shelf.");
            book.trap_eff=test.mask; book.trap_dam=test.type;
            book.trap_charge=test.charge; book.trap_level=test.level;
            P_obj source=&book;
            for (int pass=0;pass<2;++pass) {
                P_obj restored=nullptr;
                if (file_copyover) {
                    FILE *file=std::tmpfile(); assert(file);
                    assert(write_obj_entry(file,source,buffer)); std::rewind(file);
                    if (source!=&book) extract_obj(source,FALSE);
                    restored=read_obj_entry(file); std::fclose(file);
                } else {
                    const int size=world_recovery_write_object_to_buffer(
                        source,test.room,buffer.data(),buffer.size());
                    assert(size>0);
                    world_recovery_object_record record{};
                    std::memcpy(&record,buffer.data(),sizeof(record));
                    assert(record.item_count==1);
                    world_recovery_item_snapshot saved{};
                    std::memcpy(&saved,buffer.data()+sizeof(record),sizeof(saved));
                    if (source!=&book) extract_obj(source,FALSE);
                    const auto generation=object_generation({{saved}},test.room);
                    assert(world_recovery_restore(generation.data(),generation.size(),300,77,nullptr));
                    restored=object_list;
                }
                assert(restored && OBJ_ROOM(restored) && restored->loc.room==0);
                assert(restored->trap_eff==test.mask && restored->trap_dam==test.type &&
                       restored->trap_charge==test.expected && restored->trap_level==test.level);
                assert(restored->value[0]==270 && restored->value[1]==43601 &&
                       restored->value[2]==DIR_DOWN);
                source=restored;
            }
            extract_obj(source,FALSE);
            assert(!object_list);
        }
    }
    rooms[0].number=100;
    object_indexes[0].virtual_number=1000;
    return 0;
}
'''


FALLBACK_SUPPORT = r'''
// The memory fixture seeds one owned ground row shared by resets and the loader.
#include "guild/artifact_identity.h"
struct fallback_artifact_row : arti_data {
 bool removed = false;
 artifact_identity_state identity_state=artifact_identity_state::present;
 uint64_t canonical_item_uid=500;
 P_obj live_object=nullptr;
};
static std::map<int, fallback_artifact_row> artifact_rows;
static fallback_artifact_row &ground_artifact = artifact_rows[1000];
static int fallback_loads = 0;
static int fallback_resets = 0;
static int redis_loads = 0;
static bool recovery_active = true;
static bool clean_restart = false;
static bool mini_mode = false;
static constexpr int ARTIFACT_ONGROUND = 4;
// The fallback fixture supplies its reserved/absent admission result; the real
// artifact service and constructor are exercised by test_artifact_creation_admission.
static bool fallback_reserved = true;
static bool fallback_allocation_failed = false;
static char fallback_last_command = 0;
P_obj read_object_for_creation(int nr, int type)
{
    if (fallback_allocation_failed) { errno = ENOMEM; return nullptr; }
    if (fallback_fixture && fallback_reserved)
    {
        errno = EEXIST;
        return nullptr;
    }
    return read_object(nr, type);
}

P_obj get_obj_in_list_num(int rnum, P_obj)
{
    for (P_obj object = object_list; object; object = object->next)
        if (object->R_num == rnum && object->loc_p == LOC_ROOM)
            return object;
    return nullptr;
}
bool item_load_check(P_obj, int) { return true; }
void reset_zone(int zone, int force_item_repop)
{
    assert(zone == 0 && force_item_repop == 2);
    ++fallback_resets;
    struct { char command; int arg1, arg2, arg3, arg4; } command = {'O', 0, 1, 0, 100};
    P_obj obj = nullptr;
    const int respawn = 1;
    int last_cmd = 0;
#define ZCMD command
    switch (command.command)
    {
@RESET_OBJECT@
    }
#undef ZCMD
    fallback_last_command = command.command;
    (void)last_cmd;
}
@GROUND_LOADER@
int copyover_boot = 0;
bool copyover_restores_world() { return copyover_boot != 0; }
int is_copyover_boot() { return 0; }
void addOnMobArtis_sql() {}
void run_artifact_boot();
bool redis_world_recovery_boot_active() { return recovery_active; }
bool redis_world_clean_restart_boot() { return clean_restart; }
bool redis_load_world_state()
{
    ++redis_loads;
    const auto generation = object_generation({{item(500, 500, 0)}});
    return world_recovery_restore(generation.data(), generation.size(), 300, 77, nullptr);
}
void copyover_restore_combat() {}
void calc_zone_mob_level() {}
bool redis_consume_world_state() { return true; }
bool load_moonstone_fragments() { return true; }
void redis_world_recovery_boot_clear() { recovery_active = false; }
nevent_periodic_result nevent_periodic_set_enabled(const char *, bool, int)
{
    return nevent_periodic_result::enabled;
}
void run_artifact_boot()
{
@ARTIFACT_BOOT@
}
void reconcile_shopkeepers(bool) {}
void initialize_transport() {}
void arti_cache_init() {}
void run_recovery_boot()
{
@RECOVERY_BOOT@
}
'''
FALLBACK_SUPPORT = FALLBACK_SUPPORT.replace(
    "@RESET_OBJECT@", section(DB, "\t\t\tcase 'O': /* load an object to room */", "\t\t\tcase 'P':")
).replace(
    "@GROUND_LOADER@", section(ARTIFACT, "void addOnGroundArtis_sql()", "// This function either finds").replace(
        "void addOnGroundArtis_sql()\n{", "void addOnGroundArtis_sql()\n{\n    ++fallback_loads;", 1)
).replace(
    "@RECOVERY_BOOT@", section(COMM, "\t// redis crash recovery", "\tPROFILES(RESET);")
).replace(
    "@ARTIFACT_BOOT@", section(DB, "\t\t// skip loading artifacts from db during copyover", "\n\t}\n\telse")
)
HARNESS = HARNESS.replace("int main()", FALLBACK_SUPPORT + "\nint main()", 1)


COPYOVER_HELPERS = section(COPYOVER, "int copyover_write_obj_to_buffer", "int copyover_write_door_to_buffer") + COPYOVER[COPYOVER.index("P_obj copyover_restore_obj_from_buffer"):] + extract_function("copyover.c", "bool copyover_training_dummy_is(") + section(COPYOVER, "static bool copyover_world_mob", "// notify websocket users before disconnect")
TAKEABILITY = section(
    (SRC / "item/item_command_policy.c").read_text(),
    "bool item_command_object_is_takeable",
    "bool item_command_container_is_valid",
)
SELECTOR = section(HANDLER, "P_obj get_obj_in_list_vis", "/*\n * search the entire world for an object")
SELECTOR_STUBS = r'''
bool ac_can_see_obj(P_char, P_obj, int) { return true; }
bool isname(const char *name, const char *keywords) {
    return keywords && std::strstr(keywords, name);
}
int get_number(char **name) {
    char *dot = std::strchr(*name, '.');
    if (!dot) return 1;
    const int ordinal = std::atoi(*name);
    *name = dot + 1;
    return ordinal;
}
'''
TEXT_RESTORE = section(PIPELINE, "void replace_object_text", "P_obj materialize_object")
HARNESS = HARNESS.replace("int main()", TEXT_RESTORE + COPYOVER_HELPERS + TAKEABILITY + SELECTOR_STUBS + SELECTOR +
    extract_function("item_transfer_command.c", "uint64_t item_corpse_owner_id(") + "\nint main()", 1)

with tempfile.TemporaryDirectory(prefix="duris-world-recovery-") as temp_dir:
    source = Path(temp_dir) / "world_recovery_test.cpp"
    binary = Path(temp_dir) / "world_recovery_test"
    source.write_text(HARNESS)
    subprocess.run(
        [
            "g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-ffunction-sections", "-fdata-sections", "-Isrc", str(source),
            rel("world_recovery_pipeline.c"), rel("world_recovery_codec.c"), rel("generated_npc_state.c"), rel("generated_npc_runtime.c"), rel("pet_restore_state.c"),
            "src/combat/trap_legacy.c",
            rel("redis_command_observability.c"),
            "-Wl,--gc-sections", "-lz", "-pthread",
            str(HARNESS_STUBS), "-o", str(binary),
        ],
        cwd=ROOT,
        check=True,
    )
    subprocess.run([str(binary)], check=True)
print("[PASS] schema, sequence, completeness, age, length, and checksum framing validates")
print("[PASS] in-flight publication joins before pwipe deletion can continue")
print("[PASS] a world above the old 64 MiB ceiling is captured, published and restored")
print("[PASS] a failed capture completes as one, and health keeps the last publish's age")
print("[PASS] duplicate/moved items and custody failures fail closed with rollback")
print("[PASS] failed recovery and forced reset preserve reserved artifact identity without fabrication")

for token in (
    "WORLD_RECOVERY_MAX_BYTES = 256 * 1024 * 1024",
    "WORLD_RECOVERY_MAX_RECORD_BYTES = 2 * 1024 * 1024",
    "WORLD_RECOVERY_MAX_FLOOR_BYTES = 16 * 1024 * 1024",
    "WORLD_RECOVERY_MAX_FLOOR_RECORDS = 32768",
    "WORLD_RECOVERY_CAPTURE_TIME_BUDGET_USEC = 2000",
    "WORLD_RECOVERY_CAPTURE_MAX_AGE_MSEC = 300000",
    "WORLD_RECOVERY_QUEUE_CAPACITY = 2",
    "WORLD_RECOVERY_MAX_RETRIES = 3",
    "WORLD_RECOVERY_MAX_ITEM_TREE = 512",
    "WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED",
):
    assert token in HEADER
capture = section(PIPELINE, "void world_recovery_pipeline_pulse", "bool world_recovery_pipeline_take_completion")
assert "RECORD_BUDGET" not in PIPELINE + HEADER
assert "WORLD_RECOVERY_CAPTURE_TIME_BUDGET_USEC" in capture
assert "std::chrono::steady_clock::now()" in capture
assert "world_recovery_capture_age_expired" in capture
assert "fail_capture(true)" in capture
assert "PC_CORPSE" in PIPELINE
assert "item_ownership_runtime_lookup" in PIPELINE
failure = section(PIPELINE, "void fail_capture(bool expired)", "bool submit_capture()")
for token in (
    "capture_failure_completion = { active_capture.generation.sequence, false, 0, expired,",
    "capture_failure_pending = true",
    "++health.capture_expirations",
    "health.last_capture_duration_msec",
    "active_capture.generation.blob.size()",
):
    assert token in failure
completion = section(
    PIPELINE, "bool world_recovery_pipeline_take_completion", "bool world_recovery_pipeline_drain"
)
assert "capture_failure_pending" in completion
busy = section(PIPELINE, "bool world_recovery_pipeline_busy", "bool world_recovery_capture_age_expired")
assert "capture_failure_pending" in busy
worker = extract_function("world_recovery_pipeline.c", "void publisher_main()")
for forbidden in ("character_list", "object_list", "world[", "zone_table", "P_char", "P_obj", "copyover_write_"):
    assert forbidden not in worker
assert "publish_callback(generation.blob.data()" in worker
assert "&outcome, publish_context" in worker
assert "redis_worker_operation_record" in worker
assert "health.publish_operations" in worker
assert "redis_worker_operation_prepare_snapshot(&snapshot.publish_operations)" in PIPELINE
assert "crc32(0, generation->blob.data() + WORLD_RECOVERY_WIRE_HEADER_BYTES" in PIPELINE
assert "std::vector<unsigned char> blob" not in worker
request = section(PIPELINE, "bool world_recovery_pipeline_request", "void world_recovery_pipeline_pulse")
assert "blob.reserve(WORLD_RECOVERY_MAX_BYTES)" in request
assert ("static_assert(REDIS_WORLD_GENERATION_MAX_CHUNKS * REDIS_WORLD_GENERATION_CHUNK_BYTES ==\n"
        "\t      WORLD_RECOVERY_MAX_BYTES)") in STORE
print("[PASS] bounded capture is game-thread owned and publisher traverses no live graph")

save = section(WORLD_RUNTIME, "bool redis_save_world_state(void)", "void redis_world_recovery_pulse")
assert "fork()" not in save and "redis_floor_store_request_barrier" in save
generation_read = section(STORE, "bool redis_world_store_read_generation", "bool redis_world_store_publish")
assert "bounded_string" in generation_read and "REDIS_WORLD_GENERATION_CHUNK_BYTES" in generation_read
assert WORLD_RUNTIME.count("redis_world_store_read_generation") == 1
initialize = section(WORLD_RUNTIME, "bool redis_world_runtime_start", "void redis_world_runtime_shutdown")
ensure = section(WORLD_RUNTIME, "bool redis_world_recovery_ensure_initialized", "bool redis_read_floor_records")
assert "redis_world_writer_fence_claim()" in initialize
assert "redis_world_writer_fence_claim()" not in ensure
assert "world_sequence_floor" in ensure
assert "world_recovery_pipeline_set_sequence_floor(world_sequence_floor)" in ensure
publisher = STORE[STORE.index("bool redis_world_store_publish"):]
for token in (
    "WORLD_PUBLISH_SCRIPT",
    "EVAL %b 10",
    "size > WORLD_RECOVERY_MAX_BYTES",
    "REDIS_WORLD_GENERATION_CHUNK_BYTES",
    "REDIS_WORLD_GENERATION_MANIFEST_BYTES",
    "SET %s %b EX %llu",
    "reply->type == REDIS_REPLY_INTEGER && reply->integer == 1",
):
    assert token in publisher
for token in (
    "redis.call('GET',KEYS[1])~=ARGV[1]",
    "current~=ARGV[2]",
    "redis.call('SET',KEYS[3],ARGV[3])",
    "redis.call('EXPIRE',KEYS[3],ARGV[8])",
    "redis.call('SET',KEYS[2],ARGV[4])",
    "redis.call('DEL',KEYS[8],KEYS[9])",
    "if fence and fence~=ARGV[1] then return 0 end",
    "redis.call('SET',KEYS[1],ARGV[1],'PX',ARGV[7])",
):
    assert token in STORE
for token in ("WRG2", "HMAC(EVP_sha256()", "SHA256(", "CRYPTO_memcmp"):
    assert token in STORE
for token in ("SEASON_INFIX", "world_state:writer_fence",
              "world_state:generation:", "world_state:current", "world_state:timestamp",
              "world_state:sequence", "world_state:checksum", "world_state:complete",
              "world_state:clean_shutdown", "floor_drops", "floor_drop_index"):
    assert token in REGISTRY
for token in ("redis_world_store_mark_clean_shutdown",
              "redis_world_store_consume_clean_shutdown"):
    assert token in STORE
assert publisher.index("GET %s") < publisher.index("EVAL %b 10")
assert "header.sequence != staged.sequence" in section(WORLD_RUNTIME, "bool redis_capture_boot_snapshot", "redis_world_boot_result redis_world_prepare_boot")
assert "world_recovery_restore" in section(WORLD_RUNTIME, "bool redis_load_world_state", "void event_save_world_state")
consume = section(WORLD_RUNTIME, "bool redis_consume_world_state", "bool redis_load_world_state")
assert "redis_world_recovery_quiesce" not in consume
assert "redis_world_store_consume_generation" in consume
# The consume checks the sequence it restored and not the lease, which a crashed writer may
# still hold.
store_consume = section(
    STORE, "bool redis_world_store_consume_generation", "bool redis_world_store_read_generation"
)
assert "redis.call('GET',KEYS[1])~=ARGV[1]" in store_consume
assert "keys.current" in store_consume and "generation_key_buffer" in store_consume
assert "keys.fence" in store_consume and "writer_token ? writer_token" in store_consume
assert "redis_consume_world_state()" in COMM
assert "redis_clear_world_state();" not in section(
    COMM, "// redis crash recovery - restore world state from redis snapshot", "PROFILES(RESET)"
)
restore = section(PIPELINE, "bool world_recovery_restore", "void world_recovery_capture_forget_character")
transactional_restore = section(
    PIPELINE, "bool world_recovery_restore_with_floor", "bool world_recovery_restore("
)
for token in (
    "prepare_recovery_plan",
    "sql_persistence_reconcile_world_recovery_items",
    "materialize_plan",
    "redis_floor_runtime_set_materializing(true)",
    "redis_floor_runtime_set_materializing(false)",
):
    assert token in transactional_restore
planning = extract_function("world_recovery_pipeline.c", "static bool prepare_recovery_plan(")
assert "build_recovery_plan" in planning and "add_object_record" in planning
assert transactional_restore.index("prepare_recovery_plan") < transactional_restore.index(
    "sql_persistence_reconcile_world_recovery_items"
) < transactional_restore.index("materialize_plan")
for token in (
    "world_recovery_item_snapshot",
    "root_item_uid",
    "parent_item_uid",
    "existing_tree_matches",
    "rollback_materialized",
    "extract_obj(*item, FALSE)",
    "world_recovery_discard_mob(*mob)",
):
    assert token in PIPELINE
mob_capture = section(PIPELINE, "int write_mob_record", "void publisher_main")
assert "entry.num_carrying = 0" in mob_capture
assert "entry.gold = 0" in mob_capture
assert "GET_GOLD(mob)" not in mob_capture
assert "std::fill" in mob_capture and "equipment_vnums" in mob_capture
assert "copyover_write_mob_to_buffer" not in mob_capture
assert "mob->carrying" not in mob_capture
print("[PASS] recovery publication is atomic and restore accepts only validated framed generations")

FLOOR_RUNTIME = (SRC / "redis_floor_runtime.c").read_text(encoding="ascii")
flush = section(FLOOR_RUNTIME, "bool redis_flush_floor_drops", "void redis_remove_floor_drop")
pulse = section(WORLD_RUNTIME, "void redis_world_recovery_pulse", "bool redis_world_recovery_drain")
assert "redis_floor_store_submit" in flush
assert "floor_key" in flush and "floor_index_key" in flush
assert "REDIS_FLOOR_DROP_INDEX_SUFFIX" in FLOOR_RUNTIME
assert "world_recovery_floor_ack_pending" not in flush
assert "redis_append_command" not in flush and "redis_collect_integer_replies" not in flush
assert flush.count("redis_command") == 0
assert "redis_floor_store_take_barrier" in pulse
assert "world_recovery_pipeline_request" in pulse
assert "redis_floor_store_resume" in pulse
assert "redis_clear_floor_drops_checked()" not in pulse
cancel = section(PIPELINE, "void world_recovery_pipeline_cancel", "bool world_recovery_pipeline_request")
for token in ("stop_requested = true", "queued.clear()", "completions.clear()",
              "active_capture = {}", "publisher_worker.join()"):
    assert token in cancel
quiesce = section(WORLD_RUNTIME, "bool redis_world_recovery_quiesce", "redis_world_boot_result redis_world_prepare_boot")
assert "world_recovery_pipeline_cancel()" in quiesce
assert "redis_floor_store_cancel()" in quiesce
assert "redis_world_writer_fence_claim()" in quiesce
assert "redis_world_store_release_fence" not in quiesce
pwipe = section(REDIS, "bool redis_clear_pwipe_state", "bool redis_validate_pwipe_state")
assert pwipe.index("redis_world_recovery_quiesce()") < pwipe.index(
    "redis_maintenance_clear(&config)"
)
assert "redis_clear_world_state" not in WORLD_RUNTIME
cleanup = section(WORLD_RUNTIME, "void redis_world_runtime_shutdown", "bool redis_world_runtime_enabled")
assert "redis_world_store_release_fence" in cleanup
assert "world_recovery_capture_forget_character(ch);" in HANDLER
assert "world_recovery_capture_forget_object(obj);" in HANDLER
assert "redis_world_recovery_pulse();" in COMM
assert "redis_world_recovery_drain(shutdown_writer_remaining_msec(3000))" in COMM
assert "redis_world_recovery_drain(3000)" in COPYOVER
print("[PASS] fenced publisher owns atomic floor handoff and cancel/join lifecycle is fail closed")

print("[PASS] file/Redis nested corpse metadata, mortal takeability, and ordinal selection")
print("immutable world recovery contracts passed")
