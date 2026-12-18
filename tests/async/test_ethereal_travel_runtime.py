#!/usr/bin/env python3
"""Drive the production travel handler through departure callbacks and passenger gates."""
import subprocess
import tempfile
from pathlib import Path
from _paths import ROOT, extract_function

PRELUDE = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "world/db.h"
#include "magic/spells.h"
#include "abilities/abilities.h"
#include "net/comm.h"
#include <cassert>
#include <vector>
#include <cstdio>
static room_data rooms[4]{};
P_room world = rooms;
static zone_data zones[1]{};
zone_data *zone_table = zones;
static char_data chars[7]{};
static group_list members[6]{};
static int waits[7]{};
static P_char removed, blocked, unraidable, rival, hooked;
static bool change_target, veto, reject_entry, change_group, start_combat, change_height;
static int roll(int, int high) { return high; }
const Rolls live_rolls{roll, roll};
float get_property(const char *, double fallback) { return fallback; }
int how_close(int, int, int) { return 0; }
bool ac_can_see(P_char, P_char, bool) { return true; }
void logit(const char *, const char *, ...) {}
P_char find_character_by_runtime_id(uint64_t id) {
    for (auto &ch : chars) if (ch.runtime_id == id && id && &ch != removed) return &ch;
    return nullptr;
}
P_char get_linked_char(P_char, ush_int) { return nullptr; }
P_char get_linking_char(P_char, ush_int) { return nullptr; }
bool is_linked_to(P_char, P_char, ush_int) { return true; }
int is_introd(P_char, P_char) { return true; }
int is_Raidable(P_char ch, char *, int) { return ch != unraidable; }
bool racewar(P_char ch, P_char) { return ch == rival; }
int can_enter_room(P_char ch, int room, int) {
    int n=0; for (P_char p=world[room].people; p; p=p->next_in_room) ++n;
    return ch != blocked && (!(world[room].room_flags & ROOM_PRIVATE) || n < 2);
}
bool can_relocate_to(P_char ch, P_char target) { return can_enter_room(ch,target->in_room,0); }
bool affected_by_spell(P_char ch, int) { return ch == &chars[0] || ch == &chars[1]; }
void act(const char *, int, P_char, P_obj, void *, int) {}
void send_to_char(const char *, P_char) {}
void CharWait(P_char ch, int lag) { waits[ch-chars] += lag; }
void char_from_room(P_char ch) {
    if (ch == hooked && veto) return;
    auto **p = &world[ch->in_room].people;
    while (*p && *p != ch) p = &(*p)->next_in_room;
    assert(*p == ch); *p = ch->next_in_room;
    ch->next_in_room = nullptr; ch->in_room = NOWHERE;
    if (ch == hooked && change_target) chars[6].in_room = 3;
    if (ch == hooked && change_group) ch->group=nullptr;
    if (ch == hooked && start_combat) ch->specials.fighting=&chars[5];
    if (ch == hooked && change_height) ch->specials.z_cord=1;
    if (ch == hooked && !veto && !change_target && !reject_entry && !change_group &&
        !start_combat && !change_height) removed=ch;
}
bool char_to_room(P_char ch, int room, int) {
    if (ch == hooked && reject_entry && room == 2) return false;
    assert(ch != removed && ch->in_room == NOWHERE);
    ch->next_in_room = world[room].people; world[room].people = ch; ch->in_room=room;
    return true;
}
void reset() {
    removed=blocked=unraidable=rival=hooked=nullptr;
    change_target=veto=reject_entry=change_group=start_combat=change_height=false;
    for (auto &r : rooms) r = {};
    for (int i=0; i<7; ++i) {
        chars[i] = {}; waits[i]=0; chars[i].runtime_id=i+1;
        chars[i].player.level=51; SET_POS(&chars[i],STAT_NORMAL+POS_STANDING);
        chars[i].in_room=NOWHERE; char_to_room(&chars[i],i==6?2:1,-1);
        if (i<6) { chars[i].group=members; members[i].ch=&chars[i]; members[i].next=i<5?&members[i+1]:nullptr; }
    }
}
void cast() { spell_ethereal_travel(51,chars,nullptr,0,&chars[6],nullptr); }
void windwalk() {
    chars[0].player.m_class=CLASS_ETHERMANCER; chars[0].player.spec=SPEC_TEMPESTMAGUS;
    spell_windwalk(51,chars,nullptr,0,&chars[6],nullptr);
}
'''
DRIVER = r'''
int main() {
    reset(); chars[2].specials.z_cord=1; unraidable=&chars[3]; rival=&chars[4];
    chars[5].specials.fighting=&chars[0]; cast();
    assert(chars[0].in_room==2 && waits[0]==0);
    assert(chars[1].in_room==2 && waits[1]==4*WAIT_SEC);
    for (int i=2;i<=5;++i) assert(chars[i].in_room==1 && waits[i]==0);
    reset(); cast(); assert(waits[2]==8*WAIT_SEC);
    reset(); rooms[2].room_flags=ROOM_PRIVATE; cast();
    assert(chars[0].in_room==2 && chars[1].in_room==1);
    reset(); hooked=&chars[0]; veto=true; cast(); assert(chars[1].in_room==1 && chars[0].in_room==1);
    reset(); hooked=&chars[0]; cast(); assert(removed==&chars[0] && chars[1].in_room==1);
    reset(); hooked=&chars[1]; cast(); assert(removed==&chars[1] && waits[1]==0 && chars[2].in_room==2);
    reset(); hooked=&chars[0]; reject_entry=true; cast(); assert(chars[0].in_room==1 && chars[1].in_room==1);
    reset(); hooked=&chars[0]; change_target=true; cast(); assert(chars[0].in_room==1 && chars[1].in_room==1);
    reset(); hooked=&chars[1]; change_group=true; cast();
    assert(chars[1].in_room==1 && waits[1]==0 && chars[2].in_room==2);
    reset(); hooked=&chars[1]; start_combat=true; cast();
    assert(chars[1].in_room==1 && waits[1]==0);
    reset(); hooked=&chars[1]; change_height=true; cast();
    assert(chars[1].in_room==1 && waits[1]==0);
    reset(); windwalk(); assert(chars[0].in_room==2 && waits[0]==0);
    reset(); blocked=&chars[0]; windwalk(); assert(chars[0].in_room==1);
    reset(); hooked=&chars[0]; veto=true; windwalk(); assert(chars[0].in_room==1);
    reset(); hooked=&chars[0]; windwalk(); assert(removed==&chars[0]);
    reset(); hooked=&chars[0]; change_target=true; windwalk(); assert(chars[0].in_room==1);
    reset(); hooked=&chars[0]; reject_entry=true; windwalk(); assert(chars[0].in_room==1);
    reset(); rooms[2].room_flags=ROOM_NO_TELEPORT; windwalk(); assert(chars[0].in_room==1);
    puts("PASS: travel and Windwalk lags, participant eligibility, private capacity, veto, extraction, failed placement and target movement");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "test.cpp"
    exe = Path(tmp) / "test"
    cpp.write_text(PRELUDE + '\n'.join(extract_function("ethermancer.c", sig) for sig in (
        "static int ethereal_travel_member_lag(", "static bool ethereal_travel_allied(",
        "static bool ethereal_travel_has_player_companion(", "static bool ethereal_travel_move(",
        "void spell_ethereal_travel(", "static int windwalk_pc_lag(",
        "static int windwalk_npc_lag(", "static int windwalk_unseen_roll(",
        "static int windwalk_distance(", "void spell_windwalk(")) + DRIVER)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-Isrc",
                    str(cpp), "-o", str(exe)], cwd=ROOT, check=True)
    subprocess.run([str(exe)], check=True)
