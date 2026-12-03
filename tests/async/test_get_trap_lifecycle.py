#!/usr/bin/env python3
"""ASan/UBSan: pickup finalizers and scavenger floor publication/lifetime guards."""
import os
from pathlib import Path
import subprocess
import tempfile
from _paths import ROOT, SRC, HARNESS_STUBS, extract_function

source = (SRC / 'actobj.c').read_text()
def take(signature):
    return extract_function('actobj.c', signature)

prelude = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "item/wind_blade_owner.h"
#include "item/storage_lockers.h"
#include "core/utility.h"
#include "net/comm.h"
#include "net/gmcp.h"
#include "magic/spells.h"
#include "guild/artifact_admission.h"
#include "sql/sql.h"
#include "persistence/persistence_checkpoint.h"
#include "redis/redis_floor_runtime.h"
#include "economy/currency_transaction.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdarg>
#include <string>
#include <unordered_map>
#include <vector>
#define USE_SPACE 0
#define CORPSE_FLAGS 1
#define CORPSE_RACEWAR 5
#define IN_WELL_ROOM(ch) false
#define GETDBG_LOG(...) debug(__VA_ARGS__)
P_obj object_list=nullptr;
P_char character_list=nullptr;
static room_data rooms[3]{};
static int scheduled=0;
int remember_array[3]={1,1,1};
#define IS_CONTAINER(obj) ((obj)->type==ITEM_CONTAINER || (obj)->type==ITEM_CORPSE)
void event_mob_mundane(P_char,P_char,P_obj,void *) {}
#define PROFILE_START(...)
#define PROFILE_END(...)
nevent_schedule_result add_event(event_func, int, P_char ch, P_char, P_obj, int, const void *, int) {
 assert(ch==character_list && IS_ALIVE(ch) && ch->in_room>=0); ++scheduled; return {};
}
P_room world=rooms;
static index_data indexes[2]{};
P_index obj_index=indexes;
P_index mob_index=indexes;
int top_of_objt=2;
static int trap_effect=1, trap_calls=0, pickups=0, reports=0, waits=0, corpse_writes=0;
static bool item_get_ack_publication=false, item_get_rejected=false;
static bool crumble=false, refuse_coins=false, refuse_scrap=false;
static bool refuse_audit;
LockerMovementAudit::LockerMovementAudit(P_char, P_obj, P_obj, P_obj, const char *) { m_ready=!refuse_audit; }
LockerMovementAudit::~LockerMovementAudit() {}
void LockerMovementAudit::Commit() {}

