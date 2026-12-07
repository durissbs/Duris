#!/usr/bin/env python3
"""Unique equipment policy and bracer cooldown wiring."""
import subprocess
import tempfile
from pathlib import Path
from _paths import ROOT, extract_function

src = ROOT / "src"
fixture = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "net/comm.h"
#include "world/events.h"
#include "cmd/interp.h"
#include "magic/spells.h"
#include "persistence/persistence_checkpoint.h"
#include <cassert>
#include <cstdlib>

static P_obj selected;
static int activations;
static player_component_mask_t dirty;
P_obj get_obj_equipped(P_char, char *) { return selected; }
void set_obj_extra_flags(P_obj obj, unsigned flags) { obj->extra_flags = flags; }
void send_to_char(const char *, P_char) {}
void act(const char *, int, P_char, P_obj, void *, int) {}
int get_property(const char *, int fallback) { return fallback; }
int panic_corruption_int(const char *, const char *, ...) { std::abort(); }
void mark_player_dirty_components(int pid, player_component_mask_t components)
{
    assert(pid == 1);
    dirty |= components;
}
void set_short_affected_by(P_char, int skill, int duration)
{
    assert(skill == SKILL_WHIRLWIND && duration == 3 * PULSE_VIOLENCE);
    ++activations;
}
// PROC

int main()
{
    char_data player{};
    obj_data first{}, second{}, other{};
    first.R_num = second.R_num = 1;
    other.R_num = 2;
    first.extra2_flags = ITEM2_UNIQUE_EQUIPPED;
    second.extra2_flags = ITEM2_UNIQUE_EQUIPPED;
    other.extra2_flags = ITEM2_UNIQUE_EQUIPPED;
    assert(!unique_equipped_conflict(&player, &first));
    player.equipment[WEAR_WRIST_LL] = &first;
    assert(unique_equipped_conflict(&player, &second));
    assert(!unique_equipped_conflict(&player, &other));
    assert(!unique_equipped_conflict(&player, &second, WEAR_WRIST_LL));
    second.extra2_flags = 0;
    assert(unique_equipped_conflict(&player, &second));
    first.extra2_flags = 0;
    assert(!unique_equipped_conflict(&player, &second));
    second.extra2_flags = ITEM2_UNIQUE_EQUIPPED;
    assert(unique_equipped_conflict(&player, &second));
    first.extra2_flags = second.extra2_flags = 0;
    first.prototype_unique_equipped = true;
    assert(unique_equipped_conflict(&player, &second));
    first.prototype_unique_equipped = false;
    second.prototype_unique_equipped = true;
    assert(unique_equipped_conflict(&player, &second));
    player.specials.act |= ACT_ISNPC;
    assert(!unique_equipped_conflict(&player, &second));

    player.specials.act = 0;
    pc_only_data pc{};
    player.only.pc = &pc;
    pc.pid = 1;
    first.loc_p = second.loc_p = LOC_WORN;
    first.loc.wearing = second.loc.wearing = &player;
    player.equipment[WEAR_WRIST_LL] = &first;
    first.extra_flags = second.extra_flags = ITEM_HUM;
    selected = &first;
    char arg[] = "bracer";
    assert(proc_whirlwinds(&first, &player, CMD_TAP, arg));
    assert(activations == 1 && !(first.extra_flags & ITEM_HUM));
    assert(pc.pc_timer[PC_TIMER_BRACER_WHIRLWIND] >= time(nullptr) + 298);
    assert((dirty & PLAYER_COMPONENT_TIMERS) && (dirty & PLAYER_COMPONENT_EQUIPMENT));

    // A fresh charged copy cannot bypass the persistent character deadline.
    player.equipment[WEAR_WRIST_LL] = &second;
    selected = &second;
    assert(proc_whirlwinds(&second, &player, CMD_TAP, arg));
    assert(activations == 1 && (second.extra_flags & ITEM_HUM));
    assert(second.timer[0] == 0);

    // Simulate the deadline elapsing; the fresh copy is now usable.
    pc.pc_timer[PC_TIMER_BRACER_WHIRLWIND] = time(nullptr) - 1;
    assert(proc_whirlwinds(&second, &player, CMD_TAP, arg));
    assert(activations == 2 && !(second.extra_flags & ITEM_HUM));
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    source = path / "unique.cpp"
    binary = path / "unique"
    source.write_text(fixture.replace("// PROC", extract_function("specs.object.c", "int proc_whirlwinds(")))
    subprocess.run(["g++", "-std=c++20", "-I", str(src), str(source),
                    "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)

wear = extract_function("actobj.c", "int wear(P_char")
equip = extract_function("handler.c", "void equip_char(")
restore = (src / "player/player_load_items.c").read_text()
proc = extract_function("specs.object.c", "int proc_whirlwinds(")
assert wear.index("unique_equipped_conflict") < wear.index("switch (keyword)")
assert equip.index("unique_equipped_conflict") < equip.index("ch->equipment[pos] = obj")
assert "slot > 0 && !unique_equipped_conflict(character, object)" in restore
assert "item.extra2_flags | unique_flag" in restore
assert proc.index("pc_timer[PC_TIMER_BRACER_WHIRLWIND] > curr_time") < proc.index("obj->timer[0] = curr_time")
assert proc.index("timers[PC_TIMER_BRACER_WHIRLWIND] =") < proc.index("set_short_affected_by")
assert "obj_to_char_at_end(obj, ch)" in equip
assert "obj_to_char(obj, ch)" not in equip.split("if (unique_equipped_conflict", 1)[1]
assert "unique_equipped_conflict(ch,obj_object)" in "".join(extract_function("actobj.c", "void do_wear(").split())
assert "obj->prototype_unique_equipped = IS_OBJ_STAT2" in (src / "world/db.c").read_text()
assert "PLAYER_COMPONENT_TIMERS" in (src / "player/player_snapshot_capture.c").read_text()
assert "pc_timer[entry.index] = entry.value" in (src / "player/player_load_materialize.c").read_text()
area = (ROOT / "areas/obj/cosmic.obj").read_text().split("#76032\n", 1)[1]
fields = [int(value) for value in area.splitlines()[4].split()]
assert fields[7] == 4097  # TAKE | WRIST, not QUIVER
assert fields[8] == 1 << 20  # extra2 bit 21

print("Unique-equipped policy and bracer cooldown wiring passed")
