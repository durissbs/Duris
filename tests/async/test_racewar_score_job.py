#!/usr/bin/env python3
"""Racewar score job: pure measures, and with --mysql a scored run on a disposable schema.

  python3 tests/async/test_racewar_score_job.py
  tests/async/run_racewar_score_job_mysql.sh      (applies the schema, then --mysql)
"""

from fractions import Fraction
from pathlib import Path
import hashlib
import json
import os
import struct
import subprocess
import sys
import unittest
from unittest.mock import patch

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

    def test_epic_bottles_are_not_earned(self):
        with patch.object(job, "run_sql", return_value=[["1", "100", "10"]]) as query:
            job.epics(0, H, True)
            self.assertIn("e.reason_type IN (1,2,3,4,5,6,7,8,10,11,22,23)",
                          query.call_args.args[0])
            query.return_value = [["1", "0", "616C696365", "616C696365", "0"]]
            job.population(0, H, True)
            self.assertIn("e.reason_type IN (1,2,3,4,5,6,7,8,10,11,22,23)",
                          query.call_args.args[0])

    def test_account_hours_use_historical_identity_and_split_cross_faction(self):
        rows = [
            ("1", "10", "41", "41", "0"),
            ("1", "10", "41", "41", "0"),  # another character, same account
            ("2", "10", "41", "41", "0"),  # same hour, both factions
            ("2", "11", "42", "NULL", "1"),  # first login within hour
        ]
        result = job.account_hour_credit(rows, True)
        self.assertEqual((result.good, result.evil, result.samples, result.complete),
                         (Fraction(1, 2), Fraction(3, 2), 2, True))
        for ambiguous in (("1", "10", "NULL", "NULL", "0"),
                          ("1", "10", "43", "41", "1"),
                          ("1", "10", "41", "?", "1"),
                          ("1", "10", "41", "41", "2")):
            self.assertFalse(job.account_hour_credit(rows + [ambiguous], True).complete)

    def test_read_only_export_preserves_exact_values_and_unknown_health(self):
        from racewar_scoring import Domain
        measures = {name: lambda start, end, full: Domain(Fraction(1, 3), 2, 10, True)
                    for name in job.DOMAINS}
        with patch.object(job, "season", return_value=(5, 0)), \
                patch.object(job, "observation_start", return_value=0), \
                patch.object(job, "MEASURES", measures):
            row = job.export_window(0, H, H + job.LAG)
            self.assertFalse(row["full_window"])
            self.assertEqual(row["season_epoch"], 5)
            self.assertEqual(row["domains"]["zones"]["good"], "1/3")
            self.assertEqual(row["domains"]["zones"]["source_health"], "unknown")
            with self.assertRaises(ValueError):
                job.export_window(0, H, H)
            with self.assertRaises(ValueError):
                job.export_window(1, H, H + job.LAG)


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
    # Epics: 6 good and 4 evil players earn 100; a purchase and a staff award do not count.
    for i, side in enumerate([1] * 6 + [2] * 4):
        sql.append(f"INSERT INTO epic_ledger(operation_id,pid,delta,balance_after,epic_revision,reason_type,"
                   f"source_site,created_at,racewar,level) VALUES(UNHEX(MD5('epic{i}')),{8000 + i},100,100,1,1,"
                   f"1,{stamp},{side},40)")
    sql.append(f"INSERT INTO epic_ledger(operation_id,pid,delta,balance_after,epic_revision,reason_type,"
               f"source_site,created_at,racewar,level) VALUES(UNHEX(MD5('bought')),8100,500,500,1,12,1,{stamp},2,40),"
               f"(UNHEX(MD5('staff')),8101,500,500,1,1,1,{stamp},2,60),"
               f"(UNHEX(MD5('bottle')),8102,500,500,1,9,1,{stamp},2,40)")
    # Artifacts: two major artifacts on good players, one on evil, one on the ground.
    sql.append("INSERT INTO player_data(pid,name,racewar,level) VALUES(8200,'HolderA',1,50),(8201,'HolderB',1,50),"
               "(8202,'HolderC',2,50)")
    sql.append("INSERT INTO artifacts(vnum,owned,location,type,locType) VALUES(90001,'Y',8200,1,3),"
               "(90002,'Y',8201,1,3),(90003,'Y',8202,1,3),(90004,'N',1234,1,4)")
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
    # Every active fixture character has an immutable login identity.
    for pid in (*range(1000, 1012), *range(2000, 2012), *range(3000, 3010),
                *range(6000, 6010), *range(7000, 7010), *range(8000, 8010)):
        sql.append(f"INSERT INTO session_audit_outcome(operation_id,pid,event_type,occurred_at,account_name,"
                   f"is_staff,racewar,level) VALUES(UNHEX(MD5('login{pid}')),{pid},1,"
                   f"FROM_UNIXTIME({t // H * H - 1}),'fixture{pid}',0,1,40)")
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
    # Active account-hours: every fact is in one hour, so each active character counts once:
    # good 9+3 combat, 7 zones, 8 cargo, 6 XP, 6 epics = 39; evil 12+3+2+4+4 = 25.
    # 15*.75 + 25*.7 + 25*.6 + 20*39/64 + 8*.6 + 7*.8 = 66.3375 for good: tier 3 for evil.
    good, coverage, wanted, tier, streak, available, domains = mysql(
        "SELECT good_score,coverage,target_tier,tier,streak,available,domains FROM racewar_score").split("\t")
    assert (good, coverage, wanted, tier, streak, available) == ("NULL", "0", "NULL", "0", "0", "0"), good
    detail = json.loads(domains)
    assert detail["cargo"] == {"good": 8000.0, "evil": 2000.0, "samples": 10, "valid": False, "source_health": "unknown", "sample_eligible": True}
    assert detail["epics"] == {"good": 600.0, "evil": 400.0, "samples": 10, "valid": False, "source_health": "unknown", "sample_eligible": True}
    assert detail["population"] == {"good": 39.0, "evil": 25.0, "samples": 64, "valid": False, "source_health": "unknown", "sample_eligible": True}
    assert detail["artifacts"] == {"good": 2, "evil": 1, "scored": False}
    assert "scored 3 hour" in run_job(now + 3 * H), "catch-up scores each missed hour"
    assert mysql("SELECT MAX(streak), MIN(tier), COUNT(*) FROM racewar_score") == "0\t0\t4"
    assert "scored 0 hour" in run_job(now + 3 * H), "a repeated run scores nothing"
    print("racewar score job MariaDB journey passed")
    stone_report_journey(now)