static int slip_skill=0, equipment_checks=0;
static std::string output, audit;
static std::vector<std::string> events;
void send_to_char(const char *text, P_char ch) {
 assert(IS_ALIVE(ch) && ch->only.pc); output+=text;
}
void act(const char *text,int,P_char ch,P_obj,void *,int audience) {
 assert(IS_ALIVE(ch) && ch->only.pc); output+=text;
 if(audience==TO_ROOM) events.emplace_back(text);
}
void debug(const char *format,...) {
 char buf[8192]; va_list ap; va_start(ap,format); vsnprintf(buf,sizeof(buf),format,ap); va_end(ap);
}
void logit(const char *,const char *format,...) {
 char buf[8192]; va_list ap; va_start(ap,format); vsnprintf(buf,sizeof(buf),format,ap); va_end(ap);
 ++reports; audit+=buf;
}
bool account_bound_reward_owner(P_char,P_obj) { return false; }
void artifact_count_incoming(P_char, P_obj, artifact_counts &) {}
bool artifact_over_limit(P_char, const artifact_counts &, int) { return false; }
bool holds_artifact(P_obj) { return false; }
void set_short_affected_by(P_char, int, int) {}
int total_carried_weight(P_char) { return 0; }
int number(int low,int) { return low; }
int STAT_INDEX(int) { return 0; }
int GET_CHAR_SKILL_P(P_char,int skill) { return skill==SKILL_SLIP ? slip_skill : 0; }
int BOUNDED(int low,int value,int high) { return std::clamp(value,low,high); }
int checked_snprintf_at(const char *,int,char *buf,size_t size,const char *format,...) {
 va_list ap; va_start(ap,format); int n=vsnprintf(buf,size,format,ap); va_end(ap); return n;
}
int real_mobile(int) { return -1; }
obj_affect *get_obj_affect(P_obj,int) { return nullptr; }
int obj_affect_time(P_obj,obj_affect *) { return 0; }
int GET_CLASS(P_char,unsigned int) { return 0; }
void CharWait(P_char ch,int) { assert(IS_ALIVE(ch)); ++waits; }
bool MakeScrap(P_char,P_obj) { return !refuse_scrap; }
void writeCorpse(P_obj corpse) { assert(corpse && corpse->type==ITEM_CORPSE); ++corpse_writes; }
void redis_remove_floor_drop(unsigned long) {}
void mark_player_dirty_components(int,player_component_mask_t) {}
void gmcp_char_vitals(P_char) {}
int char_light(P_char ch) { assert(IS_ALIVE(ch)); return 0; }
int room_light(int room,int) { assert(room>=0); return 0; }
void sql_update_bind_data(int,int *,int *) {}
void artifact_feed_to_min_sql(P_obj,int) {}
// These pickup fixtures have no canonical artifact authority.
bool artifact_is_canonical(P_obj) { return false; }
void obj_from_obj(P_obj obj) { obj->loc_p=LOC_NOWHERE; }
void obj_from_obj_unsaved(P_obj obj) { obj->loc_p=LOC_NOWHERE; }
void currency_transaction_save_first(P_char) {}
void writeSavedItem(P_obj) {}
void obj_from_room(P_obj obj) { obj->loc_p=LOC_NOWHERE; }
bool obj_to_char(P_obj obj,P_char ch) {
 assert(IS_ALIVE(ch)); ++pickups;
 if(crumble) { object_list=obj->next; delete obj; return false; }
 obj->loc_p=LOC_CARRIED; obj->loc.carrying=ch;
 return true;
}
void extract_obj(P_obj obj,int) { object_list=obj->next; delete obj; }
void add_coins(P_obj,int,int,int,int) {}
char *coins_to_string(int,int,int,int,const char *) { static char coins[]="coins"; return coins; }
static bool credit_coins(P_char,const std::array<int32_t,CURRENCY_DENOMINATION_COUNT> &) { return !refuse_coins; }
// This boundary records evaluation ordering; the socket journey proves real wear.
void CheckEqWorthUsing(P_char ch,P_obj obj) {
 assert(OBJ_CARRIED_BY(obj,ch)); ++equipment_checks;
 events.emplace_back("evaluate");
 if(CAN_WEAR(obj,ITEM_WEAR_BODY)) events.emplace_back("$n wears $p.");
}
void trapdamage(P_char ch,P_obj obj) {
 ++trap_calls; --obj->trap_charge;
 if(trap_effect==1) {
  if(IS_PC(ch)) delete ch->only.pc; ch->only.pc=nullptr; ch->desc=nullptr;
  ch->in_room=NOWHERE; ch->specials.position=STAT_DEAD; character_list=nullptr;
 } else if(trap_effect==2) ch->in_room=2;
 else if(trap_effect==3) ch->specials.position=STAT_SLEEPING;
 else if(trap_effect==4) { P_obj next=obj->next_content; obj->next_content=nullptr; object_list=obj; obj->next=next->next; delete next; }
 else if(trap_effect==5) { P_obj container=obj->loc.inside; obj->loc_p=LOC_NOWHERE; object_list=obj; obj->next->next=nullptr; delete container; }
}
'''

trap_source = (SRC / 'trap.c').read_text()
trap_definitions = trap_source[trap_source.index('#define TRAP_DAM_SLEEP'):trap_source.index('static bool trap_damage_supported')]
parts=[prelude, trap_definitions,
       '''P_char find_character_by_runtime_id(uint64_t id) { for(P_char c=character_list;c;c=c->next) if(id&&c->runtime_id==id) return c; return nullptr; }''',
       '''P_obj find_live_object(P_obj expected,uint64_t uid) { for(P_obj o=object_list;o;o=o->next) if(o==expected&&o->obj_uid==uid) return o; return nullptr; }''',
       'static void relog_floor_tree(P_obj) {}',
       take('P_obj find_live_item_uid('), take('static bool get_can_continue('),
       take('struct synchronous_get_item')+';',take('struct bulk_get_state')+';',
       take('struct coin_get_submission_options')+';',
       'static std::unordered_map<uint32_t,bulk_get_state> bulk_gets;',
       take('static bulk_get_state *corpse_bulk_get('),
       take('int slip_get_threshold('),
       take('static bool publish_container_get('),
       take('static void report_coin_get_rejection('),
       extract_function('trap.c','static bool trap_damage_supported('),
       extract_function('trap.c','static bool trap_target_eligible('),
       extract_function('trap.c','bool checkgetput(')]
start=source.index('static bool take_coins(',source.index('// Take the selected coins'))
parts.append(source[start:source.index('P_obj find_live_item_uid(',start)])
parts += [take('void get('), take('static bool do_get_commit_pickup_core('),
          take('static bool do_get_finalize_pickup_core('),
          take('static bool do_get_finalize_container_item(')]
# Skip the forward declaration when extracting the artifact logger.
start=source.index('static void do_get_log_container_artifact_pickup(',source.index('static void do_get_log_room_artifact_pickup('))
end=source.index('\nstatic P_obj do_get_obj_in_equipment_vis(',start)
parts += [source[start:end],'static void\n'+take('do_get_finalize_container_success('),
          take('static void do_get_log_room_artifact_pickup('),
          take('static void do_get_finalize_room_item(')]
# Exercise both real scavenger arms and their real rescheduling tail.
mundane = extract_function('mobact.c', 'void event_mob_mundane(')
start = mundane.index('\t\tif (best_obj)')
end = mundane.index('\n\tif (!IS_ALIVE(ch))', start)
scavenge = mundane[start:end].rsplit('\n\t}', 1)[0]
reschedule = mundane[mundane.index('normal:'):mundane.index('quick:')]
parts += [extract_function('mobact.c', 'static P_obj find_scavenged_object('),
          'static void scavenge_floor(P_char ch,P_obj best_obj,int max=1) {\n'
          'P_obj obj, obj2;\n' + scavenge + '\n' + reschedule + '}']
parts.append(r'''
int main() {
 // A trap can extract the player corpse before the single pickup returns.
 // Execute real get() with a freed source, so ASan catches any stale save.
 {
  pc_only_data pc{}; char_data actor{};
  actor.only.pc=&pc; actor.runtime_id=1; actor.in_room=1;
  actor.specials.position=POS_STANDING|STAT_NORMAL; character_list=&actor;
  P_obj corpse=new obj_data{}; corpse->type=ITEM_CORPSE; corpse->obj_uid=60;
  corpse->value[CORPSE_FLAGS]=PC_CORPSE;
  P_obj item=new obj_data{}, next=new obj_data{};
  item->obj_uid=61; item->condition=1; item->trap_charge=1;
  item->trap_eff=TRAP_EFF_OBJECT; item->loc_p=LOC_INSIDE; item->loc.inside=corpse;
  item->next=next; next->next=corpse; object_list=item;
  trap_effect=5; refuse_audit=false; corpse_writes=0;
  get(&actor,item,corpse,TRUE);
  assert(corpse_writes==0 && item_get_rejected);
  delete item; delete next; object_list=nullptr; character_list=nullptr;
 }
 // Modes: surviving/lethal/teleport/sleep traps, delivery, crumble, whole/partial/
 // capped coins, bound/no-loot/hitched refusal, and wallet refusal.
 for(bool npc : {false,true}) for(bool container : {false,true}) for(int mode=0; mode<16; ++mode) for(bool batch : {false,true}) {
  if(npc && mode!=4) continue;
  if(batch && (npc || (mode!=4 && mode!=6))) continue;
  if((mode==7 || mode==8 || mode>=13) && !container) continue;
  trap_effect=mode; crumble=mode==5; refuse_coins=mode==12; refuse_audit=mode>=13;
  trap_calls=pickups=reports=waits=corpse_writes=0; output.clear(); audit.clear();
  pc_only_data *pc=new pc_only_data{}; char_data actor{}; descriptor_data descriptor{};
  actor.only.pc=pc; actor.runtime_id=1; actor.in_room=1; actor.desc=&descriptor;
  actor.specials.position=POS_STANDING|STAT_NORMAL; character_list=&actor;
  pc->pid=42; actor.player.name=const_cast<char *>("Looter");
  actor.player.level=1;
  npc_only_data npc_data{};
  if(npc) { actor.specials.act=ACT_ISNPC; actor.only.npc=&npc_data; }
  obj_data corpse{}; corpse.type=ITEM_CORPSE; corpse.obj_uid=50;
  corpse.value[CORPSE_FLAGS]=PC_CORPSE;
  corpse.loc_p=LOC_ROOM; corpse.loc.room=1;
  corpse.name=const_cast<char *>("corpse"); corpse.action_description=const_cast<char *>("Source");
  corpse.short_description=const_cast<char *>("the corpse of Source");
  P_obj item=new obj_data{}; item->obj_uid=51; item->condition=1;
  item->R_num=0; item->name=const_cast<char *>("stone");
  item->short_description=const_cast<char *>("an ioun stone");
  item->wear_flags=ITEM_TAKE|ITEM_WEAR_IOUN;
  item->loc_p=container?LOC_INSIDE:LOC_ROOM;
  if(container) item->loc.inside=&corpse; else item->loc.room=1;
  item->trap_eff=TRAP_EFF_OBJECT; item->trap_charge=mode<4?1:0;
  item->next=&corpse; object_list=item;
  coin_get_submission_options options{};
  if((mode>=6 && mode<=8) || mode==12 || mode>=14) {
   item->type=ITEM_MONEY;
   item->value[0]=4; item->value[1]=3; item->value[2]=5; item->value[3]=1;
   options.has_amount_limit=true; options.amount_limit={mode==8?9:1,2,3,0};
  }
  if(mode==9) item->extra2_flags=ITEM2_ACCOUNT_BOUND;
  if(mode==10) item->extra2_flags=ITEM2_NOLOOT;
  if(mode==11) item->hitched_to=&actor;
  bool found=false; int total=0;
  item_get_ack_publication=batch;
  if(container) do_get_finalize_container_success(&actor,&actor,&corpse,item,total,found,true,"post",(mode==7 || mode==8 || mode==15)?&options:nullptr);
  else do_get_finalize_room_item(&actor,item,found,total);
  item_get_ack_publication=false;
  if((mode==4 || mode==6) && !npc) assert(corpse_writes==(container && !batch ? 1 : 0));
  if(mode<4 || mode>=9) {
   assert(!found && total==0 && pickups==0 && reports==0 && waits==0);
   assert(item_get_rejected && trap_calls==(mode<4?1:0) && item->trap_charge==0);
   if(mode<4) assert(corpse_writes==(container?1:0));
   if(mode==1) assert(!actor.only.pc && !actor.desc && !character_list && actor.in_room==NOWHERE);
  } else if(mode==5) {
   assert(item_get_rejected && !found && total==0 && pickups==1 && reports==0 && waits==0);
  } else {
   assert(!item_get_rejected);
   if(mode<7) assert(found && total==1);
   if(mode==4) assert(pickups==1 && OBJ_CARRIED_BY(item,&actor));
   if(container) {
    assert(reports==1 && waits==1);
    if(mode==6) assert(audit.find("1p, 5g, 3s, 4c")!=std::string::npos);
    if(mode==7 || mode==8) {
     assert(audit.find(mode==8?"0p, 3g, 2s, 4c":"0p, 3g, 2s, 1c")!=std::string::npos);
     assert(item->value[0]==(mode==8?0:3) && item->value[1]==1 && item->value[2]==2 && item->value[3]==1);
    }
   }
  }
  if(mode!=5 && mode!=6) delete item;
  if(npc) delete pc; else delete actor.only.pc;
 }
 // Single get reports refused scrapping without moving the damaged object.
 {
  char_data actor{}; pc_only_data pc{}; descriptor_data descriptor{};
  actor.only.pc=&pc; actor.desc=&descriptor; actor.in_room=1;
  actor.specials.position=POS_STANDING|STAT_NORMAL; character_list=&actor;
  obj_data chest{}, damaged{}; chest.loc_p=LOC_ROOM; chest.loc.room=1;
  damaged.loc_p=LOC_INSIDE; damaged.loc.inside=&chest; damaged.condition=0;
  refuse_scrap=true; output.clear();
  get(&actor,&damaged,&chest,TRUE);
  assert(item_get_rejected && OBJ_INSIDE(&damaged));
  assert(output.find("could not be moved safely")!=std::string::npos);
  refuse_scrap=false;
 }
 refuse_audit=false;
 puts("pickup finalizers: death, survival, teleport, sleep, ioun, crumble, coins, refusals and NPC pickup passed");
 // Real floor caller: wearable, inventory-only, bound/no-loot/hitched/trap
 // refusals, extracted delivery, consumed money, and successful Slip.
 for(int mode=0; mode<12; ++mode) {
  char_data actor{}; npc_only_data npc{};
  actor.only.npc=&npc; actor.specials.act=ACT_ISNPC|ACT_SCAVENGER;
  actor.specials.position=POS_STANDING|STAT_NORMAL; actor.in_room=1;
  actor.runtime_id=1; actor.player.level=10; character_list=&actor;
  P_obj item=new obj_data{}; item->obj_uid=51; item->condition=1;
  item->wear_flags=ITEM_TAKE|(mode==1?0:ITEM_WEAR_BODY);
  item->loc_p=LOC_ROOM; item->loc.room=1; object_list=item;
  if(mode==2) item->extra2_flags=ITEM2_ACCOUNT_BOUND;
  if(mode==3) item->extra2_flags=ITEM2_NOLOOT;
  if(mode==4) item->hitched_to=&actor;
  item->trap_eff=TRAP_EFF_OBJECT; item->trap_charge=(mode==5 || mode>=9)?1:0;
  if(mode==7) { item->type=ITEM_MONEY; item->value[0]=1; }
  crumble=mode==6; trap_effect=mode>=9?mode-8:0; refuse_coins=false; slip_skill=mode==8?100:0;
  events.clear(); scheduled=equipment_checks=pickups=trap_calls=0;
  scavenge_floor(&actor,item);
  if(mode>=9) {
   assert(events.empty() && equipment_checks==0 && pickups==0 && trap_calls==1);
   assert(scheduled==(mode==9?0:1));
  } else if(mode>=2 && mode<=5) {
   assert(events.empty() && equipment_checks==0 && pickups==0);
   assert(OBJ_ROOM(item) && item_get_rejected);
   assert(trap_calls==(mode==5?1:0));
  } else if(mode==6 || mode==7) {
   assert((events==std::vector<std::string>{"$n gets $p."}));
   assert(!object_list && equipment_checks==0);
  } else {
   std::vector<std::string> expected;
   if(mode!=8) expected.emplace_back("$n gets $p.");
   expected.emplace_back("evaluate");
   if(mode!=1) expected.emplace_back("$n wears $p.");
   if(events!=expected) {
    fprintf(stderr,"scavenger mode %d events:",mode);
    for(const auto &event : events) fprintf(stderr," [%s]",event.c_str());
    fputc('\n',stderr);
   }
   assert(events==expected);
   assert(equipment_checks==1 && pickups==1 && OBJ_CARRIED_BY(item,&actor));
  }
  if(mode!=6 && mode!=7) delete item;
 }
 // Container traps must stop safely before touching a dead actor, old room,
 // extracted container or an extracted pending item.
 for(int effect=1; effect<=5; ++effect) for(bool money : {false,true}) {
  char_data actor{}; npc_only_data npc{};
  actor.only.npc=&npc; actor.specials.act=ACT_ISNPC|ACT_SCAVENGER;
  actor.specials.position=STAT_NORMAL|POS_STANDING; actor.in_room=1;
  actor.runtime_id=1; actor.player.level=10; character_list=&actor;
  P_obj container=new obj_data{}; container->type=ITEM_CONTAINER;
  container->obj_uid=60; container->loc_p=LOC_ROOM; container->loc.room=1;
  P_obj item=new obj_data{}; item->obj_uid=61; item->condition=1;
  item->wear_flags=ITEM_TAKE|ITEM_WEAR_BODY; item->trap_charge=1;
  item->trap_eff=TRAP_EFF_OBJECT; item->loc_p=LOC_INSIDE; item->loc.inside=container;
  if(money) { item->type=ITEM_MONEY; item->value[0]=1; }
  P_obj next=new obj_data{}; next->obj_uid=62; next->condition=1;
  next->wear_flags=ITEM_TAKE; next->loc_p=LOC_INSIDE; next->loc.inside=container;
  item->next_content=next; container->contains=item;
  item->next=next; next->next=container; object_list=item;
  trap_effect=effect; crumble=false; slip_skill=0;
  events.clear(); scheduled=equipment_checks=pickups=trap_calls=0;
  scavenge_floor(&actor,container,-1);
  assert(trap_calls==1 && equipment_checks==0);
  assert(scheduled==(effect==1?0:1));
  if(effect!=4) delete next;
  if(effect!=5) delete container;
  delete item;
 }
 puts("scavenger floor caller: pickup-before-evaluation, inventory, refusals, extraction, coins and Slip passed");
}
''')
build=ROOT/'bin/tests';build.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix='get-trap-lifecycle-',dir=build) as directory:
 cpp=Path(directory)/'test.cpp';binary=Path(directory)/'test'
 cpp.write_text('\n'.join(parts))
 subprocess.run(['g++','-std=c++20','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',
                 '-I/usr/include/mysql','-fno-pie','-no-pie','-I'+str(SRC),str(cpp),str(HARNESS_STUBS),'-o',str(binary)],check=True)
 subprocess.run([str(binary)],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=1:halt_on_error=1'})
