#!/usr/bin/env python3
"""Runtime contract for the boot-time Hardcore configuration loader."""

from _paths import SRC, extract_function, source
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = SRC / "hardcore_config.c"
HEADER_DIR = SRC
CONFIG = ROOT / "lib/hardcore.cfg"

damage_mods = source("dam_mods.c").read_text()
assert "IS_HARDCORE(caster)" not in damage_mods
assert "IS_HARDCORE(victim)" not in damage_mods
raw_damage = extract_function("fight.c", "int raw_damage(")
assert "raw_profile_damage(damProf, IS_HARDCORE(ch), IS_HARDCORE(victim))" in raw_damage
header = source("dam_mods.h").read_text()
profile = header[header.index("typedef struct"):header.index("} damage_profile;") + len("} damage_profile;")]

PROBE = r'''
#include <stdio.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include "world/hardcore_config.h"
''' + profile + "\n" + extract_function("utility.c", "float BOUNDEDF(") + "\n" + \
    extract_function("fight.c", "static double raw_profile_damage(") + r'''

static void check_damage()
{
    const auto *config = hardcore_config_get();
    const double outgoing = config->bonus_damage_outgoing_multiplier;
    const double incoming = config->bonus_damage_incoming_multiplier;
    // 0.25 is the normal global cut; 1.0 represents NOREDUCE.
    // Products on either side of the ordinary More clamp must still scale.
    for (double increased : {0.25, 1.0})
        for (double more : {0.01, 0.1, 1.0, 2.0, 4.0})
        {
            const damage_profile profile{10000.0, 0.0, increased, more};
            const double baseline = 10000.0 * increased * std::clamp(more, 0.1, 2.0);
            for (bool caster : {false, true})
                for (bool victim : {false, true})
                {
                    const double expected = std::clamp(baseline * (caster ? outgoing : 1.0) *
                                                       (victim ? incoming : 1.0), 1.0, 32766.0);
                    assert(std::abs(raw_profile_damage(profile, caster, victim) - expected) < 0.001);
                }
        }
    assert(raw_profile_damage({0.0, 0.0, 0.25, 1.0}, true, true) == 1.0);
    assert(raw_profile_damage({1e12, 0.0, 1.0, 1.0}, true, true) == 32766.0);
}

void logit(const char *file, const char *format, ...)
{
    (void)file;
    (void)format;
}

int main(int argc, char **argv)
{
    const struct hardcore_config *config;
    boot_hardcore_config();
    config = hardcore_config_get();
    check_damage();

    if (argc == 1)
        return config->death_max_count == 3 &&
               !config->death_count_arena_deaths &&
               config->bonus_hp_per_level == 2 &&
               config->score_display_divisor == 100 &&
               config->score_epic_points == 100 &&
               config->disable_in_ctf &&
               hardcore_config_death_is_final(3) &&
               hardcore_config_death_is_final(4) &&
               hardcore_config_death_is_final(5) &&
               !hardcore_config_death_is_final(2) &&
               !hardcore_config_death_is_final(1) &&
               !hardcore_config_death_is_final(0) &&
               hardcore_config_level_loss_allowed(49) &&
               !hardcore_config_level_loss_allowed(50) ? 0 : 1;

    if (argc == 2)
        return config->death_max_count == 2 &&
           config->bonus_hp_per_level == 7 &&
           config->bonus_damage_outgoing_multiplier == 3.0f &&
           config->bonus_damage_incoming_multiplier == 0.05f &&
           config->score_display_divisor == 250 &&
           config->score_epic_points == 300 &&
           !config->disable_in_ctf &&
           !hardcore_config_death_is_final(1) &&
           hardcore_config_death_is_final(2) &&
           hardcore_config_level_loss_allowed(51) &&
           !hardcore_config_level_loss_allowed(52) ? 0 : 1;

    return config->death_max_count == 3 &&
           config->bonus_hp_per_level == 2 &&
           config->score_display_divisor == 100 &&
           config->score_epic_points == 100 &&
           !hardcore_config_death_is_final(2) &&
           hardcore_config_death_is_final(3) ? 0 : 1;
}
'''

(ROOT / "bin/tests").mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="hardcore-config-runtime-", dir=ROOT / "bin/tests") as directory:
    root = Path(directory)
    (root / "lib").mkdir()
    (root / "prototypes.h").write_text(
        'void logit(const char *, const char *, ...);\n'
        '#define LOG_STATUS "status"\n'
    )
    (root / "probe.cpp").write_text(PROBE)
    shutil.copy(CONFIG, root / "lib/hardcore.cfg")

    binary = root / "probe"
    subprocess.run(
        [
            "g++",
            "-std=c++20",
            "-fsanitize=address,undefined",
            "-fno-pie",
            "-no-pie",
            f"-I{root}",
            f"-I{HEADER_DIR}",
            str(SOURCE),
            str(root / "probe.cpp"),
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], cwd=root, check=True)

    overridden = (root / "lib/hardcore.cfg").read_text()
    overridden = overridden.replace("death.max.count=3", "death.max.count=2")
    overridden = overridden.replace("bonus.hp.per.level=2", "bonus.hp.per.level=7")
    overridden = overridden.replace("bonus.damage.outgoing.multiplier=1.09", "bonus.damage.outgoing.multiplier=3.0")
    overridden = overridden.replace("bonus.damage.incoming.multiplier=0.91", "bonus.damage.incoming.multiplier=0.05")
    overridden = overridden.replace("score.display.divisor=100", "score.display.divisor=250")
    overridden = overridden.replace("score.epic.points=100", "score.epic.points=300")
    overridden = overridden.replace("mode.disable.in.ctf=true", "mode.disable.in.ctf=false")
    overridden = overridden.replace("level.loss.protected.at=50", "level.loss.protected.at=52")
    (root / "lib/hardcore.cfg").write_text(overridden)
    subprocess.run([str(binary), "override"], cwd=root, check=True)

    invalid = overridden.replace("death.max.count=2", "death.max.count=0")
    invalid = invalid.replace("bonus.hp.per.level=7", "bonus.hp.per.level=101")
    invalid = invalid.replace("score.display.divisor=250", "score.display.divisor=0")
    invalid = invalid.replace("score.epic.points=300", "score.epic.points=-1")
    (root / "lib/hardcore.cfg").write_text(invalid)
    subprocess.run([str(binary), "invalid", "bounds"], cwd=root, check=True)

    # A missing file or death-limit key must also keep the three-life policy.
    (root / "lib/hardcore.cfg").write_text("death.permadeath=true\n")
    subprocess.run([str(binary)], cwd=root, check=True)
    (root / "lib/hardcore.cfg").unlink()
    subprocess.run([str(binary)], cwd=root, check=True)

print("hardcore configuration runtime contract passed")
