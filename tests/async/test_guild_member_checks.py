#!/usr/bin/env python3
"""Society commands only reach the caller's own guild and, where ranks matter, lower ranks.

Runs the production do_society and Guild methods. The rules are the ones the SOCIETY and
"SOCIETY EXAMPLES" help pages describe.
"""
import os
from pathlib import Path
import subprocess
import tempfile

from _paths import ROOT, HARNESS_STUBS, extract_function, source

fixture = r'''
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>
#include "core/prototypes.h"
#include "core/utils.h"
#include "core/files.h"
#include "guild/assocs.h"
#include "guild/guildhall.h"
P_index mob_index = nullptr;
static std::string sent;
static std::map<std::string, P_char> visible, online;
static std::map<std::string, int> stubbed;
P_Guild get_guild_from_id(int) { return nullptr; }
Guild::Guild() {
 id_number=0; racewar=0; bits=0; member_count=0;
 prestige=construction=platinum=gold=silver=copper=0; frags={};
 strcpy(name,"Fixture"); members=nullptr;
 for(int i=0;i<ASC_NUM_RANKS;++i) strcpy(titles[i],"Rank");
}
Guild::~Guild() { while(members) { P_member m=members; members=m->next; delete m; } }
bool Guild::save() { return true; }
void Guild::frag_remove(P_char) {}
void Guild::update_member(P_char) {}
void Guild::display(P_char) { ++stubbed["display"]; }
void Guild::apply(P_char, P_char) { ++stubbed["apply"]; }
void Guild::challenge(P_char, P_char) { ++stubbed["challenge"]; }
void Guild::deposit(P_char, int, int, int, int) { ++stubbed["deposit"]; }
void Guild::enroll(P_char, P_char) { ++stubbed["enroll"]; }
void Guild::home(P_char) { ++stubbed["home"]; }
void Guild::ledger(P_char, char *) { ++stubbed["ledger"]; }
void Guild::name_title(P_char, char *) { ++stubbed["name"]; }
void Guild::ostracize(P_char, char *) { ++stubbed["ostracize"]; }
void Guild::withdraw(P_char, int, int, int, int) { ++stubbed["withdraw"]; }
Guildhall *Guildhall::find_by_vnum(int) { return nullptr; }
P_char get_char_vis(P_char, const char *name) {
 std::string key=name; if(!key.empty()) key[0]=toupper(key[0]);
 auto found=visible.find(key); return found==visible.end() ? nullptr : found->second;
}
P_char get_char_online(char *name, bool include_linkdead=TRUE);
P_char get_char_online(char *name, bool) {
 auto found=online.find(name); return found==online.end() ? nullptr : found->second;
}
int test_atm_present(P_char) { return true; }
int get_property(const char *, int value) { return value; }
void send_to_char(const char *text, P_char) { sent+=text; }
void send_to_char_f(P_char, const char *format, ...) {
 char buffer[4096]; va_list args; va_start(args,format);
 vsnprintf(buffer,sizeof(buffer),format,args); va_end(args); sent+=buffer;
}
void act(const char *text, int, P_char, P_obj, void *, int) { sent+=text; sent+='\n'; }
void debug(const char *, ...) {}
void clear_title(P_char ch) { free(GET_TITLE(ch)); GET_TITLE(ch)=nullptr; }
char *str_dup(const char *text) { return strdup(text); }
char *coin_stringv(int, int) { return const_cast<char *>("coins"); }
int writeCharacter(P_char, int, int) { return 1; }
// FUNCTIONS
struct Player {
 char_data ch{}; pc_only_data pc{}; std::string name;
 Player(const char *who, Guild *guild, unsigned int rank, bool listed=true) : name(who) {
  ch.only.pc=&pc; ch.player.name=name.data(); ch.player.level=50;
  GET_ASSOC(&ch)=guild; GET_A_BITS(&ch)=rank; SET_MEMBER(GET_A_BITS(&ch));
  visible[name]=online[name]=&ch;
  if(listed && guild) add(guild);
 }
 ~Player() { clear_title(&ch); visible.erase(name); online.erase(name); }
 void add(Guild *guild);
 unsigned int rank() { return A_GET_RANK(&ch); }
 std::string soc(std::string command) { sent.clear(); do_society(&ch,command.data(),0); return sent; }
};
struct Fixture : Guild {
 guild_member *entry(const std::string &who) {
  for(P_member m=members;m;m=m->next) if(who==m->name) return m;
  return nullptr;
 }
 void append(const std::string &who, unsigned int bits) {
  P_member added=new guild_member{}; strcpy(added->name,who.c_str());
  added->bits=bits; added->next=members; members=added; ++member_count;
 }
 long debt(const std::string &who) { return entry(who)->debt; }
};
void Player::add(Guild *guild) { static_cast<Fixture *>(guild)->append(name,GET_A_BITS(&ch)); }
#define CHECK(condition) do { if(!(condition)) { \
 printf("FAIL %s: %s\n  said: %s\n",label,#condition,sent.c_str()); ++failures; } } while(0)
static int failures;

static void help_page_example() {
 const char *label="help page example";
 Fixture guild;
 Player bigone("Bigone",&guild,A_LEADER), notsobig("Notsobig",&guild,A_DEPUTY), twink("Twink",&guild,A_NORMAL);
 bigone.soc("punish Twink"); CHECK(twink.rank()==A_PAROLE);
 notsobig.soc("rank Twink 1"); CHECK(twink.rank()==A_NORMAL);
 bigone.soc("punish Twink"); CHECK(twink.rank()==A_PAROLE);
 bigone.soc("punish Twink"); CHECK(twink.rank()==A_ENEMY);
 CHECK(A_RANK_BITS(guild.entry("Twink")->bits)==A_ENEMY);
 notsobig.soc("rank Twink 2"); CHECK(twink.rank()==A_ENEMY);
 bigone.soc("rank Twink 2"); CHECK(twink.rank()==A_NORMAL);
}
static void punish() {
 const char *label="punish";
 Fixture guild, other;
 Player leader("Leader",&guild,A_LEADER), second("Second",&guild,A_LEADER), deputy("Deputy",&guild,A_DEPUTY),
        normal("Normal",&guild,A_NORMAL), outsider("Outsider",&other,A_NORMAL), nobody("Nobody",nullptr,0);
 SET_NO_THANKS(GET_A_BITS(&nobody.ch));
 normal.soc("punish Deputy"); CHECK(deputy.rank()==A_DEPUTY);
 deputy.soc("punish Normal"); CHECK(normal.rank()==A_NORMAL);
 leader.soc("punish Second"); CHECK(second.rank()==A_LEADER);
 leader.soc("punish Outsider"); CHECK(outsider.rank()==A_NORMAL);
 leader.soc("punish Nobody"); CHECK(nobody.rank()==0);
 Player god("God",&guild,A_GOD,false); god.ch.player.level=60;
 god.soc("punish Second"); CHECK(second.rank()==A_PAROLE);
}
static void other_guild() {
 const char *label="another guild's member";
 Fixture guild, other;
 Player leader("Leader",&guild,A_LEADER), mate("Mate",&guild,A_NORMAL), outsider("Outsider",&other,A_NORMAL);
 leader.soc("rank Outsider 1"); CHECK(outsider.rank()==A_NORMAL);
 leader.soc("title Outsider Changed"); CHECK(GET_TITLE(&outsider.ch)==nullptr);
 leader.soc("rank Mate 1"); CHECK(mate.rank()==A_SENIOR);
 leader.soc("title Mate Changed"); CHECK(GET_TITLE(&mate.ch)!=nullptr);
}
static void fine() {
 const char *label="fine";
 Fixture guild;
 Player leader("Leader",&guild,A_LEADER), deputy("Deputy",&guild,A_DEPUTY), officer("Officer",&guild,A_OFFICER),
        peer("Peer",&guild,A_OFFICER), normal("Normal",&guild,A_NORMAL);
 officer.soc("fine Leader 10 p"); CHECK(guild.debt("Leader")==0);
 officer.soc("fine Peer 10 p"); CHECK(guild.debt("Peer")==0);
 officer.soc("fine all 1 p");
 CHECK(guild.debt("Leader")==0 && guild.debt("Deputy")==0 && guild.debt("Officer")==0 && guild.debt("Peer")==0);
 CHECK(guild.debt("Normal")==1000);
 officer.soc("fine Normal 10 p"); CHECK(guild.debt("Normal")==11000);
 leader.soc("fine Deputy 1 p"); CHECK(guild.debt("Deputy")==1000);
}
static void kick_absent() {
 const char *label="kick someone who is not in the game";
 Fixture guild;
 Player officer("Officer",&guild,A_OFFICER), normal("Normal",&guild,A_NORMAL);
 guild.append("Absent",A_NORMAL|A_SF2); guild.append("Peer",A_OFFICER|A_SF2); guild.append("First",A_NORMAL|A_SF2);
 normal.soc("kick Absent"); CHECK(guild.entry("Absent"));
 normal.soc("kick First"); CHECK(guild.entry("First"));
 officer.soc("kick Peer"); CHECK(guild.entry("Peer"));
 SET_DEBT(GET_A_BITS(&officer.ch));
 officer.soc("kick Absent"); CHECK(guild.entry("Absent"));
 REMOVE_DEBT(GET_A_BITS(&officer.ch));
 officer.soc("kick Absent"); CHECK(!guild.entry("Absent"));
 officer.soc("kick First"); CHECK(!guild.entry("First"));
}
static void applicant() {
 const char *label="applicant holding an old rank";
 Fixture guild;
 Player normal("Normal",&guild,A_NORMAL), applicant("Applicant",&guild,A_LEADER,false);
 SET_APPLICANT(GET_A_BITS(&applicant.ch));
 stubbed.clear();
 applicant.soc("withdraw 1 p"); CHECK(stubbed["withdraw"]==0);
 applicant.soc("rank Normal 1"); CHECK(normal.rank()==A_NORMAL);
 applicant.soc("kick Normal"); CHECK(guild.entry("Normal"));
 applicant.soc("deposit 1 p"); CHECK(stubbed["deposit"]==1);
 applicant.soc("apply Normal"); CHECK(stubbed["apply"]==1);
 CHECK(applicant.soc("help").find("Society command list")!=std::string::npos);
}
static void secede() {
 const char *label="secede wait";
 Fixture guild;
 Player normal("Normal",&guild,A_NORMAL), leaver("Leaver",&guild,A_NORMAL);
 leaver.soc("secede confirm"); CHECK(GET_ASSOC(&leaver.ch)==nullptr && !guild.entry("Leaver"));
 stubbed.clear();
 CHECK(leaver.soc("apply Normal").find("cannot join another guild until")!=std::string::npos);
 CHECK(stubbed["apply"]==0);
 GET_TIME_LEFT_GUILD(&leaver.ch)-=3*SECS_PER_REAL_DAY;
 leaver.soc("apply Normal"); CHECK(stubbed["apply"]==1);
}
int main() {
 help_page_example(); punish(); other_guild(); fine(); kick_absent(); applicant(); secede();
 if(failures) { printf("%d guild member checks failed\n",failures); return 1; }
 puts("guild member checks: own guild, lower ranks, members only and secede wait passed");
}
'''
commands = "\n".join(line for line in source("assocs.c").read_text().splitlines()
                     if line.startswith("#define SOC_CMD_"))
