#!/usr/bin/env python3
"""Regression coverage for paired nominal and committed stone rewards."""
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_stone_values import configured_values, zone_summary, read_snapshot, actual_epics  # noqa: E402


def rows(zone, sides, base, intended, flags=3, operation=None, version=5):
    group = len(sides)
    size = 47 + 13 * group + (16 * group if flags & 1 else 0) + (2 if flags & 2 else 0)
    if version == 6:
        size += 4 * group
    header = struct.pack("<HH", version, size).hex()
    data = struct.pack("<Bii", flags, base, intended).hex()
    return [[str(operation or zone), str(zone), str(group), "1024", header, data,
             str(index), str(side), "50", str(award)]
            for index, (side, award) in enumerate(sides)]


class StoneValues(unittest.TestCase):
    def test_nominal_value_independent_of_actual_group_size(self):
        result = zone_summary(rows(1, [(1, 45)], 50, 2)
                              + rows(2, [(2, 300)] * 3, 500, 10)
                              + rows(3, [(1, 90), (2, 140), (2, 160)], 100, 3))
        self.assertEqual(result["known_nominal_good"], "200")
        self.assertEqual(result["known_nominal_evil"], "5200")
        self.assertEqual(result["paired_committed_good"], 135)
        self.assertEqual(result["paired_committed_evil"], 1200)
        self.assertAlmostEqual(result["observed_nominal_evil_pct"], 100 * 5200 / 5400)
        self.assertTrue(result["all_observed_eligible_touches_have_metadata"])
        self.assertFalse(result["qualified"])

    def test_missing_configuration_attribution_and_awards(self):
        old = rows(1, [(1, 50)], 50, 2)
        old[0][4] = "04000000"
        missing = rows(2, [(2, 100), (2, 100)], 500, 10)[:1]
        unmatched = rows(3, [(2, "NULL")], 500, 10)
        result = zone_summary(old + missing + unmatched + rows(4, [(1, 9)], 100, 3))
        self.assertEqual(result["unknown_configuration"], 1)
        self.assertEqual(result["unknown_attribution"], 1)
        self.assertEqual(result["unmatched_awards"], 1)
        self.assertIsNone(result["observed_nominal_evil_pct"])
        self.assertIsNone(result["paired_committed_evil_pct"])
        self.assertEqual(result["known_nominal_good"], "300")
        self.assertEqual(result["paired_committed_good"], 9)

    def test_delivery_modes_and_malformed_metadata(self):
        for mode in (0, 1, 3):
            row = rows(1, [(1, 1), (2, 1), (2, 1)], 500, 10, mode)[0]
            self.assertEqual(configured_values(3, 1024, *row[4:6]), (500, 10))
            self.assertIsNone(configured_values(3, 512, *row[4:6]))
        self.assertIsNone(configured_values(1, 1024, "05000000", "broken"))
        self.assertIsNone(configured_values(1, 1024, *rows(1, [(1, 1)], 100, 3, 2)[0][4:6]))

    def test_assisted_receipts_keep_nominal_stone_credit(self):
        data = rows(1, [(1, 12), (2, 10)], 50, 2, version=6)
        report = zone_summary(data)
        self.assertEqual(report["known_touches"], 1)
        self.assertEqual(report["known_nominal_good"], "50")
        self.assertEqual(report["known_nominal_evil"], "50")
        self.assertEqual(report["paired_committed_good"], 12)
        self.assertTrue(report["all_observed_eligible_touches_have_metadata"])

        for invalid in (
            rows(1, [(1, 12)], 0, 0, version=6),
            rows(1, [(1, 12)], 50, 2, flags=0, version=6),
        ):
            self.assertEqual(zone_summary(invalid)["unknown_configuration"], 1)

        version_5 = rows(1, [(1, 12)], 50, 2)[0]
        self.assertIsNone(configured_values(1, 1024, "06" + version_5[4][2:], version_5[5]))

    def test_third_faction_keeps_its_share_and_unknown_is_distinct(self):
        data = rows(1, [(1, 3), (2, 4), (3, 5)], 10, 1)
        result = zone_summary(data + rows(2, [(4, 9)], 100, 1))
        self.assertEqual(result["known_nominal_good"], "10/3")
        self.assertEqual(result["known_nominal_evil"], "10/3")
        self.assertEqual(result["known_nominal_other"], "310/3")
        self.assertEqual(result["other_faction_only"], 1)
        self.assertEqual(result["observed_nominal_evil_pct"], 50)
        old_other = rows(3, [(4, "NULL")], 100, 1)
        old_other[0][4] = "04000000"
        result = zone_summary(data + old_other)
        self.assertEqual(result["other_faction_unpaired"], 1)
        self.assertEqual(result["observed_nominal_evil_pct"], 50)
        data[2][7] = "0"
        self.assertIsNone(zone_summary(data)["observed_nominal_evil_pct"])

    def test_distinct_touches_and_staff(self):
        data = rows(1, [(1, 10), (2, 20)], 100, 1, operation=101)
        data[1][8] = "57"
        result = zone_summary(data + rows(1, [(2, 40)], 100, 1, operation=102))
        self.assertEqual(result["known_touches"], 2)
        self.assertEqual(result["known_nominal_good"], "100")
        self.assertEqual(result["known_nominal_evil"], "100")

    def test_snapshot_is_single_query_and_unpaired_reasons_separate(self):
        with patch("racewar_stone_values.run_sql", return_value=[]) as query:
            self.assertEqual(read_snapshot(0, 3600), [])
        query.assert_called_once()
        sql = query.call_args.args[0]
        self.assertIn("UNHEX('3241545A')", sql)
        self.assertIn("e.delta=", sql)
        self.assertIn("FROM racewar_stone_receipt", sql)
        self.assertIn("p.pid=p.receipt_pid", sql)
        self.assertIn("e.delta=p.receipt_amount", sql)
        self.assertNotIn("critical_operation_inbox", sql)
        self.assertNotIn("result_payload", sql)
        self.assertIn("UNION ALL", sql)
        actual = actual_epics([["1", "1", "12"], ["23", "2", "30"],
                               ["9", "2", "100"], ["2", "1", "3"]])
        self.assertEqual(actual["committed_earned_excluding_bottles"], {"good": 15, "evil": 30})


if __name__ == "__main__":
    unittest.main()
