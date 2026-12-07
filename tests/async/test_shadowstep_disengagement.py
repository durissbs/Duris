#!/usr/bin/env python3
"""Run the real Shadowstep command with isolated combat-list and affect seams."""
from pathlib import Path
import subprocess
import tempfile

from _paths import extract_function


PRELUDE = r'''
#include <cassert>
#include <cstring>
#include <vector>

struct char_data {
    struct {
        char_data *fighting;
        char_data *next_fighting;
    } specials;
    bool trusted, hidden, cooldown;
};
using P_char = char_data *;
struct affected_type { int type, flags, duration, bitvector; };
P_char combat_list = nullptr;
constexpr int SKILL_SHADOWSTEP = 1, AFF_HIDE = 2;
constexpr int AFFTYPE_SHORT = 4, AFFTYPE_NODISPEL = 8, AFFTYPE_NOSHOW = 16;
constexpr int FALSE = 0, TO_CHAR = 0, TO_ROOM = 1;
#define IS_FIGHTING(ch) ((ch)->specials.fighting != nullptr)
#define GET_OPPONENT(ch) ((ch)->specials.fighting)
#define IS_TRUSTED(ch) ((ch)->trusted)

static int skill, roll, notches, cooldown_duration, hide_duration;
static std::vector<P_char> stopped;

int GET_CHAR_SKILL(P_char, int type) { assert(type == SKILL_SHADOWSTEP); return skill; }
int number(int low, int high) { assert(low == 1 && high == 102); return roll; }
bool affected_by_spell(P_char ch, int type) {
    assert(type == SKILL_SHADOWSTEP);
    return ch->cooldown;
}
void send_to_char(const char *, P_char) {}
void act(const char *, int, P_char, void *, void *, int) {}
void affect_to_char_with_messages(P_char ch, affected_type *af, const char *, const char *) {
    assert(af->type == SKILL_SHADOWSTEP && af->flags == (AFFTYPE_SHORT | AFFTYPE_NODISPEL));
    assert(!af->bitvector);
    ch->cooldown = true;
    cooldown_duration = af->duration;
}
void affect_to_char(P_char ch, affected_type *af) {
    assert(af->type == SKILL_SHADOWSTEP && af->bitvector == AFF_HIDE);
    assert(af->flags == (AFFTYPE_SHORT | AFFTYPE_NODISPEL | AFFTYPE_NOSHOW));
    assert(!IS_FIGHTING(ch));
    for (P_char attacker = combat_list; attacker; attacker = attacker->specials.next_fighting)
        assert(IS_TRUSTED(attacker) || GET_OPPONENT(attacker) != ch);
    ch->hidden = true;
    hide_duration = af->duration;
}
void set_short_affected_by(P_char ch, int type, int duration) {
    assert(type == SKILL_SHADOWSTEP);
    ch->cooldown = true;
    cooldown_duration = duration;
}
void notch_skill(P_char, int type, double) { assert(type == SKILL_SHADOWSTEP); ++notches; }
void stop_fighting(P_char ch) {
    if (!IS_FIGHTING(ch))
        return;
    P_char *link = &combat_list;
    while (*link && *link != ch)
        link = &(*link)->specials.next_fighting;
    assert(*link == ch);
    *link = ch->specials.next_fighting;
    ch->specials.next_fighting = nullptr;
    GET_OPPONENT(ch) = nullptr;
    stopped.push_back(ch);
}
void engage(P_char ch, P_char target) {
    assert(!IS_FIGHTING(ch));
    GET_OPPONENT(ch) = target;
    ch->specials.next_fighting = combat_list;
    combat_list = ch;
}
'''

DRIVER = r'''
int main() {
    char_data thief{}, mob{}, pet{}, other{}, unrelated{}, immortal{};
    auto reset = [&] {
        thief = {}; mob = {}; pet = {}; other = {}; unrelated = {}; immortal = {};
        immortal.trusted = true;
        combat_list = nullptr;
        stopped.clear();
        skill = 100; roll = 1; notches = cooldown_duration = hide_duration = 0;
    };
    // Mutual combat with multiple incoming links, including a trusted opponent.
    reset();
    engage(&unrelated, &other);
    engage(&mob, &thief);
    engage(&immortal, &thief);
    engage(&thief, &mob);
    engage(&pet, &thief);
    do_shadowstep(&thief, nullptr, 0);
    assert(!IS_FIGHTING(&thief) && !IS_FIGHTING(&mob) && !IS_FIGHTING(&pet));
    assert(GET_OPPONENT(&immortal) == &thief && GET_OPPONENT(&unrelated) == &other);
    assert(combat_list == &immortal && immortal.specials.next_fighting == &unrelated);
    assert(!unrelated.specials.next_fighting && stopped.size() == 3);
    assert(thief.hidden && thief.cooldown && cooldown_duration == 40 && hide_duration == 20);
    assert(notches == 1);

    // One-sided combat: the thief has no outgoing opponent at all.
    reset();
    engage(&mob, &thief);
    engage(&pet, &thief);
    do_shadowstep(&thief, nullptr, 0);
    assert(!combat_list && !IS_FIGHTING(&mob) && !IS_FIGHTING(&pet) && thief.hidden);

    // Existing failure roll and cooldown must not alter combat.
    reset();
    engage(&thief, &mob);
    engage(&mob, &thief);
    roll = 100;
    do_shadowstep(&thief, nullptr, 0);
    assert(GET_OPPONENT(&thief) == &mob && GET_OPPONENT(&mob) == &thief);
    assert(!thief.hidden && thief.cooldown && cooldown_duration == 40 && notches == 1);
    roll = 1;
    do_shadowstep(&thief, nullptr, 0);
    assert(stopped.empty() && !thief.hidden && notches == 1);

    // Out-of-combat use and untrained callers.
    reset();
    skill = 0;
    do_shadowstep(&thief, nullptr, 0);
    assert(!thief.hidden && !thief.cooldown && notches == 0);
    skill = 80;
    do_shadowstep(&thief, nullptr, 0);
    assert(thief.hidden && thief.cooldown && cooldown_duration == 60 && hide_duration == 20);
    assert(!combat_list && stopped.empty() && notches == 1);
}
'''


def main():
    production = "\n".join(
        extract_function("cmd/actoff.c", signature)
        for signature in (
            "static int shadowstep_duration(",
            "static int shadowstep_hide_duration(",
            "void do_shadowstep(",
        )
    )
    with tempfile.TemporaryDirectory(prefix="shadowstep-") as directory:
        cpp = Path(directory) / "shadowstep.cc"
        binary = Path(directory) / "shadowstep"
        cpp.write_text(PRELUDE + production + DRIVER, encoding="utf-8")
        subprocess.run(
            ["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(binary)],
            check=True,
        )
        subprocess.run([str(binary)], check=True, timeout=10)
    print("Shadowstep disengagement regression passed")


if __name__ == "__main__":
    main()
