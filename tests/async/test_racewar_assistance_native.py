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

    // Runtime authority: the scorer's latest Phase 3 row, epoch 7, hour 1000.
    const int64_t start = 1000 * 3600;
    racewar_assistance_decision d;
    const char *grant = R"({"controller":{"population_only":false,"state":{"available":true,)"
        R"("candidate":0,"hour":1000,"last_transition":990,"revision":8,"season":8,)"
        R"("streak":0,"tier":-3}},"economic_eligible":false})";
    assert(racewar_assistance_parse(grant, 7, start, &d));
    assert(d.tier == -3 && d.available && !d.population_only && !d.economic_eligible);
    // Usable only after its hour ends and for two hours.
    assert(racewar_assistance_decision_tier(d, 7, start + 3599) == 0);
    assert(racewar_assistance_decision_tier(d, 7, start + 3600) == -3);
    assert(racewar_assistance_decision_tier(d, 7, start + 3600 + 7199) == -3);
    assert(racewar_assistance_decision_tier(d, 7, start + 3600 + 7200) == 0);
    // Another season or policy revision authorizes nothing.
    assert(racewar_assistance_decision_tier(d, 8, start + 3600) == 0);
    racewar_assistance_decision old = d;
    old.revision = 7;
    assert(racewar_assistance_decision_tier(old, 7, start + 3600) == 0);
    // A row whose hour disagrees, an unavailable row, a fallback row or junk: nothing.
    assert(!racewar_assistance_parse(grant, 7, start + 3600, &d) && !d.loaded);
    assert(racewar_assistance_parse(R"({"controller":{"state":{"available":false,)"
                                    R"("hour":1000,"revision":8,"season":8,"tier":4}}})",
                                    7, start, &d));
    assert(racewar_assistance_decision_tier(d, 7, start + 3600) == 0);
    assert(!racewar_assistance_parse(R"({"unavailable":true,"reason":"ValueError"})", 7,
                                     start, &d));
    assert(!racewar_assistance_parse(nullptr, 7, start, &d));
    assert(!racewar_assistance_parse("not json", 7, start, &d));
    assert(!racewar_assistance_parse(R"({"controller":{"state":{"available":true,)"
                                     R"("hour":1000,"revision":8,"season":8,"tier":5}}})",
                                     7, start, &d));
    assert(!racewar_assistance_parse(R"({"controller":{"state":{"available":true,)"
                                     R"("hour":1000.5,"revision":8,"season":8,"tier":1}}})",
                                     7, start, &d));
    const char *historical = R"({"controller":{"state":{"available":false,)"
        R"("hour":1000,"revision":8,"season":8,"tier":0}},"economic_eligible":false,)"
        R"("historical_assistance":{"tier":3,"activated_at":3604500,"expires_at":3863700,)"
        R"("eligible":true,"retired":false}})";
    assert(racewar_assistance_parse(historical, 7, start, &d));
    assert(d.tier == 3 && d.available && d.population_only && !d.economic_eligible);
    assert(racewar_assistance_decision_tier(d, 7, 3604499) == 0);
    assert(racewar_assistance_decision_tier(d, 7, 3604500) == 3);
    assert(racewar_assistance_decision_tier(d, 8, 3604500) == 0);
    assert(racewar_assistance_decision_tier(d, 7, start + 3600 + 7200) == 0);
    d.hour = d.historical_expires_at / 3600 - 1;
    assert(racewar_assistance_decision_tier(d, 7, 3863699) == 3);
    assert(racewar_assistance_decision_tier(d, 7, 3863700) == 0);
    assert(!racewar_assistance_parse(R"({"controller":{"state":{"available":false,)"
        R"("hour":1000,"revision":8,"season":8,"tier":0}},"economic_eligible":true,)"
        R"("historical_assistance":{"tier":3,"activated_at":3604500,"expires_at":3863700,)"
        R"("eligible":true,"retired":false}})", 7, start, &d) && !d.loaded);
    assert(!racewar_assistance_parse(R"({"controller":{"state":{"available":false,)"
        R"("hour":1000,"revision":8,"season":8,"tier":0}},)"
        R"("historical_assistance":{"tier":3,"activated_at":3604500,"expires_at":3863701,)"
        R"("eligible":true,"retired":false}})", 7, start, &d) && !d.loaded);
}
''')
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "src"), str(source), "-lcjson", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("PASS: bounded assistance policy")
