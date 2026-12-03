#!/usr/bin/env python3
"""Regression contracts for spell level bounds and combined affect flags."""
from _paths import SRC
from pathlib import Path

from contract_text import contains, index

ROOT = Path(__file__).resolve().parents[2]
bard = (SRC / "bard.c").read_text()
psionics = (SRC / "psionics.c").read_text()
magic = (SRC / "magic.c").read_text()
score = (SRC / "actinf.c").read_text()
assert score.count('strcat(buf, " &+GSong of &+WProtection&n");') == 1

bard_start = index(bard, "void bard_sleep(int l,")
bard_end = index(bard, "void bard_calm(", bard_start)
bard_sleep = bard[bard_start:bard_end]
assert contains(bard_sleep, "int i, level = l;")
assert contains(bard_sleep, "af.duration = song_sleep_duration(level);")
assert contains(bard, "int duration = 4 + (level < 0 ? -level : level);")

agitation_start = index(psionics, "static int molecular_agitation_damage(")
agitation_end = index(psionics, "void spell_adrenaline_control(", agitation_start)
agitation = psionics[agitation_start:agitation_end]
assert contains(agitation, "level = MIN(level, static_cast<int>(ARRAY_SIZE(dam_each)) - 1);")
assert not contains(agitation, "sizeof(dam_each[0] - 1)")

shadow_start = index(magic, "void spell_shadow_projection(")
shadow_end = index(magic, "void spell_concealment(", shadow_start)
shadow = magic[shadow_start:shadow_end]
assert contains(shadow, "af.bitvector = AFF_SNEAK;")
assert contains(shadow, "af.bitvector |= AFF_HIDE;")
assert not contains(shadow, "af.bitvector = AFF_HIDE;")

# Raw jewel payload must not become an equipped affect, even for legacy gems.
affects = (SRC / "affects.c").read_text()
equipment = affects.split("void all_affects(P_char ch, int mode)", 1)[1].split(
    "for (af = ch->affected", 1
)[0]
assert contains(equipment, "if (ch->equipment[i]->R_num >= 0 && IS_ENCRUSTABLE(ch->equipment[i]))")
assert equipment.index("IS_ENCRUSTABLE") < equipment.index("affect_modify(")
assert "continue;" in equipment.split("IS_ENCRUSTABLE", 1)[1].split("affect_modify(", 1)[0]
encrust = (SRC / "salchemist.c").read_text()
assert contains(encrust, "SET_BIT(new_item->bitvector, item->bitvector | jewel->bitvector)")
assert contains(encrust, "set_encrust_affect(new_item, jewel->value[6])")

print("spell affect regression contracts passed")
