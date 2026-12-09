#!/usr/bin/env python3
"""Exercise the real XP batch and collection-segment code against a controlled writer."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "src/world/limits.c").read_text()
start = source.index("namespace\n{\nstruct xp_hour_tally")
end = source.index("\ntemplate <typename Amount> static int gain_exp_amount", start)
code = source[start:end]
harness = r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <sys/random.h>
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
struct sql_write_receipt {
    std::atomic<bool> finished{false};
    bool ok = false;
    unsigned int error_code = 0;
};
struct MYSQL {};
static MYSQL connection;
static MYSQL *DB = &connection;
static bool admit = false, direct_ok = true;
static std::vector<std::vector<std::string>> accepted;
static std::vector<std::shared_ptr<sql_write_receipt>> receipts;
static std::vector<std::string> plain, direct, logs;
static time_t cargo_oldest = 0;
time_t racewar_cargo_oldest_pending(void) { return cargo_oldest; }
static int mysql_real_query(MYSQL *, const char *sql, unsigned long size) {
    direct.emplace_back(sql, size);
    return direct_ok ? 0 : 1;
}
static void logit(const char *, const char *format, ...) { logs.emplace_back(format); }
static std::string sql_format(const char *, ...) __attribute__((format(printf, 1, 2)));
static std::string sql_format(const char *format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    return text;
}
static bool sql_queue_statements(std::vector<std::string> statements,
                                 std::shared_ptr<sql_write_receipt> receipt) {
    if (!admit) return false;
    accepted.push_back(statements);
    receipts.push_back(receipt);
    return true;
}
static bool sql_queue(const char *format, ...) __attribute__((format(printf, 1, 2)));
static bool sql_queue(const char *format, ...) {
    if (!admit) return false;
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    plain.emplace_back(text);
    return true;
}
static void finish(size_t index, bool ok, unsigned error = 0) {
    receipts.at(index)->ok = ok;
    receipts.at(index)->error_code = error;
    receipts.at(index)->finished.store(true);
}
static bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }
''' + code + r'''
int main() {
    // Boot closes segments a stopped process left open, then records this one.
    admit = true;
    racewar_collector_boot();
    assert(plain.size() == 2 && has(plain[0], "SET ended_at=NOW(6) WHERE ended_at IS NULL"));
    assert(has(plain[1], "INSERT INTO racewar_collector_run") && has(plain[1], "FROM_UNIXTIME(3601)"));
    const std::string first_segment = segment.id;
    admit = false;

    Character p{42, 1, 50};
    tally_racewar_xp(&p, 100, 80);
    clock_now = 7200;
    assert(!flush_racewar_xp(false) && accepted.empty() && xp_batches.size() == 1);
    tally_racewar_xp(&p, 200, 150);
    flush_racewar_xp(false); // a new minute: the current hour's tally is cut too
    assert(xp_batches.size() == 2 && xp_hour_tallies.empty());
    // The heartbeat never claims a fact still in memory.
    admit = true;
    racewar_collector_pulse();
    assert(has(plain.back(), "FROM_UNIXTIME(3601)) ON DUPLICATE KEY UPDATE confirmed_through=GREATEST"));
    clock_now++;
    flush_racewar_xp(false);
    assert(accepted.size() == 2);
    const auto batch = accepted[0];
    assert(batch.size() == 3 && has(batch[0], "INSERT INTO racewar_collector_run"));
    assert(has(batch[1], "INSERT INTO xp_batch_receipt") && has(batch[1], first_segment.c_str()));
    assert(has(batch[2], "FROM_UNIXTIME(3600),42,1,1,100,80") && !has(batch[2], "7200"));
    assert(has(accepted[1][2], "FROM_UNIXTIME(7200),42,1,1,200,150"));
    // A lost COMMIT reply retries the same batch ID; the receipt refuses a second count.
    finish(0, false, 2013);
    finish(1, true);
    clock_now += 2;
    assert(!flush_racewar_xp(false) && accepted.size() == 2); // backing off
    clock_now += 5;
    assert(!flush_racewar_xp(false) && accepted.size() == 3 && accepted[2] == batch);
    finish(2, false, 1062);
    assert(flush_racewar_xp(true) && xp_batches.empty() && accepted.size() == 3);
    // A minute's tallies wait for the next minute; a drain takes them now.
    tally_racewar_xp(&p, 30, 20);
    flush_racewar_xp(false);
    assert(xp_hour_tallies.size() == 1 && accepted.size() == 3);
    assert(!flush_racewar_xp(true) && accepted.size() == 4);
    finish(3, true);
    assert(flush_racewar_xp(true));
    // An error that rolled back cannot succeed on retry: the batch is a recorded gap.
    tally_racewar_xp(&p, 7, 7);
    assert(!flush_racewar_xp(true) && accepted.size() == 5);
    finish(4, false, 1114);
    assert(flush_racewar_xp(false) && segment_tainted && accepted.size() == 5);
    segment_tainted = false; // (rotation is exercised below)
    // A lost connection may hide a commit: the same ID waits five seconds, then retries.
    tally_racewar_xp(&p, 8, 8);
    assert(!flush_racewar_xp(true) && accepted.size() == 6);
    finish(5, false, 2013);
    flush_racewar_xp(false);
    assert(accepted.size() == 6);
    clock_now += 5;
    flush_racewar_xp(false);
    assert(accepted.size() == 7 && accepted[6] == accepted[5]);
    finish(6, true);
    assert(flush_racewar_xp(true));

    // A fact still pending (such as a Divine trade awaiting completion) blocks a clean end.
    cargo_oldest = clock_now - 30;
    racewar_collector_finish();
    assert(direct.empty());
    cargo_oldest = 0;

    // Copyover/shutdown after confirmation ends the segment with everything confirmed.
    clock_now = 7300;
    racewar_collector_finish();
    assert(direct.size() == 1 && has(direct[0], first_segment.c_str()) &&
           has(direct[0], "FROM_UNIXTIME(7300),FROM_UNIXTIME(7300)) ON DUPLICATE"));
    assert(segment.id.empty());
    // A copyover that fails after finishing records the next segment from the finish
    // time at once; a lazily created segment would leave the time before it uncovered.
    clock_now = 7310;
    racewar_collector_resume();
    assert(direct.size() == 2 && segment.started_at == 7300 &&
           has(direct[1], "FROM_UNIXTIME(7300),FROM_UNIXTIME(7300)) ON DUPLICATE KEY UPDATE run_id"));
    racewar_collector_resume();
    assert(direct.size() == 2); // only once per finish
    clock_now = 7300;

    // A lost fact taints the segment: the next pulse ends it without advancing its
    // confirmed time and opens the next one in the same transaction.
    tally_racewar_xp(&p, 1, 1);
    racewar_collector_pulse();
    const std::string tainted = segment.id;
    for (int pid = 0; pid < 16384; ++pid) {
        p.pid = 1000 + pid;
        tally_racewar_xp(&p, 1, 1);
    }
    assert(segment_tainted && has(logs.back(), "outcome=gap"));
    const size_t logged = logs.size();
    tally_racewar_xp(&p, 1, 1);
    p.pid = 99999;
    tally_racewar_xp(&p, 1, 1);
    assert(logs.size() == logged); // one log per tainted segment
    racewar_collector_finish();
    assert(direct.size() == 2); // never a clean end over a lost fact
    clock_now = 7400;
    const size_t before = accepted.size();
    racewar_collector_pulse();
    assert(!segment_tainted && segment.id != tainted && accepted.size() == before + 1);
    const auto &rotation = accepted.back();
    assert(rotation.size() == 2 && has(rotation[0], segment.id.c_str()) &&
           has(rotation[1], tainted.c_str()) && has(rotation[1], "FROM_UNIXTIME(7401)) ON DUPLICATE KEY UPDATE ended_at=COALESCE"));
    racewar_collector_finish();
    assert(direct.size() == 2); // the rotation is not yet confirmed
    finish(receipts.size() - 1, false, 2013);
    racewar_collector_pulse();
    assert(accepted.back() == accepted[before]); // retried as one transaction
    finish(receipts.size() - 1, true);
    racewar_collector_pulse();
    assert(segment_rotations.empty());
    cargo_oldest = 7250; // older than the XP still in memory (7300)
    clock_now = 7500;
    racewar_collector_pulse();
    assert(has(plain.back(), "FROM_UNIXTIME(7250)) ON DUPLICATE"));
    puts("racewar XP batches, exactly-once retry and collection segments passed");
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "xp.cpp"
    binary = Path(directory) / "xp"
    cpp.write_text(harness)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wformat=2",
                    "-fsanitize=address,undefined", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
