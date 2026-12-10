#!/usr/bin/env python3
"""Compile and run the native assistance arithmetic without a database."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory(prefix="racewar-assistance-") as directory:
    source = Path(directory) / "policy.cpp"
    binary = Path(directory) / "policy"
    source.write_text(r'''
#include "world/racewar_assistance_policy.h"
#include <cassert>
#include <climits>
using namespace racewar_assistance;
int main()
{
    constexpr auto r = defaults(4);
    using A = actor;
    static_assert(r.damage == 50 && r.protection == 30 && r.epics == 20);
    static_assert(defaults(1).epics == 0 && defaults(2).epics == 5 && defaults(3).epics == 10);
    static_assert(r.cargo == 25 && r.repair == 30);
    assert(damage(100, A::mortal, A::natural_npc, 1, 0, 1, 4, r) == 150);
    assert(damage(100, A::natural_npc, A::mortal, 0, 1, 1, 4, r) == 70);
    assert(damage(100, A::mortal, A::mortal, 1, 2, 1, 4, r) == 100);
    assert(damage(100, A::controlled_npc, A::mortal, 2, 1, 1, 4, r) == 100);
    assert(damage(100, A::mortal, A::controlled_npc, 1, 2, 1, 4, r) == 100);
    assert(damage(100, A::unknown, A::mortal, 0, 1, 1, 4, r) == 100);
    assert(damage(100, A::mortal, A::natural_npc, 2, 0, 1, 4, r) == 100);
    assert(scale(INT_MAX, 50) == INT_MAX && scale(1, -30) == 1);
    assert(epic_bonus(epic_source::zone_pve, 100, 190, 20, 100) == 10);
    assert(epic_bonus(epic_source::zone_pve, 100, 100, 50, 100) == 20);
    assert(epic_bonus(epic_source::zone_pve, 25, 25, 20, 100) == 5);
    assert(epic_bonus(epic_source::zone_pve, INT_MAX, INT_MAX, 20, 100) == 0);
    assert(damage(0.75, A::mortal, A::mortal, 1, 2, 1, 4, r) == 0.75);
    assert(damage(2.0, A::natural_npc, A::mortal, 0, 1, 1, 1, defaults(1)) == 1.9);
    assert(cargo_price(100, 30) == 75 && repair_price(100, 30) == 70);
    assert(repair_price(1, 30) == 1);
    static_assert(epic_bonus(epic_source::bartender, 50, 50, 20, 100) == 0);
    static_assert(epic_bonus(epic_source::unknown, 100, 100, 20, 100) == 0);
    static_assert(assisted_faction(4) == 1 && assisted_faction(-4) == 2);
    static_assert(assisted_faction(0) == 0 && assisted_faction(INT_MIN) == 0);
    static_assert(faction_tier(1, -4) == 0 && faction_tier(2, -4) == 4);
    static_assert(bartender_daily_cap == 8 && bartender_min_level == 30);
    static_assert(bartender_epics(1, 0) == 25);
    static_assert(bartender_epics(1, 1) == 30 && bartender_epics(1, 2) == 35);
    static_assert(bartender_epics(1, 3) == 40 && bartender_epics(1, 4) == 50);
    static_assert(bartender_epics(2, -4) == 50 && bartender_epics(2, 4) == 25);
    static_assert(bartender_epics(1, -4) == 25 && bartender_epics(3, 4) == 25);
    static_assert(bartender_epics(1, INT_MAX) == 25 && bartender_epics(2, INT_MIN) == 25);
    assert(bartender_award(29, 30, 1, 4, 0) == 0);
    assert(bartender_award(30, 29, 1, 4, 0) == 0);
    assert(bartender_award(30, 30, 1, 4, -1) == 0);
    for (int count = 0; count < 8; ++count) {
        assert(bartender_award(30, 30, 1, 4, count) == 50);
        assert(bartender_award(30, 56, 2, 4, count) == 25);
    }
    assert(bartender_award(30, 56, 1, 4, 8) == 0);
    assert(bartender_award(30, 56, 2, -4, 9) == 0);
}
''')
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "src"), str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("PASS: bounded assistance policy")
