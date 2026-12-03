#!/usr/bin/env python3
"""Actual constructor/clone/extraction with the artifact service and writer captures."""
from pathlib import Path
import subprocess
import re
import tempfile
from _paths import ROOT, HARNESS_STUBS, extract_function

HARNESS = r"""
#include "guild/artifact.c"
#include "combat/trap_legacy.h"
#include "world/object_template.h"
#include "cmd/interp.h"
#include "net/gmcp.h"
#include "mob/studioproc.h"
#include "redis/redis_floor_runtime.h"
#include "world/world_recovery_pipeline.h"
#include "world/world_recovery_codec.h"
#include "persistence/copyover.h"
#include "item/encumbrance_policy.h"
#include "economy/currency_command.h"
#include "sql/sql_async.h"
#include "player/player_load_repository.h"
#include "item/named_set_origin.h"
#include "player/player_snapshot.h"
#include "player/player_load_items.h"
#include "guild/artifact_guild_state.h"
#include "guild/assocs.h"
#include "player/player_save_pipeline.h"
#include "player/player_load_pipeline.h"
#include "persistence/persistence_observability.h"
#include "telemetry/telemetry_runtime.h"
#include "world/difficulty.h"
#include "world/epic.h"
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <condition_variable>
#include <mutex>
#include <thread>
index_data indexes[4] = {};
index_data mob_indexes[1] = {};
P_index mob_index=mob_indexes;
P_char character_list=nullptr;
uint64_t character_removal_generation=0;
int real_room(int vnum) { return vnum==2300 ? 0 : -1; }
room_data rooms[2] = {};
const char *equipment_types[CUR_MAX_WEAR+1] = {};
P_room world=rooms;
extern const int top_of_world=1;
P_index obj_index = indexes;
zone_data *zone_table=nullptr;
int top_of_zone_table=-1;
P_obj object_list = nullptr;
mm_ds pool = {};
mm_ds *dead_obj_pool = &pool;
const int top_of_objt = 3;
static unsigned long long next_uid=10000;
static size_t procedures=0, floors=0;
static uint64_t expected_procedure_uid=0;
static bool drop_swap_artifact_flag=false, renew_swap_source=false;
static int swap_placement_fault=0;
static size_t removed_wear_links=0;
static std::map<uint64_t,size_t> removed_wear_links_by_uid;
static std::vector<uint64_t> removed_floor_uids;
static std::vector<persistence_job_write_fn> writes;
static bool booting=false, writer_admission=true;
std::string sql_format(const char *, ...) { return {}; }
// Queued SQL lands on the same fixture writer queue as other persistence jobs.
static bool queue_statements(std::shared_ptr<sql_write_receipt> receipt) {
 if(!writer_admission) return false;
 writes.push_back([receipt] {
  if(receipt) { receipt->ok=true; receipt->finished=true; }
  return player_save_apply_result{player_save_apply_outcome::applied,0,0};
 });
 return true;
}
bool sql_queue_statements_at(persistence_query_site, std::vector<std::string>) { return queue_statements(nullptr); }
bool sql_queue_statements_at(persistence_query_site, std::vector<std::string>, std::shared_ptr<sql_write_receipt> receipt) { return queue_statements(receipt); }
player_load_result player_load_repository_execute(MYSQL *, const player_load_request &) { return {}; }
static player_save_worker_health writer_state={};
player_save_worker_health player_save_worker_health_copy() { return writer_state; }
static std::string source_diagnostics;
void logit(const char *,const char *format,...) {
 if(std::string(format).find("artifact_identity/source:")!=0) return;
 char message[8192]; va_list args; va_start(args,format);
 std::vsnprintf(message,sizeof(message),format,args); va_end(args);
 source_diagnostics+=message; source_diagnostics+='\n';
}
bool sql_async_booting() { return booting; }
static bool fail_invalidation=false;
bool redis_invalidate_artifact_cache() {
 if(fail_invalidation) { fail_invalidation=false; throw std::bad_alloc(); }
 return true;
}
player_save_submit_result persistence_writer_submit(persistence_job_kind kind,uint64_t,size_t,
 persistence_job_write_fn write) {
 assert(kind==persistence_job_kind::artifact);
 if(!writer_admission) return player_save_submit_result::unavailable;
 writes.push_back(std::move(write));
 return player_save_submit_result::accepted;
}
void drain() {
 for(auto &write:writes) assert(write().outcome==player_save_apply_outcome::applied);
 writes.clear(); assert(!artifact_save_pulse(false));
}
unsigned long long persistence_next_item_uid() { return next_uid++; }
void *_mm_get(mm_ds *source,const char *,int) { ++source->objs_used; return calloc(1,sizeof(obj_data)); }
void mm_release(mm_ds *source,void *object) { assert(source->objs_used); --source->objs_used; free(object); }
char *str_dup(const char *text) { return strdup(text); }
void str_free(const char *text) { free(const_cast<char *>(text)); }
void *__malloc(size_t size,const char *,const char *,int) { return calloc(1,size); }
void __free(void *memory,const char *,int) { free(memory); }
int strn_cmp(const char *left,const char *right,unsigned int size) { return strncasecmp(left,right,size); }
int number(int from,int) { return from; }
int real_object(const int vnum) { return vnum==21 ? 0 : vnum==22 ? 2 : vnum>=900 && vnum<=903 ? vnum-900 : -1; }
int periodic(P_obj object,P_char,int,char *) {
 if(expected_procedure_uid) assert(object->obj_uid==expected_procedure_uid && IS_ARTIFACT(object) && !artifact_is_canonical(object));
 if(OBJ_VNUM(object)==902 && drop_swap_artifact_flag) object->extra_flags&=~ITEM_ARTIFACT;
 if(OBJ_VNUM(object)==902 && renew_swap_source) artifact_rows.at(900).timer+=60;
 ++procedures; return 0;
}
int item_switch(P_obj,P_char,int,char *) { return 0; }
void event_object_proc(P_char,P_char,P_obj,void *) {}
void event_random_exit(P_char,P_char,P_obj,void *) {}
nevent_schedule_result add_event(event_func,int,P_char,P_char,P_obj,int,const void *,int) { return {}; }
int proclibObj_add(P_obj,char *,char *) { return 0; }
int FillMasterSpellBook(P_obj) { return 0; }
void convertObj(P_obj) {}
void world_recovery_capture_forget_object(P_obj) {}
static std::map<P_obj,unsigned> pending_actions;
void item_actions_source_leaving(P_obj object) { pending_actions.erase(object); }
void ferry_forget_object(P_obj) {}
void redis_remove_floor_drop(unsigned long uid) { ++floors; removed_floor_uids.push_back(uid); }
void disarm_obj_nevents(P_obj,event_func_type) {}
void remove_linked_object(P_obj) {}
void free_obj(P_obj object) { mm_release(dead_obj_pool,object); }
void unlink_content(P_obj object,P_obj *head) {
 for(;*head && *head!=object;head=&(*head)->next_content) {}
 if(*head==object) *head=object->next_content;
 object->next_content=nullptr; object->loc_p=LOC_NOWHERE; object->loc.room=NOWHERE;
}
void obj_from_room(P_obj object) { unlink_content(object,&rooms[object->loc.room].contents); }
void obj_from_char(P_obj object) { auto *owner=object->loc.carrying; unlink_content(object,&owner->carrying); }
void obj_from_obj(P_obj object) { auto *parent=object->loc.inside; unlink_content(object,&parent->contains); }
void all_affects(P_char,int) {}
static void mark_char_or_owner_dirty(P_char) {}
int char_light(P_char) { return 0; }
int room_light(int,int) { return 0; }
// ACTUAL_UNEQUIP
void place_tree(P_obj object) {
 for(P_obj child=object->contains;child;child=child->next_content) place_tree(child);
 artifact_object_placed(object);
}
// Exercise the void placement contract: refusal, an alternate destination, or destruction.
static bool intercept_swap_placement(P_obj object) {
 if(object->R_num!=2 || !swap_placement_fault) return false;
 const int fault=swap_placement_fault;
 if(fault==2) { swap_placement_fault=0; obj_to_room(object,1); swap_placement_fault=fault; }
 else if(fault==3) extract_obj(object,TRUE);
 return true;
}
void obj_to_room(P_obj object,int room) {
 if(intercept_swap_placement(object)) return;
 object->loc_p=LOC_ROOM; object->loc.room=room;
 object->next_content=rooms[room].contents; rooms[room].contents=object; place_tree(object);
}
bool obj_to_char(P_obj object,P_char mob) {
 if(intercept_swap_placement(object)) return swap_placement_fault != 3;
 if(IS_OBJ_STAT2(object,ITEM2_CRUMBLELOOT) && IS_PC(mob) && !IS_TRUSTED(mob)) { extract_obj(object,TRUE); return false; }
 object->loc_p=LOC_CARRIED; object->loc.carrying=mob;
 object->next_content=mob->carrying; mob->carrying=object; artifact_object_placed(object);
 return true;
}
void obj_to_obj(P_obj object,P_obj parent) {
 if(intercept_swap_placement(object)) return;
 object->loc_p=LOC_INSIDE; object->loc.inside=parent;
 object->next_content=parent->contains; parent->contains=object;
 P_obj root=parent; while(OBJ_INSIDE(root)) root=root->loc.inside;
 if(!OBJ_NOWHERE(root)) place_tree(object);
}
void equip_char(P_char mob,P_obj object,int slot,int) {
 if(intercept_swap_placement(object)) return;
 mob->equipment[slot]=object; object->loc_p=LOC_WORN; object->loc.wearing=mob; artifact_object_placed(object);
}
P_obj get_obj_num(int number) {
 for(P_obj object=object_list;object;object=object->next) if(object->R_num==number) return object;
 return nullptr;
}
P_obj get_obj_in_list_num(int number,P_obj list) {
 for(;list;list=list->next_content) if(list->R_num==number) return list;
 return nullptr;
}
float get_property(const char *,double fallback) { return fallback; }
int get_property(const char *,int fallback) { return fallback; }
int real_room0(const int) { return 0; }
bool item_load_check(P_obj,int) { return true; }
void enhance_on_npc_item_reset_skipped(P_char,P_obj) {}
int shop_keeper(P_char,P_char,int,char *) { return 0; }
object_template parse_object_template(int index) {
 object_template prototype; prototype.R_num=index; prototype.extra_flags=(index==1 || index==3) ? 0 : ITEM_ARTIFACT;
 prototype.type=index==3 ? ITEM_CONTAINER : 0; prototype.wear_flags=ITEM_TAKE;
 prototype.short_description="cached fixture artifact";
 return prototype;
}
static size_t studio_feedback=0;
void act(const char *text,int,P_char,P_obj,void *,int) {
 if(std::string(text).find("materializes")!=std::string::npos) ++studio_feedback;
}
std::string pad_ansi(const char *text,int,bool) { return text ? text : ""; }
static std::string command_output;
void send_to_char(const char *text,P_char) { command_output+=text; }
void send_to_char_f(P_char,const char *format,...) {
 char text[MAX_STRING_LENGTH]; va_list args; va_start(args,format); std::vsnprintf(text,sizeof(text),format,args); va_end(args); command_output+=text;
}
char *one_argument(const char *input,char *word) {
 while(*input && isspace(static_cast<unsigned char>(*input))) ++input;
 while(*input && !isspace(static_cast<unsigned char>(*input))) *word++=*input++;
 *word=0; while(*input && isspace(static_cast<unsigned char>(*input))) ++input;
 return const_cast<char *>(input);
}
bool is_abbrev(const char *word,const char *full) { return *word && !strncasecmp(word,full,strlen(word)); }
const object_template *find_object_template(int vnum) {
 static bool ready=false; static object_template templates[4];
 if(!ready) { for(int index=0;index<4;++index) templates[index]=parse_object_template(index); ready=true; }
 const int index=real_object(vnum); return index<0 ? nullptr : &templates[index];
}
static size_t offline_released=0, offline_saves=0, corpse_saves=0, expiry_retries=0;
static bool owner_online=false, offline_save_allowed=true;
static P_char offline_pet=nullptr, offline_pet_owner=nullptr;
static bool offline_includes_pets=false, inspect_pet_snapshot=false;
static std::vector<std::function<void(P_char)>> offline_callbacks;
static int offline_requested_pid=0;
char *get_player_name_from_pid(int pid) {
 offline_requested_pid=pid;
 return pid==77 ? const_cast<char *>("Offline") : pid==88 ? const_cast<char *>("Recipient") : nullptr;
}
bool is_pid_online(int,bool) { return owner_online; }
static std::mutex read_mutex;
static std::condition_variable read_changed;
static bool read_started=false, read_released=false;
static player_load_result read_fixture;
bool player_load_request_valid(const player_load_request &request,uint64_t now) {
 return request.request_id && request.pid>0 && request.deadline_usec>now;
}
static player_load_result execute_read(const player_load_request &request,void *) {
 std::unique_lock<std::mutex> lock(read_mutex);
 auto result=read_fixture; result.request_id=request.request_id; result.pid=request.pid;
 read_started=true; read_changed.notify_all();
 read_changed.wait(lock,[]{return read_released;});
 return result;
}
static void start_read(int pid,const player_load_result &fixture) {
 std::unique_lock<std::mutex> lock(read_mutex);
 read_started=read_released=false; read_fixture=fixture;
 player_load_request request={}; request.pid=pid;
 request.request_id=player_load_pipeline_next_request_id();
 request.deadline_usec=persistence_observability_now_usec()+PLAYER_LOAD_TIMEOUT_USEC;
 assert(player_load_pipeline_submit(request)==player_load_submit_outcome::accepted);
 assert(read_changed.wait_for(lock,std::chrono::seconds(5),[]{return read_started;}));
}
static player_load_result finish_read() {
 { std::lock_guard<std::mutex> lock(read_mutex); read_released=true; }
 read_changed.notify_all();
 player_load_result result;
 const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
 while(!player_load_pipeline_pulse(&result,1)) {
  assert(std::chrono::steady_clock::now()<deadline);
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 return result;
}
bool player_load_offline(const char *,bool,std::function<void(P_char)> done) { offline_callbacks.push_back(std::move(done)); return true; }
bool player_load_offline(int pid,std::function<void(P_char)> done) {
 offline_requested_pid=pid; offline_includes_pets=true;
 if(pid!=77 && pid!=88) return false;
 offline_callbacks.push_back(std::move(done)); return true;
}
bool player_load_offline_for(P_char staff,const char *,bool,std::function<void(P_char,P_char)> done,bool) {
 offline_callbacks.push_back([staff,done=std::move(done)](P_char owner) { done(staff,owner); }); return true;
}
static bool inspect_swap_snapshot=false;
int writeCharacter(P_char owner,int,int) {
 ++offline_saves;
 if(inspect_pet_snapshot && IS_PC(owner)) {
  assert(owner==offline_pet_owner && owner->followers->follower==offline_pet);
  assert(offline_pet->carrying && !IS_ARTIFACT(offline_pet->carrying) && !offline_pet->carrying->next_content);
 }
 if(inspect_swap_snapshot) assert(!artifact_on_owner(owner,900) && artifact_on_owner(owner,902));
 return offline_save_allowed ? 1 : 0;
}
void clear_links(P_char,P_obj object,int flag) { assert(flag==LNKFLG_BREAK_REMOVE); ++removed_wear_links; ++removed_wear_links_by_uid[object->obj_uid]; }
void writeCorpse(P_obj) { ++corpse_saves; }
void do_shout(P_char,char *,int) {}
void free_char(P_char owner) {
 assert(!owner->carrying); for(auto *object:owner->equipment) assert(!object); ++offline_released;
}
void nevent_periodic_continue_after(unsigned long long) {}
void nevent_periodic_retry_after(unsigned long long,const char *) { ++expiry_retries; }
void balance_affects(P_char) {}
bool training_dummy_is(P_char) { return false; }
double difficulty_multiplier(difficulty_dial) { return 1; }
int check_nexus_bonus(P_char,int value,int) { return value; }
bool Guild::save() { return true; }
static size_t owner_mismatch_alerts=0, terminal_queue_failures=0;
void persistence_alert(int,const char *,const char *,const char *,const char *,const char *reason,const char *,...) {
 if(std::string(reason)=="owner_mismatch") ++owner_mismatch_alerts;
 if(std::string(reason)=="queue_failed") ++terminal_queue_failures;
}
// RESTORE_CARRIED
// PLAYER_ATTACHMENT
// TERMINAL_EXTRACTION
// CONSTRUCTORS
// EXTRACTION
// RECOVERY_TREE
// CLONE
// NEST_CHECK
// RESET
// RESTORE_WRAPPER
// NATIVE_EXISTING_CASES
// OWNED_RECOVERY_CASES
// LOCKER_RELOAD_CASES
// CREATION_REPAIR_CASES
// RECOVERY_CASES
// MAINTENANCE_CASES
// SWAP_CASES
// CORPSE_BIND_CASES
// MONOLITH_CASES
// STUDIO_CASES
// TRANSFORMATION_CASES
// OWNER_RECONCILIATION_CASES
int main() {
 assert(player_load_pipeline_init(execute_read,nullptr));
 indexes[0].virtual_number=900; indexes[1].virtual_number=901; indexes[2].virtual_number=902; indexes[3].virtual_number=903; rooms[0].number=2300;
 indexes[0].func.obj=periodic;
 artifact_cache_loaded=true;
 {
  char_data player{}; pc_only_data pc{}; player.only.pc=&pc; pc.pid=77;
  obj_data incoming{}; incoming.R_num=2;
  incoming.name=const_cast<char *>("ordinary artifact");
  incoming.extra_flags=ITEM_ARTIFACT;
  artifact_rows[900]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  assert(artifact_others_of_type(&player,&incoming)==1);
  assert(!artifact_holds_extra(&player));
  incoming.name=const_cast<char *>("unique");
  assert(artifact_others_of_type(&player,&incoming)==0);
  incoming.wear_flags=ITEM_WEAR_IOUN;
  assert(artifact_others_of_type(&player,&incoming)==0);
  incoming.wear_flags=0; incoming.name=const_cast<char *>("ordinary artifact");
  // The artifact itself is never counted, so moving one's own stays legal.
  artifact_rows[902]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  assert(artifact_others_of_type(&player,&incoming)==1);
  assert(artifact_holds_extra(&player));
  artifact_rows[903]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  assert(artifact_others_of_type(&player,&incoming)==2);
  artifact_rows[903].location=78; // Another player's artifact does not count.
  assert(artifact_others_of_type(&player,&incoming)==1);
  artifact_rows.erase(902); player.player.level=IMMORTAL;
  artifact_rows[903].location=77;
  assert(artifact_others_of_type(&player,&incoming)==0);
  assert(!artifact_holds_extra(&player));
  artifact_rows.clear();
 }
 {
  // Artifacts inside a container count toward the limit; ones already held do not.
  char_data player{}; pc_only_data pc{}; player.only.pc=&pc; pc.pid=77;
  obj_data bag{}, inner{}, plain{};
  bag.name=plain.name=const_cast<char *>("bag"); inner.name=const_cast<char *>("ordinary artifact");
  inner.R_num=3; inner.extra_flags=ITEM_ARTIFACT; bag.contains=&inner;
  assert(holds_artifact(&bag) && holds_artifact(&inner) && !holds_artifact(&plain));
  artifact_counts incoming;
  artifact_count_incoming(&player,&bag,incoming);
  assert(incoming.by_type[ARTIFACT_MAJOR]==1 && incoming.by_type[ARTIFACT_UNIQUE]==0);
  assert(!artifact_over_limit(&player,incoming,2) && !artifact_over_limit(&player,incoming,1));
  artifact_rows[900]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  assert(!artifact_over_limit(&player,incoming,2)); // A second may be looted...
  assert(artifact_over_limit(&player,incoming,1));  // ...but not given.
  artifact_rows[902]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  assert(artifact_over_limit(&player,incoming,2));  // A third, even in a bag, may not.
  artifact_counts nothing;
  assert(!artifact_over_limit(&player,nothing,2));   // Taking no artifact is never over.
  // The bag's artifact already tracked on this player (moving their own bag) adds nothing.
  artifact_rows[903]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  artifact_counts own;
  artifact_count_incoming(&player,&bag,own);
  assert(own.by_type[ARTIFACT_MAJOR]==0 && !artifact_over_limit(&player,own,2));
  player.player.level=IMMORTAL;
  artifact_counts staff;
  artifact_count_incoming(&player,&bag,staff);
  assert(staff.by_type[ARTIFACT_MAJOR]==0 && !artifact_over_limit(&player,incoming,1));
  artifact_rows.clear();
 }
 owner_reconciliation_cases();
 const std::vector<artifact_population_template> prototypes={{900,ITEM_ARTIFACT},{901,0},{902,ITEM_ARTIFACT}};
 const auto stage=[&](bool complete) {
  booting=true; const bool result=artifacts_stage_population({},prototypes,complete); booting=false; return result;
 };
 fail_invalidation=true;
 assert(stage(true) && fail_invalidation); // canonical staging does not need the report cache
 fail_invalidation=false;
 obj_data invalid={}; invalid.R_num=-1; invalid.extra_flags=ITEM_ARTIFACT; invalid.obj_uid=123;
 assert(!artifact_begin_creation(&invalid) && errno==ENODATA && !clone_obj(&invalid));
 artifact_object_extracted(&invalid,true); assert(!artifact_is_canonical(&invalid));
 artifact_binds[900]={42,777}; artifact_rows.at(900).timer=888;
 fail_invalidation=true;
 auto *probe=read_object_for_creation(900,VIRTUAL); assert(probe && fail_invalidation);
 extract_obj(probe,FALSE); assert(fail_invalidation && artifact_rows.at(900).pending==artifact_pending::none && !pool.objs_used);
 fail_invalidation=false; procedures=0;
 auto *first=read_object_for_creation(900,VIRTUAL);
 assert(first && procedures==1 && pool.objs_used==1 && indexes[0].number==1);
 assert(artifact_rows.at(900).pending==artifact_pending::creation && writes.empty());
 assert(!read_object_for_creation(900,VIRTUAL) && errno==EEXIST && procedures==1);
 assert(pool.objs_used==1 && indexes[0].number==1 && object_list==first);
 fail_invalidation=true;
 extract_obj(first,FALSE); assert(fail_invalidation); fail_invalidation=false;
 assert(artifact_rows.at(900).identity_state==artifact_identity_state::absent &&
  !artifact_rows.at(900).canonical_item_uid && artifact_rows.at(900).timer==888 &&
  artifact_binds.at(900).owner_pid==42 && artifact_binds.at(900).timer==777 && writes.empty());
 assert(!object_list && !pool.objs_used && !indexes[0].number);
 artifact_rows.at(900).canonical_item_uid=123;
 artifact_rows.at(900).identity_state=artifact_identity_state::retired;
 first=read_object_for_creation(900,VIRTUAL); assert(first); extract_obj(first,FALSE);
 assert(artifact_rows.at(900).identity_state==artifact_identity_state::retired &&
  artifact_rows.at(900).canonical_item_uid==123 && writes.empty());
 first=read_object_for_creation(900,VIRTUAL); assert(first);
 first->loc_p=LOC_ROOM; first->loc.room=0; artifact_object_placed(first);
 assert(artifact_is_canonical(first) && artifact_rows.at(900).pending==artifact_pending::none &&
  artifact_rows.at(900).live_object==first && artifact_binds.at(900).owner_pid==0);
 artifact_save_pulse(true); drain();
 artifact_rows.at(900).timer=9999; artifact_binds[900]={55,666};
 auto *temporary=read_object(900,VIRTUAL); assert(temporary);
 // Rejected physical copies cannot feed, bind, or emit positive feedback.
 char_data feed_owner={}; pc_only_data feed_pc={}; feed_owner.only.pc=&feed_pc;
 feed_pc.pid=55; feed_owner.player.level=51;
 for(bool alias : {false,true}) {
  if(alias) temporary->obj_uid=first->obj_uid;
  temporary->loc_p=LOC_WORN; temporary->loc.wearing=&feed_owner;
  const auto messages=command_output;
  const auto unchanged=[&]() {
   assert(artifact_rows.at(900).timer==9999 && artifact_binds.at(900).owner_pid==55 &&
          artifact_binds.at(900).timer==666 && writes.empty() && command_output==messages &&
          "rejected physical artifact changed canonical feed/bind state or feedback");
  };
  artifact_feed_sql(&feed_owner,temporary,60,false); unchanged();
  artifact_feed_to_min_sql(temporary,1); unchanged();
  artifact_switch_check(&feed_owner,temporary); unchanged();
  artifact_update_sql(temporary,'Y',12345); unchanged();
 }
 temporary->loc_p=LOC_NOWHERE; temporary->loc.room=NOWHERE;
 assert(!remove_owned_artifact_sql(temporary) && writes.empty());
 const auto before=floors; temporary->obj_uid=first->obj_uid;
 extract_obj(temporary,TRUE);
 assert(floors==before && artifact_is_canonical(first) && artifact_rows.at(900).timer==9999 &&
  artifact_binds.at(900).owner_pid==55 && writes.empty());
 // Effective flags on an ordinary prototype use the same claim before placement.
 auto *converted=read_object(901,VIRTUAL); assert(converted); converted->extra_flags=ITEM_ARTIFACT;
 assert(artifact_begin_creation(converted));
 converted->loc_p=LOC_ROOM; converted->loc.room=0; artifact_object_placed(converted);
 auto *extra_converted=read_object(901,VIRTUAL); assert(extra_converted); extra_converted->extra_flags=ITEM_ARTIFACT;
 assert(!artifact_begin_creation(extra_converted) && errno==EEXIST);
 extract_obj(extra_converted,FALSE); extract_obj(converted,TRUE); drain();
 assert(!clone_obj(first));
 auto *container=read_object(903,VIRTUAL); auto *nested_copy=read_object(903,VIRTUAL);
 auto *blocked=read_object(900,VIRTUAL); auto *sibling=read_object(901,VIRTUAL);
 assert(container && nested_copy && blocked && sibling);
 obj_to_obj(blocked,container); obj_to_obj(sibling,container);
 clone_container_obj(nested_copy,container);
 assert(nested_copy->contains && !IS_ARTIFACT(nested_copy->contains) && !nested_copy->contains->next_content);
 extract_obj(container,FALSE); extract_obj(nested_copy,FALSE);
 assert(artifact_is_canonical(first) && artifact_rows.at(900).timer==9999 && artifact_binds.at(900).owner_pid==55);
 auto *ordinary=read_object(901,VIRTUAL); assert(ordinary);
 ordinary->extra_flags=ITEM_ARTIFACT; assert(!clone_obj(ordinary)); ordinary->extra_flags=0;
 auto *copy=clone_obj(ordinary); assert(copy && !IS_ARTIFACT(copy));
 extract_obj(copy,FALSE); extract_obj(ordinary,FALSE); extract_obj(first,FALSE);
 assert(artifact_rows.at(900).identity_state==artifact_identity_state::present &&
  !artifact_rows.at(900).live_object && !read_object_for_creation(900,VIRTUAL) && errno==EEXIST);
 assert(stage(false));
 assert(!read_object_for_creation(902,VIRTUAL) && errno==ENODATA);
 assert(stage(true)); artifact_save_pulse(true); drain();
 auto *second=read_object_for_creation(902,VIRTUAL); assert(second);
 second->loc_p=LOC_ROOM; second->loc.room=0; artifact_object_placed(second);
 artifact_save_pulse(true); drain(); extract_obj(second,TRUE);
 assert(artifact_rows.at(902).identity_state==artifact_identity_state::retired &&
  !artifact_rows.at(902).live_object);
 auto *replacement=read_object_for_creation(902,VIRTUAL); assert(replacement);
 replacement->loc_p=LOC_ROOM; replacement->loc.room=0; artifact_object_placed(replacement);
 artifact_save_pulse(true); drain(); // old retirement ACKs cannot release the replacement
 assert(artifact_rows.at(902).canonical_item_uid==replacement->obj_uid && artifact_is_canonical(replacement));
 assert(!read_object_for_creation(902,VIRTUAL) && errno==EEXIST);
 extract_obj(replacement,FALSE);
 assert(!object_list && !pool.objs_used);
 reset_matrix(prototypes);
 artifact_rows.at(902).timer=1234; artifact_binds[902]={77,88};
 const auto prior_uid=artifact_rows.at(902).canonical_item_uid;
 const auto prior_state=artifact_rows.at(902).identity_state;
 {
  artifact_restore_scope restoring; assert(restoring);
  auto *staged=read_object_for_creation(902,VIRTUAL); assert(staged);
  staged->loc_p=LOC_ROOM; staged->loc.room=0; artifact_object_placed(staged);
  artifact_update_sql(902,true,ARTIFACT_ON_PC,55,9999,ARTIFACT_MAJOR);
  artifact_bind_store(902,55,66); assert(artifact_binds_reset(-1));
  artifact_save_pulse(true); assert(writes.empty());
  extract_obj(staged,FALSE);
 } // a later world-step failure restores the complete pre-recovery authority
 assert(artifact_rows.at(902).canonical_item_uid==prior_uid && artifact_rows.at(902).identity_state==prior_state &&
  artifact_rows.at(902).timer==1234 && artifact_binds.at(902).owner_pid==77 && artifact_binds.at(902).timer==88 && writes.empty());
 P_obj committed=nullptr;
 {
  artifact_restore_scope restoring; assert(restoring);
  artifact_restore_scope nested; assert(!nested && errno==EBUSY);
  committed=read_object_for_creation(902,VIRTUAL); assert(committed);
  committed->loc_p=LOC_ROOM; committed->loc.room=0; artifact_object_placed(committed);
  artifact_update_sql(902,true,ARTIFACT_ON_PC,55,9999,ARTIFACT_MAJOR);
  artifact_bind_store(902,55,66); artifact_save_pulse(true); assert(writes.empty());
  restoring.commit();
 }
 assert(artifact_is_canonical(committed) && artifact_rows.at(902).timer==9999 && artifact_binds.at(902).owner_pid==55);
 artifact_save_pulse(true); assert(!writes.empty()); drain();
 extract_obj(committed,FALSE); assert(!object_list && !pool.objs_used);
 assert(stage(true)); artifact_save_pulse(true); drain();
 artifact_rows.at(902).timer=4321; artifact_binds[902]={77,99};
 const auto wrapper_uid=artifact_rows.at(902).canonical_item_uid;
 const auto wrapper_state=artifact_rows.at(902).identity_state;
 fail_materialization=true;
 assert(!world_recovery_restore_with_floor(nullptr,0,300,0,nullptr,nullptr,0,nullptr));
 assert(!materializing && !object_list && writes.empty() && artifact_rows.at(902).canonical_item_uid==wrapper_uid &&
  artifact_rows.at(902).identity_state==wrapper_state && artifact_rows.at(902).timer==4321 && artifact_binds.at(902).owner_pid==77);
 native_fixture=true;
 assert(!world_recovery_restore_copyover_object_from_buffer("fixture",7,44));
 native_fixture=false;
 assert(!materializing && !object_list && writes.empty() && artifact_rows.at(902).canonical_item_uid==wrapper_uid &&
  artifact_rows.at(902).identity_state==wrapper_state && artifact_rows.at(902).timer==4321 && artifact_binds.at(902).owner_pid==77);
 fail_materialization=false;
 world_recovery_header header={};
 assert(world_recovery_restore_with_floor(nullptr,0,300,0,nullptr,nullptr,0,&header));
 assert(!materializing && last_materialized && artifact_is_canonical(last_materialized) &&
  artifact_rows.at(902).timer==9876 && artifact_binds.at(902).owner_pid==88 && header.sequence==123);
 artifact_save_pulse(true); drain(); extract_obj(last_materialized,FALSE); assert(!object_list && !pool.objs_used);
 recovery_cases(prototypes);
 offline_expiry_cases();
 maintenance_inspection_cases();
 swap_admission_cases();
 monolith_cases();
 studio_cases();
 transformation_cases();
 corpse_bind_cases();
 native_existing_recovery_cases();
 owned_recovery_cases();
 locker_reload_cases();
 creation_repair_cases();
 // Tracking metadata alone is not a physical restore source, even with a known UID.
 auto &legacy=artifact_rows[900];
 legacy={true,ARTIFACT_ONGROUND,2300,7777,ARTIFACT_MAJOR};
 legacy.identity_state=artifact_identity_state::present; legacy.canonical_item_uid=80001;
 artifact_binds[900]={55,666};
 const auto before_legacy=procedures;
 addOnGroundArtis_sql(); addOnGroundArtis_sql();
 assert(!object_list && !legacy.live_object && procedures==before_legacy && legacy.timer==7777);
 artifact_payload_projection qualified={}; qualified.domain=artifact_payload_domain::copyover_ground;
 qualified.row_id=1; qualified.owner_reference=2300; qualified.owner_context=1;
 qualified.item_uid=qualified.payload_root_item_uid=80001; qualified.vnum=900;
 qualified.extra_flags_present=true; qualified.extra_flags=ITEM_ARTIFACT; qualified.quantity=1;
 legacy.canonical_payloads={qualified}; legacy.population_reason=artifact_population_reason::complete;
 auto *ground=read_object_for_recovery(qualified); assert(ground); obj_to_room(ground,0);
 assert(artifact_is_canonical(ground) && legacy.timer==7777 && artifact_binds.at(900).owner_pid==55);
 addOnGroundArtis_sql(); assert(object_list==ground && !ground->next);
 extract_obj(ground,TRUE); artifact_save_pulse(true); drain();
 char_data holder={}; npc_only_data npc={}; holder.only.npc=&npc;
 holder.specials.act=ACT_ISNPC; npc.R_num=0; mob_indexes[0].virtual_number=2000; character_list=&holder;
 legacy={true,ARTIFACT_ON_NPC,2000,7777,ARTIFACT_MAJOR};
 legacy.identity_state=artifact_identity_state::present; legacy.canonical_item_uid=80002;
 addOnMobArtis_sql(); addOnMobArtis_sql();
 assert(!holder.carrying && !object_list && !legacy.live_object);
 // Unqualified same-UID placement cannot register, mutate or retire the authority.
 auto *hydrated=read_object(900,VIRTUAL); hydrated->obj_uid=80002;
 player_item_snapshot saved={}; saved.equipment_slot=0;
 attach_loaded_inventory(&holder,{hydrated},{0},{saved});
 assert(!legacy.live_object && !artifact_is_canonical(hydrated));
 artifact_update_location_sql(hydrated); artifact_feed_sql(&holder,hydrated,100,false,false);
 assert(legacy.timer==7777 && legacy.location==2000);
 player_load_items_discard(&holder);
 assert(!legacy.live_object && legacy.identity_state==artifact_identity_state::present && !object_list);
 // A qualified saved UID still registers and unloads/reloads without resetting state.
 qualified.item_uid=qualified.payload_root_item_uid=80002;
 legacy.canonical_payloads={qualified}; legacy.population_reason=artifact_population_reason::complete;
 hydrated=read_object_for_recovery(qualified); assert(hydrated);
 attach_loaded_inventory(&holder,{hydrated},{0},{saved});
 assert(legacy.live_object==hydrated && legacy.pending==artifact_pending::none && legacy.timer==7777);
 player_load_items_discard(&holder); assert(!legacy.live_object);
 hydrated=read_object_for_recovery(qualified); assert(hydrated); attach_loaded_inventory(&holder,{hydrated},{0},{saved});
 auto *duplicate=read_object(900,VIRTUAL); duplicate->obj_uid=80002; obj_to_char(duplicate,&holder);
 assert(!artifact_is_canonical(duplicate) && legacy.live_object==hydrated); extract_obj(duplicate,TRUE);
 assert(legacy.identity_state==artifact_identity_state::present);
 artifact_binds.erase(900); // a legacy canonical row need not have a soul row
 extract_obj(hydrated,TRUE); assert(legacy.identity_state==artifact_identity_state::retired && !legacy.live_object);
 artifact_save_pulse(true); drain(); character_list=nullptr;
 assert(!object_list && !pool.objs_used);
 std::cout<<"actual artifact constructor/clone/extraction admission: PASS\n";
 player_load_pipeline_shutdown();
}
"""
HARNESS=HARNESS.replace("// OWNER_RECONCILIATION_CASES", r"""
void owner_reconciliation_cases() {
 player_load_result delayed;
 delayed.outcome=player_load_outcome::applied; delayed.item_read_writer_sequence=0;
 delayed.snapshot.items.resize(1); delayed.item_identities.resize(1);
 delayed.snapshot.items[0].extra_flags=ITEM_ARTIFACT;
 assert(player_load_items_qualify(&delayed)==EAGAIN && delayed.snapshot.items.size()==1);
 delayed.snapshot.pets.resize(1); delayed.snapshot.pets[0].items=delayed.snapshot.items;
 delayed.snapshot.items.clear(); delayed.item_identities.clear();
 assert(player_load_items_qualify(&delayed)==EAGAIN && delayed.snapshot.pets[0].items.size()==1);
 for(int placement=0;placement<3;++placement) for(int stale=0;stale<5;++stale) {
  assert(!object_list && !pool.objs_used && writes.empty());
  artifact_rows.clear(); artifact_binds.clear(); item_ownership_runtime_reset();
  char_data owner={}; pc_only_data pc={}; owner.only.pc=&pc; pc.pid=77;
  owner.player.level=51; owner.specials.act=PLR_MORTAL; owner.in_room=0;
  owner.player.name=const_cast<char *>("Restorefixture");
  const time_t before=time(nullptr)+3600;
  auto &row=artifact_rows[900];
  row={stale<3,stale==0 ? ARTIFACT_ONGROUND : stale==1 ? ARTIFACT_ON_NPC : ARTIFACT_ON_PC,
       88,stale==4 ? 0 : before,ARTIFACT_MAJOR};
  row.canonical_item_uid=4242; row.identity_state=artifact_identity_state::present;
  artifact_binds[900]={77,666};
  artifact_payload_projection source={}; source.domain=artifact_payload_domain::player;
  source.row_id=1; source.item_uid=4242; source.vnum=900; source.owner_reference=77;
  source.extra_flags=ITEM_ARTIFACT; source.extra_flags_present=true; source.quantity=1;
  source.payload_owner={item_owner_type::player,77,0};
  source.payload_root_item_uid=placement==2 ? 5000 : 4242;
  source.parent_item_uid=placement==2 ? 5000 : 0;
  source.custody_examined=source.custody_found=source.custody_owner_revision_found=true;
  source.custody={4242,source.payload_root_item_uid,source.parent_item_uid,source.payload_owner,
                  1,1,900,item_custody_state::active};
  assert(item_ownership_runtime_hydrate(source.custody));
  // A later attachment failure releases only the pending body, with no publication.
  auto *body=read_object_for_recovery(source); assert(body);
  assert(!artifact_reconcile_player_owner(body));
  extract_obj(body,FALSE);
  assert(!row.live_object && row.location==88 && row.timer==(stale==4 ? 0 : before));
  assert(row.canonical_item_uid==4242 && row.identity_state==artifact_identity_state::present && writes.empty());
  body=read_object_for_recovery(source); assert(body);
  writer_admission=placement!=0 || stale!=0;
  item_ownership_runtime_reset(); // normal login hydrates only after attachment
  auto *unrelated=read_object(901,VIRTUAL); obj_to_char(unrelated,&owner);
  player_item_snapshot saved={}; saved.equipment_slot=placement==0 ? 1 : 0;
  if(placement==2) {
   auto *bag=read_object(903,VIRTUAL); bag->obj_uid=5000;
   obj_to_obj(body,bag);
   attach_loaded_inventory(&owner,{bag,body},{0},{saved,player_item_snapshot{}});
   assert(owner.carrying==unrelated && unrelated->next_content==bag && bag->contains==body);
  } else {
   attach_loaded_inventory(&owner,{body},{0},{saved});
   assert(owner.carrying==unrelated);
   assert(placement==0 ? owner.equipment[0]==body : unrelated->next_content==body);
  }
  assert(artifact_is_canonical(body) && row.owned && row.locType==ARTIFACT_ON_PC && row.location==77);
  assert(row.timer==(stale==4 ? time(nullptr)+ARTIFACT_BLOOD_DAYS*SECS_PER_REAL_DAY : before));
  assert(artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==666);
  assert(item_ownership_runtime_hydrate(source.custody));
  if(placement==0) {
   critical_operation_id operation={}; operation.bytes[0]=1;
   artifact_guild_payload payload={};
   owner.equipment[1]=body; // alias slot must not double-feed
   assert(artifact_guild_state_capture(&owner,1,EPIC_BOON,operation,&payload)==artifact_guild_capture_status::ready);
   assert(payload.artifact_count==1 && payload.artifacts[0].timer_before==row.timer);
   const auto expected=std::min<int64_t>(row.timer+900,time(nullptr)+ARTIFACT_BLOOD_DAYS*SECS_PER_REAL_DAY);
   artifact_guild_state_apply(&owner,payload); assert(row.timer==expected);
   owner.equipment[1]=nullptr;
   // A valid body can also repair tracking that drifted while already online.
   for(bool capture : {false,true}) {
    row.owned=false; row.locType=ARTIFACT_ON_PC; row.location=88; row.timer=before;
    if(capture) {
     assert(artifact_guild_state_capture(&owner,1,EPIC_BOON,operation,&payload)==artifact_guild_capture_status::ready);
     assert(payload.artifact_count==1 && payload.artifacts[0].timer==before+900);
     artifact_guild_state_apply(&owner,payload);
    } else assert(artifact_feed_sql(&owner,body,900,false,false)==artifact_feed_result::positive);
    assert(row.timer==before+900 && row.owned && row.location==77);
   }
   // Rejected/same-UID copies cannot repair tracking or receive an award.
   auto *copy=read_object(900,VIRTUAL); copy->obj_uid=body->obj_uid;
   row.location=88; obj_to_char(copy,&owner);
   assert(!artifact_reconcile_player_owner(copy) && row.location==88);
   assert(artifact_feed_sql(&owner,copy,900,false,false)==artifact_feed_result::rejected);
   extract_obj(copy,FALSE);
   const auto alerts=owner_mismatch_alerts;
   // Optional cache evidence cannot overrule the canonical body's live holder.
   for(int conflict=0;conflict<6;++conflict) {
    row.location=88; row.timer=before;
    item_ownership_runtime_reset(); auto custody=source.custody;
    switch(conflict) {
     case 0: custody.owner.id=88; break;
     case 1: custody.vnum=902; break;
     case 2: custody.root_item_uid=5000; break;
     case 3: custody.parent_item_uid=5000; break;
     case 4: custody.state=item_custody_state::quarantined; break;
    }
    if(conflict!=5) assert(item_ownership_runtime_hydrate(custody));
    assert(artifact_reconcile_player_owner(body) && row.location==77 && row.timer==before);
    assert(artifact_guild_state_capture(&owner,1,EPIC_BOON,operation,&payload)==artifact_guild_capture_status::ready);
    assert(payload.artifact_count==1 && payload.artifacts[0].timer_before==before);
    assert(artifact_feed_sql(&owner,body,900,false,false)==artifact_feed_result::positive);
    assert(row.timer==before+900 && row.location==77 && row.canonical_item_uid==4242);
    assert(artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==666);
   }
   assert(owner_mismatch_alerts==alerts);
   owner_mismatch_alerts=0;
  }
  assert(owner_mismatch_alerts==0);
  const auto saved_timer=row.timer;
  const auto saved_location=row.location;
  const auto failures=terminal_queue_failures;
  terminal_admission=stale%2 ? player_save_pipeline_result::unavailable : player_save_pipeline_result::queued;
  character_list=&owner;
  assert(persistence_save_all_characters_terminal(RENT_CRASH));
  extract_char_after_terminal_save(&owner);
  character_list=nullptr;
  assert(terminal_queue_failures==failures+(stale%2));
  assert(!owner.carrying && !owner.equipment[0] && !rooms[0].contents);
  assert(row.timer==saved_timer && row.location==saved_location);
  assert(!row.live_object && row.canonical_item_uid==4242 && row.identity_state==artifact_identity_state::present);
  assert(artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==666);
  if(!writer_admission) assert(writes.empty() && row.save.dirty);
  writer_admission=true; artifact_save_pulse(true); drain();
 }
 artifact_rows.clear(); artifact_binds.clear(); item_ownership_runtime_reset();
 std::cout<<"qualified worn/carried/nested owner reconciliation, first feed, conflicts and cancellation: PASS\n";
}
""")
source=HARNESS.replace("// PLAYER_ATTACHMENT", "\n".join(extract_function("player_load_items.c", sig) for sig in ("void attach_loaded_inventory(", "void clear_item_uids(", "void player_load_items_discard(", "bool player_load_items_read_current(", "unsigned int player_load_items_qualify(")))
source=source.replace("// RESTORE_CARRIED",extract_function("handler.c","static void append_obj_to_list(")+"\n"+extract_function("handler.c","void obj_to_char_at_end("))
source=source.replace("// CONSTRUCTORS","\n".join(extract_function("db.c",sig) for sig in (
 "static P_obj instantiate_object_template_impl(","P_obj instantiate_object_template(const object_template &prototype)",
 "P_obj read_object_for_creation(","P_obj read_object_for_recovery(","P_obj read_object_for_creation_repair(","P_obj read_object(int nr, int type)")))
