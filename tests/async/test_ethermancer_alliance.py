#!/usr/bin/env python3
"""Exercise actual alliance ownership, refresh, caps and link-break handlers."""
from pathlib import Path
import subprocess
import tempfile
from _paths import ROOT, extract_function

PRELUDE = r'''
#include "core/prototypes.h"
#include "core/utils.h"
#include "magic/spells.h"
#include "net/comm.h"
#include <cassert>
#include <cstdio>
int GET_CLASS(P_char ch, uint cls) { return bool(ch->player.m_class & cls); }
void act(const char *, int, P_char, P_obj, void *, int) {}
void send_to_char(const char *, P_char) {}
affected_type *get_spell_from_char(P_char ch, int type, void *, int) {
    for (auto *af = ch->affected; af; af = af->next)
        if (af->type == type) return af;
    return nullptr;
}
bool affected_by_spell(P_char ch, int type) { return get_spell_from_char(ch,type) != nullptr; }
affected_type *affect_to_char(P_char ch, affected_type *af) {
    auto *copy = new affected_type(*af);
    copy->next = ch->affected; ch->affected = copy;
    return copy;
}
void affect_from_char(P_char ch, int type) {
    auto **p = &ch->affected;
    while (*p) {
        if ((*p)->type != type) { p = &(*p)->next; continue; }
        auto *af = *p; *p = af->next; delete af;
    }
    if (type == SPELL_ETHEREAL_ALLIANCE) end_ethereal_alliance(ch);
}
char_link_data *link_char(P_char ch, P_char target, ush_int type) {
    auto *link = new char_link_data{};
    link->linking = ch; link->linked = target; link->type = type;
    link->next_linking = ch->linking; ch->linking = link;
    link->next_linked = target->linked; target->linked = link;
    return link;
}
void unlink_char(P_char ch, P_char target, ush_int type) {
    auto **p = &ch->linking;
    while (*p && ((*p)->type != type || (*p)->linked != target)) p = &(*p)->next_linking;
    if (!*p) return;
    auto *link = *p; *p = link->next_linking;
    auto **q = &target->linked;
    while (*q != link) q = &(*q)->next_linked;
    *q = link->next_linked;
    if (type == LNK_ETHEREAL) ethereal_alliance_broken(link);
    if (type == LNK_CONSENT) ethereal_consent_broken(link);
    delete link;
}
'''
DRIVER = r'''
int main() {
    char_data chars[6]{};
    group_list group{};
    for (auto &ch : chars) {
        SET_POS(&ch, STAT_NORMAL + POS_STANDING);
        ch.group = &group; ch.in_room = 1;
    }
    auto *caster = &chars[0]; caster->player.m_class = CLASS_ETHERMANCER;
    affected_type form{}; form.type = SPELL_ETHEREAL_FORM;
    affect_to_char(caster, &form);
    for (int i=1; i<=5; ++i) link_char(&chars[i], caster, LNK_CONSENT);
    auto cast = [&](int i) { spell_ethereal_alliance(51,caster,nullptr,0,&chars[i],nullptr); };
    cast(1); cast(2); cast(3);
    assert(ethereal_alliance_active(caster,&chars[1]));
    assert(ethereal_alliance_active(caster,&chars[2]));
    assert(!ethereal_alliance_active(caster,&chars[3]));
    caster->player.spec = SPEC_TEMPESTMAGUS;
    cast(3); cast(4); cast(5);
    assert(ethereal_alliance_active(caster,&chars[4]));
    assert(!ethereal_alliance_active(caster,&chars[5]));
    auto *aff = get_spell_from_char(&chars[1],SPELL_ETHEREAL_ALLIANCE);
    assert(aff && (aff->bitvector & (AFF_FLY | AFF_HASTE)) == (AFF_FLY | AFF_HASTE));
    assert(aff->flags & AFFTYPE_NOSAVE);
    aff->duration = 2;
    aff->bitvector &= ~AFF_INVISIBLE;
    chars[1].specials.affected_by &= ~AFF_INVISIBLE;
    cast(1); assert(aff->duration == 32);
    assert(aff->bitvector & AFF_INVISIBLE);
    assert(IS_AFFECTED(&chars[1], AFF_INVISIBLE));
    unlink_char(&chars[2],caster,LNK_CONSENT);
    assert(!ethereal_alliance_active(caster,&chars[2]));
    assert(!affected_by_spell(&chars[2],SPELL_ETHEREAL_ALLIANCE));
    assert(ethereal_alliance_active(caster,&chars[1]));
    chars[1].in_room = 2;
    assert(ethereal_alliance_active(caster,&chars[1]));
    chars[1].in_room = 1;
    assert(ethereal_alliance_active(caster,&chars[1]));
    affect_from_char(&chars[1],SPELL_ETHEREAL_ALLIANCE);
    assert(!ethereal_alliance_active(caster,&chars[1]));
    assert(ethereal_alliance_active(caster,&chars[3]));
    end_ethereal_alliance(caster);
    assert(!affected_by_spell(caster,SPELL_ETHEREAL_ALLIANCE));
    for (int i=1; i<=5; ++i) {
        assert(!affected_by_spell(&chars[i],SPELL_ETHEREAL_ALLIANCE));
        clear_links(&chars[i],LNK_CONSENT);
    }
    affect_from_char(caster,SPELL_ETHEREAL_FORM);
    puts("PASS: alliance capacity, consent, timed cleanup, refresh and active ownership across rooms");
}
'''
functions = [("affects.c", x) for x in (
    "P_char get_linked_char(", "P_char get_linking_char(", "bool is_linked_to(P_char target,",
    "void clear_links(P_char ch, ush_int type)")]
functions += [("ethermancer.c", x) for x in (
    "static int ethereal_alliance_duration(", "static int ethereal_alliance_capacity(",
    "bool ethereal_alliance_active(", "void end_ethereal_alliance(",
    "void ethereal_alliance_broken(", "void ethereal_consent_broken(",
    "void spell_ethereal_alliance(")]
with tempfile.TemporaryDirectory() as temp:
    cpp = Path(temp) / "harness.cpp"
    binary = Path(temp) / "harness"
    cpp.write_text(PRELUDE + "\n".join(extract_function(*f) for f in functions) + DRIVER)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Isrc",
                    str(cpp), "-o", str(binary)], cwd=ROOT, check=True)
    subprocess.run([str(binary)], check=True)
