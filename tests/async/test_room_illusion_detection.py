#!/usr/bin/env python3
"""Exercise native room listing, vision, visibility and all three scan branches.

The fixture supplies room/light/character state and deterministic rolls; normal
character description delegates to the real room-status renderer. Networking,
unrelated character description details and the game database are not linked.
"""
import subprocess
import tempfile
from pathlib import Path

from _paths import extract_function, source
from _source_contract import function_body

PREAMBLE = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

constexpr int FALSE = 0, TRUE = 1, MAX_STRING_LENGTH = 4096, NOWHERE = -1;
constexpr int NUM_EXITS = 10, TO_CHAR = 0, LOG_EXIT = 0;
enum { AFF_HIDE=1, AFF_WRAITHFORM=2, AFF_INFRAVISION=4, AFF_SENSE_LIFE=8,
       AFF_INVISIBLE=16, AFF_DETECT_INVISIBLE=32, AFF_BLIND=64, AFF_CAMPING=128 };
enum { AFF2_ULTRAVISION=1, AFF2_CONCEALMENT=2, AFF2_MINOR_PARALYSIS=4,
       AFF2_MAJOR_PARALYSIS=8, AFF2_DETECT_EVIL=16, AFF2_DETECT_GOOD=32 };
enum { AFF3_NON_DETECTION=1, AFF3_ECTOPLASMIC_FORM=2, AFF3_COVER=4 };
enum { AFF4_DETECT_ILLUSION=1, AFF4_MAGE_FLAME=2, AFF4_GLOBE_OF_DARKNESS=4,
       AFF4_VAMPIRE_FORM=8, AFF4_SENSE_FOLLOWER=16, AFF4_SENSE_HOLINESS=32 };
enum { AFF5_BLOOD_SCENT=1, AFF5_IMPRISON=2, AFF5_OBSCURING_MIST=4 };
enum { INNATE_DET_SUBVERSION=1, INNATE_OPHIDIAN_EYES=2 };
enum { CLASS_DRAGOON=1, CLASS_RANGER=2 };
enum { SPEC_DRAGON_HUNTER=1, SPEC_DRAGON_PRIEST=2, SPEC_DRAGON_LANCER=3 };
enum { RACE_GREY=1, RACE_HALFLING=2, RACE_MOUNTAIN=3, RACE_CONSTRUCT=4 };
enum { SECT_FOREST=1, SECT_HILLS=2, SECT_MOUNTAIN=3, SECT_UNDERWATER=4,
       SECT_UNDRWLD_MOUNTAIN=5 };
enum { POS_STANDING=0, POS_PRONE=1, POS_KNEELING=2, POS_SITTING=3 };
enum { EX_SECRET=1, EX_BLOCKED=2, EX_CLOSED=4 };
enum { ROOM_BLOCKS_SIGHT=1, ROOM_LOCKER=2 };
struct Character {
    struct { int z_cord=0; } specials;
    Character *next_in_room=nullptr, *following=nullptr;
    bool npc=false, disguise=false, illusion=false, shape=false, trusted=false;
    bool subversion=false, eyes=false, alive=true, awake=true, wiz_invis=false;
    bool dayblind=false, undead=false, angel=false, pet=false, casting=false;
    bool evil=false, good=false, holy=false;
    int flags=0, flags2=0, flags3=0, flags4=0, flags5=0;
    int vnum=0, spec=0, race=RACE_GREY, size=0, level=56, pos=POS_STANDING;
    int in_room=0, light=0, wisdom=80, hit=100, max_hit=100;
    const char *name="target";
};
using P_char=Character *;
struct Exit { int to_room=NOWHERE, exit_info=0; };
struct Room {
    P_char people=nullptr;
    Exit *dir_option[NUM_EXITS]{};
    int flags=0, sector_type=0;
    bool lit=true, twilight=false, inside=false, magic_light=false, magic_dark=false;
};
Room world[2];
constexpr int top_of_world=1;
struct OutputContext {};
const char *size_types[]={"medium"};
const char *dist_name[]={"just","close by","not far off","a brief walk away",
                         "rather far off","in the distance","almost out of sight"};
