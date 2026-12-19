#!/usr/bin/env python3
"""Run production room effect lifecycle and Void damage dispatch with deterministic fixtures."""
import re
import subprocess
import tempfile
from pathlib import Path
from _paths import ROOT, extract_function

PRELUDE = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "core/mm.h"
#include "magic/spells.h"
#include "combat/damage.h"
#include "net/comm.h"
#include "net/gmcp.h"
#include "world/db.h"
#include "world/events.h"
#include <cassert>
#include <cstdio>
static room_data rooms[3]{};
P_room world = rooms;
extern const int top_of_world = 2;
struct tempest_data { int room; int old_sect; };
static zone_data zones[1]{};
zone_data *zone_table = zones;
Skill skills[MAX_SKILLS]{};
struct event_room_affect_data { room_affect *af; int room; };
static room_affect slot{};
static mm_ds pool{};
mm_ds *dead_room_affect_pool=nullptr;
P_nevent current_nevent=nullptr;
static nevent_data timer{};
static nevent_handle scheduled{};
static unsigned long long sequence=0;
static int cancel_count=0, reschedule_count=0, damage_count=0, updates=0;
static bool in_use=false, reject_schedule=false, rival=true;
static P_char owner_live=nullptr, victim_live=nullptr, nonraidable=nullptr;
static int deaths=0;
mm_ds *mm_create(const char *, size_t, size_t, unsigned) { return &pool; }
void *_mm_get(mm_ds *, const char *, int) { assert(!in_use); in_use=true; return &slot; }
void mm_release(mm_ds *, void *p) { assert(in_use && p==&slot); in_use=false; }
nevent_schedule_result add_event(event_func, int, P_char, P_char, P_obj, int, const void *, int) {
    if (reject_schedule) return {nevent_schedule_status::invalid_payload,{}};
    timer.sequence=++sequence; scheduled={&timer,sequence};
    return {nevent_schedule_status::scheduled,scheduled};
}
nevent_cancel_result nevent_cancel(nevent_handle h) {
    assert(h.event==scheduled.event && h.sequence==scheduled.sequence);
    ++cancel_count; scheduled={}; return nevent_cancel_result::canceled;
}
bool nevent_reschedule_after(nevent_handle h, unsigned long long) {
    if (h.event != scheduled.event || h.sequence != scheduled.sequence || !h.event) return false;
    ++reschedule_count; return true;
}
int is_char_in_room(P_char ch, int room) { return ch && ch->in_room==room; }
void send_to_room(const char *, int) {}
void send_to_char(const char *, P_char) {}
void act(const char *, int, P_char, P_obj, void *, int) {}
int GET_CLASS(P_char ch, uint c) { return !!(ch->player.m_class&c); }
void affect_remove(P_char, affected_type *) { assert(false); }
P_char get_linked_char(P_char, ush_int) { return nullptr; }
P_char get_linking_char(P_char, ush_int) { return nullptr; }
int is_Raidable(P_char ch, char *, int) { return ch != nonraidable; }
bool opposite_racewar(P_char, P_char) { return rival; }
bool grouped(P_char, P_char) { return !rival; }
P_char find_character_by_runtime_id(uint64_t id) {
    if (owner_live && owner_live->runtime_id==id) return owner_live;
    if (victim_live && victim_live->runtime_id==id) return victim_live;
    return nullptr;
}
room_affect *get_spell_from_room(P_room room, int spell) {
    for (auto *af=room->affected;af;af=af->next) if(af->type==spell) return af;
    return nullptr;
}
int raw_damage(P_char owner,P_char victim,double dam,uint,damage_messages *,int *) {
    assert(owner==owner_live && victim==victim_live && dam==3);
    ++damage_count; return 0;
}
void die(P_char, P_char) { ++deaths; }
void update_pos(P_char) { ++updates; }
void StartRegen(P_char, regen_resource) {}
void update_group_vitals(P_char, bool) {}
void gmcp_char_vitals(P_char) {}
'''
DRIVER = r'''
int main() {
    room_affect input{}; input.type=SPELL_VOID_TERRAIN; input.duration=50; input.room_flags=ROOM_DARK;
    auto *a=affect_to_room(1,&input); assert(a && rooms[1].affected==a);
    const auto old=a->expiry;
    affect_room_refresh(1,a,150);
    assert(reschedule_count==1 && a->duration==1+150/PULSES_IN_TICK);
    affect_room_remove(1,a); assert(cancel_count==1 && !in_use && !rooms[1].affected);
    auto *b=affect_to_room(1,&input); assert(b==a && b->expiry.sequence!=old.sequence);
    nevent_data old_event{}; old_event.sequence=old.sequence;
    event_room_affect_data payload{a,1}; current_nevent=&old_event;
    event_room_affect(nullptr,nullptr,nullptr,&payload); assert(in_use && rooms[1].affected==b);
    // Even reusing the exact event storage must fail the sequence check.
    timer.sequence=old.sequence; current_nevent=&timer;
    event_room_affect(nullptr,nullptr,nullptr,&payload); assert(in_use);
    timer.sequence=b->expiry.sequence; current_nevent=&timer;
    event_room_affect(nullptr,nullptr,nullptr,&payload); assert(!in_use && !rooms[1].affected);
    reject_schedule=true; assert(!affect_to_room(1,&input)); assert(!rooms[1].affected && !in_use);
    reject_schedule=false;

    int room=2;
    rooms[room].sector_type=SECT_FIELD; rooms[room].room_flags=ROOM_INDOORS;
    const auto before=sequence;
    event_tempest_terrain(nullptr,nullptr,nullptr,&room);
    assert(rooms[room].sector_type==SECT_FIELD && sequence==before);
    rooms[room].room_flags=0;
    event_tempest_terrain(nullptr,nullptr,nullptr,&room);
    assert(rooms[room].sector_type==SECT_AIR_PLANE && sequence==before+1);
    event_tempest_terrain(nullptr,nullptr,nullptr,&room);
    assert(sequence==before+1);
    tempest_data restore{room,SECT_FIELD};
    event_tempest_terrain_bye(nullptr,nullptr,nullptr,&restore);
    assert(rooms[room].sector_type==SECT_FIELD);

    char_data owner{}, victim{};
    owner.runtime_id=11; victim.runtime_id=12;
    owner.player.m_class=CLASS_ETHERMANCER; owner.player.spec=SPEC_STARMAGUS;
    owner.player.level=victim.player.level=51;
    SET_POS(&owner,STAT_NORMAL+POS_STANDING); SET_POS(&victim,STAT_NORMAL+POS_STANDING);
    owner.in_room=victim.in_room=1; victim.points.hit=2;
    owner_live=&owner; victim_live=&victim;
    room_affect terrain{}; terrain.type=SPELL_VOID_TERRAIN; terrain.caster_runtime_id=11;
    rooms[1].sector_type=SECT_FIELD; rooms[1].affected=&terrain;
    event_negsector(&victim,nullptr,nullptr,nullptr); assert(damage_count==1);
    owner.in_room=2; event_negsector(&victim,nullptr,nullptr,nullptr);
    assert(victim.points.hit==1 && damage_count==1 && updates==1 && deaths==0);
    event_negsector(&victim,nullptr,nullptr,nullptr); assert(victim.points.hit==1 && deaths==0);
    owner.in_room=1; victim.points.hit=10; nonraidable=&victim;
    event_negsector(&victim,nullptr,nullptr,nullptr); assert(victim.points.hit==10 && damage_count==1);
    nonraidable=nullptr; rooms[1].room_flags=ROOM_SAFE;
    event_negsector(&victim,nullptr,nullptr,nullptr); assert(victim.points.hit==10 && damage_count==1);
    rooms[1].room_flags=0; rival=false; event_negsector(&victim,nullptr,nullptr,nullptr);
    assert(victim.points.hit==7 && damage_count==1 && deaths==0);
    puts("PASS: room timer cancellation/reuse/refresh; Void attribution, nonlethality and safety");
}
'''
# raw_damage explicitly accepts null messages. Its optional item-destruction
# metadata must not be dereferenced on a lethal damage-only call.
raw = extract_function("fight.c", "int raw_damage(")
assert re.search(r"if \(messages && victim && killer && IS_PC\(victim\)", raw)
functions = [extract_function("affects.c", sig) for sig in (
    "void event_room_affect(", "struct room_affect *affect_to_room(",
    "void affect_room_refresh(", "void affect_room_remove(")]
functions.append(extract_function("specials.c", "void event_negsector("))
functions += [extract_function("ethermancer.c", sig) for sig in (
    "static bool ether_terrain_room_allowed(",
    "static int tempest_terrain_duration(", "void event_tempest_terrain_bye(",
    "void event_tempest_terrain(")]
with tempfile.TemporaryDirectory() as tmp:
    cpp=Path(tmp)/"test.cpp"; exe=Path(tmp)/"test"
    cpp.write_text(PRELUDE + '\n'.join(functions) + DRIVER)
    subprocess.run(["g++","-std=c++20","-Wall","-Wextra","-Werror","-fsanitize=address,undefined",
                    "-fno-pie","-no-pie","-Isrc",str(cpp),"-o",str(exe)],cwd=ROOT,check=True)
    subprocess.run([str(exe)],check=True)