terminal_cleanup=extract_function("handler.c","static void extract_char_items(")
source=source.replace("// TERMINAL_EXTRACTION", terminal_cleanup+"\n"+r"""
static player_save_pipeline_result terminal_admission=player_save_pipeline_result::queued;
int calculate_save_room(P_char,int,int room) { return room; }
void locker_post_save_hook(P_char) {}
void locker_return_norent_items(P_char) {}
static void remove_norent_items(P_char) {}
player_save_pipeline_result player_save_pipeline_request(P_char ch,player_component_mask_t components,int intent,int) {
 assert(ch->carrying && components==PLAYER_CHECKPOINT_COMPONENT_ALL && intent==RENT_CRASH);
 ++writer_state.submitted;
 return terminal_admission;
}
struct deferred_save_slot { int pid; };
deferred_save_slot *find_deferred_save_slot(int) { return nullptr; }
void clear_manual_save_status(int) {}
telemetry_capture_result telemetry_runtime_game_session_exit(P_char,P_desc,telemetry_session_end_reason) { return {}; }
void terminal_item_cleanup(P_char ch) {
 const bool terminal_items_saved=IS_PC(ch) && IS_SET(ch->runtime_flags,CHAR_RFLAG_TERMINAL_ITEMS_SAVED);
 extract_char_items(ch,terminal_items_saved);
}
"""+
extract_function("handler.c","void extract_char_after_terminal_save(P_char ch)")+"\n"+
extract_function("actoth.c","bool persistence_save_character_terminal(P_char ch, int type)")+"\n"+
extract_function("actoth.c","bool persistence_save_all_characters_terminal(int type)"))
source=source.replace("// ACTUAL_UNEQUIP",extract_function("handler.c","P_obj unequip_char("))
source=source.replace("// EXTRACTION","static std::unordered_set<P_obj> live_objects;\nvoid remember_live_object(P_obj o) { live_objects.insert(o); }\nvoid forget_live_object(P_obj o) { live_objects.erase(o); }\n"+extract_function("handler.c","void extract_obj(P_obj obj, int gone_for_good)")+"\n"+extract_function("handler.c","P_obj find_live_object(P_obj expected, uint64_t uid)"))
source=source.replace("// RECOVERY_TREE",extract_function("world_recovery_pipeline.c","P_obj find_object_uid(")+"\n"+extract_function("world_recovery_pipeline.c","struct planned_object")+";\n"+
 extract_function("world_recovery_pipeline.c","void replace_object_text(")+"\n"+
 extract_function("world_recovery_pipeline.c","P_obj materialize_object("))

