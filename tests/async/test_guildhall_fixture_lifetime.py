#!/usr/bin/env python3
"""Guildhall fixtures and golems: no dangling pointers, no restored duplicates.

- extract_obj()/extract_char() tell the halls, so `purge` cannot leave a hall
  holding a freed door or golem for the next reload to free again.
- deinit() extracts the fixtures it placed instead of leaking them.
- After a copyover or Redis world restore, copies that no hall tracks (an old,
  maybe sunk, door; a second golem) are removed; everything else stays.
- A guildhall door marks itself ITEM_FLOAT so a hall on water does not sink.
"""

from pathlib import Path
import subprocess
import sys
import tempfile

from _paths import ROOT, HARNESS_STUBS, extract_function

# Source contracts for the code the harness cannot run.
entrance_init = extract_function("guildhall_rooms.c", "bool EntranceRoom::init()")
flag = entrance_init.find("SET_BIT(this->door->extra_flags, ITEM_FLOAT)")
if flag < 0 or flag > entrance_init.find("obj_to_room(this->door"):
    sys.exit("EntranceRoom::init() must mark the door ITEM_FLOAT before placing it")
rooms = (ROOT / "src/guild/guildhall_rooms.c").read_text(encoding="utf-8")
if "obj_from_room(this->" in rooms:
    sys.exit("guildhall room deinit must extract its fixture, not leak it")
extract_obj = extract_function("handler.c", "void extract_obj(P_obj obj, int gone_for_good)")
extract_char = extract_function("handler.c", "void extract_char(P_char ch)")
if "guildhall_forget_object(obj);" not in extract_obj:
    sys.exit("extract_obj() must call guildhall_forget_object()")
if "guildhall_forget_char(ch);" not in extract_char:
    sys.exit("extract_char() must call guildhall_forget_char()")
game_loop = extract_function("comm.c", "void game_loop(int port, int sslport)")
restore = game_loop.find("redis_world_recovery_boot_active()")
sweep = game_loop.find("remove_restored_guildhall_copies();")
if restore < 0 or sweep < restore:
    sys.exit("game_loop() must remove restored guildhall copies after the world restore")

production = "\n".join(
    extract_function("guildhall.c", signature)
    for signature in (
        "void guildhall_forget_object(P_obj obj)",
        "void guildhall_forget_char(P_char ch)",
        "void remove_restored_guildhall_copies()",
    )
)

harness = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "guild/guildhall.h"
#include <cassert>
#include <unordered_set>

static room_data rooms[3]{};
P_room world = rooms;
static index_data obj_indices[2]{};
P_index obj_index = obj_indices;
static index_data mob_indices[2]{};
P_index mob_index = mob_indices;
P_char character_list = nullptr;
vector<Guildhall *> Guildhall::guildhalls;
static std::unordered_set<void *> freed;

int real_room(int vnum) { return vnum >= 100 && vnum <= 102 ? vnum - 100 : -1; }

void place(P_obj obj, int rnum) {
    obj->loc_p = LOC_ROOM;
    obj->loc.room = rnum;
    obj->next_content = world[rnum].contents;
    world[rnum].contents = obj;
}

void extract_obj(P_obj obj, int) {
    guildhall_forget_object(obj);
    P_obj *link = &world[obj->loc.room].contents;
    while (*link != obj) link = &(*link)->next_content;
    *link = obj->next_content;
    obj->loc_p = LOC_NOWHERE;
    freed.insert(obj);
}

void extract_char(P_char ch) {
    guildhall_forget_char(ch);
    P_char *link = &character_list;
    while (*link != ch) link = &(*link)->next;
    *link = ch->next;
    freed.insert(ch);
}

bool GuildhallRoom::init() { return true; }
bool GuildhallRoom::deinit() { return true; }
bool EntranceRoom::init() { return true; }
bool EntranceRoom::deinit() { return true; }
bool HeartstoneRoom::init() { return true; }
bool HeartstoneRoom::deinit() { return true; }

// PRODUCTION

static obj_data fixture(int r_num) {
    obj_data obj{};
    obj.R_num = r_num;
    return obj;
}

struct golem_data {
    char_data ch{};
    npc_only_data npc{};
    golem_data() {
        SET_BIT(ch.specials.act, ACT_ISNPC);
        ch.only.npc = &npc;
        npc.R_num = 0;
        ch.next = character_list;
        character_list = &ch;
    }
};

int main() {
    obj_indices[0].virtual_number = GH_DOOR_VNUM;
    obj_indices[1].virtual_number = GH_HEARTSTONE_VNUM;
    mob_indices[0].virtual_number = GH_GOLEM_WARRIOR;
    mob_indices[1].virtual_number = 1234;

    Guildhall hall;
    hall.outside_vnum = 100;
    auto *entrance = new EntranceRoom();
    entrance->vnum = 101;
    auto *heart = new HeartstoneRoom();
    heart->vnum = 102;
    hall.rooms.push_back(entrance);
    hall.rooms.push_back(heart);
    hall.entrance_room = entrance;
    Guildhall::guildhalls.push_back(&hall);

    // The hall's live fixtures, plus what a world restore brought back.
    auto door = fixture(0), stone = fixture(1);
    auto old_door = fixture(0), old_stone = fixture(1), loot = fixture(1);
    SET_BIT(loot.wear_flags, ITEM_TAKE);
    old_door.z_cord = -7;
    entrance->door = &door;
    heart->heartstone = &stone;
    place(&door, 0);
    place(&old_door, 0);
    place(&stone, 2);
    place(&old_stone, 2);
    place(&loot, 2);
    golem_data golem, old_golem, other;
    other.npc.R_num = 1;
    entrance->golems[0] = &golem.ch;

    remove_restored_guildhall_copies();
    assert(freed.count(&old_door) && freed.count(&old_stone) && freed.count(&old_golem.ch));
    assert(!freed.count(&door) && !freed.count(&stone) && !freed.count(&loot));
    assert(!freed.count(&golem.ch) && !freed.count(&other.ch));
    assert(entrance->door == &door && heart->heartstone == &stone);
    assert(entrance->golems[0] == &golem.ch);

    // Purging a fixture or golem clears the hall's pointer to it.
    extract_obj(&door, TRUE);
    extract_char(&golem.ch);
    assert(entrance->door == nullptr && entrance->golems[0] == nullptr);
    assert(heart->heartstone == &stone);

    // Neither hook touches what a hall does not own.
    extract_obj(&loot, TRUE);
    extract_char(&other.ch);
    assert(heart->heartstone == &stone);

    Guildhall::guildhalls.clear();
    return 0;
}
'''.replace("// PRODUCTION", production)

build = ROOT / "bin/tests"
build.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="guildhall-fixtures-", dir=build) as temporary:
    source = Path(temporary) / "harness.cpp"
    binary = Path(temporary) / "harness"
    source.write_text(harness, encoding="utf-8")
    subprocess.run([
        "g++", "-std=c++20", "-g", "-fsanitize=address,undefined",
        "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
        "-ffunction-sections", "-fdata-sections", "-I", str(ROOT / "src"),
        str(source), str(HARNESS_STUBS), "-Wl,--gc-sections", "-o", str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
print("guildhall fixture lifetime: ok")
