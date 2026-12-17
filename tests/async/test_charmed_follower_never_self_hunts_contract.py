#!/usr/bin/env python3
"""A charmed follower never retaliates, hunts or walks home on its own.

A ranged spell cast from the next room runs MobRetaliateRange() for every NPC in
the target room, including the caster's own charmed pet.  Without these guards the
pet takes the charge branch (a HUNT_JUSTICE_INVADER hunt plus return_home), and
return_home() re-adds itself forever for an ACT_SENTINEL mob outside its
birthplace (a pet's birthplace is 0); each pass schedules a hunt, and
event_mob_hunt() wakes and stands a sleeping hunter, so an ordered sleep is undone
within seconds.  Each guard must come before the code it protects.
"""
from pathlib import Path
import re
import subprocess
import tempfile

from _source_contract import function_bodies

SRC = Path(__file__).resolve().parents[2] / "src"
mobact = (SRC / "mob/mobact.c").read_text(encoding="utf-8", errors="replace")
range_c = (SRC / "combat/range.c").read_text(encoding="utf-8", errors="replace")

CHARM_GUARD = re.compile(r"if\s*\(\s*GET_MASTER\(ch\)\s*&&\s*IS_AFFECTED\(ch,\s*AFF_CHARM\)\s*\)\s*return\s*;")
MASTER_GUARD = re.compile(r"if\s*\(\s*GET_MASTER\(ch\)\s*\)\s*return\s*;")

# MobRetaliateRange: the charm guard precedes the charge branch; uncharmed NPCs still charge.
body = function_bodies(mobact, r"\bvoid\s+MobRetaliateRange\s*\(")[0]
guard = CHARM_GUARD.search(body)
assert guard, "MobRetaliateRange must return early for a charmed follower"
assert guard.start() < body.index("schedule_mob_hunt("), "the guard must precede the hunt"
assert guard.start() < body.index("add_event(return_home"), "the guard must precede return_home"
assert "HUNT_JUSTICE_INVADER" in body, "an uncharmed NPC still charges a ranged attacker"

# return_home: a mob with a master returns WITHOUT re-adding itself, which also ends an existing loop.
body = function_bodies(range_c, r"\bvoid\s+return_home\s*\(")[0]
guard = MASTER_GUARD.search(body)
assert guard, "return_home must stop for a mob with a master"
assert guard.start() < body.index("add_event(return_home"), "the guard must precede every re-add"
assert guard.start() < body.index("schedule_mob_hunt("), "the guard must precede the go-home hunt"

# event_mob_hunt: a charmed follower's hunt is dropped before the wake and the stand.
body = function_bodies(mobact, r"\bvoid\s+event_mob_hunt\s*\(")[0]
guard = CHARM_GUARD.search(body)
assert guard, "event_mob_hunt must drop the hunt for a charmed follower"
assert guard.start() < body.index("do_wake("), "the guard must precede the wake"
assert guard.start() < body.index("do_stand("), "the guard must precede the stand"

print("[PASS] charmed followers never retaliate, hunt or walk home on their own; uncharmed NPCs still charge")

# Verify the other autonomous entry points and both producers of home hunts.
mundane = function_bodies(mobact, r"\bvoid\s+event_mob_mundane\s*\(")[0]
noise = mundane[mundane.index("PROFILE_START(mundane_wakeup)"):mundane.index('do_wake(ch, 0, -4)')]
assert "!(GET_MASTER(ch) && IS_AFFECTED(ch, AFF_CHARM))" in noise
memory = function_bodies(mobact, r"\bvoid\s+mobact_memoryHandle\s*\(")[0]
assert re.search(r"if\s*\(GET_MASTER\(mob\)\s*&&\s*IS_AFFECTED\(mob, AFF_CHARM\)\)\s*return;", memory)
throw = function_bodies(range_c, r"\bvoid\s+do_throw\s*\(")[0]
assert re.search(r"if\s*\(IS_NPC\(vict\)\s*&&\s*!\(GET_MASTER\(vict\)\s*&&\s*IS_AFFECTED\(vict, AFF_CHARM\)\)\)\s*\{\s*remember\(vict, ch\);", throw)
home = function_bodies(mobact, r"\bbool\s+TryToGetHome\s*\(")[0]
assert "ch->following || GET_MASTER(ch)" in home
assert "data.returning_home = true;" in home
home = function_bodies(range_c, r"\bvoid\s+return_home\s*\(")[0]
assert "h_data.returning_home = true;" in home
hunt = function_bodies(mobact, r"\bvoid\s+event_mob_hunt\s*\(")[0]
home_guard = re.search(r"if\s*\(data->returning_home\s*&&\s*GET_MASTER\(ch\)\)\s*return\s*;", hunt)
assert home_guard and home_guard.start() < hunt.index("do_wake(")
init = function_bodies(mobact, r"\bbool\s+InitNewMobHunt\s*\(")[0]
assert init.index("GET_MASTER(ch) && IS_AFFECTED(ch, AFF_CHARM)") < init.index("SKILL_TAUNT")

# Compile the real hunt entry guards with the production types and an ownership
# lookup stub. Simulate ownership changing after the hunt was scheduled.
guards = hunt[hunt.index("if (IS_PC(ch))"):hunt.index("cur_room = ch->in_room;")]
harness = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include <cassert>
static char_data owner{};
static bool owned = false;
P_char get_linked_char(P_char, int) { return owned ? &owner : nullptr; }
static bool ran = false;
void run_hunt(P_char ch, void *d) {
    hunt_data *data;
''' + guards + r'''
    ran = true;
}
int main() {
    char_data npc{};
    npc.specials.act = ACT_ISNPC;
    hunt_data home{};
    home.returning_home = true;
    hunt_data ordinary{};
    // Home hunts work for unowned NPCs.
    run_hunt(&npc, &home); assert(ran);
    // Ownership without charm (PET_NOORDER) blocks only home hunts.
    owned = true;
    ran = false; run_hunt(&npc, &home); assert(!ran);
    run_hunt(&npc, &ordinary); assert(ran);
    // Full charm blocks all hunts, including ordinary/justice hunts.
    npc.specials.affected_by = AFF_CHARM;
    ran = false; run_hunt(&npc, &ordinary); assert(!ran);
    // Once released, an unowned NPC can run an ordinary hunt again.
    owned = false;
    npc.specials.affected_by = 0;
    run_hunt(&npc, &ordinary); assert(ran);
}
'''
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    source = tmp / "hunt.cpp"
    binary = tmp / "hunt"
    source.write_text(harness)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I" + str(SRC), str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)

print("[PASS] ordered sleep, autonomous memory retaliation and queued home hunts are guarded")
