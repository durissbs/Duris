#!/usr/bin/env python3
"""Execute actual group mutation bodies with isolated telemetry observations."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def function(source, signature):
    start = source.index(signature)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def main():
    source = (ROOT / 'src/guild/group.c').read_text()
    hook_signature = 'static void telemetry_group_context_changed('
    helper = function(source, hook_signature) if hook_signature in source else ''
    bodies = '\n'.join(function(source, s) for s in (
        'bool group_remove_member(', 'bool group_add_member(', 'void do_disband(', 'void update_groupies(',
        'static bool do_group_add(P_char ch, P_char victim)\n'))
    bodies += '\n' + function((ROOT / 'src/core/utility.c').read_text(), 'bool racewar(')
    bodies += '\n' + function((ROOT / 'src/net/sparser.c').read_text(), 'void add_follower(')
    prelude = r'''
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <utility>
#include <algorithm>
struct character;
using P_char = character*;
struct affected_type { int type; };
struct char_link_data { int type; affected_type *affect; P_char linking; char_link_data *next_linked; };
struct descriptor { bool msp_group_manual = false; int connected = 0, last_group_update = 0, term_type = 0, gmcp_enabled = 1; };
struct group_list { P_char ch; group_list *next; };
struct follow_type { P_char follower; follow_type *next; };
struct character {
    int in_room = 1;
    group_list *group = nullptr;
    P_char following = nullptr;
    follow_type *followers = nullptr;
    bool pet = false;
    int faction = 1, vnum = 0;
    struct { int racewar = 0; } disguise;
    char_link_data *linked = nullptr;
    descriptor *desc = nullptr;
    bool alive = true, npc = false;
    const char *name = "synthetic";
    struct { unsigned act2 = 0; } specials;
    struct { const char *short_descr = "synthetic"; } player;
};
struct mm_ds {};
mm_ds pool;
mm_ds *dead_group_pool = &pool;
constexpr int TERM_MSP = 9, CON_PLAYING = 0, MAX_STRING_LENGTH = 1024, LOG_DEBUG = 0;
constexpr int LOG_EXIT = 0, NOWHERE = -1, IMAGE_REFLECTION_VNUM = 250;
constexpr unsigned PLR2_BACK_RANK = 1;
constexpr int GROUP_UPDATE_ALL = 1, TO_CHAR = 1, TO_VICT = 2, TO_NOTVICT = 3;
constexpr int LNK_CONSENT = 0, LNK_SONG = 1, SONG_SHADOW_PIPER = 2, SONG_NIMBLENESS = 3;
bool affected_by_spell(P_char, int) { return false; }
void affect_from_char(P_char, int) { assert(false); }
void affect_remove(P_char, affected_type *) { assert(false); }
#define TRUE true
#define FALSE false
#define IS_ALIVE(c) ((c) && (c)->alive)
#define IS_PC(c) (!(c)->npc)
#define IS_NPC(c) ((c)->npc)
#define IS_PC_PET(c) ((c)->npc && (c)->pet)
#define IS_MORPH(c) false
#define MORPH_ORIG(c) (c)
#define IS_TRUSTED(c) false
#define IS_DISGUISE_NPC(c) false
#define GET_VNUM(c) ((c)->vnum)
#define GET_RACEWAR(c) ((c)->faction)
#define GET_MASTER(c) ((c)->following)
#define CREATE(p,t,n,tag) ((p) = new t{})
#define IS_DISGUISE(c) false
#define IS_RACEWAR_EVIL(c) ((c)->faction == 2)
#define IS_RACEWAR_GOOD(c) ((c)->faction == 1)
#define GET_NAME(c) ((c)->name)
#define REMOVE_BIT(v,b) ((v) &= ~(b))
bool training_dummy_is(P_char) { return false; }
enum class telemetry_encounter_outcome { withdrawal = 5 };
void purge_linked_auras(P_char) {}
void end_ethereal_alliance(P_char) {}
bool in_command_aura(P_char) { return false; }
void remove_aura_message(P_char, P_char) {}
void add_aura_message(P_char, P_char) {}
void send_to_char(const char *, P_char) {}
void act(const char *, bool, P_char, int, P_char, int) {}
void wizlog(int, const char *, const char *) {}
void logit(int, const char *) {}
void fix_group_ranks(P_char) {}
int free_back_slots(P_char) { return 0; }
void update_groupies(P_char, bool only_in_room = false);
bool racewar(P_char, P_char);
bool opposite_racewar(P_char a, P_char b) { return a->faction != b->faction; }
bool collector_presence_is_npc(P_char) { return false; }
bool circle_follow(P_char, P_char) { return false; }
bool is_linked_to(P_char, P_char, int) { return true; }
static int group_limit = 13;
int get_property(const char *, int) { return group_limit; }
mm_ds *mm_create(const char *, std::size_t, std::size_t, int) { return &pool; }
void *mm_get(mm_ds *) { return new group_list{}; }
void mm_release(mm_ds *, void *p) { delete static_cast<group_list*>(p); }
std::vector<std::pair<P_char, int>> observed;
int telemetry_runtime_game_context(P_char c, descriptor *) {
    int n = c->group ? 0 : 1;
    for (auto *g = c->group; g && n < 300; g = g->next) ++n;
    observed.emplace_back(c, n);
    return 0;
}
int telemetry_runtime_game_encounter_group_sync(P_char) { return 0; }
int telemetry_runtime_game_encounter_leave(P_char, telemetry_encounter_outcome) { return 0; }
'''
    cases = r'''
int last_size(P_char c) {
    for (auto it = observed.rbegin(); it != observed.rend(); ++it)
        if (it->first == c) return it->second;
    return -1;
}
int main() {
    descriptor da, db, dc;
    character a, b, c;
    a.desc = &da; b.desc = &db; c.desc = &dc;
    assert(group_add_member(&a, &b));
    assert(last_size(&a) == 2 && last_size(&b) == 2);
    observed.clear();
    b.in_room = 2;
    da.last_group_update = db.last_group_update = dc.last_group_update = 0;
    db.term_type = TERM_MSP; db.gmcp_enabled = 0;
    assert(group_add_member(&a, &c));
    assert(da.last_group_update && db.last_group_update && dc.last_group_update);
    assert(observed.size() == 3 && last_size(&a) == 3 && last_size(&b) == 3 && last_size(&c) == 3);
    observed.clear();
    assert(!group_add_member(&a, &b));
    assert(observed.empty());
    da.last_group_update=db.last_group_update=dc.last_group_update=0;
    assert(group_remove_member(&b));
    assert(da.last_group_update && db.last_group_update && dc.last_group_update);
    assert(last_size(&b) == 1 && last_size(&a) == 2 && last_size(&c) == 2);
    observed.clear();
    da.last_group_update=dc.last_group_update=0;
    assert(group_remove_member(&a));
    assert(da.last_group_update && dc.last_group_update);
    assert(last_size(&a) == 1 && last_size(&c) == 1);
    assert(!a.group && !b.group && !c.group);
    observed.clear();
    assert(group_remove_member(&a));
    assert(observed.empty());
    assert(group_add_member(&a, &b));
    assert(group_add_member(&a, &c));
    observed.clear();
    do_disband(&a, nullptr, 0);
    assert(last_size(&a) == 1 && last_size(&b) == 1 && last_size(&c) == 1);
    assert(!a.group && !b.group && !c.group);
    // A leader departure with a retained multi-player group must notify every survivor.
    character d; descriptor dd; d.desc = &dd;
    assert(group_add_member(&a, &b));
    assert(group_add_member(&a, &c));
    assert(group_add_member(&a, &d));
    observed.clear();
    assert(group_remove_member(&a));
    assert(last_size(&a) == 1 && last_size(&b) == 3 && last_size(&c) == 3 && last_size(&d) == 3);
    do_disband(&b, nullptr, 0);
    // A merge that runs out of slots detaches the rejected member and
    // must clear their panel even when the member is in another room.
    assert(group_add_member(&a, &b));
    assert(group_add_member(&c, &d));
    group_limit = 3;
    d.in_room = 2;
    dd.term_type = TERM_MSP; dd.gmcp_enabled = 0;
    dd.last_group_update = 0;
    assert(do_group_add(&a, &c));
    assert(c.group == a.group && !d.group);
    assert(dd.last_group_update == GROUP_UPDATE_ALL);
    do_disband(&a, nullptr, 0);
    observed.clear();
    // Exercise the real follower, racewar and group admission bodies together.
    for (int side : {1, 2}) {
        for (bool nonleader : {false, true}) {
            character owner, leader, ally, image1, image2, enemy, ordinary;
            owner.faction = leader.faction = ally.faction = side;
            image1.npc = image2.npc = enemy.npc = ordinary.npc = true;
            image1.pet = image2.pet = enemy.pet = ordinary.pet = true;
            image1.vnum = image2.vnum = enemy.vnum = IMAGE_REFLECTION_VNUM;
            image1.faction = image2.faction = side;
            enemy.faction = 3 - side;
            group_limit = nonleader ? 3 : 2;
            if (nonleader) assert(group_add_member(&leader, &owner));
            add_follower(&image1, &owner);
            add_follower(&image2, &owner);
            add_follower(&enemy, &owner);
            add_follower(&ordinary, &owner);
            P_char head = nonleader ? &leader : &owner;
            assert(owner.group && owner.group->ch == head);
            assert(image1.group == owner.group && image2.group == owner.group);
            assert(ordinary.group == owner.group && !enemy.group);
            assert(group_add_member(head, &ally));
            character excess; excess.faction = side;
            assert(!group_add_member(head, &excess));
            // Expiry/recast removes the old image node before attaching a replacement.
            assert(group_remove_member(&image1));
            assert(!image1.group && image2.group == owner.group);
            assert(group_add_member(head, &image1));
            assert(group_remove_member(head));
            P_char successor = nonleader ? &owner : &ally;
            assert(successor->group && successor->group->ch == successor);
            assert(image1.group == successor->group && image2.group == successor->group);
            do_disband(successor, nullptr, 0);
            assert(!owner.group && !leader.group && !ally.group &&
                   !image1.group && !image2.group && !ordinary.group);
            while (owner.followers) {
                auto *next = owner.followers->next;
                delete owner.followers;
                owner.followers = next;
            }
        }
    }
    // Leaving an image-only group must disband instead of promoting a decoy.
    character owner, pet1, pet2;
    pet1.npc = pet2.npc = pet1.pet = pet2.pet = true;
    assert(group_add_member(&owner, &pet1));
    assert(group_add_member(&owner, &pet2));
    assert(group_remove_member(&owner));
    assert(!owner.group && !pet1.group && !pet2.group);
    observed.clear();
#if HAVE_TELEMETRY_GROUP_HOOK
    group_list cycle{&a, nullptr}; cycle.next = &cycle; a.group = &cycle;
    telemetry_group_context_changed(&cycle);
    assert(observed.size() == 256);
    a.group = nullptr;
#endif
    std::puts("telemetry real group mutation journeys passed");
}
'''
    with tempfile.TemporaryDirectory(prefix='telemetry-group-') as temp:
        cpp = Path(temp) / 'group-hooks.cc'
        exe = Path(temp) / 'group-hooks'
        cpp.write_text(prelude + '\n' + helper + '\n' + bodies + '\n' + cases)
        subprocess.run(['g++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                        '-DHAVE_TELEMETRY_GROUP_HOOK=' + str(int(bool(helper))),
                        str(cpp), '-o', str(exe)], check=True, timeout=30)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == '__main__':
    main()
