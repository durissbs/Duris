#!/usr/bin/env python3
"""Exercise the real switch handler with reciprocal, one-way and invalid exits."""

import subprocess
import tempfile
from pathlib import Path

from _paths import ROOT, extract_function


HARNESS = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "cmd/interp.h"
#include "net/comm.h"

#include <cassert>
#include <cstdio>

room_data rooms[3]{};
room_data *world = rooms;
extern const int top_of_world = 2;
index_data indexes[1]{};
P_index obj_index = indexes;
const char *dirs[] = {"north", "east", "south", "west", "up", "down",
                      "northwest", "southwest", "northeast", "southeast"};
extern const int rev_dir[] = {2, 3, 0, 1, 5, 4, 9, 8, 7, 6};
static obj_data book{};
static int diagnostics;

int real_room(int vnum) { return vnum == 43601 ? 0 : NOWHERE; }
int generic_find(const char *, int, P_char, P_char *, P_obj *object)
{
    *object = &book;
    return FIND_OBJ_ROOM;
}
void send_to_char(const char *, P_char) {}
void send_to_room(const char *, int) {}
void CAP(char *) {}
void act(const char *, int, P_char, P_obj, void *, int) {}
void wizlog(int, const char *, ...) { ++diagnostics; }
int panic_corruption_int(const char *, const char *, ...) { std::abort(); }
'''

DRIVER = r'''
int main()
{
    char_data actor{};
    actor.specials.position = POS_STANDING + STAT_RESTING;
    actor.in_room = 0;
    indexes[0].virtual_number = 43503;
    book.R_num = 0;
    book.type = ITEM_SWITCH;
    book.value[0] = CMD_PUSH;
    book.value[1] = 43601;
    book.value[2] = DIR_DOWN;
    book.loc_p = LOC_ROOM;
    book.loc.room = 0;
    book.short_description = const_cast<char *>("a red book");
    room_direction_data source{}, reverse{};
    rooms[0].dir_option[DIR_DOWN] = &source;
    char argument[] = "book";

    // An ordinary reciprocal passage still opens both sides.
    source.exit_info = reverse.exit_info = EX_BLOCKED;
    source.to_room = 1;
    reverse.to_room = 0;
    rooms[1].dir_option[DIR_UP] = &reverse;
    assert(item_switch(&book, &actor, CMD_PUSH, argument));
    assert(!IS_SET(source.exit_info, EX_BLOCKED));
    assert(!IS_SET(reverse.exit_info, EX_BLOCKED));

    // A valid one-way passage cannot crash on a missing reverse.
    source.exit_info = EX_BLOCKED;
    rooms[1].dir_option[DIR_UP] = nullptr;
    assert(item_switch(&book, &actor, CMD_PUSH, argument));
    assert(!IS_SET(source.exit_info, EX_BLOCKED));

    // A reverse direction pointing at a different room is not ours to change.
    source.exit_info = reverse.exit_info = EX_BLOCKED;
    reverse.to_room = 2;
    rooms[1].dir_option[DIR_UP] = &reverse;
    assert(item_switch(&book, &actor, CMD_PUSH, argument));
    assert(!IS_SET(source.exit_info, EX_BLOCKED));
    assert(IS_SET(reverse.exit_info, EX_BLOCKED));

    // Invalid destinations leave the source blocked and diagnose the data.
    for (int destination : {NOWHERE, top_of_world + 1}) {
        source.exit_info = EX_BLOCKED;
        source.to_room = destination;
        const int before = diagnostics;
        assert(item_switch(&book, &actor, CMD_PUSH, argument));
        assert(IS_SET(source.exit_info, EX_BLOCKED));
        assert(diagnostics == before + 1);
    }

    // Secret switches keep their original one-sided behavior.
    source.to_room = 1;
    source.exit_info = EX_BLOCKED | EX_SECRET;
    reverse.to_room = 0;
    reverse.exit_info = EX_BLOCKED;
    assert(item_switch(&book, &actor, CMD_PUSH, argument));
    assert(!IS_SET(source.exit_info, EX_BLOCKED));
    assert(IS_SET(source.exit_info, EX_SECRET));
    assert(IS_SET(reverse.exit_info, EX_BLOCKED));
    std::puts("item switch runtime: reciprocal, one-way, nonreciprocal, invalid and secret exits passed");
}
'''

build = ROOT / "bin/tests"
build.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="item-switch-", dir=build) as directory:
    source = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    source.write_text(HARNESS + extract_function("specs.object.c", "int item_switch(") + DRIVER)
    subprocess.run(
        ["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-pie", "-no-pie",
         "-Isrc", str(source), "-o", str(binary)],
        cwd=ROOT, check=True,
    )
    subprocess.run([str(binary)], check=True)
