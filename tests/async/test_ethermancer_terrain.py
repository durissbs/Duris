#!/usr/bin/env python3
"""Exercise terrain overlays, group range and alliance ownership predicates."""
from pathlib import Path
import subprocess
import tempfile
from _paths import ROOT, extract_function

PRELUDE = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "magic/spells.h"
#include <cassert>
#include <cstdio>
bool affected_by_spell(P_char ch, int type) {
    for (auto *af = ch->affected; af; af = af->next)
        if (af->type == type) return true;
    return false;
}
P_char active_caster = nullptr;
P_char active_ally = nullptr;
P_char get_linking_char(P_char ch, ush_int type) {
    return ch == active_ally && type == LNK_ETHEREAL ? active_caster : nullptr;
}
bool ethereal_alliance_active(P_char caster, P_char recipient) {
    return caster && caster == active_caster && recipient == active_ally &&
        caster->group && caster->group == recipient->group;
}
'''
DRIVER = r'''
int main() {
    room_data room{};
    room.sector_type = SECT_FIELD;
    room_affect tundra{}, void_terrain{};
    tundra.type = SPELL_TUNDRA_TERRAIN; void_terrain.type = SPELL_VOID_TERRAIN;
    room.affected = &tundra; tundra.next = &void_terrain;
    assert(ether_terrain_active(room, SPELL_TUNDRA_TERRAIN));
    assert(ether_terrain_active(room, SPELL_VOID_TERRAIN));
    room.affected = nullptr;
    assert(!ether_terrain_active(room, SPELL_TUNDRA_TERRAIN));
    assert(!ether_terrain_active(room, SPELL_VOID_TERRAIN));
    assert(room.sector_type == SECT_FIELD);

    char_data caster{}, ally{}, outsider{}, second{};
    group_list a{}, b{}, c{};
    a.ch = &caster; a.next = &b; b.ch = &ally; b.next = &c; c.ch = &second;
    for (auto *ch : {&caster, &ally, &outsider, &second}) {
        SET_POS(ch, STAT_NORMAL + POS_STANDING);
        ch->in_room = 1;
    }
    caster.group = ally.group = second.group = &a;
    caster.player.m_class = second.player.m_class = CLASS_ETHERMANCER;
    caster.player.spec = second.player.spec = SPEC_TEMPESTMAGUS;
    affected_type tail{}, tail2{}, song{};
    tail.type = tail2.type = SPELL_TAILWIND;
    caster.affected = &tail; second.affected = &tail2;
    assert(ethereal_tailwind_bonus(&caster) == 5);
    assert(ethereal_tailwind_bonus(&ally) == 5);
    assert(ethereal_tailwind_bonus(&outsider) == 0);
    song.type = SONG_FLIGHT; song.location = APPLY_MOVE_REG; ally.affected = &song;
    assert(ethereal_tailwind_bonus(&ally) == 0);
    ally.affected = nullptr; ally.in_room = 2;
    assert(ethereal_tailwind_bonus(&ally) == 0);
    ally.in_room = 1;
    caster.player.spec = SPEC_FROSTMAGUS;
    tail.type = SPELL_PATH_OF_FROST;
    active_caster = &caster; active_ally = &ally;
    assert(frost_path_allows(&caster, 2));
    assert(frost_path_allows(&ally, 2));
    assert(!frost_path_allows(&outsider, 2));
    caster.in_room = 2;
    assert(frost_path_allows(&ally, 2));
    caster.in_room = 3;
    assert(!frost_path_allows(&ally, 2));
    caster.in_room = 1; ally.group = nullptr;
    assert(!frost_path_allows(&ally, 2));
    puts("PASS: terrain overlay, Tailwind group/range/stacking, Path of Frost ownership");
}
'''
with tempfile.TemporaryDirectory() as temp:
    cpp = Path(temp) / "harness.cpp"
    binary = Path(temp) / "harness"
    functions = ("static int tailwind_bonus(", "int ethereal_tailwind_bonus(",
                 "bool frost_path_allows(")
    cpp.write_text(PRELUDE + "\n".join(extract_function("ethermancer.c", f)
                                      for f in functions) + DRIVER)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Isrc",
                    str(cpp), "-o", str(binary)], cwd=ROOT, check=True)
    subprocess.run([str(binary)], check=True)
