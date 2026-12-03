#!/usr/bin/env python3
"""Execute the real Tupor spell and short-affect expiry with controlled rolls."""
import subprocess
import tempfile
from pathlib import Path

from _paths import ROOT, extract_function

PRELUDE = r'''
#include <cassert>
#include <cstring>
#include <strings.h>
constexpr int TRUE=1, MAX_WEAR=10, ITEM_NOSLEEP=1, AFF_SLEEP=1, AFF_KNOCKED_OUT=2,
    AFF4_TUPOR=1, SPELL_SLEEP=1, AFFTYPE_SHORT=1, AFFTYPE_NODISPEL=2,
    STAT_SLEEPING=1, STAT_NORMAL=2, SAVING_SPELL=1, TO_CHAR=1, TO_ROOM=2,
    CMD_WAKE=1, CMD_ALERT=2, PULSE_VIOLENCE=4;
struct obj_data { unsigned extra_flags{}; };
struct affected_type { int type{}, duration{}; unsigned flags{}, bitvector{}; affected_type *next{}; };
struct char_data {
    bool npc{}, fighting{}, trusted{}, elite{}, greater{}, alive=true;
    unsigned bits{}, bits4{};
    int stat=STAT_NORMAL, pos=0;
    obj_data *equipment[MAX_WEAR]{};
    affected_type *affected{};
    char_data *next{};
};
using P_char=char_data*;
using P_obj=obj_data*;
struct event_short_affect_data { P_char ch; affected_type *af; };
P_char character_list;
#define IS_ALIVE(ch) ((ch) && (ch)->alive)
#define IS_TRUSTED(ch) ((ch)->trusted)
#define IS_AFFECTED(ch,b) ((ch)->bits & (b))
#define IS_AFFECTED4(ch,b) ((ch)->bits4 & (b))
#define IS_SET(x,b) ((x)&(b))
#define IS_PC(ch) (!(ch)->npc)
#define IS_NPC(ch) ((ch)->npc)
#define IS_ELITE(ch) ((ch)->elite)
#define IS_GREATER_RACE(ch) ((ch)->greater)
#define GET_STAT(ch) ((ch)->stat)
#define GET_POS(ch) ((ch)->pos)
#define SET_POS(ch,p) ((ch)->stat=(p))
#define GET_OPPONENT(ch) ((ch)->fighting)
#define PROFILE_START(x) ((void)0)
#define PROFILE_END(x) ((void)0)
enum class memorization_stop_reason { disrupted };
int roll, saves, roll_calls, save_calls, preparation_stops, wake_calls, alert_calls, stop_calls, event_calls;
bool save_result;
struct Rolls { int number(int, int) const { ++roll_calls; return roll; } };
const Rolls live_rolls{};
affected_type sleep_storage{}, replacement{};
void send_to_char(const char*, P_char) {}
void act(const char*, int, P_char, P_obj, P_char, int) {}
bool resists_spell(P_char,P_char) { return false; }
bool affected_by_spell(P_char ch,int type) { for(auto *af=ch->affected;af;af=af->next) if(af->type==type)return true; return false; }
bool NewSaves(P_char,int,int) { ++save_calls; return save_result; }
void stop_fighting(P_char ch) { ++stop_calls; ch->fighting=false; }
void affect_to_char(P_char ch, affected_type *af) {
    sleep_storage=*af; sleep_storage.next=ch->affected; ch->affected=&sleep_storage;
    ch->bits|=af->bitvector; if(af->flags&AFFTYPE_SHORT) ++event_calls;
}
void stop_memorizing(P_char,memorization_stop_reason) { ++preparation_stops; }
void clearMemory(P_char) {}
void StopMercifulAttackers(P_char) {}
void wear_off_message(P_char,affected_type*) {}
void affect_remove(P_char ch,affected_type *af) {
    auto **link=&ch->affected;
    while(*link && *link!=af) link=&(*link)->next;
    assert(*link==af); *link=af->next;
    ch->bits=0; for(auto *p=ch->affected;p;p=p->next) ch->bits|=p->bitvector;
}
void do_wake(P_char ch,char*,int) { ++wake_calls; ch->stat=STAT_NORMAL; }
void do_alert(P_char,char*,int) { ++alert_calls; }
'''
DRIVER = r'''
int main() {
    for(bool npc_caster : {false,true}) for(bool npc_victim : {false,true})
        for(int result : {0,1}) for(bool protected_target : {false,true})
            for(bool save_success : {false,true}) {
                char_data caster{}, victim{};
                caster.npc=npc_caster; victim.npc=npc_victim; victim.fighting=true;
                character_list=&victim;
                obj_data gear{ITEM_NOSLEEP};
                if(protected_target) victim.equipment[MAX_WEAR-1]=&gear;
                roll=result; save_result=save_success;
                roll_calls=save_calls=preparation_stops=wake_calls=alert_calls=stop_calls=event_calls=0;
                spell_induce_tupor(56,&caster,nullptr,0,&victim,nullptr);
                const bool expected=!protected_target && (result==0 || !save_success);
                assert(bool(victim.bits&AFF_SLEEP)==expected);
                assert(bool(victim.affected)==expected);
                assert(event_calls==int(expected) && preparation_stops==int(expected));
                assert(stop_calls==int(expected) && victim.fighting!=expected);
                if(protected_target) assert(roll_calls==0 && save_calls==0);
                else assert(save_calls==int(result!=0));
                if(!expected) continue;
                event_short_affect_data event{&victim,victim.affected};
                event_short_affect(&victim,nullptr,nullptr,&event);
                assert(wake_calls==1 && alert_calls==1 && victim.affected==nullptr && !victim.bits);
            }
    char_data caster{}, victim{}; character_list=&victim;
    roll=0; save_result=false; wake_calls=alert_calls=0;
    spell_induce_tupor(56,&caster,nullptr,0,&victim,nullptr);
    event_short_affect_data stale{&victim,victim.affected};
    affect_remove(&victim,victim.affected);
    replacement={SPELL_SLEEP,10,0,AFF_SLEEP,nullptr};
    victim.affected=&replacement; victim.bits=AFF_SLEEP;
    event_short_affect(&victim,nullptr,nullptr,&stale);
    assert(victim.affected==&replacement && victim.bits==AFF_SLEEP && !wake_calls && !alert_calls);

    victim={}; character_list=&victim;
    spell_induce_tupor(56,&caster,nullptr,0,&victim,nullptr);
    replacement={SPELL_SLEEP,10,0,AFF_SLEEP,nullptr};
    victim.affected->next=&replacement;
    event_short_affect_data expiry{&victim,victim.affected};
    event_short_affect(&victim,nullptr,nullptr,&expiry);
    assert(victim.affected==&replacement && victim.bits==AFF_SLEEP && !wake_calls && !alert_calls);
}
'''

functions = "\n".join(extract_function("classes/ethermancer.c", signature) for signature in (
    "static int induce_tupor_save_roll(", "static int induce_tupor_save_mod(",
    "static int induce_tupor_duration(", "static int induce_tupor_forget_roll(",
    "void spell_induce_tupor(",
))
functions += "\n" + extract_function("magic/affects.c", "void event_short_affect(")
with tempfile.TemporaryDirectory(prefix="tupor-runtime-") as directory:
    source, binary = Path(directory) / "test.cpp", Path(directory) / "test"
    source.write_text("#include <initializer_list>\n" + PRELUDE + functions + DRIVER)
    subprocess.run(["g++", "-std=c++20", "-fsanitize=undefined",
                    "-fno-sanitize-recover=undefined", str(source), "-o", str(binary)],
                   cwd=ROOT, check=True)
    subprocess.run([str(binary)], check=True)
print("Tupor immunity and owned expiry runtime passed")