def stone_report_journey(now):
    # The disposable schema wrapper already applied the real migrations. Seed a
    # separate hour with a byte-accurate v5 projected receipt and child ledgers.
    from racewar_stone_values import read_snapshot, zone_summary, actual_epics

    start = (now // H + 1) * H
    stamp = f"FROM_UNIXTIME({start})"
    op = bytes.fromhex("a1" * 16)
    pids = (9500, 9501, 9502)
    awards = (150, 400, 70)
    group = len(pids)
    payload = struct.pack("<IIiiH", 77, pids[0], start, start, group)
    payload += struct.pack("<III", *pids)
    payload += struct.pack("<ihBQiB", 100, 0, 0, 12345, 50, 1)
    payload += struct.pack("<Bii", 3, 200, 6)
    for award in awards:
        payload += struct.pack("<iiBQd", award, 0, 0, 0, 100.0)
    payload += struct.pack("<H", 0)  # projected artifact-intent child count
    receipt = struct.pack("<HH", 5, len(payload)) + payload
    receipt += b"".join(struct.pack("<qQ", award, 1) for award in awards)
    receipt += struct.pack("<QQQ", 0, 0, 0) + op + b"\x00"
    receipt = receipt.ljust(1024, b"\x00")
    parent = f"UNHEX('{op.hex()}')"
    sql = ["SET FOREIGN_KEY_CHECKS=0", "SET time_zone='+00:00'",
           "INSERT INTO critical_operation_inbox(operation_id,command_hash,keys_hash,command_type,"
           "schema_version,payload_version,status,result_payload) "
           f"VALUES({parent},UNHEX(REPEAT('00',32)),UNHEX(REPEAT('00',32)),1,1,5,1,"
           f"UNHEX('{receipt.hex()}'))",
           "INSERT INTO zone_touch_outcome(operation_id,zone_number,toucher_pid,boot_time,touched_at,"
           f"group_size,epic_value,alignment_delta,created_at) VALUES({parent},77,{pids[0]},"
           f"{start},{start},{group},100,0,{stamp})"]
    child = None
    for index, (pid, side, award) in enumerate(zip(pids, (1, 2, 4), awards)):
        digest = hashlib.sha256(op + struct.pack("<IQ", 0x5a544132, pid)).digest()[:16]
        child = f"UNHEX('{digest.hex()}')"
        sql.append("INSERT INTO zone_touch_outcome_participant(operation_id,participant_index,pid,"
                   f"epic_value,racewar,level) VALUES({parent},{index},{pid},100,{side},50)")
        sql.append("INSERT INTO epic_ledger(operation_id,pid,delta,balance_after,epic_revision,"
                   f"reason_type,reason_id,source_site,created_at,racewar,level) VALUES({child},"
                   f"{pid},{award},{award},1,23,77,1,{stamp},{side},50)")
    # Separate PvP reward must affect the all-source aggregate, not the paired stones.
    sql.append("INSERT INTO epic_ledger(operation_id,pid,delta,balance_after,epic_revision,"
               f"reason_type,reason_id,source_site,created_at,racewar,level) VALUES(UNHEX(MD5('pvp-extra')),"
               f"9600,90,90,1,2,0,1,{stamp},2,50)")
    mysql("; ".join(sql))
    env = {job.ENV + name: os.environ["DB_" + name] for name in ("HOST", "PORT", "USER")}
    env.update({job.ENV + "DATABASE": os.environ["DB_NAME"],
                job.ENV + "PASSWORD": os.environ["DB_PASSWD"]})
    with patch.dict(os.environ, env):
        rows = read_snapshot(start, start + H)
        report = zone_summary(row[1:] for row in rows if row[0] == "zone")
        assert report["known_nominal_good"] == report["known_nominal_evil"] == "400", report
        assert report["known_nominal_other"] == "400", report
        assert report["paired_committed_good"] == 150 and report["paired_committed_evil"] == 400, report
        aggregate = actual_epics(row[1:] for row in rows if row[0] == "epic")
        assert aggregate["committed_earned_excluding_bottles"] == {"good": 150, "evil": 490}, aggregate
        # Inside one snapshot, a commit from another session stays invisible.
        with job.consistent_snapshot():
            before = read_snapshot(start, start + H)
            mysql(f"UPDATE epic_ledger SET delta=71 WHERE operation_id={child}")
            assert read_snapshot(start, start + H) == before
        rows = read_snapshot(start, start + H)
        report = zone_summary(row[1:] for row in rows if row[0] == "zone")
        assert report["unmatched_awards"] == 1 and report["observed_nominal_evil_pct"] is None, report
    print("paired stone report MariaDB journey passed")


if __name__ == "__main__":
    if "--mysql" in sys.argv:
        mysql_journey()
    else:
        unittest.main()
