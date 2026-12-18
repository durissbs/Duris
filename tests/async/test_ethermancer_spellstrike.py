#!/usr/bin/env python3
"""The casting-round cap is applied before rolling each retained opportunity."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
fight = (ROOT / "src/combat/fight.c").read_text()
skills = (ROOT / "src/classes/skills.c").read_text()
helpers = []
for name in ("spellstrike_attack_limit", "spellstrike_chance"):
    helpers.append(re.search(rf"static int {name}\([^{{]+{{[^}}]+}}", fight).group())
assert "if (spellstriking)\n\t\t\treal_attacks = spellstrike_attack_limit(real_attacks);" in fight
assert fight.index("for (i = 0; i < real_attacks; i++)") < fight.index(
    "if (spellstriking && !battle_mage && number(1, 100) > spellstrike_skill)")
assert "SPEC_SKILL_ADD(CLASS_ETHERMANCER, 46, 80, SPEC_STARMAGUS);" in skills
assert "SPEC_SKILL_ADD(CLASS_CLERIC, 46, 80, SPEC_ZEALOT);" in skills

with tempfile.TemporaryDirectory() as temp:
    source = Path(temp) / "test.cpp"
    binary = Path(temp) / "test"
    source.write_text(r'''
#include <algorithm>
#include <cassert>
#define MIN(a,b) std::min(a,b)
#define BOUNDED(a,b,c) std::clamp(b,a,c)
''' + "\n".join(helpers) + r'''
int main() {
    for (int n = 0; n < 12; ++n)
        assert(spellstrike_attack_limit(n) == std::min(3,n));
    for (int skill = -10; skill < 110; ++skill)
        assert(spellstrike_chance(skill) == std::clamp(skill,0,80));
    int outcomes[4] = {};
    for (int a = 1; a <= 100; ++a)
        for (int b = 1; b <= 100; ++b)
            for (int c = 1; c <= 100; ++c)
                ++outcomes[(a <= spellstrike_chance(80)) +
                           (b <= spellstrike_chance(80)) +
                           (c <= spellstrike_chance(80))];
    assert(outcomes[0] == 8000 && outcomes[1] == 96000 &&
           outcomes[2] == 384000 && outcomes[3] == 512000);
}
''')
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("PASS: Spellstrike independent roll distribution and caps")
