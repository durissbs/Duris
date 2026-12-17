#!/usr/bin/env python3
"""The "(flaming)" tags use the same weapon rule as the Ilienze's flaming sword burn.

FLAME_REAVER_WEAPONS decides which wielded weapons the spell accepts and burns.  The
object-view tag used to check sword-or-axe and the equipment-list tag checked
value[3] == 3, so a whip or flail burned without a tag and an axe was tagged without
burning.  Both tag sites must gate on the macro.
"""
from pathlib import Path
import re
import subprocess
import tempfile

from _source_contract import function_bodies, strip_comments

SRC = Path(__file__).resolve().parents[2] / "src"
actinf = (SRC / "cmd/actinf.c").read_text(encoding="utf-8", errors="replace")
utils = strip_comments((SRC / "core/utils.h").read_text(encoding="utf-8", errors="replace"))
reavers = strip_comments((SRC / "classes/reavers.c").read_text(encoding="utf-8", errors="replace"))

assert re.search(r"#define\s+FLAME_REAVER_WEAPONS\s*\(\s*wpn\s*\)", utils), "the one weapon rule lives in utils.h"
assert "find_flame_reaver_weapon(ch)" in reavers
assert "FLAME_REAVER_WEAPONS(wpn)" in reavers
mobact = (SRC / "mob/mobact.c").read_text()
assert re.search(r"find_flame_reaver_weapon\(ch\)\s*&&\s*npc_has_spell_slot\(ch, SPELL_ILIENZES_FLAME_SWORD\)", mobact)

FLAMING_TAG = "&+rf&+Rl&+Ya&+Wm&+Yi&+Rn&+rg"


def tag_conditions(body):
    """The condition text guarding each "(flaming)" tag inside an ILIENZES_FLAME_SWORD block."""
    out = []
    for block in re.finditer(r"SPELL_ILIENZES_FLAME_SWORD", body):
        tail = body[block.end():block.end() + 900]
        tag = tail.find(FLAMING_TAG)
        assert tag >= 0, "a flame-sword block without the (flaming) tag"
        out.append(tail[:tag])
    return out


# show_obj_to_char has several overloads; check every definition that holds a flame-sword block.
views = [b for b in function_bodies(actinf, r"\bshow_obj_to_char\s*\(") if "SPELL_ILIENZES_FLAME_SWORD" in b]
equips = [b for b in function_bodies(actinf, r"\bbool\s+get_equipment_list\s*\(") if "SPELL_ILIENZES_FLAME_SWORD" in b]
assert views, "object view: no flame-sword tag site found"
assert equips, "equipment list: no flame-sword tag site found"
for name, body in [("object view", b) for b in views] + [("equipment list", b) for b in equips]:
    for cond in tag_conditions(body):
        assert "flame_reaver_wielded_weapon(" in cond, name + ": the tag must require a wielded eligible weapon"
        assert "IS_AXE(" not in cond, name + ": a separate sword-or-axe rule disagrees with the burn"
        assert not re.search(r"value\[3\]\s*==\s*3", cond), name + ": a separate value[3] rule disagrees with the burn"

# Compile and exercise the actual shared predicates; non-weapon value[0] fields
# can coincide with the flail/whip numbers, and HOLD is not an attacking slot.
harness = r"""
#include "core/prototypes.h"
#include "classes/reavers.h"
#include <cassert>

int main()
{
    char_data ch{};
    obj_data weapon{}, other{};
    assert(!FLAME_REAVER_WEAPONS(static_cast<P_obj>(nullptr)));
    assert(!find_flame_reaver_weapon(&ch));
    for (int type : {ITEM_WAND, ITEM_BOOK, ITEM_DRINKCON}) {
        other.type = type;
        for (int value : {WEAPON_FLAIL, WEAPON_WHIP}) {
            other.value[0] = value;
            ch.equipment[WIELD] = &other;
            assert(!FLAME_REAVER_WEAPONS(ch.equipment[WIELD]));
            assert(!find_flame_reaver_weapon(&ch));
        }
    }
    weapon.type = ITEM_WEAPON;
    for (int val : {WEAPON_LONGSWORD, WEAPON_SHORTSWORD, WEAPON_2HANDSWORD,
                    WEAPON_FLAIL, WEAPON_WHIP, WEAPON_AXE, WEAPON_MACE}) {
        weapon.value[0] = val;
        const bool eligible = val != WEAPON_AXE && val != WEAPON_MACE;
        P_obj candidate = &weapon;
        assert(FLAME_REAVER_WEAPONS(candidate) == eligible);
        ch.equipment[HOLD] = &weapon;
        assert(!find_flame_reaver_weapon(&ch));
        assert(!flame_reaver_wielded_weapon(&ch, &weapon));
        ch.equipment[HOLD] = nullptr;
        for (int slot : {WIELD, WIELD2, WIELD3, WIELD4}) {
            ch.equipment[slot] = &weapon;
            assert((find_flame_reaver_weapon(&ch) == &weapon) == eligible);
            assert(flame_reaver_wielded_weapon(&ch, &weapon) == eligible);
            ch.equipment[slot] = nullptr;
        }
    }
}
"""
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    source = tmp / "flame.cpp"
    binary = tmp / "flame"
    source.write_text(harness)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I" + str(SRC), str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)

print("[PASS] eligible wielded weapons agree across tags, spell casts and NPC selection")
