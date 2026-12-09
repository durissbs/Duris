#!/usr/bin/env python3
"""Exercise real cargo audit queue admission, commit receipts and drain custody."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / "src/ships/ship_cargo.c").read_text()
start = source.index("namespace\n{\nstruct cargo_audit_pending")
harness = r'''
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <memory>
#include <new>
#include <string>
#include <vector>
#define NUM_PORTS 20
#define LOG_SHIP "ship"
static time_t clock_now = 3600;
#define time(arg) clock_now
struct sql_write_receipt {
    std::atomic<bool> finished{false};
    bool ok = false;
    unsigned int error_code = 0;
};
static bool admit = false;
static bool booting = false;
static unsigned attempts = 0;
static std::vector<std::string> accepted;
static std::vector<std::shared_ptr<sql_write_receipt>> receipts;
static std::vector<std::string> logs;
static bool sql_async_booting() { return booting; }
static unsigned gaps = 0;
static std::string racewar_collector_segment_sql() { return "SEGMENT"; }
static time_t divine_pending = 0;
static time_t divine_trade_runtime_pending_since() { return divine_pending; }
static void racewar_collector_gap(const char *) { ++gaps; }
static void logit(const char *, const char *fmt, ...) {
    logs.emplace_back(fmt);
}
static std::string sql_format(const char *, ...) __attribute__((format(printf, 1, 2)));
static std::string sql_format(const char *fmt, ...) {
    char text[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    return text;
}
static bool sql_queue_statements(std::vector<std::string> statements,
                                 std::shared_ptr<sql_write_receipt> receipt) {
    ++attempts;
    if (!admit) return false;
    assert(statements.size() == 2 && statements[0] == "SEGMENT"); // the segment row commits with the fact
    accepted.push_back(statements.at(1));
    receipts.push_back(receipt);
    return true;
}
''' + source[start:] + r'''
int main() {
    // Faction and level are fixed at the event; a delayed retry cannot rewrite them.
    record_cargo_trade(42, 1, 30, 3600, 3, true, false, 1, 2, 5, 800, 100);
    assert(cargo_audit_queue.size() == 1 && racewar_cargo_oldest_pending() == 3600);
    flush_racewar_cargo(false);
    assert(attempts == 1 && accepted.empty());
    flush_racewar_cargo(false);
    assert(attempts == 1);
    // A rejected drain keeps the row and reports that custody is not proven.
    assert(!flush_racewar_cargo(true) && cargo_audit_queue.size() == 1);
    assert(logs.back().find("unconfirmed_at_drain") != std::string::npos);
    clock_now = 3660;
    admit = true;
    flush_racewar_cargo(false);
    assert(accepted.size() == 1 && cargo_audit_queue.size() == 1);
    assert(accepted[0].find("VALUES(FROM_UNIXTIME(3600),42,1,30,3,2,1,1,2,5,800,100)") !=
           std::string::npos);
    flush_racewar_cargo(false);
    assert(attempts == 3);
    receipts[0]->error_code = 2013;
    receipts[0]->finished.store(true);
    flush_racewar_cargo(false);
    assert(cargo_audit_queue.empty() && attempts == 3 && racewar_cargo_oldest_pending() == 0);
    divine_pending = 3500; // a Divine trade's row arrives only with its completion
    assert(racewar_cargo_oldest_pending() == 3500);
    divine_pending = 0;
    assert(logs.back().find("write_unconfirmed") != std::string::npos && gaps == 1);
    // Admitted but not yet committed is still not custody.
    record_cargo_trade(42, 2, 12, 3660, 3, true, false, 1, 2, 5, 800, 100);
    assert(!flush_racewar_cargo(true));
    receipts[1]->ok = true;
    receipts[1]->finished.store(true);
    assert(flush_racewar_cargo(true));
    assert(cargo_audit_queue.empty() && accepted.size() == 2);
    for (size_t i = 0; i < 65; ++i)
        record_cargo_trade(42, 1, 30, 3660, 3, true, false, 1, 2, 1, 1, 1);
    flush_racewar_cargo(false);
    assert(accepted.size() == 66);
    flush_racewar_cargo(false);
    assert(accepted.size() == 67);
    puts("cargo admission retention, captured actor facts, uncertain completion and drain custody passed");
}
'''
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "cargo.cpp"
    binary = Path(directory) / "cargo"
    cpp.write_text(harness)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wformat=2",
                    str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
