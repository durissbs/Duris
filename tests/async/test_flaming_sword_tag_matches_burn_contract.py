#!/usr/bin/env python3
"""The "(flaming)" tags use the same weapon rule as the Ilienze's flaming sword burn.

FLAME_REAVER_WEAPONS decides which wielded weapons the spell accepts and burns.  The
object-view tag used to check sword-or-axe and the equipment-list tag checked
value[3] == 3, so a whip or flail burned without a tag and an axe was tagged without
burning.  Both tag sites must gate on the macro.
"""
from pathlib import Path
import re

from _source_contract import function_bodies, strip_comments

SRC = Path(__file__).resolve().parents[2] / "src"
actinf = (SRC / "cmd/actinf.c").read_text(encoding="utf-8", errors="replace")
utils = strip_comments((SRC / "core/utils.h").read_text(encoding="utf-8", errors="replace"))
reavers = strip_comments((SRC / "classes/reavers.c").read_text(encoding="utf-8", errors="replace"))

assert re.search(r"#define\s+FLAME_REAVER_WEAPONS\s*\(\s*wpn\s*\)", utils), "the one weapon rule lives in utils.h"
assert reavers.count("FLAME_REAVER_WEAPONS(") >= 3, "the cast and the burn use the macro"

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
        assert "FLAME_REAVER_WEAPONS(" in cond, name + ": the tag must use FLAME_REAVER_WEAPONS"
        assert "IS_AXE(" not in cond, name + ": a separate sword-or-axe rule disagrees with the burn"
        assert not re.search(r"value\[3\]\s*==\s*3", cond), name + ": a separate value[3] rule disagrees with the burn"

print("[PASS] both (flaming) tags use FLAME_REAVER_WEAPONS, the same rule as the cast and the burn")
