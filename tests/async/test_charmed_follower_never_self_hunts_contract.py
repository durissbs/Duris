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