source += "\n" + extract_function("utility.c", "string strip_ansi(")
source=source.replace("// CLONE",extract_function("actwiz.c","struct obj_data *clone_obj(P_obj obj)")+"\n"+extract_function("actwiz.c","void clone_container_obj(P_obj to, P_obj obj)"))
reset=extract_function("db.c","void reset_zone(int zone, int force_item_repop)")
parts=[]
for letter in "OPGE":
 start=reset.index("case '"+letter+"':")
 after=start+len("case 'X':")
 following=re.search(r"(?m)^\s*(?:case |default:)", reset[after:])
 assert following
 parts.append(reset[start:after+following.start()])
reset_harness=r"""
int reset_command(reset_com &command,P_char mob,int respawn,int force_item_repop) {
 int last_cmd=1,zone=0; P_obj obj=nullptr,obj_to=nullptr;
 #define ZCMD command
 switch(command.command) {
 // RESET_CASES
 }
 #undef ZCMD
 return last_cmd;
}
void reset_matrix(const std::vector<artifact_population_template> &original) {
 auto prototypes=original; prototypes[0].vnum=51005; indexes[0].virtual_number=51005;
 for(int respawn=0;respawn<=2;++respawn) for(int force=0;force<=2;++force)
 for(char kind: {'O','P','G','E'}) for(int artifact=0;artifact<2;++artifact) {
  booting=true; assert(artifacts_stage_population({},prototypes,true)); booting=false;
  artifact_save_pulse(true); drain();
  char_data mob={}; npc_only_data npc={}; mob.only.npc=&npc; mob.specials.act=ACT_ISNPC; mob.in_room=0;
  if(kind=='P') { auto *bag=read_object_for_creation(903,VIRTUAL); assert(bag); obj_to_room(bag,0); }
  reset_com command={kind,false,artifact ? 0 : 1,3,kind=='P' ? 3 : kind=='E' ? 12 : 0,100};
  for(int attempt=0;attempt<4;++attempt) {
   const auto before=indexes[artifact ? 0 : 1].number;
   const auto completed=reset_command(command,&mob,respawn,force);
   if(artifact && before) assert(!completed);
  }
  const int expected=artifact ? ((respawn==2 || (respawn==1 && force==2)) ? 1 : 0) : (force ? 4 : 3);
  if(indexes[artifact ? 0 : 1].number!=expected || command.command!=kind)
   std::cerr<<"reset "<<kind<<" respawn="<<respawn<<" force="<<force<<" artifact="<<artifact<<" actual="<<indexes[artifact ? 0 : 1].number<<" expected="<<expected<<" command="<<command.command<<'\n';
  assert(indexes[artifact ? 0 : 1].number==expected && command.command==kind);
  if(artifact && expected) assert(artifact_rows.at(51005).identity_state==artifact_identity_state::present);
  while(object_list) extract_obj(object_list,TRUE);
  artifact_save_pulse(true); drain();
  assert(!pool.objs_used && !rooms[0].contents);
 }
 booting=true; assert(artifacts_stage_population({},prototypes,true)); booting=false;
 artifact_save_pulse(true); drain();
 const auto previous_state=artifact_rows.at(51005).identity_state;
 const auto previous_uid=artifact_rows.at(51005).canonical_item_uid;
 auto *wrong_parent=read_object_for_creation(901,VIRTUAL); assert(wrong_parent); obj_to_room(wrong_parent,0);
 reset_com refused={'P',false,0,3,1,100};
 for(int attempt=0;attempt<3;++attempt) reset_command(refused,nullptr,2,2);
 assert(!indexes[0].number && artifact_rows.at(51005).pending==artifact_pending::none && artifact_rows.at(51005).canonical_item_uid==previous_uid);
 extract_obj(wrong_parent,FALSE);
 reset_com missing={'P',false,0,3,3,100};
 for(int attempt=0;attempt<3;++attempt) reset_command(missing,nullptr,2,2);
 assert(!object_list && artifact_rows.at(51005).pending==artifact_pending::none &&
  artifact_rows.at(51005).identity_state==previous_state && artifact_rows.at(51005).canonical_item_uid==previous_uid && writes.empty());
 for(char kind: {'G','E'}) {
  reset_com absent={kind,false,0,3,12,100};
  for(int attempt=0;attempt<3;++attempt) reset_command(absent,nullptr,2,2);
  assert(!object_list && artifact_rows.at(51005).pending==artifact_pending::none &&
   artifact_rows.at(51005).canonical_item_uid==previous_uid && writes.empty());
 }
 indexes[0].virtual_number=900;
}
""".replace("// RESET_CASES","\n".join(parts))
source=source.replace("// NEST_CHECK",extract_function("handler.c","bool obj_can_nest("))
source=source.replace("// RESET",reset_harness)
restore_support = "".join(
    extract_function("world_recovery_pipeline.c", f"struct {name}") + ";\n"
    for name in ("planned_mob", "recovery_plan")
) + r"""
// Keep the actual restore coordinator; world planning/materialization I/O is
// controlled here, while its callback uses the real artifact/constructor code.
bool fail_materialization=false,materializing=false,native_fixture=false,native_existing_fixture=false,native_existing_late_fail=false;
planned_object native_existing_plan;
bool world_recovery_read_copyover_object_record(const char *,size_t,world_recovery_copyover_tree *tree) {
 *tree={}; if(native_existing_fixture) { tree->items=native_existing_plan.items; tree->record={2300,static_cast<uint32_t>(tree->items.size())}; }
 return native_fixture;
}
P_obj last_materialized=nullptr;
bool build_recovery_plan(const unsigned char *,size_t,int,uint64_t,recovery_plan *plan,bool) { plan->header.sequence=123; return true; }
bool floor_record_repeats(const recovery_plan &,const std::vector<unsigned char> &) { return false; }
bool add_object_record(recovery_plan *plan,const unsigned char *,size_t,artifact_payload_domain,uint64_t) {
 if(!native_fixture) return false;
 if(native_existing_fixture) { plan->objects.push_back(native_existing_plan); return true; }
 static obj_data existing={}; planned_object tree={}; tree.existing_root=&existing;
 plan->objects.push_back(tree); return true;
}
bool leave_out_owned_trees(recovery_plan *) { return true; }
bool add_object_tree(recovery_plan *,int,std::vector<world_recovery_item_snapshot>,artifact_payload_domain,uint64_t) { return false; }
template <typename Selector>
std::unordered_set<uint64_t> prune_items(std::vector<world_recovery_item_snapshot> *,Selector) { return {}; }
bool world_recovery_read_object_record(const unsigned char *,size_t,world_recovery_object_record *,std::vector<world_recovery_item_snapshot> *) { return false; }
bool world_recovery_decode_record(world_recovery_record_type,const unsigned char *,size_t,std::vector<unsigned char> *) { return false; }
bool sql_persistence_reconcile_world_recovery_items(const world_recovery_authority_item *,size_t,item_ownership_runtime_entry *,size_t) { return true; }
void redis_floor_runtime_set_materializing(bool active) { materializing=active; }
bool materialize_plan(const recovery_plan &,const std::vector<item_ownership_runtime_entry> &) {
 if(native_existing_fixture) return materialize_object(native_existing_plan)!=nullptr && !native_existing_late_fail;
 last_materialized=read_object_for_creation(902,VIRTUAL); assert(last_materialized);
 last_materialized->loc_p=LOC_ROOM; last_materialized->loc.room=0; artifact_object_placed(last_materialized);
 artifact_update_sql(902,true,ARTIFACT_ON_PC,88,9876,ARTIFACT_MAJOR); artifact_bind_store(902,88,123);
 artifact_save_pulse(true); assert(writes.empty());
 if(fail_materialization) { extract_obj(last_materialized,FALSE); last_materialized=nullptr; return false; }
 return true;
}
"""
source=source.replace("// RESTORE_WRAPPER",restore_support+extract_function("world_recovery_pipeline.c","static bool prepare_recovery_plan(")+"\n"+extract_function("world_recovery_pipeline.c","bool world_recovery_restore_with_floor(")+"\n"+extract_function("world_recovery_pipeline.c","P_obj world_recovery_restore_copyover_object_from_buffer("))

