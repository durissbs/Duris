#!/usr/bin/env python3
"""Racewar score job: pure measures, and with --mysql a scored run on a disposable schema.

  python3 tests/async/test_racewar_score_job.py
  tests/async/run_racewar_score_job_mysql.sh      (applies the schema, then --mysql)
"""

from fractions import Fraction
from pathlib import Path
import json
import os
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import racewar_score_job as job  # noqa: E402

H = job.HOUR


class MeasureTests(unittest.TestCase):
    def test_zone_split_cap_and_weight(self):
        rows = [
            ("a", 10, "d1", 2, 1, 1), ("a", 10, "d1", 2, 2, 3),  # mixed group: good 1/4, evil 3/4
            ("b", 10, "d1", 2, 1, 2),                            # same zone, day: good capped at 1
            ("c", 11, "d1", 0, 2, 1),                            # difficulty 0 weighs 1
        ]
        credit, touches = job.zone_credit(rows)
        self.assertEqual(touches, 3)
        self.assertEqual(credit[1], 2)  # min(1/4 + 1, 1) * 2
        self.assertEqual(credit[2], Fraction(3, 4) * 2 + 1)

    def test_online_minutes_union_cap_and_exclusions(self):
        start, end = 0, 10 * H
        L, O = job.LOGIN, job.LOGOUT
        events = [
            (1, 1 * H, L, "acct", 1, 30, 0), (1, 3 * H, O, "acct", 1, 30, 0),     # 2h
            (2, 2 * H, L, "acct", 1, 40, 0), (2, 4 * H, O, "acct", 1, 40, 0),     # overlaps: +1h
            (3, -1 * H, L, "other", 2, 20, 0),                                   # crash: capped 8h, clipped 7h
            (4, 1 * H, L, "staff", 1, 60, 0), (5, 1 * H, L, "flagged", 2, 20, 1),  # staff excluded
            (6, 1 * H, L, None, 1, 20, 0), (7, 1 * H, L, "neutral", 4, 20, 0),   # legacy and neutral
        ]
        minutes, accounts = job.online_minutes(events, start, end)
        self.assertEqual(minutes[1], 180)
        self.assertEqual(minutes[2], 420)
        self.assertEqual(accounts, 2)


def mysql(statement: str) -> str:
    command = ["mysql", "--protocol=tcp", "-h", os.environ["DB_HOST"], "-P", os.environ["DB_PORT"],
               "-u", os.environ["DB_USER"], "-N", "-B", os.environ["DB_NAME"], "-e", statement]
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout.strip()


