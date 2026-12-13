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
        with patch.object(job, "run_sql", side_effect=[[["1", "100", "10"]], []]) as query:
            job.epics(0, H, True)
            self.assertIn("e.reason_type IN (1,2,3,4,6,7,8,10,11,22,23)",
                          query.call_args_list[0].args[0])
            query.side_effect = None
            query.return_value = [["1", "0", "616C696365", "616C696365", "0"]]
            job.population(0, H, True)
            self.assertIn("e.reason_type IN (1,2,3,4,5,6,7,8,10,11,22,23)",
                          query.call_args.args[0])

    def test_stone_assistance_is_not_earned(self):
        # Good earned 600 of which 100 was Phase 3 stone assistance; Evil 500.
        earned = [["1", "600", "6"], ["2", "500", "5"]]
        with patch.object(job, "run_sql", side_effect=[earned, [["1", "100"]]]) as query:
            measured = job.epics(0, H, True)
            self.assertIn("assist_bonus", query.call_args_list[1].args[0])
        with patch.object(job, "run_sql", side_effect=[[["1", "500", "6"], ["2", "500", "5"]], []]):
            self.assertEqual(measured, job.epics(0, H, True))

    def test_phase3_failure_does_not_block_observations(self):
        import racewar_phase3_publish as phase3
        with patch.object(phase3, "publish", side_effect=[SystemExit("timeout"), 6]) as publish:
            with self.assertRaises(SystemExit) as failed:
                phase3.publish_with_fallback(100)
            self.assertEqual(failed.exception.code, phase3.PHASE3_FAILED)
            self.assertEqual(publish.call_args.kwargs, {"observation_only": True, "reason": "SystemExit"})

    def test_phase3_revision_mismatch_does_not_block_scoring(self):
        from dataclasses import asdict, replace
        import racewar_phase3_publish as phase3
        from racewar_assistance import REVISION, initial
        old = initial(5)
        old = replace(old, state=replace(old.state, revision=REVISION-1, hour=10))
        with patch.object(job, "run_sql", return_value=[[json.dumps(asdict(old)), str(10*H), "NULL"]]):
            controller, exists = phase3.load_controller(5)
        self.assertTrue(exists)
        self.assertEqual(controller.state.revision, REVISION)
        self.assertEqual(controller.state.hour, -1)
        self.assertTrue(controller.bootstrap_used)
        self.assertFalse(controller.state.available)

    def test_phase3_quest_epics_are_not_standalone_activity(self):
        with patch.object(job, "run_sql", return_value=[]) as query:
            job.account_hour_rows(0, H)
            self.assertNotIn("e.reason_type<>5", query.call_args.args[0])
            job.account_hour_rows(0, H, exclude_quest_epics=True)
            sql = query.call_args.args[0]
            self.assertIn("e.reason_type<>5", sql)
            self.assertIn("FROM xp_gain_hour", sql)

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

    def test_read_only_export_preserves_exact_values_and_reports_health(self):
        from racewar_scoring import Domain
        measures = {name: lambda start, end, full: Domain(Fraction(1, 3), 2, 10, True)
                    for name in job.DOMAINS}
        with patch.object(job, "season", return_value=(5, 0)), \
                patch.object(job, "observation_start", return_value=0), \
                patch.object(job, "collector_health", return_value="gap"), \
                patch.object(job, "MEASURES", measures):
            row = job.export_window(0, H, H + job.LAG)
            self.assertFalse(row["full_window"])
            self.assertEqual(row["season_epoch"], 5)
            self.assertEqual(row["domains"]["zones"]["good"], "1/3")
            # Transactional facts are verified with their evidence; collected facts carry
            # the collector's health; ship sinkings have no witness.
            self.assertEqual((row["domains"]["zones"]["source_health"],
                              row["domains"]["zones"]["health_evidence"]),
                             ("verified", "critical transaction"))
            self.assertEqual(row["domains"]["cargo"]["source_health"], "gap")
            self.assertEqual(row["domains"]["population"]["health_evidence"], "")
            self.assertEqual(row["domains"]["naval_pvp"]["source_health"], "unknown")
            with self.assertRaises(ValueError):
                job.export_window(0, H, H)
            with self.assertRaises(ValueError):
                job.export_window(1, H, H + job.LAG)

    def test_health_is_read_before_the_facts(self):
        # A fact committing between the two reads must not be vouched for unseen.
        from racewar_scoring import Domain, State
        calls = []
        def health(start, end):
            calls.append("health")
            return {name: "verified" for name in job.DOMAINS}
        def measure(start, end, full):
            calls.append("fact")
            return Domain(1, 1, 10, True)
        with patch.object(job, "domain_health", side_effect=health), \
                patch.object(job, "MEASURES", {name: measure for name in job.DOMAINS}), \
                patch.object(job, "season", return_value=(5, 0)), \
                patch.object(job, "observation_start", return_value=0):
            job.score_hour(5, State(season=6, revision=job.POLICY_REVISION, hour=-1), 0, 0, {})
            self.assertEqual(calls[0], "health")
            calls.clear()
            job.export_window(0, H, H + job.LAG)
            self.assertEqual(calls[0], "health")

    def test_snapshot_deadline_and_large_stderr(self):
        # A real child blocks after filling stderr; the snapshot must abort and
        # reap it rather than deadlock while waiting for the result marker.
        program = "import sys,time; sys.stderr.write('x'*200000); sys.stderr.flush(); time.sleep(30)"
        with patch.object(job, "mysql_command", return_value=([sys.executable, "-c", program], dict(os.environ))), \
                patch.object(job, "SNAPSHOT_TIMEOUT", 0.2):
            with self.assertRaises(SystemExit):
                with job.consistent_snapshot():
                    self.fail("hung client returned a result")
        self.assertIsNone(job._snapshot)

    def test_collector_health_states(self):
        for rows, expected in (([["0", "0"]], "unknown"), ([["7200", "0"]], "unknown"),
                               ([["3600", "0"]], "verified"), ([["3600", "1"]], "gap")):
            with patch.object(job, "run_sql", return_value=rows):
                self.assertEqual(job.collector_health(3600, 7200), expected)

