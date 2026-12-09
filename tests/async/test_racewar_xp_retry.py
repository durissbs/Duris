#!/usr/bin/env python3
"""Exercise the real XP tally/flush code against a rejecting asynchronous queue."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "src/world/limits.c").read_text()
start = source.index("namespace\n{\nstruct xp_hour_tally")
end = source.index("\ntemplate <typename Amount> static int gain_exp_amount", start)
code = source[start:end]
harness = r'''
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <map>
#include <string>
#include <tuple>
#include <vector>
struct Character { int pid; int racewar; int level; };
using P_char = Character *;
#define IS_NPC(ch) false
#define GET_LEVEL(ch) ((ch)->level)
#define GET_PID(ch) ((ch)->pid)
#define GET_RACEWAR(ch) ((ch)->racewar)
#define MINLVLIMMORTAL 57
#define LOG_FILE "test"
static time_t clock_now = 3601;
#define time(arg) clock_now
static bool admit = false;
static unsigned attempts = 0;
static std::vector<std::string> accepted;
static void logit(const char *, const char *, ...) {}
static std::string sql_format(const char *, ...) __attribute__((format(printf, 1, 2)));
static std::string sql_format(const char *format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    return text;
}
static bool sql_queue(const char *, const char *query) {
    ++attempts;
    if (!admit) return false;
    accepted.emplace_back(query);
    return true;
}
''' + code + r'''
int main() {
    Character p{42, 1, 50};
    tally_racewar_xp(&p, 100, 80);
    clock_now = 7200;
    flush_racewar_xp(false);
    assert(attempts == 1 && xp_hour_tallies.size() == 1);
    tally_racewar_xp(&p, 200, 150);
    flush_racewar_xp(false);
    assert(attempts == 1 && xp_hour_tallies.size() == 2);
    clock_now++;
    admit = true;
    flush_racewar_xp(false);
    assert(accepted.size() == 1 && xp_hour_tallies.size() == 1);
    assert(accepted[0].find("FROM_UNIXTIME(3600),42,1,1,100,80") != std::string::npos);
    assert(accepted[0].find("7200") == std::string::npos);
    flush_racewar_xp(false);
    assert(accepted.size() == 2 && xp_hour_tallies.empty());
    assert(accepted[1].find("FROM_UNIXTIME(7200),42,1,1,200,150") != std::string::npos);
    tally_racewar_xp(&p, 30, 20);
    flush_racewar_xp(false);
    assert(accepted.size() == 2 && xp_hour_tallies.size() == 1);
    clock_now = 7260;
    admit = false;
    flush_racewar_xp(false);
    assert(xp_hour_tallies.size() == 1);
    ++clock_now;
    admit = true;
    flush_racewar_xp(false);
    assert(accepted.size() == 3 && xp_hour_tallies.empty());
    assert(accepted[2].find("FROM_UNIXTIME(7200),42,1,1,30,20") != std::string::npos);
    tally_racewar_xp(&p, 50, 40);
    flush_racewar_xp(true);
    assert(accepted.size() == 4 && xp_hour_tallies.empty());
    assert(accepted[3].find("FROM_UNIXTIME(7200),42,1,1,50,40") != std::string::npos);
    for (int pid = 1; pid <= 257; ++pid) {
        p.pid = pid;
        tally_racewar_xp(&p, 1, 1);
    }
    clock_now = 10800;
    flush_racewar_xp(false);
    assert(xp_hour_tallies.size() == 1);
    flush_racewar_xp(false);
    assert(xp_hour_tallies.empty());
    puts("racewar XP retry and hour boundaries passed");
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "xp.cpp"
    binary = Path(directory) / "xp"
    cpp.write_text(harness)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wformat=2",
                    str(cpp),
                    "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
