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
#include <cassert>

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
    player.specials.act |= ACT_ISNPC;
    assert(!unique_equipped_conflict(&player, &second));
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    source = path / "unique.cpp"
    binary = path / "unique"
    source.write_text(fixture)
    subprocess.run(["g++", "-std=c++17", "-I", str(src), str(source),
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
assert proc.index("named_set_cooldown_remaining") < proc.index("obj->timer[0] = curr_time")
assert proc.index("start_named_set_cooldown") < proc.index("set_short_affected_by")
area = (ROOT / "areas/obj/cosmic.obj").read_text().split("#76032\n", 1)[1]
assert int(area.splitlines()[4].split()[7]) & (1 << 20)
print("Unique-equipped policy and bracer cooldown wiring passed")