def mysql(statement: str) -> str:
    command = ["mysql", "--protocol=tcp", "-h", os.environ["DB_HOST"], "-P", os.environ["DB_PORT"],
               "-u", os.environ["DB_USER"], "-N", "-B", os.environ["DB_NAME"], "-e", statement]
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout.strip()


def seed(now: int) -> None:
    """Six days of facts in which good leads every domain."""
    t = now - 12 * H  # inside the one-day window
    stamp = f"FROM_UNIXTIME({t})"
    sql = ["SET FOREIGN_KEY_CHECKS=0", "SET time_zone='+00:00'",
           f"INSERT INTO session_audit_outcome(operation_id,pid,event_type,occurred_at,account_name,"
           f"is_staff,racewar,level) VALUES(UNHEX(MD5('first')),9000,1,FROM_UNIXTIME({now - 8 * 86400}),"
           "'first',0,1,10)",
           # One collection segment, running since before the window, has confirmed every
           # XP and cargo fact up to now.
           "INSERT INTO racewar_collector_run(run_id,started_at,confirmed_through) VALUES("
           f"UNHEX(MD5('segment')),FROM_UNIXTIME({now - 9 * 86400}),FROM_UNIXTIME({now}))"]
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
    # Fixed quest payouts must not change the earned epics domain.
    sql.append(f"INSERT INTO epic_ledger(operation_id,pid,delta,balance_after,epic_revision,reason_type,"
               f"source_site,created_at,racewar,level) VALUES(UNHEX(MD5('bartender')),8000,400,500,2,5,"
               f"1,{stamp},1,40)")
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
                   f"is_staff,account_created_at,racewar,level) VALUES(UNHEX(MD5('login{pid}')),{pid},1,"
                   f"FROM_UNIXTIME({t // H * H - 1}),'fixture{pid}',0,FROM_UNIXTIME(1600000000),1,40)")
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
    # Verified sources: combat, zones and epics commit transactionally; population and
    # cargo are confirmed by the collection segment; ship sinkings have no witness.
    # 100 * (15*.75 + 25*.7 + 25*.6 + 20*39/64 + 7*.8) / 92 = 66.888587 for good.
    good, coverage, wanted, tier, candidate, streak, available, domains = mysql(
        "SELECT good_score,coverage,target_tier,tier,candidate,streak,available,domains "
        "FROM racewar_score").split("\t")
    assert (good, coverage, wanted, tier, candidate, streak, available) == (
        "66.888587", "92", "-3", "0", "-1", "1", "1"), good
    detail = json.loads(domains)
    assert detail["cargo"] == {"good": 8000.0, "evil": 2000.0, "samples": 10, "valid": True,
                               "source_health": "verified", "sample_eligible": True}
    assert detail["population"]["good"] == 39.0 and detail["population"]["valid"]
    assert detail["naval_pvp"]["source_health"] == "unknown" and not detail["naval_pvp"]["valid"]
    assert detail["artifacts"] == {"good": 2, "evil": 1, "scored": False}
    # Later windows end after the segment's confirmed time: a gap withholds the score
    # and resets the consecutive-hour streak.
    assert "scored 3 hour" in run_job(now + 3 * H), "catch-up scores each missed hour"
    later = mysql("SELECT good_score,coverage,streak,available,"
                  "JSON_UNQUOTE(JSON_EXTRACT(domains,'$.population.source_health')) "
                  "FROM racewar_score ORDER BY hour_start LIMIT 3 OFFSET 1").splitlines()
    assert later == ["NULL\t65\t0\t0\tgap"] * 3, later
    assert "scored 0 hour" in run_job(now + 3 * H), "a repeated run scores nothing"
    print("racewar score job MariaDB journey passed")
    stone_report_journey(now)
    durable_observation_journey(now)
    phase3_publication_journey(now)