source=source.replace("// NATIVE_EXISTING_CASES",r"""
void native_existing_recovery_cases() {
 assert(!object_list && !pool.objs_used); artifact_rows.clear(); artifact_binds.clear(); writes.clear();
 auto *bag=read_object(903,VIRTUAL); bag->obj_uid=71000; bag->value[0]=1000; obj_to_room(bag,0);
 auto *first=read_object(900,VIRTUAL); first->obj_uid=71001; obj_to_obj(first,bag);
 auto *second=read_object(902,VIRTUAL); second->obj_uid=71002; obj_to_obj(second,bag);
 native_existing_plan={}; native_existing_plan.existing_root=bag;
 native_existing_plan.room_vnum=2300; native_existing_plan.source_domain=artifact_payload_domain::copyover_ground;
 native_existing_plan.source_context=44;
 for(P_obj body : {bag,first,second}) {
  world_recovery_item_snapshot item={}; item.item_uid=body->obj_uid; item.root_item_uid=bag->obj_uid;
  item.parent_item_uid=body==bag ? 0 : bag->obj_uid; item.vnum=OBJ_VNUM(body); item.extra_flags=body->extra_flags;
  native_existing_plan.items.push_back(item);
  if(body==bag) continue;
  artifact_payload_projection source={}; source.domain=artifact_payload_domain::copyover_ground;
  source.owner_reference=2300; source.owner_context=44; source.item_uid=item.item_uid;
  source.payload_root_item_uid=item.root_item_uid; source.parent_item_uid=item.parent_item_uid;
  source.vnum=item.vnum; source.extra_flags=item.extra_flags; source.extra_flags_present=true; source.quantity=1;
  auto &row=artifact_rows[source.vnum]; row.canonical_item_uid=source.item_uid;
  row.identity_state=artifact_identity_state::present; row.timer=5678; row.canonical_payloads={source};
  artifact_binds[source.vnum]={77,88};
 }
 artifact_rows.at(902).canonical_item_uid=99999; // later item refuses after the first entered recovery
 native_fixture=native_existing_fixture=true;
 assert(!world_recovery_restore_copyover_object_from_buffer("fixture",7,44));
 assert(!artifact_rows.at(900).live_object && artifact_rows.at(900).pending==artifact_pending::none &&
        artifact_rows.at(900).timer==5678 && artifact_binds.at(900).owner_pid==77 && object_list && pool.objs_used==3 && writes.empty());
 artifact_rows.at(902).canonical_item_uid=second->obj_uid;
 native_existing_late_fail=true;
 assert(!world_recovery_restore_copyover_object_from_buffer("fixture",7,44,true));
 assert(OBJ_ROOM(bag) && bag->loc.room==0 && !artifact_rows.at(900).live_object && !artifact_rows.at(902).live_object);
 {
  artifact_restore_scope outer; assert(outer);
  assert(!world_recovery_restore_copyover_object_from_buffer("fixture",7,44,true));
  assert(artifact_rows.at(900).live_object==first && artifact_rows.at(902).live_object==second);
 }
 assert(!artifact_rows.at(900).live_object && !artifact_rows.at(902).live_object && OBJ_ROOM(bag));
 native_existing_late_fail=false;
 {
  artifact_restore_scope outer; assert(outer);
  assert(world_recovery_restore_copyover_object_from_buffer("fixture",7,44,true)==bag && OBJ_NOWHERE(bag));
  outer.commit();
 }
 assert(artifact_is_canonical(first) && artifact_is_canonical(second) && artifact_rows.at(900).timer==5678 && writes.empty());
 native_fixture=native_existing_fixture=false;
 extract_obj(bag,FALSE); assert(!object_list && !pool.objs_used);
 std::cout<<"actual existing native tree: later refusal rolls back earlier admissions, successful retry registers both: PASS\n";
}
""")

source=source.replace("// LOCKER_RELOAD_CASES",
 extract_function("sql.c","item_ownership_runtime_entry sql_persistence_item_owner_entry(")+"\n"+
 extract_function("sql_player.c","static P_obj locker_read_object(")+r"""
// A locker reload rejoins the canonical identity, and the locker's holder (a
// non-NPC with no player identity) neither publishes player 0 nor binds the soul.
void locker_reload_cases() {
 assert(!object_list && !pool.objs_used); artifact_rows.clear(); artifact_binds.clear(); writes.clear();
 auto &row=artifact_rows[900]; row={true,ARTIFACT_ONGROUND,2300,4567,ARTIFACT_MAJOR};
 row.canonical_item_uid=6400; row.identity_state=artifact_identity_state::present;
 artifact_binds[900]={0,0};
 sql_row saved; saved.fields.resize(40);
 saved.fields[1]="5"; saved.fields[6]=std::to_string(ITEM_ARTIFACT); saved.fields[21]="6400";
 // Without custody the item still loads, as before, but stays outside the identity.
 auto *legacy=locker_read_object(0,saved,15,3);
 assert(legacy && !artifact_is_canonical(legacy) && !row.live_object);
 extract_obj(legacy,FALSE);
 const std::string custody[]={"6400","0",std::to_string(static_cast<unsigned>(item_owner_type::locker)),"15","3",
  "2","900",std::to_string(static_cast<unsigned>(item_custody_state::active)),"1"};
 for(size_t i=0;i<9;++i) saved.fields[31+i]=custody[i];
 // Custody another chest holds is refused; the item still loads outside the identity.
 legacy=locker_read_object(0,saved,15,4);
 assert(legacy && !artifact_is_canonical(legacy) && !row.live_object);
 extract_obj(legacy,FALSE);
 auto *body=locker_read_object(0,saved,15,3);
 assert(body && body->obj_uid==6400 && row.live_object==body && row.pending==artifact_pending::recovery);
 char_data locker={}; pc_only_data locker_pc={}; locker.only.pc=&locker_pc;
 locker.player.name=const_cast<char *>("Fixture.locker"); locker.in_room=0;
 obj_to_char_at_end(body,&locker);
 assert(artifact_is_canonical(body) && row.owned && row.locType==ARTIFACT_ONGROUND && row.location==2300 &&
        row.timer==4567 && artifact_binds.at(900).owner_pid==0 && writes.empty());
 char_data owner={}; pc_only_data pc={}; owner.only.pc=&pc; pc.pid=77;
 owner.player.level=51; owner.specials.act=PLR_MORTAL; owner.in_room=0;
 owner.player.name=const_cast<char *>("Lockerfixture");
 obj_from_char(body); obj_to_char_at_end(body,&owner);
 assert(row.owned && row.locType==ARTIFACT_ON_PC && row.location==77 && row.timer==4567 &&
        artifact_binds.at(900).owner_pid==77);
 drain(); obj_from_char(body); extract_obj(body,FALSE);
 assert(!object_list && !pool.objs_used && !row.live_object && row.location==77);
 std::cout<<"locker reload: saved custody rejoins the identity, its holder keeps tracking and soul, a player takes it: PASS\n";
}
""")

source=source.replace("// OWNED_RECOVERY_CASES",r"""
void owned_recovery_cases() {
 const std::pair<artifact_payload_domain,item_owner_type> domains[]={
  {artifact_payload_domain::player,item_owner_type::player}, {artifact_payload_domain::pet,item_owner_type::pet},
  {artifact_payload_domain::corpse,item_owner_type::corpse}, {artifact_payload_domain::locker,item_owner_type::locker},
  {artifact_payload_domain::room,item_owner_type::room}, {artifact_payload_domain::shopkeeper,item_owner_type::shopkeeper},
  {artifact_payload_domain::auction,item_owner_type::auction}, {artifact_payload_domain::collector,item_owner_type::collector},
  {artifact_payload_domain::embedded,item_owner_type::container}};
 uint64_t uid=9000000;
 for(const auto &[domain,type]:domains) {
  assert(!object_list && !pool.objs_used); artifact_rows.clear(); artifact_binds.clear(); writes.clear();
  artifact_payload_projection source={}; source.domain=domain; source.row_id=1;
  source.item_uid=source.payload_root_item_uid=++uid; source.vnum=900;
  source.extra_flags=ITEM_ARTIFACT; source.extra_flags_present=true; source.quantity=1;
  source.payload_owner={type,77,type==item_owner_type::pet ? 42ULL : 0ULL};
  source.owner_reference=77; source.owner_context=source.payload_owner.context_id;
  source.custody_examined=source.custody_found=source.custody_owner_revision_found=true;
  source.custody={uid,uid,0,source.payload_owner,7,5,900,item_custody_state::active};
  auto &row=artifact_rows[900]; row.canonical_item_uid=uid; row.identity_state=artifact_identity_state::present;
  row.timer=4567; artifact_binds[900]={77,88};
  auto wrong=source; ++wrong.custody.owner.context_id;
  assert(!read_object_for_recovery(wrong) && errno==ESTALE && !row.live_object);
  expected_procedure_uid=uid; auto *body=read_object_for_recovery(source); expected_procedure_uid=0;
  assert(body && row.live_object==body && row.pending==artifact_pending::recovery && body->obj_uid==uid);
  artifact_object_placed(body); assert(artifact_is_canonical(body) && row.timer==4567 && artifact_binds.at(900).owner_pid==77);
  const auto effects=procedures; assert(!read_object_for_recovery(source) && errno==EEXIST && procedures==effects);
  extract_obj(body,FALSE);
  assert(!row.live_object && row.identity_state==artifact_identity_state::present && row.timer==4567 && writes.empty());
 }
 std::cout<<"qualified owner domains: saved UID before procedures, source mismatch refusal, live alias isolation and unload: PASS\n";
}
""")

creation_helpers="\n".join(extract_function("item_movement_transaction.c",sig) for sig in (
 "size_t creation_payload_depth(","bool stage_displaced_creation_objects(","void restore_displaced_creation_objects(",
 "void extract_creation_roots(","void extract_displaced_creation_objects(",
 "bool item_creation_grant_reconstruct(","bool reconcile_creation_grant_batch("))
source=source.replace("// CREATION_REPAIR_CASES",r"""
struct pending_creation_grant { uint64_t item_uid; uint64_t target_container_uid = 0; };
struct creation_grant_queue { std::vector<pending_creation_grant> requests; };
struct pending_movement { bool creation_batch=true; item_transfer_payload payload={}; };
"""+extract_function("item_movement_transaction.c","struct displaced_creation_object")+";\n"+r"""
P_obj find_item(uint64_t uid) { return find_object_uid(uid); }
bool creation_grant_request_live_ready(P_char,const pending_creation_grant &) { return false; }
static bool fail_creation_materialization=false;
bool player_load_item_graph_materialize_creation(const item_transfer_payload &payload,const item_transfer_result &result,std::vector<P_obj> *roots) {
 roots->clear(); if(fail_creation_materialization) return false;
 artifact_payload_projection source={}; source.domain=artifact_payload_domain::player; source.row_id=1;
 source.item_uid=source.payload_root_item_uid=payload.items[0].item_uid;
 source.vnum=payload.items[0].vnum; source.extra_flags=ITEM_ARTIFACT; source.extra_flags_present=true; source.quantity=1;
 source.owner_reference=payload.to_owner.id; source.payload_owner=payload.to_owner;
 source.custody_examined=source.custody_found=source.custody_owner_revision_found=true;
 source.custody={source.item_uid,source.item_uid,0,payload.to_owner,1,result.to_owner_revision,source.vnum,item_custody_state::active};
 auto *object=read_object_for_creation_repair(source); if(!object) return false;
 artifact_object_placed(object); roots->push_back(object); return true;
}
"""+creation_helpers+r"""
void creation_repair_cases() {
 for(int variant=0;variant<4;++variant) {
  assert(!object_list && !pool.objs_used); artifact_rows.clear(); artifact_binds.clear(); writes.clear();
  artifact_population_complete=artifact_cache_loaded=true;
  auto *old=read_object_for_creation(900,VIRTUAL); assert(old); const auto uid=old->obj_uid;
  char_data actor={}; pc_only_data pc={}; actor.only.pc=&pc; pc.pid=77; actor.player.level=51; actor.in_room=0;
  if(variant==1) extract_obj(old,FALSE); // committed grant's pending body vanished
  if(variant==2) { obj_to_room(old,0); artifact_rows.at(900).timer=5678; artifact_binds[900]={77,88}; }
  pending_movement entry; entry.payload.item_count=1; entry.payload.multi_root=true;
  entry.payload.from_owner={item_owner_type::system,0,0}; entry.payload.to_owner={item_owner_type::player,77,0};
  entry.payload.reason=item_transfer_reason::creation;
  entry.payload.items[0]={uid,uid,0,ITEM_TRANSFER_ABSENT_REVISION,900,item_custody_state::absent};
  creation_grant_queue queue; queue.requests.push_back({uid}); item_transfer_result result={uid,1,1,1,1,0};
  if(variant==3) {
   const auto effects=procedures;
   entry.payload.items[0].item_uid=entry.payload.items[0].root_item_uid=uid+5000000;
   queue.requests[0].item_uid=result.root_item_uid=uid+5000000;
   assert(!reconcile_creation_grant_batch(&actor,entry,queue,result) && errno==EEXIST &&
          old->obj_uid==uid && artifact_rows.at(900).live_object==old && procedures==effects && pool.objs_used==1);
   extract_obj(old,FALSE); continue;
  }
  if(variant!=1) {
   const auto before=artifact_rows.at(900);
   fail_creation_materialization=true; assert(!reconcile_creation_grant_batch(&actor,entry,queue,result)); fail_creation_materialization=false;
   assert(old->obj_uid==uid && artifact_rows.at(900).live_object==old && artifact_rows.at(900).pending==before.pending && artifact_rows.at(900).timer==before.timer);
  }
  const auto cursor=next_uid;
  assert(reconcile_creation_grant_batch(&actor,entry,queue,result));
  auto *replacement=find_item(uid); assert(replacement && (variant==1 || replacement!=old) && artifact_is_canonical(replacement) &&
      OBJ_CARRIED(replacement) && replacement->loc.carrying==&actor && next_uid==cursor && pool.objs_used==1);
  assert(artifact_rows.at(900).timer==(variant==2 ? 5678 : 0));
  if(variant==2) assert(artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==88);
  artifact_save_pulse(true); drain(); extract_obj(replacement,FALSE);
 }
 std::cout<<"actual creation reconciliation: pending/missing/published artifacts keep committed UID, rollback and canonical state: PASS\n";
}
""")