functions = commands + "\n" + "\n".join(extract_function(file, signature) for file, signature in (
    ("utility.c", "bool is_ansi_char("), ("utility.c", "string strip_ansi("),
    ("utility.c", "void CAP("), ("utility.c", "int coin_type("),
    ("interp.c", "bool is_number(char *str)"), ("interp.c", "bool is_abbrev("),
    ("interp.c", "char *lohrr_chop("), ("assocs.c", "bool str_to_money("),
    ("assocs.c", "void Guild::kick(P_char ch)"), ("assocs.c", "void Guild::kick(P_char kicker"),
    ("assocs.c", "void Guild::remove_member_from_list("), ("assocs.c", "void Guild::update_bits("),
    ("assocs.c", "void Guild::fine("), ("assocs.c", "void Guild::punish("),
    ("assocs.c", "void Guild::rank("), ("assocs.c", "void Guild::secede("),
    ("assocs.c", "void Guild::title("), ("assocs.c", "void Guild::title_trim("),
    ("assocs.c", "void do_society(")))
with tempfile.TemporaryDirectory(prefix="guild-member-checks-") as temp:
    test = Path(temp) / "checks.cpp"
    binary = test.with_suffix("")
    test.write_text(fixture.replace("// FUNCTIONS", functions))
    subprocess.run(["g++", "-std=c++20", "-g", "-O1", "-fsanitize=address,undefined",
                    "-ffunction-sections", "-fdata-sections", "-Isrc", "-I/usr/include/mysql",
                    str(test), str(HARNESS_STUBS), "-Wl,--gc-sections", "-lmysqlclient",
                    "-o", str(binary)], cwd=ROOT, check=True)
    subprocess.run([str(binary)], check=True, env=dict(os.environ,
                   ASAN_OPTIONS="detect_leaks=1:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1"))