def stone_report_journey(now):
    # The disposable schema wrapper already applied the real migrations. Seed a
    # separate hour with a byte-accurate v5 projected receipt and child ledgers.
    from racewar_stone_values import read_snapshot, zone_summary, actual_epics
    from racewar_progression import stone_rows, stone_totals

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
           f"VALUES({parent},UNHEX(REPEAT('00',32)),UNHEX(REPEAT('00',32)),12,1,5,1,"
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
        restricted_scorer_journey(start, rows)
        assert stone_totals(stone_rows(start, start + H), {start//H}) == (1, 1, [150, 400], [400, 400], 0)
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
        # Decode the earlier v4 payout layout and v6's exact assistance bonus through SQL.
        mysql(f"UPDATE epic_ledger SET delta=70 WHERE operation_id={child}")
        award_start = 47 + 4 * group
        old = payload[:award_start-9] + payload[award_start:]
        boosted = payload[:award_start] + b"".join(
            payload[award_start+25*i:award_start+25*(i+1)] + struct.pack("<i", 20 if i == 0 else 0)
            for i in range(group)) + payload[-2:]
        for version, body, bonus in ((4, old, 0), (6, boosted, 20)):
            projection = (struct.pack("<HH", version, len(body)) + body).ljust(1024, b"\0")
            mysql(f"UPDATE critical_operation_inbox SET payload_version={version},"
                  f"result_payload=UNHEX('{projection.hex()}') WHERE operation_id={parent}; "
                  f"UPDATE zone_touch_outcome_participant SET assist_bonus={bonus} "
                  f"WHERE operation_id={parent} AND participant_index=0")
            total = stone_totals(stone_rows(start, start + H), {start//H})
            assert total == (1, int(version == 6), [150-bonus, 400],
                             [400, 400] if version == 6 else [0, 0], bonus), total
    print("paired stone report MariaDB journey passed")


def restricted_scorer_journey(start, expected_rows):
    """Real database account: required queries succeed; raw data stays denied."""
    from racewar_phase2_readiness import coverage_checks
    from racewar_stone_values import read_snapshot

    database = os.environ["DB_NAME"]
    account = "'racewar_view_test'@'%'"
    password = "disposable-racewar-view-test"
    mysql(f"CREATE USER {account} IDENTIFIED BY '{password}'")
    try:
        for table in ("racewar_stone_receipt", "racewar_divine_receipt",
                      "racewar_telemetry_progression", "racewar_telemetry_gap",
                      "epic_ledger", "cargo_trade", "xp_gain_hour"):
            mysql(f"GRANT SELECT ON {database}.{table} TO {account}")
        expected = coverage_checks(start, start + H, (1, 1))
        with patch.dict(os.environ, {job.ENV + "USER": "racewar_view_test",
                                     job.ENV + "PASSWORD": password}):
            assert sorted(map(tuple, read_snapshot(start, start + H))) == sorted(map(tuple, expected_rows))
            assert coverage_checks(start, start + H, (1, 1)) == expected
            for query in ("SELECT result_payload FROM critical_operation_inbox LIMIT 1",
                          "SELECT * FROM telemetry_interval LIMIT 1",
                          "SELECT result_payload FROM racewar_stone_receipt LIMIT 1",
                          "SELECT pid FROM racewar_telemetry_progression LIMIT 1"):
                command, env = job.mysql_command("-e", query)
                denied = subprocess.run(command, env=env, capture_output=True, text=True)
                assert denied.returncode != 0 and (
                    "denied" in denied.stderr.lower() or "unknown column" in denied.stderr.lower()), denied.stderr
    finally:
        mysql(f"DROP USER {account}")
    print("Restricted scorer database access journey passed")


def durable_observation_journey(now):
    env = {job.ENV + name: os.environ["DB_" + name] for name in ("HOST", "PORT", "USER")}
    env.update({job.ENV + "DATABASE": os.environ["DB_NAME"],
                job.ENV + "PASSWORD": os.environ["DB_PASSWD"]})
    with patch.dict(os.environ, env):
        # Collection began inside this window: unknown, never verified by absence.
        assert job.collector_health(now - 10 * 86400, now) == "unknown"
        assert job.collector_health(now - 86400, now) == "verified"
        assert job.collector_health(now - 86400, now + H) == "gap"
        # A segment that ended cleanly covers the time up to its end; one a crashed
        # process left open (closed at the next boot) is a gap after its confirmed time.
        mysql("INSERT INTO racewar_collector_run(run_id,started_at,confirmed_through,ended_at) VALUES"
              f"(UNHEX(MD5('clean')),FROM_UNIXTIME({now + H}),FROM_UNIXTIME({now + 2 * H}),"
              f"FROM_UNIXTIME({now + 2 * H})),"
              f"(UNHEX(MD5('crashed')),FROM_UNIXTIME({now + 5 * H}),FROM_UNIXTIME({now + 5 * H + 60}),"
              f"FROM_UNIXTIME({now + 8 * H}))")
        mysql(f"UPDATE racewar_collector_run SET ended_at=FROM_UNIXTIME({now}) "
              "WHERE run_id=UNHEX(MD5('segment'))")
        assert job.collector_health(now + H, now + 3 * H) == "verified"  # clean, then downtime
        assert job.collector_health(now + 4 * H, now + 6 * H) == "gap"

        # Exactly once: a retried XP batch is refused by its receipt, in one transaction.
        batch = ("SET time_zone='+00:00'; START TRANSACTION; "
                 "INSERT INTO xp_batch_receipt(batch_id,run_id,entries) "
                 "VALUES(UNHEX(MD5('batch')),UNHEX(MD5('segment')),1); "
                 "INSERT INTO xp_gain_hour(hour_start,pid,racewar,gains,requested_xp,applied_xp) "
                 "VALUES(FROM_UNIXTIME(3600),9100,1,1,10,9) ON DUPLICATE KEY UPDATE "
                 "gains=gains+VALUES(gains),requested_xp=requested_xp+VALUES(requested_xp),"
                 "applied_xp=applied_xp+VALUES(applied_xp); COMMIT")
        mysql(batch)
        try:
            mysql(batch)
            raise AssertionError("a retried batch must be refused")
        except subprocess.CalledProcessError as error:
            assert "Duplicate entry" in error.stderr, error.stderr
        assert mysql("SELECT gains,requested_xp FROM xp_gain_hour WHERE pid=9100") == "1\t10"

        # Account incarnation: the same name recreated is a different account, and an
        # audit without the creation time is unknown.
        hour = now + 20 * H
        stamp = f"FROM_UNIXTIME({hour + 60})"
        rows = []
        for pid, created in ((9200, 1600000000), (9201, 1700000000), (9202, None)):
            created_sql = "NULL" if created is None else f"FROM_UNIXTIME({created})"
            rows.append(f"(UNHEX(MD5('inc{pid}')),{pid},1,FROM_UNIXTIME({hour - 60}),'reused',0,"
                        f"{created_sql},1,40)")
        mysql("SET FOREIGN_KEY_CHECKS=0; INSERT INTO session_audit_outcome(operation_id,pid,event_type,"
              "occurred_at,account_name,is_staff,account_created_at,racewar,level) VALUES " + ",".join(rows))
        mysql("INSERT INTO cargo_trade(occurred_at,pid,racewar,level,ship_id,action,goods,commodity,port,"
              f"crates,amount_copper) VALUES({stamp},9200,1,40,1,2,1,0,1,1,1),({stamp},9201,1,40,1,2,1,0,1,1,1),"
              f"({stamp},9202,1,40,1,2,1,0,1,1,1)")
        accounts = {row[2] for row in job.account_hour_rows(hour, hour + H)}
        name = "reused".encode().hex().upper()
        assert accounts == {"?", name + "@1600000000", name + "@1700000000"}, accounts

        # The staff readiness report runs end to end in one snapshot with a replay.
        report = subprocess.run(
            [sys.executable, str(ROOT / "scripts/racewar_phase2_readiness.py"),
             "--start", str(now // H * H - 2 * H), "--end", str(now // H * H), "--replay-hours", "2",
             "--now", str(now)],
            env=dict(os.environ, **env), check=False, capture_output=True, text=True)
        assert report.returncode == 0, report.stderr
        result = json.loads(report.stdout)
        assert result["snapshot"] == "one REPEATABLE READ consistent snapshot"
        assert result["source_health"]["population"] == "verified"
        assert [step["collector_health"] for step in result["replay"]] == ["verified", "verified"]
    print("durable collection, exactly-once XP, account incarnation and readiness journey passed")


def phase3_publication_journey(now):
    """Exercise the real journal, restart, lease refusal and failure fallback."""
    import racewar_phase3_publish as phase3
    env = {job.ENV + name: os.environ["DB_" + name] for name in ("HOST", "PORT", "USER")}
    env.update({job.ENV + "DATABASE": os.environ["DB_NAME"],
                job.ENV + "PASSWORD": os.environ["DB_PASSWD"]})
    with patch.dict(os.environ, env):
        epoch, begun = job.season()
        begun = max(begun, job.observation_start())
        previous = job.last_state(epoch)
        # Keep evidence deterministic here: the scoring/receipt queries have
        # their own journeys; this one exercises actual controller persistence.
        from dataclasses import asdict
        from racewar_assistance import evaluate
        from racewar_scoring import Score

        def evaluated(controller, start, _begun, bootstrap=False):
            state = evaluate(controller, hour=start // H, score=Score(Fraction(20), 100),
                             full_window=True, population_verified=True, good_hours=40,
                             evil_hours=60, bootstrap=bootstrap)
            return state, {"controller": asdict(state), "economic_eligible": False,
                           "progression_evidence": {"policy": phase3.PROGRESSION_POLICY}}

        with patch.object(phase3, "evaluate_hour", side_effect=evaluated):
            self_now = (previous.hour + 2)*H + job.LAG
            assert phase3.publish(self_now) == 1
            first, exists = phase3.load_controller(epoch)
            assert exists and first.state.hour == previous.hour + 1
            assert first.state.streak == 1
            assert phase3.publish(self_now + H) == 1
            second, exists = phase3.load_controller(epoch)
            assert exists and second.state.hour == first.state.hour + 1
            assert second.state.streak == 2
            last = job.last_state(epoch)
            # A stale publisher must not insert even a well-formed new row.
            _, row = job.score_hour(epoch, last, (last.hour + 1)*H, begun, {})
            try:
                phase3.guarded_insert(epoch, last.hour-1, [row])
                raise AssertionError("stale publisher succeeded")
            except SystemExit:
                pass
            assert job.last_state(epoch) == last
            # A long backlog is drained in bounded batches, oldest first.
            assert phase3.publish(self_now + 20*H) == phase3.PHASE3_BATCH_HOURS
            assert job.last_state(epoch).hour == last.hour + phase3.PHASE3_BATCH_HOURS
        with patch.object(phase3, "evaluate_hour", side_effect=ValueError("bad evidence")):
            latest = job.last_state(epoch)
            try:
                phase3.publish_with_fallback((latest.hour+2)*H + job.LAG)
                raise AssertionError("Phase 3 failure exited successfully")
            except SystemExit as failed:
                assert failed.code == phase3.PHASE3_FAILED, failed.code
        saved = job.run_sql("SELECT JSON_EXTRACT(domains,'$.phase3.unavailable'),"
                            "JSON_UNQUOTE(JSON_EXTRACT(domains,'$.phase3.reason')) "
                            f"FROM racewar_score WHERE season_epoch={epoch} ORDER BY hour_start DESC LIMIT 1")
        assert saved == [["true", "ValueError"]], saved
        assert job.last_state(epoch).hour == latest.hour + 1
        # Recovering the old internal controller is safe only if the skipped
        # observation forces requalification on the next valid evaluation.
        recovered, exists = phase3.load_controller(epoch)
        assert exists and recovered.state.hour == latest.hour
    print("Phase 3 publication, restart, lease, bounded catch-up and fallback journey passed")


if __name__ == "__main__":
    if "--mysql" in sys.argv:
        mysql_journey()
    else:
        unittest.main()