output=ROOT/"bin/tests"; output.mkdir(parents=True,exist_ok=True)
recovery_cases=r"""
void recovery_cases(const std::vector<artifact_population_template> &prototypes) {
 assert(!object_list && !pool.objs_used); artifact_rows.clear(); artifact_binds.clear();
 artifact_payload_projection saved={}; saved.domain=artifact_payload_domain::copyover_ground;
 saved.owner_reference=2300; saved.owner_context=44; saved.row_id=1;
 saved.item_uid=4242; saved.payload_root_item_uid=4242; saved.vnum=900;
 saved.extra_flags=ITEM_ARTIFACT; saved.extra_flags_present=true; saved.quantity=1;
 saved.payload_owner={item_owner_type::room,2300,0}; saved.custody_examined=true;
 auto &prior=artifact_rows[900]; prior.canonical_item_uid=4242;
 prior.identity_state=artifact_identity_state::present; prior.timer=4567;
 prior.locType=ARTIFACT_ONGROUND; prior.location=2300; prior.owned=true;
 artifact_binds[900]={77,88};
 const auto stage_saved=[&](const std::vector<artifact_payload_projection> &items,bool complete) {
  booting=true; const bool result=artifacts_stage_population(items,prototypes,complete); booting=false;
  assert(result); artifact_save_pulse(true); drain();
 };
 stage_saved({saved},false); // known qualified UID survives unrelated incomplete sources
 assert(artifact_rows.at(900).canonical_payloads.size()==1);
 const auto uid_cursor=next_uid;
 for(int variant=0;variant<11;++variant) {
  auto wrong=saved;
  switch(variant) {
  case 0: wrong.domain=artifact_payload_domain::player; break;
  case 1: ++wrong.owner_context; break;
  case 2: ++wrong.owner_reference; break;
  case 3: ++wrong.payload_root_item_uid; break;
  case 4: ++wrong.parent_item_uid; break;
  case 5: wrong.extra_flags |= ITEM_GLOW; break;
  case 6: ++wrong.item_uid; break;
  case 7: wrong.role=artifact_payload_role::history; break;
  case 8: wrong.source_quarantined=true; break;
  case 9: wrong.owner_context=0; break;
  case 10: wrong.extra_flags=0; break;
  }
  const auto count=procedures;
  assert(!read_object_for_recovery(wrong) && errno==ENODATA);
  assert(procedures==count && !pool.objs_used && !object_list && next_uid==uid_cursor && writes.empty());
 }
 expected_procedure_uid=4242;
 auto *first=read_object_for_recovery(saved); assert(first && first->obj_uid==4242 && next_uid==uid_cursor);
 expected_procedure_uid=0;
 assert(artifact_rows.at(900).pending==artifact_pending::recovery && !artifact_is_canonical(first));
 const auto count=procedures;
 assert(!read_object_for_recovery(saved) && errno==EEXIST && procedures==count);
 assert(!read_object_for_creation(900,VIRTUAL) && errno==EEXIST);
 extract_obj(first,FALSE);
 assert(!object_list && !pool.objs_used && artifact_rows.at(900).timer==4567 &&
  artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==88 && writes.empty());
 first=read_object_for_recovery(saved); assert(first); obj_to_room(first,0);
 assert(artifact_is_canonical(first) && artifact_rows.at(900).timer==4567 &&
  artifact_rows.at(900).owned && artifact_binds.at(900).owner_pid==77 && writes.empty());
 auto *copy=read_object(900,VIRTUAL); assert(copy); copy->obj_uid=4242;
 const auto floor_count=floors; extract_obj(copy,TRUE);
 assert(floors==floor_count && artifact_is_canonical(first) && artifact_rows.at(900).timer==4567);
 extract_obj(first,FALSE);
 assert(!artifact_rows.at(900).live_object && artifact_rows.at(900).canonical_item_uid==4242);
 auto &row=artifact_rows.at(900); row.identity_state=artifact_identity_state::retired;
 assert(!read_object_for_recovery(saved) && errno==ENODATA); row.identity_state=artifact_identity_state::present;
 // Real location tracking must preserve an unowned recovered timer, including zero.
 for(time_t timer:{time_t{0},time_t{4567}}) {
  artifact_rows.at(900).owned=false; artifact_rows.at(900).timer=timer;
  { artifact_restore_scope group; assert(group);
    first=read_object_for_recovery(saved); assert(first); obj_to_room(first,0);
    artifact_update_location_sql(first);
    assert(artifact_rows.at(900).timer==timer && artifact_binds.at(900).owner_pid==77);
    extract_obj(first,FALSE);
    artifact_update_sql(900,false,ARTIFACT_ONGROUND,2300,timer,ARTIFACT_MAJOR);
    assert(artifact_rows.at(900).timer==timer);
  }
  assert(writes.empty());
 }
 artifact_rows.at(900).owned=true; artifact_rows.at(900).timer=4567;
 // All three pinned sources require their own exact qualified locator.
 for(auto domain:{artifact_payload_domain::redis_generation,artifact_payload_domain::redis_floor,
                  artifact_payload_domain::copyover_ground}) {
  saved.domain=domain; stage_saved({saved},true);
  first=read_object_for_recovery(saved); assert(first); obj_to_room(first,0); extract_obj(first,FALSE);
  assert(artifact_rows.at(900).timer==4567 && artifact_binds.at(900).owner_pid==77);
 }
 // A saved artifact flag on an ordinary prototype is checked before its procedure too.
 auto converted=saved; converted.row_id=2; converted.vnum=901; converted.item_uid=5151;
 converted.payload_root_item_uid=5151;
 stage_saved({saved,converted},true); indexes[1].func.obj=periodic;
 first=read_object_for_recovery(converted); assert(first && IS_ARTIFACT(first));
 assert(!read_object_for_recovery(converted) && errno==EEXIST); extract_obj(first,FALSE);
 converted.extra_flags=0; converted.item_uid=6161; first=read_object_for_recovery(converted); assert(first && !IS_ARTIFACT(first));
 obj_to_room(first,0); extract_obj(first,FALSE); indexes[1].func.obj=nullptr;
 // The actual recovery tree body carries pinned provenance and commits descendants
 // only when its ordinary ancestor is placed. A refused child releases the root.
 auto parent=saved; parent.row_id=1; parent.vnum=901; parent.item_uid=70000;
 parent.payload_root_item_uid=70000; parent.extra_flags=0;
 saved.row_id=2; saved.parent_row_id=1; saved.parent_item_uid=70000; saved.payload_root_item_uid=70000;
 stage_saved({parent,saved},true);
 planned_object plan; plan.room_rnum=0; plan.room_vnum=2300;
 plan.source_domain=saved.domain; plan.source_context=saved.owner_context;
 world_recovery_item_snapshot outer={},inner={};
 outer.item_uid=70000; outer.root_item_uid=70000; outer.vnum=901; outer.type=ITEM_CONTAINER;
 inner.item_uid=4242; inner.root_item_uid=70000; inner.parent_item_uid=70000; inner.vnum=900;
 inner.extra_flags=ITEM_ARTIFACT; plan.items={outer,inner};
 ++plan.source_context; assert(!materialize_object(plan) && !object_list && !pool.objs_used);
 assert(artifact_rows.at(900).timer==4567 && artifact_binds.at(900).owner_pid==77 && writes.empty());
 --plan.source_context;
 { artifact_restore_scope transaction; assert(transaction);
   auto *tree=materialize_object(plan); assert(tree && tree->contains && artifact_is_canonical(tree->contains));
   assert(artifact_rows.at(900).timer==4567 && artifact_binds.at(900).owner_pid==77);
   extract_obj(tree,FALSE); // a later group step failed; all captures remain deferred
 }
 assert(!object_list && !pool.objs_used && !artifact_rows.at(900).live_object && writes.empty());
 auto *tree=materialize_object(plan); assert(tree && artifact_is_canonical(tree->contains));
 plan.existing_root=tree; const auto prior_procedures=procedures;
 artifact_rows.at(900).live_object=nullptr; // a legacy materializer already placed this exact UID
 assert(materialize_object(plan)==tree && artifact_is_canonical(tree->contains) && procedures==prior_procedures);
 ++plan.source_context; assert(!materialize_object(plan) && artifact_is_canonical(tree->contains));
 --plan.source_context;
 extract_obj(tree,FALSE); assert(!object_list && !pool.objs_used && writes.empty());
 // A captured corpse wrapper can contain a distinct logical custody root.
 parent.payload_owner=saved.payload_owner={item_owner_type::corpse,77,12};
 parent.custody_examined=parent.custody_found=parent.custody_required=parent.custody_owner_revision_found=true;
 saved.custody_examined=saved.custody_found=saved.custody_required=saved.custody_owner_revision_found=true;
 parent.custody={70000,70000,0,parent.payload_owner,1,1,901,item_custody_state::active};
 saved.custody={4242,4242,0,saved.payload_owner,1,1,900,item_custody_state::active};
 stage_saved({parent,saved},true); plan.existing_root=nullptr; plan.items[0].type=ITEM_CORPSE;
 tree=materialize_object(plan); assert(tree && tree->contains && artifact_is_canonical(tree->contains));
 assert(artifact_rows.at(900).timer==4567 && artifact_binds.at(900).owner_pid==77);
 extract_obj(tree,FALSE); assert(!object_list && !pool.objs_used && writes.empty());
 // A mutable player cut may legitimately move after the pinned boot source.
 auto player=saved; player.domain=artifact_payload_domain::player;
 player.owner_reference=77; player.owner_context=0; player.row_id=100;
 player.parent_row_id=0; player.parent_item_uid=0; player.payload_root_item_uid=4242;
 player.payload_owner={item_owner_type::player,77,0};
 player.custody_examined=player.custody_found=player.custody_owner_revision_found=true;
 player.custody={4242,4242,0,player.payload_owner,3,7,900,item_custody_state::active};
 stage_saved({player},true); item_ownership_runtime_reset();
 assert(!artifact_player_source_error(player));
 auto zero_revision=player; zero_revision.custody.owner_revision=0;
 assert(!artifact_player_source_error(zero_revision));
 const auto before_player_procedures=procedures;
 const char *expected_reasons[]={"captured_custody_unavailable","saved_copy_owned_elsewhere",
  "captured_state_not_active","captured_vnum_mismatch","captured_item_revision_missing",
  "captured_custody_unavailable","captured_parent_mismatch","captured_root_mismatch",
  "source_parent_missing","source_topology_mismatch","source_artifact_flag_missing",
  "canonical_identity_unavailable"};
 for(int kind=0;kind<12;++kind) {
  auto bad=player;
  switch(kind) {
   case 0: bad.custody_found=false; break;
   case 1: bad.custody.owner.id=88; break;
   case 2: bad.custody.state=item_custody_state::absent; break;
   case 3: bad.custody.vnum=901; break;
   case 4: bad.custody.item_revision=0; break;
   case 5: bad.custody_owner_revision_found=false; break;
   case 6: bad.parent_item_uid=10; break;
   case 7: bad.payload_root_item_uid=10; break;
   case 8: bad.parent_missing=true; break;
   case 9: bad.parent_owner_disagrees=true; break;
   case 10: bad.extra_flags=0; break;
   case 11: ++bad.item_uid; bad.payload_root_item_uid=bad.item_uid; bad.custody.item_uid=bad.item_uid; bad.custody.root_item_uid=bad.item_uid; break;
  }
  const char *reason=nullptr;
  assert(artifact_player_source_error(bad,nullptr,&reason) && std::string(reason)==expected_reasons[kind]);
  assert(!read_object_for_recovery(bad));
  assert(procedures==before_player_procedures && !object_list && !pool.objs_used);
 }
 auto current=player.custody; current.owner.id=88;
 assert(item_ownership_runtime_hydrate(current));
 assert(!artifact_player_source_error(player));
 item_ownership_runtime_reset(); current=player.custody; ++current.item_revision;
 assert(item_ownership_runtime_hydrate(current));
 assert(!artifact_player_source_error(player));
 // Cached revisions and topology, including newer entries, are not a live cut.
 for(int former=0;former<5;++former) {
  item_ownership_runtime_reset(); current=player.custody;
  current.item_revision=100;
  if(former==0) current.owner={item_owner_type::corpse,88,0};
  if(former==1) current.owner={item_owner_type::pet,88,77};
  if(former==2) current.owner={item_owner_type::locker,88,0};
  if(former==3) current.root_item_uid=5555;
  if(former==4) current.parent_item_uid=5555;
  assert(item_ownership_runtime_hydrate(current));
  for(int login=0;login<2;++login) assert(!artifact_player_source_error(player));
 }
 // Pending or later saves require a fresh read rather than source retention.
 auto delayed=player; delayed.read_writer_sequence=persistence_writer_read_sequence();
 writer_state.submitted++;
 assert(artifact_player_source_error(delayed)==EAGAIN && !read_object_for_recovery(delayed) && errno==EAGAIN);
 assert(source_diagnostics.find("reason=writer_overlap_requires_fresh_read outcome=construction_refused")!=std::string::npos);
 assert(source_diagnostics.find("captured(found=1 uid=4242 vnum=900 state=1 owner=")!=std::string::npos);
 assert(source_diagnostics.find("cache(bookkeeping_only=1 found=")!=std::string::npos);
 delayed.read_writer_sequence=0;
 assert(artifact_player_source_error(delayed)==EAGAIN);
 delayed.read_writer_sequence=persistence_writer_read_sequence();
 assert(!artifact_player_source_error(delayed));
 writer_state.queued_jobs=1;
 assert(artifact_player_source_error(delayed)==EAGAIN);
 writer_state={};
 item_ownership_runtime_reset(); current=player.custody; ++current.owner_revision;
 assert(item_ownership_runtime_hydrate(current));
 assert(!artifact_player_source_error(player)); // unrelated owner-fence advance
 expected_procedure_uid=4242;
 first=read_object_for_recovery(player); assert(first && first->obj_uid==4242);
 assert(artifact_player_source_error(player)==EEXIST && !read_object_for_recovery(player));
 extract_obj(first,FALSE); // cancelled before placement: release only the tentative pointer
 assert(!artifact_rows.at(900).live_object && artifact_rows.at(900).canonical_item_uid==4242);
 first=read_object_for_recovery(player); assert(first); obj_to_room(first,0);
 assert(artifact_is_canonical(first) && artifact_rows.at(900).timer==4567 && artifact_binds.at(900).owner_pid==77);
 extract_obj(first,FALSE); expected_procedure_uid=0;
 assert(!artifact_rows.at(900).live_object && writes.empty());
 artifact_rows.at(900).identity_state=artifact_identity_state::retired;
 assert(artifact_player_source_error(player)==EIDRM && !read_object_for_recovery(player));
 artifact_rows.at(900).identity_state=artifact_identity_state::present;
 // A canonical UID cannot become ordinary by changing its payload vnum.
 auto foreign_vnum=player; foreign_vnum.vnum=901; foreign_vnum.extra_flags=0;
 assert(artifact_player_source_error(foreign_vnum));
 assert(!read_object_for_recovery(foreign_vnum) && !object_list && !pool.objs_used);
 foreign_vnum.domain=artifact_payload_domain::copyover_ground; foreign_vnum.owner_context=44;
 assert(!read_object_for_recovery(foreign_vnum) && !object_list && !pool.objs_used);
 auto ordinary=player; ordinary.extra_flags=0; ordinary.item_uid=99999;
 assert(!artifact_player_source_error(ordinary));
 first=read_object_for_recovery(ordinary); assert(first && !IS_ARTIFACT(first)); extract_obj(first,FALSE);
 player_load_result foreign_only={}; foreign_only.pid=77; foreign_only.outcome=player_load_outcome::applied;
 player_load_source_item raw={}; raw.row_id=100; raw.item_uid=raw.root_item_uid=4242; raw.bytes=50;
 raw.vnum=900; raw.quantity=1; raw.extra_flags=ITEM_ARTIFACT; raw.extra_flags_present=true;
 raw.custody_found=raw.custody_owner_revision_found=true; raw.custody=player.custody; raw.custody.owner.id=88;
 foreign_only.item_sources={raw};
 assert(!player_load_items_qualify(&foreign_only) && foreign_only.snapshot.items.empty() &&
  foreign_only.snapshot.retained_items.rows.empty());
 assert(!read_object_for_recovery([&]{auto old=player; old.custody.owner.id=88; return old;}()) && errno==EXDEV);
 // Valid foreign artifacts do not withhold their old bag or ordinary sibling.
 auto old_artifact=raw; old_artifact.parent_row_id=99; old_artifact.root_item_uid=6000;
 player_load_result bag_cut={}; bag_cut.pid=77; bag_cut.outcome=player_load_outcome::applied;
 bag_cut.authoritative_item_count=2;
 player_item_snapshot bag={},sibling={};
 bag.object_uid=6000; bag.vnum=903; bag.type=ITEM_CONTAINER;
 sibling.object_uid=6001; sibling.vnum=901; sibling.parent_index=0;
 bag_cut.snapshot.items={bag,sibling};
 player_load_item_identity bag_id={},sibling_id={};
 bag_id.database_id=99; bag_id.item_uid=bag_id.root_item_uid=6000;
 bag_id.owner=player.payload_owner; bag_id.quantity=1; bag_id.state=item_custody_state::active;
 sibling_id=bag_id; sibling_id.database_id=101; sibling_id.item_uid=6001; sibling_id.parent_item_uid=6000;
 bag_cut.item_identities={bag_id,sibling_id};
 auto bag_raw=raw; bag_raw.row_id=99; bag_raw.item_uid=bag_raw.root_item_uid=6000;
 bag_raw.vnum=903; bag_raw.extra_flags=0;
 bag_raw.custody={6000,6000,0,player.payload_owner,1,7,903,item_custody_state::active};
 auto sibling_raw=bag_raw; sibling_raw.row_id=101; sibling_raw.parent_row_id=99;
 sibling_raw.item_uid=6001; sibling_raw.vnum=901;
 sibling_raw.custody={6001,6000,6000,player.payload_owner,1,7,901,item_custody_state::active};
 bag_cut.item_sources={bag_raw,old_artifact,sibling_raw};
 for(int login=0;login<2;++login) {
  auto qualified=bag_cut;
  if(login) qualified.item_sources[1].custody_owner_revision_found=false; // flat foreign cut
  assert(!player_load_items_qualify(&qualified) && qualified.snapshot.items.size()==2 &&
         qualified.snapshot.retained_items.rows.empty() && qualified.snapshot.items[1].parent_index==0);
 }
 // Missing current identity/population proof and damaged foreign custody still
 // retain the whole component; old-holder cleanup is not blanket deletion.
 const char *foreign_refusals[]={"canonical_identity_unavailable","captured_owner_mismatch",
  "captured_state_not_active","captured_custody_invalid"};
 for(int damage=0;damage<4;++damage) {
  auto damaged=bag_cut;
  auto &known=artifact_rows.at(900); const auto prior=known;
  if(damage==0) known.identity_state=artifact_identity_state::unresolved;
  if(damage==1) { known.population_reason=artifact_population_reason::unqualified_payload; known.canonical_payloads.clear(); }
  if(damage==2) damaged.item_sources[1].custody.state=item_custody_state::quarantined;
  if(damage==3) damaged.item_sources[1].custody.root_item_uid=0;
  source_diagnostics.clear();
  assert(!player_load_items_qualify(&damaged) && damaged.snapshot.items.empty() &&
         damaged.snapshot.retained_items.rows.size()==3);
  assert(source_diagnostics.find(std::string("reason=")+foreign_refusals[damage]+" outcome=source_retained")!=std::string::npos);
  assert(source_diagnostics.find("source(owner=1/77/0 root=6000 parent=6000)")!=std::string::npos &&
         source_diagnostics.find("cache(bookkeeping_only=1 found=")!=std::string::npos);
  known=prior;
 }
 raw.vnum=901; raw.extra_flags=0; foreign_only.item_sources={raw}; foreign_only.snapshot.retained_items={};
 assert(!player_load_items_qualify(&foreign_only) && foreign_only.snapshot.retained_items.rows.size()==1);
 raw.item_uid=raw.root_item_uid=99999; raw.vnum=901; raw.extra_flags=0; raw.custody.item_uid=raw.custody.root_item_uid=99999; raw.custody.vnum=901;
 foreign_only.item_sources={raw}; foreign_only.snapshot.retained_items={};
 assert(!player_load_items_qualify(&foreign_only) && foreign_only.snapshot.retained_items.rows.empty());
 // The real reader pauses with the former holder's saved cut. Another holder
 // receives, saves and unloads the actual canonical body before it replies.
 char_data giver={},recipient={}; pc_only_data giver_pc={},recipient_pc={};
 giver.only.pc=&giver_pc; giver_pc.pid=77;
 recipient.only.pc=&recipient_pc; recipient_pc.pid=88;
 giver.player.name=const_cast<char *>("Giver"); recipient.player.name=const_cast<char *>("Recipient");
 giver.player.level=recipient.player.level=51;
 giver.specials.act=recipient.specials.act=PLR_MORTAL;
 player_load_result cut={}; cut.pid=77; cut.outcome=player_load_outcome::applied;
 cut.authoritative_item_count=1;
 player_item_snapshot item={}; item.object_uid=4242; item.vnum=900; item.extra_flags=ITEM_ARTIFACT;
 cut.snapshot.items={item};
 player_load_item_identity identity={}; identity.database_id=100; identity.quantity=1;
 identity.item_uid=identity.root_item_uid=4242; identity.owner=player.payload_owner;
 identity.item_revision=3; identity.owner_revision=7; identity.state=item_custody_state::active;
 cut.item_identities={identity};
 raw={}; raw.row_id=100; raw.item_uid=raw.root_item_uid=4242; raw.bytes=50;
 raw.vnum=900; raw.quantity=1; raw.extra_flags=ITEM_ARTIFACT; raw.extra_flags_present=true;
 raw.custody_found=raw.custody_owner_revision_found=true; raw.custody=player.custody;
 cut.item_sources={raw};
 first=read_object_for_recovery(player); assert(first); obj_to_char(first,&giver);
 start_read(77,cut);
 const auto read_sequence=persistence_writer_read_sequence();
 obj_from_char(first); obj_to_char(first,&recipient); artifact_update_sql(first,'Y',4567);
 assert(artifact_rows.at(900).location==88 && artifact_is_canonical(first));
 terminal_admission=player_save_pipeline_result::queued;
 assert(persistence_save_character_terminal(&recipient,RENT_CRASH));
 extract_char_after_terminal_save(&recipient);
 assert(!artifact_rows.at(900).live_object && !object_list && !pool.objs_used);
 auto reply=finish_read();
 assert(!player_load_items_read_current(reply) && reply.request.pid==77 &&
        reply.request.request_id==reply.request_id && reply.request.deadline_usec>0);
 auto pet_cut=reply; pet_cut.snapshot.pets.resize(1);
 pet_cut.snapshot.pets[0].items=pet_cut.snapshot.items;
 pet_cut.snapshot.items.clear(); pet_cut.item_sources.clear();
 assert(!player_load_items_read_current(pet_cut));
 assert(reply.item_read_writer_sequence==read_sequence &&
        reply.item_read_writer_sequence!=persistence_writer_read_sequence());
 const auto diagnostics_before_refresh=source_diagnostics;
 assert(player_load_items_qualify(&reply)==EAGAIN && reply.snapshot.items.size()==1 &&
        reply.snapshot.retained_items.rows.empty() && !reply.item_sources[0].retain);
 // Whole-load refresh happens before any source is qualified or retained.
 assert(source_diagnostics==diagnostics_before_refresh);
 // A fresh recipient read follows the ordinary admission/construction path.
 cut.pid=88; cut.item_identities[0].owner.id=88;
 cut.item_sources[0].custody.owner.id=88;
 for(int login=0;login<2;++login) {
  start_read(88,cut); reply=finish_read();
  assert(player_load_items_read_current(reply));
  assert(!player_load_items_qualify(&reply) && reply.snapshot.items.size()==1 &&
         reply.snapshot.retained_items.rows.empty() && reply.item_admission_sources.size()==1);
  first=read_object_for_recovery(reply.item_admission_sources[0]); assert(first);
  obj_to_char(first,&recipient);
  assert(artifact_is_canonical(first) && artifact_reconcile_player_owner(first));
  assert(artifact_rows.at(900).timer==4567 && artifact_binds.at(900).owner_pid==77);
  player_load_items_discard(&recipient);
 }
 artifact_save_pulse(true); drain();
 std::cout<<"threaded delayed read, other-holder handoff/save/unload, fresh repeated admission: PASS\n";
 item_ownership_runtime_reset();
 std::cout<<"mutable player source/custody qualification, live reservation and cancellation: PASS\n";
 std::cout<<"source-qualified recovery factory and actual nested tree: PASS\n";
}
"""
recovery_cases += r"""
void offline_expiry_cases() {
 assert(!object_list && !pool.objs_used && writes.empty());
 artifact_rows.clear(); artifact_binds.clear(); item_ownership_runtime_reset();
 artifact_population_complete=true; artifact_cache_loaded=true;
 char_data owner={}; pc_only_data pc={}; owner.only.pc=&pc; pc.pid=77;
 owner.player.name=const_cast<char *>("Offline"); owner.player.level=51; owner.specials.act=PLR_MORTAL; owner.in_room=NOWHERE;
 auto &missing=artifact_rows[900]; missing.canonical_item_uid=70000;
 missing.identity_state=artifact_identity_state::present; missing.type=ARTIFACT_MAJOR; missing.owned=true;
 missing.locType=ARTIFACT_ON_PC; missing.location=77; missing.timer=1;
 artifact_binds[900]={77,88};
 auto before=offline_saves;
 poof_loaded_owner(900,77,&owner);
 assert(artifact_rows.at(900).owned && artifact_rows.at(900).timer==1 &&
        artifact_rows.at(900).canonical_item_uid==70000 && artifact_rows.at(900).identity_state==artifact_identity_state::present &&
        artifact_binds.at(900).owner_pid==77 && offline_saves==before && writes.empty());
 const auto make_nested=[&]() {
  assert(!object_list && !pool.objs_used && writes.empty());
  artifact_rows.clear(); artifact_binds.clear();
  auto &absent=artifact_rows[900]; absent.type=ARTIFACT_MAJOR; absent.identity_state=artifact_identity_state::absent;
  absent.population_reason=artifact_population_reason::complete; absent.removed=true;
  auto *object=read_object_for_creation(900,VIRTUAL); assert(object);
  auto *bag=read_object_for_creation(903,VIRTUAL); assert(bag); bag->value[0]=1000;
  obj_to_obj(object,bag); obj_to_char(bag,&owner); artifact_object_placed(object);
  auto &row=artifact_rows.at(900); row.owned=true; row.removed=false; row.locType=ARTIFACT_ON_PC;
  row.location=77; row.timer=1; artifact_binds[900]={77,88}; assert(artifact_expired(row));
  return object;
 };
 // Trusted holders are exempt even when legacy tracking still names another PID.
 for(int location=0;location<3;++location) {
  auto *held=make_nested(); auto *bag=held->loc.inside;
  if(location<2) {
   obj_from_obj(held); extract_obj(bag,FALSE); bag=nullptr;
   if(location==0) obj_to_char(held,&owner); else equip_char(&owner,held,0,TRUE);
  }
  auto &tracked=artifact_rows.at(900); tracked.location=88;
  artifact_save_pulse(true); drain();
  const auto count=pool.objs_used; const auto uid=held->obj_uid;
  owner.player.level=FORGER; owner.specials.act=0;
  updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
  event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
  assert(tracked.identity_state==artifact_identity_state::present && tracked.live_object==held &&
         tracked.canonical_item_uid==uid && tracked.timer==1 && pool.objs_used==count && writes.empty());
  owner.player.level=51; owner.specials.act=PLR_MORTAL;
  updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
  event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
  assert(tracked.identity_state==artifact_identity_state::retired && !tracked.live_object);
  if(bag) extract_obj(bag,FALSE);
  artifact_save_pulse(true); drain(); assert(!object_list && !pool.objs_used);
 }
 auto *object=make_nested(); const uint64_t saved_uid=object->obj_uid;
 assert(artifact_on_owner(&owner,900)==object);
 auto *alias=read_object(0,REAL); assert(alias); alias->obj_uid=saved_uid; obj_to_char(alias,&owner);
 const auto before_alias=pool.objs_used;
 poof_artifact(alias); assert(pool.objs_used==before_alias && artifact_rows.at(900).live_object==object && artifact_is_canonical(object));
 alias->obj_uid=0; extract_obj(alias,FALSE);
 artifact_rows.at(900).timer=time(nullptr)+1000; before=offline_saves;
 poof_loaded_owner(900,77,&owner); // a feed renewed the timer while the read was in flight
 assert(!object_list && !pool.objs_used && offline_saves==before &&
        artifact_rows.at(900).identity_state==artifact_identity_state::present &&
        artifact_rows.at(900).canonical_item_uid==saved_uid && artifact_binds.at(900).owner_pid==77);
 artifact_save_pulse(true); drain();
 object=make_nested(); const uint64_t retired_uid=object->obj_uid;
 poof_loaded_owner(900,77,&owner);
 assert(!object_list && !pool.objs_used && artifact_rows.at(900).identity_state==artifact_identity_state::retired &&
        artifact_rows.at(900).canonical_item_uid==retired_uid && !artifact_rows.at(900).owned &&
        !artifact_binds.at(900).owner_pid && offline_saves>before);
 artifact_save_pulse(true); drain();
 // A refused snapshot queue must not leak an unlisted temporary owner.
 object=make_nested(); const auto before_release=offline_released;
 offline_save_allowed=false; poof_loaded_owner(900,77,&owner); offline_save_allowed=true;
 assert(!object_list && !pool.objs_used && offline_released==before_release+1 &&
        artifact_rows.at(900).identity_state==artifact_identity_state::retired &&
        "temporary offline owner leaked after snapshot queue failure");
 artifact_save_pulse(true); drain();
 // A missing owner cannot clear its UID or starve a healthy later page.
 artifact_rows.clear(); artifact_binds.clear();
 auto &lost=artifact_rows[900]; lost.type=ARTIFACT_MAJOR; lost.identity_state=artifact_identity_state::present;
 lost.canonical_item_uid=80000; lost.owned=true; lost.locType=ARTIFACT_ON_PC; lost.location=99; lost.timer=1;
 auto &available=artifact_rows[902]; available.type=ARTIFACT_MAJOR; available.identity_state=artifact_identity_state::absent;
 available.population_reason=artifact_population_reason::complete; available.removed=true;
 auto *healthy=read_object_for_creation(902,VIRTUAL); assert(healthy); obj_to_room(healthy,0);
 artifact_rows.at(902).owned=true; artifact_rows.at(902).removed=false; artifact_rows.at(902).timer=1;
 updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
 const auto retries=expiry_retries;
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
 assert(expiry_retries==retries+1 && artifact_rows.at(900).canonical_item_uid==80000 && artifact_rows.at(900).owned);
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
 assert(!object_list && !pool.objs_used && artifact_rows.at(902).identity_state==artifact_identity_state::retired &&
        artifact_rows.at(900).identity_state==artifact_identity_state::present && artifact_rows.at(900).owned);
 artifact_save_pulse(true); drain();
 // A queued read stays singular; a failed result retains the canonical UID.
 artifact_rows.clear(); artifact_binds.clear();
 auto &offline=artifact_rows[900]; offline.type=ARTIFACT_MAJOR; offline.identity_state=artifact_identity_state::present;
 offline.canonical_item_uid=81000; offline.owned=true; offline.locType=ARTIFACT_ON_PC; offline.location=77; offline.timer=1;
 updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
 assert(offline_callbacks.size()==1);
 start_read(77,{});
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); // wrap cursor
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
 assert(offline_callbacks.size()==1);
 offline_callbacks.front()(nullptr); offline_callbacks.clear(); finish_read();
 assert(artifact_rows.at(900).owned && artifact_rows.at(900).canonical_item_uid==81000 && writes.empty());
 // Expiry follows the qualified boot source while its holder stays offline,
 // even when the legacy location is a room or a different player.
 artifact_payload_projection saved_holder={}; saved_holder.domain=artifact_payload_domain::player;
 saved_holder.item_uid=81000; saved_holder.payload_owner={item_owner_type::player,77,0};
 offline.canonical_payloads={saved_holder};
 for(const int stale_type : {ARTIFACT_ONGROUND,ARTIFACT_ON_PC}) {
  offline.locType=stale_type; offline.location=99;
  updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
  event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
  assert(offline_callbacks.size()==1 && offline.timer==1 && offline.location==99);
  offline_callbacks.front()(nullptr); offline_callbacks.clear();
 }
 // Failed construction keeps the boot repair locator. Accepted recovery retires
 // only player locators, and handoff/unload expiry follows the current player.
 saved_holder.row_id=1; saved_holder.vnum=900; saved_holder.owner_reference=77;
 saved_holder.payload_root_item_uid=saved_holder.item_uid;
 saved_holder.extra_flags_present=true; saved_holder.extra_flags=ITEM_ARTIFACT; saved_holder.quantity=1;
 saved_holder.custody_examined=saved_holder.custody_found=saved_holder.custody_owner_revision_found=true;
 saved_holder.custody={81000,81000,0,saved_holder.payload_owner,1,1,900,item_custody_state::active};
 auto world_source=saved_holder; world_source.domain=artifact_payload_domain::copyover_ground;
 offline.canonical_payloads={saved_holder,world_source};
 item_ownership_runtime_reset();
 auto *recovered=read_object_for_recovery(saved_holder); assert(recovered);
 extract_obj(recovered,FALSE);
 assert(offline.canonical_payloads.size()==2 && !offline.live_object);
 recovered=read_object_for_recovery(saved_holder); assert(recovered); obj_to_char(recovered,&owner);
 assert(offline.canonical_payloads.size()==1 &&
        offline.canonical_payloads[0].domain==artifact_payload_domain::copyover_ground);
 pc.pid=88; artifact_update_sql(recovered,'Y',1);
 assert(offline.location==88 && offline.timer==1 && artifact_is_canonical(recovered));
 extract_obj(recovered,FALSE);
 updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
 assert(offline_requested_pid==88 && offline_callbacks.size()==1 && !offline.live_object);
 auto recipient=saved_holder; recipient.owner_reference=88;
 recipient.payload_owner.id=recipient.custody.owner.id=88;
 recovered=read_object_for_recovery(recipient); assert(recovered); obj_to_char(recovered,&owner);
 offline_callbacks.front()(&owner); offline_callbacks.clear(); pc.pid=77;
 assert(!offline.live_object && offline.identity_state==artifact_identity_state::retired &&
        offline.canonical_item_uid==81000 && !object_list && !pool.objs_used);
 artifact_save_pulse(true); drain();
 // Boot and same-uptime unload expiry target the durable pet's player. The
 // callback saves the remaining pet equipment before releasing temporary pets.
 for(bool durable : {false,true}) {
 artifact_rows.clear(); artifact_binds.clear(); item_ownership_runtime_reset();
 auto pet_source=saved_holder;
 if(durable) {
 pet_source.domain=artifact_payload_domain::pet;
 pet_source.payload_owner={item_owner_type::pet,123,77};
 pet_source.owner_context=77; pet_source.owner_reference=123;
 pet_source.custody.owner=pet_source.payload_owner;
 }
 auto &pet_row=artifact_rows[900]; pet_row.type=ARTIFACT_MAJOR;
 pet_row.identity_state=artifact_identity_state::present; pet_row.canonical_item_uid=81000;
 // Qualified pet recovery must override a stale previous player's tracking,
 // including after placement retires the saved boot locator and the pet unloads.
 pet_row.owned=true; pet_row.locType=ARTIFACT_ON_PC; pet_row.location=99; pet_row.timer=1;
 pet_row.canonical_payloads={pet_source};
 char_data pet={}; npc_only_data pet_data={}; pet.only.npc=&pet_data;
 pet.specials.act=ACT_ISNPC; pet.in_room=NOWHERE; pet.player.name=const_cast<char *>("Pet");
 pet.durable_pet_uid=durable ? 123 : 0; pet.durable_pet_owner_pid=durable ? 77 : 0;
 follow_type follower={&pet,nullptr}; owner.followers=&follower;
 offline_pet=&pet; offline_pet_owner=&owner;
 for(int attempt=0;attempt<2;++attempt) {
  updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
  event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
  assert(offline_requested_pid==77 && offline_includes_pets && offline_callbacks.size()==1);
  auto *recovered_pet_item=read_object_for_recovery(pet_source); assert(recovered_pet_item);
  obj_to_char(recovered_pet_item,&pet);
  assert(pet_row.canonical_payloads.empty() && pet_row.offline_pet_owner_pid==77);
  if(!attempt) {
   player_load_items_discard(&pet);
   offline_callbacks.front()(nullptr);
  } else {
   auto *sibling=read_object(903,VIRTUAL); obj_to_char(sibling,&pet);
   inspect_pet_snapshot=true; offline_callbacks.front()(&owner); inspect_pet_snapshot=false;
   assert(!owner.followers && !pet.carrying && pet_row.identity_state==artifact_identity_state::retired);
  }
  offline_callbacks.clear();
 }
 offline_pet=offline_pet_owner=nullptr;
 artifact_save_pulse(true); drain(); assert(!object_list && !pool.objs_used);
 }
 // Qualified absence may clear obsolete timer tracking, preserving configured availability.
 artifact_rows.clear(); artifact_binds.clear();
 auto &absent=artifact_rows[900]; absent.type=ARTIFACT_MAJOR; absent.identity_state=artifact_identity_state::absent;
 absent.population_reason=artifact_population_reason::complete; absent.owned=true; absent.timer=1;
 updateArtis=false; event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr); updateArtis=true;
 event_artifact_check_poof_sql(nullptr,nullptr,nullptr,nullptr);
 assert(!artifact_rows.at(900).owned && !artifact_rows.at(900).canonical_item_uid && artifact_rows.at(900).identity_state==artifact_identity_state::absent);
 artifact_save_pulse(true); drain();
 auto *fresh=read_object_for_creation(900,VIRTUAL); assert(fresh); obj_to_room(fresh,0); extract_obj(fresh,FALSE);
 artifact_save_pulse(true); drain();
 assert(!object_list && !pool.objs_used && offline_callbacks.empty());
 std::cout<<"offline canonical target, timer renewal, nested retirement and independent expiry pages: PASS\n";
}
"""
source=source.replace("// RECOVERY_CASES",recovery_cases)
source=source.replace("// MAINTENANCE_CASES", r"""
void maintenance_inspection_cases() {
 assert(!object_list && !pool.objs_used && writes.empty());
 artifact_rows.clear(); artifact_binds.clear();
 auto &row=artifact_rows[900]; row.canonical_item_uid=70000; row.identity_state=artifact_identity_state::present;
 row.type=ARTIFACT_MAJOR; row.owned=true; row.locType=ARTIFACT_ON_PC; row.location=77; row.timer=time(nullptr)+3600;
 artifact_binds[900]={77,88};
 char_data staff={}; pc_only_data pc={}; staff.only.pc=&pc; staff.player.level=OVERLORD;
 const auto cursor=next_uid; const auto effects=procedures;
 char invalid[]="set 900 not-a-number"; arti_timer_sql(&staff,invalid);
 assert(next_uid==cursor && procedures==effects && !object_list && !pool.objs_used &&
        "timer argument inspection constructed a gameplay object");
 char valid[]="set 900 1"; const auto before=time(nullptr); arti_timer_sql(&staff,valid);
 assert(row.timer>=before+60 && row.timer<=time(nullptr)+60 && row.canonical_item_uid==70000 &&
        artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==88);
 assert(next_uid==cursor && procedures==effects && !object_list && !pool.objs_used);
 artifact_save_pulse(true); drain();
 const auto before_wrapped_vnum=row.timer;
 char wrapped_vnum[]="set 4294968196 10"; arti_timer_sql(&staff,wrapped_vnum);
 assert(row.timer==before_wrapped_vnum && writes.empty() && "overflowing vnum updated a different record");
 row.timer=time(nullptr)+3600;
 char enormous[]="add 900 2147483647"; arti_timer_sql(&staff,enormous);
 assert(row.timer<=time(nullptr)+ARTIFACT_BLOOD_DAYS*SECS_PER_REAL_DAY && row.timer>time(nullptr));
 artifact_save_pulse(true); drain();
 row.timer=INT64_MAX;
 char subtract[]="subtract 900 9223372036854775807"; const auto subtract_start=time(nullptr); arti_timer_sql(&staff,subtract);
 assert(row.timer>=subtract_start+60 && row.timer<=time(nullptr)+60);
 artifact_save_pulse(true); drain();
 row.timer=INT64_MIN;
 char cancel_extreme[]="add 900 153722867280912931"; const auto cancel_start=time(nullptr);
 arti_timer_sql(&staff,cancel_extreme);
 assert(row.timer>=cancel_start+60 && row.timer<=time(nullptr)+60 && "extreme addition saturated before accounting for its negative epoch");
 artifact_save_pulse(true); drain();
 row.timer=INT64_MIN;
 char repair[]="set +900 +2"; const auto repair_start=time(nullptr); arti_timer_sql(&staff,repair);
 assert(row.timer>=repair_start+120 && row.timer<=time(nullptr)+120);
 artifact_save_pulse(true); drain();
 const auto unchanged=row.timer;
 char overflow[]="set 900 9223372036854775808"; arti_timer_sql(&staff,overflow);
 char negative[]="add 900 -9223372036854775808"; arti_timer_sql(&staff,negative);
 char ordinary[]="set 901 1"; arti_timer_sql(&staff,ordinary);
 char missing[]="set 999 1"; arti_timer_sql(&staff,missing);
 assert(row.timer==unchanged && writes.empty() && next_uid==cursor && procedures==effects && !pool.objs_used);
 char invalid_poof[]="4294968196"; arti_poof_sql(&staff,invalid_poof);
 char swap_wrapped_source[]="4294968196 902"; arti_swap_sql(&staff,swap_wrapped_source);
 char swap_wrapped_target[]="900 4294968198"; arti_swap_sql(&staff,swap_wrapped_target);
 assert(offline_callbacks.empty() && next_uid==cursor && procedures==effects && !pool.objs_used && writes.empty());
 char swap_invalid[]="900 0"; arti_swap_sql(&staff,swap_invalid);
 assert(next_uid==cursor && procedures==effects && !pool.objs_used && writes.empty());
 // A poof request pins the UID before the asynchronous source read.
 row.locType=ARTIFACT_ON_PC; row.location=77; row.removed=false;
 char requested[]="900"; arti_poof_sql(&staff,requested); assert(offline_callbacks.size()==1);
 row.canonical_item_uid=70001;
 char_data owner={}; pc_only_data owner_pc={}; owner.only.pc=&owner_pc; owner_pc.pid=77;
 owner.player.name=const_cast<char *>("Offline"); owner.player.level=51; owner.specials.act=PLR_MORTAL; owner.in_room=NOWHERE;
 artifact_payload_projection restored={}; restored.domain=artifact_payload_domain::player;
 restored.row_id=1; restored.item_uid=restored.payload_root_item_uid=70001; restored.owner_reference=77;
 restored.payload_owner={item_owner_type::player,77,0}; restored.vnum=900;
 restored.extra_flags=ITEM_ARTIFACT; restored.extra_flags_present=true; restored.quantity=1;
 restored.custody_examined=restored.custody_found=restored.custody_owner_revision_found=true;
 restored.custody={70001,70001,0,restored.payload_owner,1,1,900,item_custody_state::active};
 auto *replacement=read_object_for_recovery(restored); assert(replacement); obj_to_char(replacement,&owner);
 const auto restored_effects=procedures;
 offline_callbacks.front()(&owner); offline_callbacks.clear();
 assert(row.canonical_item_uid==70001 && row.identity_state==artifact_identity_state::present && row.timer==unchanged &&
        artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==88 && writes.empty() &&
        procedures==restored_effects && !object_list && !pool.objs_used);
 // The live pointer is authoritative even when a same-vnum legacy alias is first.
 replacement=read_object_for_recovery(restored); assert(replacement); obj_to_char(replacement,&owner);
 auto *alias=read_object(0,REAL); assert(alias); alias->obj_uid=70002; obj_to_char(alias,&owner);
 const auto poof_cursor=next_uid; const auto poof_effects=procedures;
 char live_poof[]="900"; arti_poof_sql(&staff,live_poof);
 assert(row.canonical_item_uid==70001 && row.identity_state==artifact_identity_state::retired &&
        owner.carrying==alias && pool.objs_used==1 && next_uid==poof_cursor && procedures==poof_effects);
 alias->obj_uid=0; extract_obj(alias,FALSE); artifact_save_pulse(true); drain();
 row.identity_state=artifact_identity_state::present; row.canonical_item_uid=70001;
 row.owned=true; row.removed=false; row.timer=unchanged;
 // Effective saved artifact flags may promote an ordinary prototype.
 auto &promoted=artifact_rows[901]; promoted.canonical_item_uid=71000;
 promoted.identity_state=artifact_identity_state::present; promoted.owned=true;
 promoted.type=ARTIFACT_MAJOR; promoted.locType=ARTIFACT_ON_PC; promoted.location=77; promoted.timer=unchanged;
 char promoted_timer[]="set 901 1"; const auto promoted_start=time(nullptr); arti_timer_sql(&staff,promoted_timer);
 assert(promoted.timer>=promoted_start+60 && promoted.timer<=time(nullptr)+60 && promoted.canonical_item_uid==71000 &&
        next_uid==poof_cursor && procedures==poof_effects && !pool.objs_used);
 artifact_save_pulse(true); drain();
 row.identity_state=artifact_identity_state::unresolved; row.canonical_item_uid=0;
 char unverified[]="set 900 10"; arti_timer_sql(&staff,unverified);
 assert(row.timer==unchanged && writes.empty());
 row.identity_state=artifact_identity_state::absent; row.canonical_item_uid=0; row.owned=false;
 row.removed=false;
 char invalid_clear[]="4294968196"; arti_clear_sql(&staff,invalid_clear);
 assert(!row.removed && writes.empty());
 char clear[]="  +900  "; const auto clear_cursor=next_uid; const auto clear_effects=procedures;
 arti_clear_sql(&staff,clear);
 assert(row.identity_state==artifact_identity_state::absent && row.removed && !row.canonical_item_uid &&
        next_uid==clear_cursor && procedures==clear_effects && !pool.objs_used);
 artifact_save_pulse(true); drain();
 // Binding repair reads labels without allocating gameplay specimens.
 artifact_rows.clear(); artifact_binds.clear();
 for(int vnum : {900,901,999}) {
  artifact_rows[vnum]={true,ARTIFACT_ON_PC,77,100,ARTIFACT_MAJOR};
  artifact_rows[vnum].identity_state=artifact_identity_state::present;
  artifact_rows[vnum].canonical_item_uid=80000+vnum;
  artifact_binds[vnum]={55,66};
 }
 const auto fixit_uid=next_uid; const auto fixit_procedures=procedures;
 const auto fixit_time=time(nullptr); command_output.clear();
 arti_fixit_sql(&staff);
 assert(next_uid==fixit_uid && procedures==fixit_procedures && !pool.objs_used && !object_list &&
        "binding repair constructed a gameplay object for its label");
 assert(command_output.find("cached fixture artifact")!=std::string::npos && command_output.find("NULL")!=std::string::npos);
 for(int vnum : {900,901,999}) {
  assert(artifact_rows.at(vnum).canonical_item_uid==static_cast<uint64_t>(80000+vnum) &&
         artifact_rows.at(vnum).identity_state==artifact_identity_state::present &&
         artifact_rows.at(vnum).location==77 && artifact_binds.at(vnum).owner_pid==77 &&
         artifact_rows.at(vnum).timer>=fixit_time+ARTIFACT_BLOOD_DAYS*SECS_PER_REAL_DAY);
 }
 artifact_save_pulse(true); drain(); command_output.clear();
 arti_fixit_sql(&staff);
 assert(writes.empty() && next_uid==fixit_uid && procedures==fixit_procedures &&
        command_output.find("up to date")!=std::string::npos);
 artifact_rows.clear(); artifact_binds.clear();
 std::cout<<"cached maintenance inspection and bounded canonical timer editing: PASS\n";
}
""")
source=source.replace("// SWAP_CASES", r"""
void swap_admission_cases() {
 assert(!object_list && !pool.objs_used && writes.empty());
 artifact_rows.clear(); artifact_binds.clear();
 for(int vnum : {900,902}) {
  auto &row=artifact_rows[vnum]; row.identity_state=artifact_identity_state::absent;
  row.population_reason=artifact_population_reason::complete; row.type=ARTIFACT_MAJOR; row.removed=true;
 }
 auto *source=read_object_for_creation(900,VIRTUAL); assert(source); obj_to_room(source,0);
 auto *occupied=read_object_for_creation(902,VIRTUAL); assert(occupied); obj_to_room(occupied,0);
 auto &row=artifact_rows.at(900); row.owned=true; row.removed=false; row.locType=ARTIFACT_ONGROUND;
 row.location=2300; row.timer=time(nullptr)+3600; artifact_binds[900]={77,88};
 const auto source_uid=source->obj_uid; const auto occupied_uid=occupied->obj_uid;
 const auto source_timer=row.timer;
 artifact_save_pulse(true); drain();
 indexes[2].func.obj=periodic;
 char_data staff={}; pc_only_data pc={}; staff.only.pc=&pc; staff.player.level=OVERLORD;
 const auto effects=procedures; const auto population=pool.objs_used;
 char blocked[]="900 902"; arti_swap_sql(&staff,blocked);
 assert(procedures==effects && pool.objs_used==population &&
        "swap constructed or removed an already-present replacement");
 assert(artifact_rows.at(900).canonical_item_uid==source_uid && artifact_rows.at(900).live_object==source &&
        artifact_rows.at(900).timer==source_timer && artifact_binds.at(900).owner_pid==77 &&
        artifact_rows.at(902).canonical_item_uid==occupied_uid && artifact_rows.at(902).live_object==occupied && writes.empty());
 // A first same-vnum alias cannot choose the source or clear the survivor.
 extract_obj(occupied,TRUE); artifact_save_pulse(true); drain();
 const auto refused_uid=next_uid; const auto refused_effects=procedures;
 obj_from_room(source);
 char unlocated[]="900 902"; arti_swap_sql(&staff,unlocated);
 assert(next_uid==refused_uid && procedures==refused_effects && artifact_is_canonical(source) && writes.empty());
 obj_to_room(source,0);
 row.owned=false;
 char stopped[]="900 902"; arti_swap_sql(&staff,stopped);
 assert(next_uid==refused_uid && procedures==refused_effects && !artifact_rows.at(902).live_object && writes.empty());
 row.owned=true;
 const auto previous_target=artifact_rows.at(902);
 artifact_rows.at(902).identity_state=artifact_identity_state::unresolved; artifact_rows.at(902).canonical_item_uid=0;
 char unverified[]="900 902"; arti_swap_sql(&staff,unverified);
 assert(procedures==refused_effects && pool.objs_used==1 && artifact_is_canonical(source) && writes.empty());
 artifact_rows.at(902)=previous_target;
 // Unregistered legacy target bodies must also block replacement creation.
 for(const auto target_state : {artifact_identity_state::absent, artifact_identity_state::retired}) {
  auto &target_row=artifact_rows.at(902); target_row.identity_state=target_state;
  target_row.canonical_item_uid=target_state==artifact_identity_state::absent ? 0 : occupied_uid;
  auto *legacy_target=read_object(902,VIRTUAL); assert(legacy_target && !artifact_is_canonical(legacy_target));
  const auto uid_cursor=next_uid; const auto creation_effects=procedures; const auto live_count=pool.objs_used;
  char duplicate_target[]="900 902"; arti_swap_sql(&staff,duplicate_target);
  assert(next_uid==uid_cursor && procedures==creation_effects && pool.objs_used==live_count &&
         artifact_rows.at(900).live_object==source && artifact_rows.at(900).canonical_item_uid==source_uid &&
         artifact_rows.at(900).timer==source_timer && !target_row.live_object && writes.empty());
  extract_obj(legacy_target,FALSE);
 }
 artifact_rows.at(902)=previous_target;
 drop_swap_artifact_flag=true;
 char lost_flag[]="900 902"; arti_swap_sql(&staff,lost_flag); drop_swap_artifact_flag=false;
 assert(pool.objs_used==1 && artifact_is_canonical(source) &&
        artifact_rows.at(902).canonical_item_uid==occupied_uid &&
        artifact_rows.at(902).identity_state==artifact_identity_state::retired &&
        artifact_rows.at(902).pending==artifact_pending::none && writes.empty());
 auto *alias=read_object(0,REAL); assert(alias); alias->obj_uid=99900; obj_to_room(alias,0);
 char allowed[]="900 902"; renew_swap_source=true; arti_swap_sql(&staff,allowed); renew_swap_source=false;
 auto &target=artifact_rows.at(902); auto *replacement=target.live_object;
 assert(replacement && artifact_is_canonical(replacement) && replacement->obj_uid!=occupied_uid &&
        target.timer==source_timer+60 && target.owned && OBJ_ROOM(replacement) && replacement->loc.room==0);
 assert(artifact_rows.at(900).canonical_item_uid==source_uid && artifact_rows.at(900).identity_state==artifact_identity_state::retired &&
        !artifact_binds.at(900).owner_pid && pool.objs_used==2 && OBJ_ROOM(alias) && alias->obj_uid==99900);
 alias->obj_uid=0; extract_obj(alias,FALSE); extract_obj(replacement,TRUE); artifact_save_pulse(true); drain();
 // Existing carried, worn, nested, NPC and corpse locations still use the same finisher.
 char_data owner={}; pc_only_data owner_pc={}; npc_only_data npc={};
 owner.only.pc=&owner_pc; owner_pc.pid=77; owner.player.name=const_cast<char *>("Offline");
 owner.player.level=51; owner.specials.act=PLR_MORTAL; owner.in_room=NOWHERE;
 for(int location=0; location<5; ++location) {
  P_obj parent=nullptr;
  if(location==3) { owner.only.npc=&npc; owner.specials.act=ACT_ISNPC; }
  else { owner.only.pc=&owner_pc; owner.specials.act=PLR_MORTAL; }
  source=read_object_for_creation(900,VIRTUAL); assert(source);
  if(location==0 || location==3) obj_to_char(source,&owner);
  else if(location==1) equip_char(&owner,source,0,TRUE);
  else {
   parent=read_object_for_creation(903,VIRTUAL); assert(parent);
   if(location==4) { parent->type=ITEM_CORPSE; parent->value[CORPSE_FLAGS]=PC_CORPSE; obj_to_room(parent,0); }
   else obj_to_char(parent,&owner);
   obj_to_obj(source,parent);
  }
  auto &from=artifact_rows.at(900); from.owned=true; from.removed=false; from.timer=source_timer;
  from.locType=location==4 ? ARTIFACT_ONCORPSE : location==3 ? ARTIFACT_ON_NPC : ARTIFACT_ON_PC;
  from.location=77;
  P_obj child=nullptr;
  if(location==2) {
   source->type=ITEM_CONTAINER; source->value[0]=1000;
   child=read_object_for_creation(901,VIRTUAL); assert(child); child->value[0]=123; obj_to_obj(child,source);
  }
  artifact_binds[900]={77,88}; artifact_save_pulse(true); drain();
  const auto original_uid=source->obj_uid; const auto original_population=pool.objs_used;
  if(location==1) {
   pending_actions[source]=3; // active and passive actions referencing the worn source
   assert(unequip_char(&owner,0,FALSE)==source && !pending_actions.contains(source));
   equip_char(&owner,source,0,TRUE); pending_actions[source]=3;
  }
  for(int fault : {1,2,3}) {
   const auto before_target_uid=artifact_rows.at(902).canonical_item_uid;
   const auto before_links=removed_wear_links; const auto before_floor=removed_floor_uids.size();
   const auto before_saves=offline_saves; const auto before_corpses=corpse_saves;
   swap_placement_fault=fault;
   char refused[]="900 902"; arti_swap_sql(&staff,refused);
   swap_placement_fault=0;
   if(location==1) assert(pending_actions.contains(source) && pending_actions.at(source)==3);
   assert(!rooms[1].contents && "failed redirection left a live object on the alternate floor");
   assert(artifact_rows.at(900).live_object==source && artifact_rows.at(900).canonical_item_uid==original_uid &&
          artifact_rows.at(900).identity_state==artifact_identity_state::present && artifact_is_canonical(source) &&
          artifact_rows.at(900).timer==source_timer && artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==88 &&
          "failed placement retired or changed the original artifact");
   if(location==0 || location==3) assert(OBJ_CARRIED(source) && source->loc.carrying==&owner);
   else if(location==1) assert(owner.equipment[0]==source && OBJ_WORN(source) && source->loc.wearing==&owner);
   else assert(OBJ_INSIDE(source) && source->loc.inside==parent);
   if(child) assert(source->contains==child && child->value[0]==123 && child->loc.inside==source);
   assert(artifact_rows.at(902).canonical_item_uid==before_target_uid && !artifact_rows.at(902).live_object &&
          artifact_rows.at(902).pending==artifact_pending::none && pool.objs_used==original_population &&
          removed_wear_links==before_links && offline_saves==before_saves && corpse_saves==before_corpses && writes.empty());
   assert(artifact_save_pulse(false)==0);
   for(size_t index=before_floor; index<removed_floor_uids.size(); ++index) assert(removed_floor_uids[index]!=original_uid);
  }
  char swap[]="900 902"; arti_swap_sql(&staff,swap);
  assert(!pending_actions.contains(source)); // committed replacement cancels old-source actions
  replacement=artifact_rows.at(902).live_object;
  assert(replacement && artifact_is_canonical(replacement) && artifact_rows.at(902).timer==source_timer);
  if(location==0 || location==3) assert(OBJ_CARRIED(replacement) && replacement->loc.carrying==&owner);
  else if(location==1) assert(owner.equipment[0]==replacement && OBJ_WORN(replacement));
  else assert(OBJ_INSIDE(replacement) && replacement->loc.inside==parent);
  extract_obj(replacement,TRUE); if(parent) extract_obj(parent,FALSE);
  artifact_save_pulse(true); drain(); assert(!object_list && !pool.objs_used);
 }
 owner.only.pc=&owner_pc; owner.specials.act=PLR_MORTAL;
 // A delayed request cannot substitute a later physical UID of the same artifact.
 auto &offline=artifact_rows.at(900); offline.canonical_item_uid=80000;
 offline.identity_state=artifact_identity_state::present; offline.owned=true; offline.removed=false;
 offline.locType=ARTIFACT_ON_PC; offline.location=77; offline.timer=source_timer;
 artifact_binds[900]={77,88};
 const auto request_uid=next_uid; const auto request_effects=procedures;
 char requested[]="900 902"; arti_swap_sql(&staff,requested);
 assert(offline_callbacks.size()==1 && next_uid==request_uid && procedures==request_effects && !pool.objs_used);
 offline.canonical_item_uid=80001;
 artifact_payload_projection restored={}; restored.domain=artifact_payload_domain::player;
 restored.row_id=1; restored.item_uid=restored.payload_root_item_uid=80001; restored.owner_reference=77;
 restored.payload_owner={item_owner_type::player,77,0}; restored.vnum=900;
 restored.extra_flags=ITEM_ARTIFACT; restored.extra_flags_present=true; restored.quantity=1;
 restored.custody_examined=restored.custody_found=restored.custody_owner_revision_found=true;
 restored.custody={80001,80001,0,restored.payload_owner,1,1,900,item_custody_state::active};
 source=read_object_for_recovery(restored); assert(source); obj_to_char(source,&owner);
 const auto restored_effects=procedures;
 offline_callbacks.front()(&owner); offline_callbacks.clear();
 assert(offline.canonical_item_uid==80001 && offline.identity_state==artifact_identity_state::present && offline.timer==source_timer &&
        artifact_binds.at(900).owner_pid==77 && procedures==restored_effects && !object_list && !pool.objs_used && writes.empty());
 // Staging rollback must precede discarding a temporary graph, so no saved live pointer dangles.
 char failed_placement[]="900 902"; arti_swap_sql(&staff,failed_placement); assert(offline_callbacks.size()==1);
 source=read_object_for_recovery(restored); assert(source); obj_to_char(source,&owner);
 swap_placement_fault=2; offline_callbacks.front()(&owner); swap_placement_fault=0; offline_callbacks.clear();
 assert(artifact_rows.at(900).canonical_item_uid==80001 && !artifact_rows.at(900).live_object &&
        artifact_rows.at(900).identity_state==artifact_identity_state::present && artifact_rows.at(900).timer==source_timer &&
        artifact_binds.at(900).owner_pid==77 && !object_list && !pool.objs_used && writes.empty());
 // Refused snapshots restore source identity before discarding the temporary graph.
 inspect_swap_snapshot=true;
 for(int refused_location=0;refused_location<4;++refused_location) {
  char retry[]="900 902"; arti_swap_sql(&staff,retry); assert(offline_callbacks.size()==1);
  source=read_object_for_recovery(restored); assert(source);
  if(refused_location==0 || refused_location==3) obj_to_char(source,&owner);
  else if(refused_location==1) equip_char(&owner,source,0,TRUE);
  else {
   auto *bag=read_object_for_creation(903,VIRTUAL); assert(bag); bag->value[0]=1000;
   obj_to_char(bag,&owner); obj_to_obj(source,bag);
  }
  if(refused_location==3) source->extra2_flags|=ITEM2_CRUMBLELOOT;
  const auto releases=offline_released;
  const auto links_before=removed_wear_links_by_uid[80001];
  const auto target_before_refusal=artifact_rows.at(902);
  command_output.clear();
  offline_save_allowed=false; offline_callbacks.front()(&owner); offline_save_allowed=true; offline_callbacks.clear();
  assert(offline_released==releases+1 && !object_list && !pool.objs_used &&
         artifact_rows.at(900).canonical_item_uid==80001 && artifact_rows.at(900).identity_state==artifact_identity_state::present &&
         !artifact_rows.at(900).live_object && artifact_rows.at(900).timer==source_timer &&
         artifact_binds.at(900).owner_pid==77 && artifact_binds.at(900).timer==88 &&
         artifact_rows.at(902).canonical_item_uid==target_before_refusal.canonical_item_uid &&
         artifact_rows.at(902).identity_state==target_before_refusal.identity_state &&
         !artifact_rows.at(902).live_object && writes.empty() && !artifact_save_pulse(false) && removed_wear_links_by_uid[80001]==links_before);
  assert(command_output.find("original retained")!=std::string::npos && command_output.find("swapped with")==std::string::npos);
 }
 // The unchanged durable source remains admissible when snapshot capture recovers.
 char admitted_retry[]="900 902"; arti_swap_sql(&staff,admitted_retry); assert(offline_callbacks.size()==1);
 source=read_object_for_recovery(restored); assert(source); obj_to_char(source,&owner);
 offline_callbacks.front()(&owner); offline_callbacks.clear(); inspect_swap_snapshot=false;
 assert(!object_list && !pool.objs_used && artifact_rows.at(900).identity_state==artifact_identity_state::retired &&
        artifact_rows.at(902).identity_state==artifact_identity_state::present && artifact_rows.at(902).timer==source_timer);
 artifact_save_pulse(true); drain();
 // A saved artifact on an ordinary prototype is eligible through its actual UID/flags.
 artifact_rows.clear(); artifact_binds.clear();
 auto &empty_target=artifact_rows[902]; empty_target.identity_state=artifact_identity_state::absent;
 empty_target.population_reason=artifact_population_reason::complete; empty_target.type=ARTIFACT_MAJOR; empty_target.removed=true;
 auto &promoted=artifact_rows[901]; promoted.canonical_item_uid=81000;
 promoted.identity_state=artifact_identity_state::present; promoted.owned=true;
 promoted.type=ARTIFACT_MAJOR; promoted.locType=ARTIFACT_ON_PC; promoted.location=77; promoted.timer=source_timer;
 auto saved_promoted=restored; saved_promoted.vnum=901;
 saved_promoted.item_uid=saved_promoted.payload_root_item_uid=81000;
 saved_promoted.custody={81000,81000,0,saved_promoted.payload_owner,1,1,901,item_custody_state::active};
 source=read_object_for_recovery(saved_promoted); assert(source); obj_to_char(source,&owner);
 char promoted_swap[]="901 902"; arti_swap_sql(&staff,promoted_swap);
 replacement=artifact_rows.at(902).live_object;
 assert(replacement && artifact_is_canonical(replacement) && artifact_rows.at(902).timer==source_timer &&
        artifact_rows.at(901).canonical_item_uid==81000 && artifact_rows.at(901).identity_state==artifact_identity_state::retired);
 extract_obj(replacement,TRUE); artifact_save_pulse(true); drain();
 assert(!object_list && !pool.objs_used && offline_callbacks.empty());
 std::cout<<"canonical swap admission and UID-pinned callbacks: PASS\n";
}
""")
source=source.replace("// MONOLITH_CASES", r"""
void artifact_monolith_update(P_obj) {}
P_obj get_obj_in_list_vis(P_char,const char *,P_obj list,bool) { return list; }
""" + extract_function("specs.object.c", "int artifact_monolith(P_obj monolith, P_char ch, int cmd, char *arg)") + r"""
void monolith_cases() {
 assert(!object_list && !pool.objs_used);
 booting=true;
 assert(artifacts_stage_population({},{{900,ITEM_ARTIFACT},{901,0},{902,ITEM_ARTIFACT}},true));
 booting=false; artifact_save_pulse(true); drain();
 char_data owner={}; pc_only_data pc={}; owner.only.pc=&pc; pc.pid=55;
 owner.player.level=51; owner.in_room=0;
 auto *first=read_object_for_creation(900,VIRTUAL);
 auto *second=read_object_for_creation(902,VIRTUAL);
 auto *copy=read_object(900,VIRTUAL); assert(first && second && copy);
 equip_char(&owner,first,0,0); equip_char(&owner,second,1,0);
 artifact_update_location_sql(first); artifact_update_location_sql(second);
 const time_t initial=time(nullptr)+100;
 artifact_rows.at(900).timer=initial; artifact_rows.at(902).timer=initial;
 artifact_save_pulse(true); drain();
 copy->loc_p=LOC_WORN; copy->loc.wearing=&owner;
 obj_data monolith={}; monolith.R_num=3; monolith.loc_p=LOC_ROOM; monolith.loc.room=0;
 monolith.value[0]=5; monolith.value[1]=CMD_SCRATCH; rooms[0].contents=&monolith;
 char argument[]="monolith";
 const auto use=[&]() { command_output.clear(); assert(artifact_monolith(&monolith,&owner,CMD_SCRATCH,argument)); };
 owner.equipment[0]=copy; owner.equipment[1]=nullptr;
 use(); assert(monolith.value[0]==5 && artifact_rows.at(900).timer==initial &&
  command_output.find("satisfaction")==std::string::npos && "rejected-only equipment consumed a monolith charge");
 owner.equipment[0]=first; owner.equipment[1]=second; owner.equipment[2]=copy;
 use(); assert(monolith.value[0]==4 && artifact_rows.at(900).timer==initial+3600 &&
  artifact_rows.at(902).timer==initial+3600 &&
  command_output=="&+RYou feel a sense of satisfaction from above.&n\r\n");
 // Repeating a canonical pointer in another slot must not divide or apply twice.
 owner.equipment[2]=first;
 use(); assert(monolith.value[0]==3 && artifact_rows.at(900).timer==initial+7200 &&
  artifact_rows.at(902).timer==initial+7200 &&
  command_output=="&+RYou feel a sense of satisfaction from above.&n\r\n");
 owner.equipment[1]=nullptr; owner.equipment[2]=nullptr;
 use(); assert(monolith.value[0]==2 && artifact_rows.at(900).timer==initial+14400 &&
  command_output=="&+RYou feel a sense of satisfaction from above.&n\r\n");
 owner.player.level=62; use(); assert(monolith.value[0]==2 && artifact_rows.at(900).timer==initial+14400 &&
  command_output.find("satisfaction")==std::string::npos); owner.player.level=51;
 // Stale tracking repairs from the live wearer before the monolith feeds it. The
 // repair is an arrival, and 902 is tracked on the same holder as a second major,
 // so it starts the loot grace once; the feeds above, which move nothing, stayed silent.
 artifact_rows.at(900).location=77; use(); assert(monolith.value[0]==1 &&
  artifact_rows.at(900).location==55 && artifact_rows.at(900).timer==initial+21600 &&
  command_output=="&+RYou carry two artifacts of the same type. Give one away or drop one "
   "within 10 minutes, or the newer one falls to the ground. Until then you cannot wear either.&n\r\n"
   "&+RYou feel a sense of satisfaction from above.&n\r\n");
 monolith.value[0]=0; use(); assert(artifact_rows.at(900).timer==initial+21600 &&
  command_output.find("satisfaction")==std::string::npos);
 // Clamping an over-cap artifact keeps its negative feedback, without a false positive.
 monolith.value[0]=1; artifact_rows.at(900).timer=time(nullptr)+ARTIFACT_BLOOD_DAYS*SECS_PER_REAL_DAY+120;
 use(); assert(monolith.value[0]==0 && command_output.find("satisfaction")==std::string::npos &&
  command_output.find("distant cry")!=std::string::npos);
 rooms[0].contents=nullptr; owner.equipment[0]=nullptr;
 for(auto *object : {first,second,copy}) { object->loc_p=LOC_NOWHERE; object->loc.room=NOWHERE; extract_obj(object,FALSE); }
 artifact_save_pulse(true); drain();
 assert(!object_list && !pool.objs_used);
 std::cout<<"actual monolith: canonical recipients, charge admission, equal feeds and one feedback: PASS\n";
}
""")
studio=(ROOT/"src/mob/studioproc.c").read_text()
studio_actions=studio[studio.index("case SP_A_OLOAD:"):studio.index("case SP_A_TRANSFER:")]
studio_actor_context=(extract_function("studioproc.c","struct sp_ctx")+";\n"+
 extract_function("utility.c","int char_in_list(const P_char ch)")+"\n"+
 extract_function("studioproc.c","static void sp_revalidate_actor("))
