#!/usr/bin/env python3
"""Execute the actual reveal, passive bleed and spell post-damage boundaries."""
from pathlib import Path
import subprocess
import tempfile

from _paths import ROOT, extract_function, source


def main():
    header = source("core/prototypes.h").read_text()
    helpers = header[header.index("inline void break_character_hide("):
                     header.index("\n}", header.index("inline bool shadowstep_hidden(")) + 2]
    raw = extract_function("combat/fight.c", "int raw_damage(")
    reveal = raw[raw.index("const bool passive_bleed"):
                 raw.index("\n\n", raw.index("const bool passive_bleed"))]
    spell = extract_function("combat/fight.c", "int spell_damage(")
    begin = spell.index("if (result == DAM_NONEDEAD)", spell.index("result = raw_damage(ch, victim, dam,"))
    end = spell.index("if (IS_AFFECTED5(victim, AFF5_WET)", begin)
    corrosion = spell[begin:end] + "}\nreturn result;"
    harness = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
constexpr unsigned long AFF_HIDE = 1;
constexpr int SKILL_SHADOWSTEP = 1299, SPLDAM_ACID = 6;
constexpr int DAM_NONEDEAD = 0, DAM_VICTDEAD = 1, DAM_CHARDEAD = -1, FALSE = 0;
constexpr unsigned RAWDAM_PASSIVE_BLEED = 256, PHSDAM_ARROW = 128;
struct affect { int type; unsigned long bitvector; affect *next; };
struct char_data { struct { unsigned long affected_by; } specials; affect *affected; };
using P_char = char_data *;
''' + helpers + r'''
void appear(P_char ch, bool remove) { if (remove) break_character_hide(ch); }
void reveal(P_char ch, P_char victim, unsigned flags) {
''' + reveal + r'''
}
int corrosion_calls, retaliation_calls, retaliation_result;
int number(int, int) { return 0; }
void DamageStuff(P_char victim, int) { assert(victim); ++corrosion_calls; }
int attack_back(P_char ch, P_char victim, int) {
    assert(ch && victim); ++retaliation_calls; return retaliation_result;
}
using std::ilogb;
int post_damage(P_char ch, P_char victim, double dam, int type, int result) {
''' + corrosion + r'''
}
int main() {
    affect cooldown{SKILL_SHADOWSTEP, 0, nullptr};
    affect hidden{SKILL_SHADOWSTEP, AFF_HIDE, &cooldown};
    char_data thief{{AFF_HIDE}, &hidden}, attacker{{AFF_HIDE}, nullptr};
    reveal(&attacker, &thief, RAWDAM_PASSIVE_BLEED);
    assert(shadowstep_hidden(&thief) && !attacker.specials.affected_by);
    reveal(&thief, &attacker, RAWDAM_PASSIVE_BLEED);
    assert(shadowstep_hidden(&thief));
    reveal(&attacker, &thief, 0);
    assert(!shadowstep_hidden(&thief) && !hidden.bitvector && !cooldown.bitvector);
    // An affect recalculation cannot restore the consumed concealment.
    thief.specials.affected_by |= hidden.bitvector | cooldown.bitvector;
    assert(!thief.specials.affected_by);
    thief.specials.affected_by = AFF_HIDE;
    reveal(&attacker, &thief, RAWDAM_PASSIVE_BLEED);
    assert(!thief.specials.affected_by); // ordinary Hide retains historical behavior
    // Arrow damage preserves the shooter's ordinary Hide, not the target's.
    attacker.specials.affected_by = thief.specials.affected_by = AFF_HIDE;
    reveal(&attacker, &thief, PHSDAM_ARROW);
    assert(attacker.specials.affected_by == AFF_HIDE && !thief.specials.affected_by);
    // Ordinary melee still reveals both participants.
    thief.specials.affected_by = AFF_HIDE;
    reveal(&attacker, &thief, 0);
    assert(!attacker.specials.affected_by && !thief.specials.affected_by);
    // A new arrow hit also breaks an active Shadowstep on the target.
    hidden.bitvector = AFF_HIDE;
    thief.specials.affected_by = AFF_HIDE;
    attacker.specials.affected_by = AFF_HIDE;
    reveal(&attacker, &thief, PHSDAM_ARROW);
    assert(attacker.specials.affected_by == AFF_HIDE && !shadowstep_hidden(&thief));
    assert(!hidden.bitvector && !cooldown.bitvector);
    assert(post_damage(&attacker, nullptr, 100, SPLDAM_ACID, DAM_VICTDEAD) == DAM_VICTDEAD);
    assert(!corrosion_calls && !retaliation_calls);
    retaliation_result = DAM_CHARDEAD;
    assert(post_damage(&attacker, &thief, 1, SPLDAM_ACID, DAM_NONEDEAD) == DAM_CHARDEAD);
    assert(corrosion_calls == 1 && retaliation_calls == 1);
}
'''
    with tempfile.TemporaryDirectory(prefix="shadowstep-reveal-") as directory:
        cpp, binary = Path(directory) / "test.cpp", Path(directory) / "test"
        cpp.write_text(harness, encoding="utf-8")
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=10)
    sneaky = extract_function("cmd/actoff.c", "void event_sneaky_strike(")
    assert sneaky.index("begin_attack_continuation") < sneaky.index("melee_damage(ch, victim")
    assert sneaky.count("if (single_stab(ch, victim, weapon) ||") == 4
    assert "RAWDAM_PASSIVE_BLEED" in extract_function("cmd/actoff.c", "void event_bleedproc(")
    assert "RAWDAM_PASSIVE_BLEED" in extract_function("combat/fight.c", "void event_tainted_blade(")
    print("Shadowstep reveal, passive bleed and lethal corrosion regression passed")


if __name__ == "__main__":
    main()
