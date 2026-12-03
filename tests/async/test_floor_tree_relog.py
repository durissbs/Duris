#!/usr/bin/env python3
"""A change inside a tree on the floor rewrites the floor record of the tree's root."""

from pathlib import Path
import subprocess
import tempfile

from _paths import ROOT, HARNESS_STUBS, extract_function

harness = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include <cassert>
#include <vector>

static room_data rooms[2]{};
P_room world = rooms;
static std::vector<std::pair<uint64_t, int>> logged;
void redis_log_floor_drop(P_obj object, int room_vnum) {
    logged.emplace_back(object->obj_uid, room_vnum);
}
static P_obj elsewhere = nullptr;
bool world_recovery_restored_elsewhere(P_obj object) { return object == elsewhere; }

// RELOG

static obj_data object(uint64_t uid) {
    obj_data value{};
    value.obj_uid = uid;
    return value;
}
static void inside(obj_data &child, obj_data &parent) {
    child.loc_p = LOC_INSIDE;
    child.loc.inside = &parent;
}

int main() {
    rooms[1].number = 3001;
    auto chest = object(10), bag = object(11), gem = object(12);
    chest.loc_p = LOC_ROOM;
    chest.loc.room = 1;
    inside(bag, chest);
    inside(gem, bag);

    // A nested container rewrites its floor root, in the root's room.
    relog_floor_tree(&gem);
    relog_floor_tree(&bag);
    relog_floor_tree(&chest);
    assert((logged == std::vector<std::pair<uint64_t, int>>{{10, 3001}, {10, 3001}, {10, 3001}}));

    // Carried trees, untracked objects, trees another system restores (a player
    // corpse, a cargo crate) and no object write nothing.
    logged.clear();
    char_data holder{};
    chest.loc_p = LOC_CARRIED;
    chest.loc.carrying = &holder;
    relog_floor_tree(&gem);
    chest.loc_p = LOC_ROOM;
    chest.loc.room = 1;
    chest.obj_uid = 0;
    relog_floor_tree(&bag);
    relog_floor_tree(nullptr);
    chest.obj_uid = 10;
    elsewhere = &chest;
    relog_floor_tree(&gem);
    assert(logged.empty());
}
'''.replace("// RELOG", extract_function("actobj.c", "static void relog_floor_tree("))

build = ROOT / "bin/tests"
build.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="floor-tree-relog-", dir=build) as temporary:
    source = Path(temporary) / "harness.cpp"
    binary = Path(temporary) / "harness"
    source.write_text(harness, encoding="utf-8")
    subprocess.run([
        "g++", "-std=c++20", "-g", "-fsanitize=address,undefined", "-I", str(ROOT / "src"),
        "-I/usr/include/mysql", "-ffunction-sections", "-fdata-sections",
        str(source), str(HARNESS_STUBS), "-Wl,--gc-sections", "-o", str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