source=source.replace("// STUDIO_CASES", studio_actor_context+"\n"+r"""
void run_studio_factory(bool give,int vnum,P_char actor) {
 struct { int num; } action={vnum}; auto *a=&action;
 P_obj o=nullptr; const int room=actor->in_room;
 sp_ctx context={}; context.actor=actor; auto *cx=&context;
 const uint64_t actor_id=actor->runtime_id, removal_before=character_removal_generation;
 const bool actor_was_alive=IS_ALIVE(actor);
 switch(give ? SP_A_GIVE : SP_A_OLOAD) {
"""+studio_actions+r"""
 }
}
void studio_cases() {
 for(bool give : {false,true}) {
  assert(!object_list && !pool.objs_used);
  booting=true; assert(artifacts_stage_population({},{{900,ITEM_ARTIFACT},{901,0},{902,ITEM_ARTIFACT}},true));
  booting=false; artifact_save_pulse(true); drain();
  char_data owner={}; pc_only_data pc={}; owner.only.pc=&pc; pc.pid=55; owner.player.level=51; owner.in_room=0;
  const auto before=procedures; const auto messages=studio_feedback;
  run_studio_factory(give,900,&owner); run_studio_factory(give,900,&owner);
  assert(pool.objs_used==1 && procedures==before+1 && "Studio load/give constructed another physical artifact");
  assert(studio_feedback==messages+(give ? 2 : 0));
  auto *first=object_list; assert(artifact_is_canonical(first));
  assert(give ? (OBJ_CARRIED(first) && first->loc.carrying==&owner) : (OBJ_ROOM(first) && first->loc.room==0));
  extract_obj(first,TRUE); artifact_save_pulse(true); drain();
  run_studio_factory(give,901,&owner); run_studio_factory(give,901,&owner);
  assert(pool.objs_used==2 && object_list && object_list->next);
  while(object_list) extract_obj(object_list,FALSE);
  assert(!pool.objs_used && !owner.carrying && !rooms[0].contents);
  const auto failed_messages=studio_feedback;
  for(int fault : {1,3}) {
   const auto previous_uid=artifact_rows.at(902).canonical_item_uid;
   const auto previous_state=artifact_rows.at(902).identity_state;
   swap_placement_fault=fault; run_studio_factory(give,902,&owner); swap_placement_fault=0;
   assert(!pool.objs_used && !object_list && writes.empty() &&
          artifact_rows.at(902).canonical_item_uid==previous_uid &&
          artifact_rows.at(902).identity_state==previous_state &&
          artifact_rows.at(902).pending==artifact_pending::none && studio_feedback==failed_messages);
  }
  // A legitimate redirect stays in the world without claiming it reached the actor.
  swap_placement_fault=2; run_studio_factory(give,902,&owner); swap_placement_fault=0;
  assert(pool.objs_used==1 && object_list && OBJ_ROOM(object_list) && object_list->loc.room==1 &&
         artifact_is_canonical(object_list) && !owner.carrying && studio_feedback==failed_messages);
  extract_obj(object_list,TRUE); artifact_save_pulse(true); drain();
 }
 std::cout<<"actual Studio load/give actions: singular artifact and ordinary-object controls: PASS\n";
}
""")
source=source.replace("// TRANSFORMATION_CASES", r"""
void mobsay(P_char,const char *) {}
static char_data transformed_mob;
static npc_only_data transformed_data;
static P_char transformation_source;
static size_t transformation_loads=0, transformation_removals=0;
static bool transformation_load_fails=false, transformed_live=false;
static int transformation_room_failure=0;
bool isname(const char *name,const char *keys) { return name && keys && !strcmp(name,keys); }
P_char read_mobile(int vnum,int) {
 assert(vnum==142213); ++transformation_loads;
 if(transformation_load_fails) return nullptr;
 transformed_mob={}; transformed_data={}; transformed_mob.only.npc=&transformed_data;
 transformed_mob.specials.act=ACT_ISNPC; transformed_mob.specials.position=STAT_NORMAL;
 transformed_mob.runtime_id=876543; transformed_mob.in_room=NOWHERE; transformed_live=true;
 return &transformed_mob;
}
bool char_to_room(P_char ch,int room,int) {
 assert(ch==&transformed_mob);
 if(transformation_room_failure) { if(transformation_room_failure==2) transformed_live=false; return false; }
 ch->in_room=room; return true;
}
P_char find_character_by_runtime_id(uint64_t id) { return transformed_live && id==transformed_mob.runtime_id ? &transformed_mob : nullptr; }
void extract_char(P_char ch) {
 if(ch==offline_pet) { assert(!ch->carrying); offline_pet_owner->followers=nullptr; return; }
 if(IS_PC(ch)) { terminal_item_cleanup(ch); return; }
 if(ch==transformation_source) ++transformation_removals;
 else { assert(ch==&transformed_mob && transformed_live && !ch->carrying); transformed_live=false; }
}
"""+extract_function("specs.mobile.c","int fooquest_mob(P_char ch, P_char pl, int cmd, char *arg)")+r"""
void transformation_cases() {
 indexes[0].virtual_number=21; indexes[2].virtual_number=22;
 for(bool evil : {false,true}) {
  assert(!object_list && !pool.objs_used);
  booting=true; assert(artifacts_stage_population({},{{21,ITEM_ARTIFACT},{22,ITEM_ARTIFACT}},true));
  booting=false; artifact_save_pulse(true); drain();
  char_data source={},staff={}; npc_only_data npc={}; pc_only_data pc={};
  source.only.npc=&npc; source.specials.act=ACT_ISNPC; source.specials.position=STAT_NORMAL;
  source.player.racewar=evil ? RACEWAR_EVIL : RACEWAR_GOOD; source.in_room=0;
  staff.only.pc=&pc; staff.player.level=62; transformation_source=&source;
  transformation_loads=transformation_removals=0;
  const int vnum=evil ? 21 : 22; char argument[]="transform";
  auto *existing=read_object_for_creation(vnum,VIRTUAL); assert(existing); obj_to_room(existing,0);
  assert(fooquest_mob(&source,&staff,CMD_USE,argument));
  assert(pool.objs_used==1 && transformation_loads==0 && transformation_removals==0 &&
         artifact_is_canonical(existing) && "quest transformation duplicated an artifact or replaced its source after refusal");
  extract_obj(existing,TRUE); artifact_save_pulse(true); drain();
  const auto prior_uid=artifact_rows.at(vnum).canonical_item_uid;
  const auto prior_state=artifact_rows.at(vnum).identity_state;
  transformation_load_fails=true;
  fooquest_mob(&source,&staff,CMD_USE,argument);
  transformation_load_fails=false;
  assert(!object_list && !pool.objs_used && !transformation_removals &&
         artifact_rows.at(vnum).canonical_item_uid==prior_uid && artifact_rows.at(vnum).identity_state==prior_state);
  for(int failure : {1,2}) {
   transformation_room_failure=failure;
   fooquest_mob(&source,&staff,CMD_USE,argument);
   transformation_room_failure=0;
   assert(!object_list && !pool.objs_used && !transformed_live && !transformation_removals &&
          artifact_rows.at(vnum).canonical_item_uid==prior_uid && artifact_rows.at(vnum).identity_state==prior_state);
  }
  assert(fooquest_mob(&source,&staff,CMD_USE,argument));
  assert(pool.objs_used==1 && transformed_live && transformation_removals==1 &&
         object_list && artifact_is_canonical(object_list) && OBJ_CARRIED(object_list) &&
         object_list->loc.carrying==&transformed_mob);
  extract_obj(object_list,TRUE); extract_char(&transformed_mob); artifact_save_pulse(true); drain();
 }
 indexes[0].virtual_number=900; indexes[2].virtual_number=902;
 std::cout<<"actual quest transformation: duplicate refusal, rollback and both alignment artifacts: PASS\n";
}
""")
source=source.replace("// CORPSE_BIND_CASES", extract_function("actobj.c", "struct coin_get_submission_options")+";\n"+r"""
static bool item_get_rejected=false, item_get_ack_publication=false;
static bool take_coins(P_char,P_obj,P_obj,int,const coin_get_submission_options &) { return false; }
static void report_coin_get_rejection(P_char,P_obj) {}
static bool do_get_finalize_container_item(P_char,P_obj,P_obj,int &total,bool &found,const char *) {
 ++total; found=true; return true;
}
static void do_get_log_container_artifact_pickup(P_char,P_char,P_obj,P_obj) {}
static void *corpse_bulk_get(P_char,uint64_t) { return nullptr; }
void CharWait(P_char,int) {}
"""+extract_function("actobj.c", "static void\ndo_get_finalize_container_success(")+r"""
void corpse_bind_cases() {
 artifact_rows.clear(); artifact_binds.clear(); writes.clear();
 artifact_rows[900].identity_state=artifact_identity_state::absent;
 artifact_rows.at(900).population_reason=artifact_population_reason::complete;
 char_data owner={}; pc_only_data pc={}; owner.only.pc=&pc; pc.pid=77;
 owner.player.name=const_cast<char *>("Looter"); owner.player.level=51;
 owner.player.racewar=1; owner.specials.act=PLR_MORTAL; owner.in_room=0;
 auto *canonical=read_object_for_creation(900,VIRTUAL); assert(canonical); obj_to_char(canonical,&owner);
 auto *alias=read_object(0,REAL); assert(alias); obj_to_char(alias,&owner);
 artifact_save_pulse(true); drain(); writes.clear();
 auto &row=artifact_rows.at(900); row.timer=time(nullptr)+60;
 artifact_binds[900]={88,123};
 obj_data corpse={}; corpse.type=ITEM_CORPSE; corpse.value[5]=2;
 int total=0; bool found=false;
 const auto timer=row.timer;
 do_get_finalize_container_success(&owner,&owner,&corpse,alias,total,found,true,"fixture");
 assert(total==1 && found && artifact_binds.at(900).owner_pid==88 &&
        artifact_binds.at(900).timer==123 && row.timer==timer && writes.empty());
 corpse.value[5]=owner.player.racewar;
 do_get_finalize_container_success(&owner,&owner,&corpse,canonical,total,found,true,"fixture");
 assert(artifact_binds.at(900).owner_pid==88 && row.timer==timer && writes.empty());
 corpse.value[5]=2;
 do_get_finalize_container_success(&owner,&owner,&corpse,canonical,total,found,true,"fixture");
 assert(total==3 && artifact_binds.at(900).owner_pid==-1 && artifact_binds.at(900).timer>=timer-60 &&
        row.timer>timer && !writes.empty());
 alias->obj_uid=0; extract_obj(alias,FALSE); extract_obj(canonical,TRUE);
 artifact_save_pulse(true); drain();
 assert(!object_list && !pool.objs_used);
 std::cout<<"actual corpse-loot binding preserves noncanonical souls and canonical controls: PASS\n";
}
""")
with tempfile.TemporaryDirectory(prefix="artifact-creation-",dir=output) as directory:
 cpp=Path(directory)/"creation.cpp"; binary=Path(directory)/"creation"; cpp.write_text(source)
 subprocess.run(["g++","-std=c++20","-Wall","-Wextra","-Werror","-Isrc",'-I/usr/include/mysql',"-ffunction-sections","-fdata-sections","-fsanitize=address,undefined",
  "-fno-sanitize-recover=all","-fno-omit-frame-pointer",str(cpp),"src/guild/artifact_population.c",
  "src/item/named_set_origin.c","src/item/random_equipment_tables.c","src/item/item_transfer_command.c","src/item/item_ownership_runtime.c","src/guild/artifact_guild_state.c",
  "src/guild/artifact_guild_command.c","src/persistence/critical_command.c","src/core/safe_format.c","src/player/player_load_topology.c","src/combat/trap_legacy.c",str(HARNESS_STUBS),"-Wl,--gc-sections","-lmysqlclient","-lcrypto","-pthread",
  "src/player/player_load_pipeline.c","src/persistence/persistence_observability.c",
  "-o",str(binary)],cwd=ROOT,check=True)
 subprocess.run([str(binary)],cwd=ROOT,check=True,timeout=30)
