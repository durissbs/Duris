#!/usr/bin/env python3
"""Run the real stone absorption loop against a native deleting object list."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "src/world/epic.c").read_text()
start = source.index("void epic_stone_absorb(P_obj obj)")
end = source.index("/* calculate the epic point payout", start)
harness = r'''
#include <cassert>
#include <cstddef>
struct Object {
    int R_num;
    int vnum;
    Object *next_content;
    struct { int room; struct Carrier *carrying; } loc;
    struct { int location; } affected[1];
};
using P_obj = Object *;
struct Carrier { P_obj carrying; };
struct Room { P_obj contents; };
Room world[1];
struct Index { struct { int (*obj)(P_obj, void *, int, char *); } func; };
int epic_stone(P_obj, void *, int, char *) { return 0; }
Index obj_index[2] = {{{epic_stone}}, {{nullptr}}};
#define OBJ_ROOM(o) true
#define OBJ_CARRIED(o) false
#define OBJ_VNUM(o) ((o)->vnum)
#define APPLY_LEVEL 1
int removed = 0;
void extract_obj(P_obj obj) {
    P_obj *link = &world[0].contents;
    while (*link != obj) {
        assert(*link);
        link = &(*link)->next_content;
    }
    *link = obj->next_content;
    ++removed;
    delete obj;
}
''' + source[start:end] + r'''
int main() {
    auto *keep = new Object{1, 100, nullptr, {}, {{0}}};
    auto *potion = new Object{1, 100, keep, {}, {{1}}};
    auto *both = new Object{0, 10, potion, {}, {{1}}};
    auto *small = new Object{0, 10, both, {}, {{0}}};
    auto *stone = new Object{0, 20, small, {}, {{0}}};
    world[0].contents = stone;
    epic_stone_absorb(stone);
    assert(removed == 3 && stone->next_content == keep);
    epic_stone_absorb(stone);
    assert(removed == 3);
    extract_obj(stone);
    extract_obj(keep);
    assert(!world[0].contents);
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "absorb.cpp"
    binary = Path(directory) / "absorb"
    cpp.write_text(harness)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address", "-fno-omit-frame-pointer", "-no-pie",
                    str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