def seed(now: int) -> None:
    """Six days of facts in which good leads every domain."""
    t = now - 2 * 86400
    stamp = f"FROM_UNIXTIME({t})"
    sql = ["SET FOREIGN_KEY_CHECKS=0", "SET time_zone='+00:00'",
           f"INSERT INTO session_audit_outcome(operation_id,pid,event_type,occurred_at,account_name,"
           f"is_staff,racewar,level) VALUES(UNHEX(MD5('first')),9000,1,FROM_UNIXTIME({now - 8 * 86400}),"
           "'first',0,1,10)"]
    # Land PvP: 9 good kills of distinct evil victims, 3 evil kills.
    for i, side in enumerate([1] * 9 + [2] * 3):
        op = f"UNHEX(MD5('kill{i}'))"
        sql.append(f"INSERT INTO combat_outcome(operation_id,pkill_event_id,victim_pid,room_vnum,"
                   f"participant_count,created_at) VALUES({op},{i + 1},{2000 + i},1,2,{stamp})")
        for index, (role, pid, racewar, frags) in enumerate(((1, 1000 + i, side, 1),
                                                             (3, 2000 + i, 3 - side, -1))):
            sql.append(f"INSERT INTO combat_outcome_participant(operation_id,participant_index,pid,role,"
                       f"flags,frag_delta,epic_delta,wallet_delta_copper,frag_after,frag_revision,"
                       f"epic_revision,wallet_revision,bank_revision,racewar,level) VALUES({op},{index},"
                       f"{pid},{role},0,{frags},0,0,0,0,0,0,0,{racewar},40)")
    # Zones: 7 good and 3 evil solo touches of distinct zones.
    for i, side in enumerate([1] * 7 + [2] * 3):
        op = f"UNHEX(MD5('zone{i}'))"
        sql.append(f"INSERT INTO zone_touch_outcome(operation_id,zone_number,toucher_pid,boot_time,touched_at,"
                   f"group_size,epic_value,alignment_delta,created_at,difficulty) VALUES({op},{100 + i},"
                   f"{3000 + i},0,0,1,1,0,{stamp},1)")
        sql.append(f"INSERT INTO zone_touch_outcome_participant(operation_id,participant_index,pid,epic_value,"
                   f"racewar,level) VALUES({op},0,{3000 + i},1,{side},40)")
    # Population: 7 good and 3 evil accounts online for an hour each.
    for i, side in enumerate([1] * 7 + [2] * 3):
        for event, when in ((1, t), (2, t + H)):
            sql.append(f"INSERT INTO session_audit_outcome(operation_id,pid,event_type,occurred_at,account_name,"
                       f"is_staff,racewar,level) VALUES(UNHEX(MD5('s{i}{event}')),{4000 + i},{event},"
                       f"FROM_UNIXTIME({when}),'acct{i}',0,{side},40)")
    # Naval: 6 good and 4 evil sinkings of the other side's ships.
    for i, side in enumerate([1] * 6 + [2] * 4):
        sql.append(f"INSERT INTO ship_sink_event(occurred_at,ship_id,ship_class,ship_racewar,owner_pid,"
                   f"attacker_ship_id,attacker_class,attacker_racewar,attacker_pid) VALUES({stamp},{i},1,"
                   f"{3 - side},{5000 + i},{50 + i},1,{side},{5100 + i})")
    # Cargo: 8 good and 2 evil sales of 1000 copper.
    for i, side in enumerate([1] * 8 + [2] * 2):
        sql.append(f"INSERT INTO cargo_trade(occurred_at,pid,racewar,level,ship_id,action,goods,commodity,port,"
                   f"crates,amount_copper,cost_basis_copper) VALUES({stamp},{6000 + i},{side},40,1,2,1,0,1,"
                   f"5,1000,500)")
    # Progression: 6 good and 4 evil players with 100 base XP each.
    for i, side in enumerate([1] * 6 + [2] * 4):
        sql.append(f"INSERT INTO xp_gain_hour(hour_start,pid,racewar,gains,requested_xp,applied_xp) "
                   f"VALUES(FROM_UNIXTIME({t // H * H}),{7000 + i},{side},1,100,90)")
    mysql("; ".join(sql))


def run_job(now: int) -> str:
    environment = dict(os.environ)
    for name in ("HOST", "PORT", "USER"):
        environment[job.ENV + name] = os.environ["DB_" + name]
    environment[job.ENV + "DATABASE"] = os.environ["DB_NAME"]
    environment[job.ENV + "PASSWORD"] = os.environ["DB_PASSWD"]
    result = subprocess.run([sys.executable, str(ROOT / "scripts/racewar_score_job.py"), "--now", str(now)],
                            env=environment, check=False, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return result.stdout


def mysql_journey() -> None:
    now = 1_800_000_000 // H * H + 20 * 60
    seed(now)
    assert "scored 1 hour" in run_job(now), "first run scores only the last complete hour"
    # 30*.75 + 25*.7 + 20*.7 + 8*.6 + 7*.8 + 10*.6 = 70.4 for good: evil is weaker, tier 3 for evil.
    good, coverage, wanted, tier, streak, available, domains = mysql(
        "SELECT good_score,coverage,target_tier,tier,streak,available,domains FROM racewar_score").split("\t")
    assert (good, coverage, wanted, tier, streak, available) == ("70.400000", "100", "-3", "0", "1", "1"), good
    assert json.loads(domains)["cargo"] == {"good": 8000.0, "evil": 2000.0, "samples": 10}
    assert "scored 3 hour" in run_job(now + 3 * H), "catch-up scores each missed hour"
    assert mysql("SELECT MAX(streak), MIN(tier), COUNT(*) FROM racewar_score") == "4\t0\t4"
    assert "scored 0 hour" in run_job(now + 3 * H), "a repeated run scores nothing"
    print("racewar score job MariaDB journey passed")


if __name__ == "__main__":
    if "--mysql" in sys.argv:
        mysql_journey()
    else:
        unittest.main()
