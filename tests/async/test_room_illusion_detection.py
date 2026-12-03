#!/usr/bin/env python3
"""Exercise room illusion labels using the actual C++ classification and rendering helpers."""
import subprocess
import tempfile
from pathlib import Path

from _paths import extract_function, source

PREAMBLE = r"""
#include <cassert>
#include <cstring>
struct Character {
    bool npc = false, disguise = false, illusion = false, shape = false;
    bool detect = false, subversion = false, eyes = false, trusted = false;
    int vnum = 0, spec = 0;
};
using P_char = Character*;
#define IS_NPC(c) ((c)->npc)
#define GET_VNUM(c) ((c)->vnum)
#define IS_DISGUISE(c) ((c)->disguise)
#define IS_DISGUISE_ILLUSION(c) ((c)->illusion)
#define IS_DISGUISE_SHAPE(c) ((c)->shape)
#define IS_TRUSTED(c) ((c)->trusted)
#define IS_AFFECTED4(c, flag) ((c)->detect)
#define INNATE_DET_SUBVERSION 1
#define INNATE_OPHIDIAN_EYES 2
#define CLASS_DRAGOON 1
#define SPEC_DRAGON_HUNTER 1
#define SPEC_DRAGON_PRIEST 2
#define GET_SPEC(c, cls, spec_id) ((c)->spec == (spec_id))
bool has_innate(P_char c, int innate) {
    return innate == INNATE_DET_SUBVERSION ? c->subversion : c->eyes;
}
"""

MAIN = r"""
int main() {
    Character observer{}, image{}, magical{}, disguise{}, shape{}, ordinary{};
    image.npc = ordinary.npc = true;
    image.vnum = 250;
    ordinary.vnum = 251;
    magical.disguise = magical.illusion = true;
    disguise.disguise = shape.disguise = shape.shape = true;
    const char *tag = "(&+mIllusion&n)";
    for (int flags = 0; flags < 32; ++flags) {
        observer.detect = flags & 1;
        observer.subversion = flags & 2;
        observer.eyes = flags & 4;
        observer.trusted = flags & 8;
        observer.spec = flags & 16 ? SPEC_DRAGON_PRIEST : SPEC_DRAGON_HUNTER;
        const bool detects = observer.detect || observer.subversion || observer.eyes;
        const bool broader = observer.subversion || observer.trusted ||
            (observer.eyes && observer.spec == SPEC_DRAGON_PRIEST);
        assert(detects_room_illusion(&observer) == detects);
        assert(!strcmp(room_deception_status(&observer, &image),
                       (detects || observer.trusted) ? tag : ""));
        assert(!strcmp(room_deception_status(&observer, &magical),
                       (detects || observer.trusted) ? tag : ""));
        assert(!strcmp(room_deception_status(&observer, &disguise),
                       broader ? "(&+mdisguised&n)" : ""));
        assert(!strcmp(room_deception_status(&observer, &shape),
                       broader ? "(&+mShapechanged&n)" : ""));
        assert(!strcmp(room_deception_status(&observer, &ordinary), ""));
    }
}
"""


def test_room_illusion_detection():
    functions = [
        extract_function("sillusionist.c", "int is_illusion_char("),
        extract_function("actinf.c", "static bool detects_room_illusion("),
        extract_function("actinf.c", "static const char *room_deception_status("),
    ]
    with tempfile.TemporaryDirectory() as temp:
        cpp = Path(temp) / "illusion.cpp"
        exe = Path(temp) / "illusion"
        cpp.write_text("\n".join([PREAMBLE, *functions, MAIN]), encoding="utf-8")
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

    actinf = source("actinf.c").read_text(encoding="utf-8")
    room = extract_function("actinf.c", "void create_in_room_status(")
    assert room.count("room_deception_status(ch, i)") == 1
    assert "is_illusion_char(i) && detects_room_illusion(ch)" in actinf
    assert "You see the red shape of a %s living being %shere.%s" in actinf


if __name__ == "__main__":
    test_room_illusion_detection()