const char *dir_desc[]={"north","east","south","west","above you","below you",
                        "northwest","southwest","northeast","southeast"};
int map_dayblind_modifier=0, map_ultra_modifier=0, map_normal_modifier=0;
#define MIN(a,b) ((a)<(b)?(a):(b))
#define IS_SET(bits,flag) (((bits)&(flag))!=0)
#define IS_AFFECTED(c,f) IS_SET((c)->flags,f)
#define IS_AFFECTED2(c,f) IS_SET((c)->flags2,f)
#define IS_AFFECTED3(c,f) IS_SET((c)->flags3,f)
#define IS_AFFECTED4(c,f) IS_SET((c)->flags4,f)
#define IS_AFFECTED5(c,f) IS_SET((c)->flags5,f)
#define IS_NPC(c) ((c)->npc)
#define GET_VNUM(c) ((c)->vnum)
#define IS_DISGUISE(c) ((c)->disguise)
#define IS_DISGUISE_ILLUSION(c) ((c)->illusion)
#define IS_DISGUISE_SHAPE(c) ((c)->shape)
#define IS_TRUSTED(c) ((c)->trusted)
#define GET_SPEC(c,cls,sp) ((c)->spec==(sp))
#define GET_CLASS(c,cls) (false)
#define IS_ALIVE(c) ((c)->alive)
#define IS_AWAKE(c) ((c)->awake)
#define WIZ_INVIS(c,t) ((t)->wiz_invis && !(c)->trusted)
#define IS_BLIND(c) IS_AFFECTED(c,AFF_BLIND)
#define IS_DAYBLIND(c) ((c)->dayblind)
#define IS_DAYBLIND_AT(c,r) IS_DAYBLIND(c)
#define GET_LEVEL(c) ((c)->level)
#define GET_RACE(c) ((c)->race)
#define GET_RACE2(c) GET_RACE(c)
#define INFRA_INVIS_RACE(r) ((r)==RACE_CONSTRUCT)
#define GET_ALT_SIZE(c) ((c)->size)
#define GET_POS(c) ((c)->pos)
#define GET_C_WIS(c) ((c)->wisdom)
#define GET_HIT(c) ((c)->hit)
#define GET_MAX_HIT(c) ((c)->max_hit)
#define GET_NAME(c) ((c)->name)
#define IS_UNDEAD(c) ((c)->undead)
#define IS_ANGEL(c) ((c)->angel)
#define IS_HOLY(c) ((c)->holy)
#define IS_EVIL(c) ((c)->evil)
#define IS_GOOD(c) ((c)->good)
#define IS_PC_PET(c) ((c)->pet)
#define IS_CASTING(c) ((c)->casting)
#define IS_TWILIGHT_ROOM(r) (world[r].twilight)
#define CAN_DAYPEOPLE_SEE(r) (world[r].lit)
#define CAN_NIGHTPEOPLE_SEE(r) (!world[r].lit)
#define IS_ROOM(r,f) IS_SET(world[r].flags,f)
#define IS_INSIDE(r) (world[r].inside)
#define IS_MAGIC_LIGHT(r) (world[r].magic_light)
#define IS_MAGIC_DARK(r) (world[r].magic_dark)
#define IS_UNDERWORLD(r) (false)
#define IS_MAP_ROOM(r) (false)
#define IS_SURFACE_MAP(r) (false)
#define IS_UD_MAP(r) (false)
#define IS_SUNLIT(r) (world[r].lit)
#define EXIT(c,d) (world[(c)->in_room].dir_option[d])
#define CAN_GO(c,d) (EXIT(c,d) && !IS_SET(EXIT(c,d)->exit_info,EX_CLOSED))
#define CAN_SEE(c,t) ac_can_see_from(c,t,(c)->in_room)
#define CAN_SEE_Z_CORD(c,t) CAN_SEE(c,t)
bool has_innate(P_char c,int innate) {
    return innate==INNATE_DET_SUBVERSION ? c->subversion : c->eyes;
}
int ophidian_invisible_level() {return 30;}
int number(int,int high) {return high;}
int str_cmp(const char *a,const char *b) {return strcmp(a,b);}
bool isname(const char *a,const char *b) {return !strcmp(a,b);}
void logit(int,const char *) {assert(false);}
void recover_from_room_ch_loop(P_char) {assert(false);}
std::string output;
void send_authored_output(const char *s,P_char,const OutputContext &) {output+=s;}
void send_to_char(const char *s,P_char) {output+=s;}
void act(const char *s,int,P_char,int,P_char target,int) {
    std::string text=s;
    const auto at=text.find("$N");
    if(at!=std::string::npos) text.replace(at,2,target->name);
    output+=text+"\n";
}
"""

NORMAL_RENDER = r"""
void show_char_to_char(P_char target,P_char viewer,int,const OutputContext &) {
    char buf[MAX_STRING_LENGTH]{};
    strcpy(buf,target->name);
    create_in_room_status(viewer,target,buf);
    output+=std::string(buf)+"\n";
}
"""

MAIN = r"""
static int occurrences(const std::string &needle) {
    int count=0;
    for(size_t at=0;(at=output.find(needle,at))!=std::string::npos;at+=needle.size())
        ++count;
    return count;
}
int main() {
    Character observer{}, image{}, magical{}, disguise{}, shape{}, ordinary{}, remote{};
    image.npc=ordinary.npc=remote.npc=true;
    image.vnum=remote.vnum=250; ordinary.vnum=251;
    image.name="reflection"; remote.name="remote image";
    ordinary.name="ordinary"; magical.name="masked"; disguise.name="disguised player";
    magical.disguise=magical.illusion=true;
    disguise.disguise=shape.disguise=shape.shape=true;
    world[0].people=&observer; observer.next_in_room=&image;
    image.next_in_room=&ordinary;
    for(int flags=0;flags<32;++flags) {
        observer.flags4=(flags&1)?AFF4_DETECT_ILLUSION:0;
        observer.subversion=flags&2;
        observer.eyes=flags&4;
        observer.trusted=flags&8;
        observer.spec=flags&16?SPEC_DRAGON_PRIEST:SPEC_DRAGON_HUNTER;
        const bool detects=observer.flags4||observer.subversion||observer.eyes;
        const bool broader=observer.subversion||observer.trusted||
            (observer.eyes&&observer.spec==SPEC_DRAGON_PRIEST);
        assert(detects_room_illusion(&observer)==detects);
        output.clear();
        list_char_to_char(&observer,&observer,0,OutputContext{});
        assert(occurrences("Illusion")==int(detects||observer.trusted));
        assert(output.find("reflection")!=std::string::npos);
        assert(output.find("ordinary")!=std::string::npos);
        assert(!strcmp(room_deception_status(&observer,&magical),
                       (detects||observer.trusted)?"(&+mIllusion&n)":""));
        assert(!strcmp(room_deception_status(&observer,&disguise),
                       broader?"(&+mdisguised&n)":""));
        assert(!strcmp(room_deception_status(&observer,&shape),
                       broader?"(&+mShapechanged&n)":""));
        char here[]="here";
        output.clear(); do_scan(&observer,here,0);
        assert(occurrences("Illusion")==int(detects));
        image.specials.z_cord=1;
        remote.in_room=1; world[1].people=&remote;
        Exit north{1,0}; world[0].dir_option[0]=&north;
        output.clear(); do_scan(&observer,nullptr,0);
        assert(occurrences("Illusion")==2*int(detects));
        assert(output.find("reflection")!=std::string::npos);
        assert(output.find("remote image")!=std::string::npos);
        assert(observer.in_room==0);
        image.specials.z_cord=0;
        world[0].dir_option[0]=nullptr;
    }
    observer={}; observer.next_in_room=&image;
    world[0].lit=false;
    assert(get_vis_mode(&observer,0)==3);
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("red shape")==2 && occurrences("Illusion")==0);
    observer.flags4=AFF4_DETECT_ILLUSION;
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("red shape")==2 && occurrences("Illusion")==1);
    assert(output.find("reflection")==std::string::npos);
    assert(output.find("ordinary")==std::string::npos);
    image.flags=AFF_HIDE;
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("red shape")==1 && occurrences("Illusion")==0);
    image.flags=AFF_INVISIBLE;
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("red shape")==1 && occurrences("Illusion")==0);
    observer.flags=AFF_DETECT_INVISIBLE;
    image.flags3=AFF3_NON_DETECTION;
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("Illusion")==0);
    image.flags3=0; image.flags=0;
    observer.flags=AFF_INFRAVISION;
    assert(get_vis_mode(&observer,0)==2);
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("Illusion")==1 && output.find("reflection")!=std::string::npos);
    observer.flags=0; observer.eyes=true; observer.spec=SPEC_DRAGON_HUNTER;
    assert(get_vis_mode(&observer,0)==2);
    observer.eyes=false;
    // Dark fallback must never reveal mundane disguise or a hidden target.
    observer.next_in_room=&disguise;
    output.clear(); list_char_to_char(&observer,&observer,0,OutputContext{});
    assert(occurrences("red shape")==1 && occurrences("Illusion")==0);
    assert(output.find("disguised player")==std::string::npos);
    // Existing scan visibility, cover and mist boundaries are retained.
    world[0].lit=true;
    observer.next_in_room=&image; image.specials.z_cord=1; image.flags=AFF_HIDE;
    Exit north{1,0}; world[0].dir_option[0]=&north;
    remote.flags5=AFF5_OBSCURING_MIST;
    output.clear(); do_scan(&observer,nullptr,0);
    assert(occurrences("Illusion")==0 && occurrences("blocks your vision")==1);
    assert(output.find("reflection")==std::string::npos);
    remote.flags5=0;
    north.exit_info=EX_CLOSED;
    output.clear(); do_scan(&observer,nullptr,0);
    assert(occurrences("Illusion")==0);
    world[0].dir_option[0]=nullptr;
    observer.specials.z_cord=1; image.specials.z_cord=0; image.flags=0;
    image.flags3=AFF3_COVER;
    output.clear(); do_scan(&observer,nullptr,0);
    assert(occurrences("Illusion")==0);
}
"""


def test_room_illusion_detection():
    actinf = source("actinf.c").read_text(encoding="utf-8")
    # The production list function contains a historic commented-out brace.
    # Use the shared comment-aware parser to select the four-argument overload.
    listing = function_body(
        actinf, r"void list_char_to_char\(P_char list, P_char ch, int\s*,\s*const OutputContext &context\)"
    )
    assert listing is not None
    functions = [
        extract_function("sillusionist.c", "int is_illusion_char("),
        extract_function("utility.c", "int get_vis_mode("),
        extract_function("utility.c", "bool ac_can_see_from("),
        extract_function("actinf.c", "static bool detects_room_illusion("),
        extract_function("actinf.c", "static const char *room_deception_status("),
        extract_function("actinf.c", "void create_in_room_status("),
        NORMAL_RENDER,
        "void list_char_to_char(P_char list, P_char ch, int, const OutputContext &context) " + listing,
        extract_function("actinf.c", "static const char *scan_illusion_prefix("),
        extract_function("actinf.c", "static void scan_direction("),
        extract_function("actinf.c", "void do_scan("),
    ]
    with tempfile.TemporaryDirectory() as temp:
        cpp = Path(temp) / "illusion.cpp"
        exe = Path(temp) / "illusion"
        cpp.write_text("\n".join([PREAMBLE, *functions, MAIN]), encoding="utf-8")
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Wformat=2", "-Werror",
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

    # Target inspection uses the same capability but retains its own visibility checks.
    visual = function_body(actinf, r"void show_visual_status\(")
    assert visual is not None
    assert "detects_room_illusion(ch) && is_illusion_char(tar_char)" in visual


if __name__ == "__main__":
    test_room_illusion_detection()
