#!/usr/bin/env python3
"""Regression coverage for the nominal stone payout report."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_stone_values import configured_values, zone_summary  # noqa: E402


def row(zone, good, evil, base, intended, flags=3):
    group = good + evil
    size = 47 + 13 * group + (16 * group if flags & 1 else 0) + (2 if flags & 2 else 0)
    header = struct.pack("<HH", 5, size).hex()
    data = struct.pack("<Bii", flags, base, intended).hex()
    return [str(zone), str(group), str(group), str(good), str(evil), "0", "1024", header, data]


class StoneValues(unittest.TestCase):
    def test_nominal_value_independent_of_actual_group_size(self):
        result = zone_summary([row(1, 1, 0, 50, 2), row(2, 0, 3, 500, 10),
                               row(3, 1, 2, 100, 3)])
        self.assertEqual(result["known_nominal_good"], "200")
        self.assertEqual(result["known_nominal_evil"], "5200")
        self.assertAlmostEqual(result["observed_nominal_evil_pct"], 100 * 5200 / 5400)
        self.assertTrue(result["all_observed_eligible_touches_have_metadata"])
        self.assertFalse(result["qualified"])
        self.assertEqual(result["source_health"], "unknown")

    def test_legacy_and_missing_participants_withhold_comparison(self):
        old = row(1, 1, 0, 50, 2)
        old[-2] = "04000000"
        missing = row(2, 0, 2, 500, 10)
        missing[2] = "1"
        result = zone_summary([old, missing, row(3, 1, 0, 100, 3)])
        self.assertEqual(result["unknown_configuration"], 1)
        self.assertEqual(result["unknown_attribution"], 1)
        self.assertIsNone(result["observed_nominal_evil_pct"])
        self.assertEqual(result["known_nominal_good"], "300")

    def test_delivery_modes_and_malformed_metadata(self):
        for mode in (0, 1, 3):
            data = row(1, 1, 2, 500, 10, mode)
            self.assertEqual(configured_values(3, 1024, *data[-2:]), (500, 10))
            self.assertIsNone(configured_values(3, 512, *data[-2:]))
        bad = row(1, 1, 0, 0, 10)
        self.assertIsNone(configured_values(1, 1024, *bad[-2:]))
        self.assertIsNone(configured_values(1, 1024, "05000000", "broken"))
        self.assertIsNone(configured_values(1, 1024, *row(1, 1, 0, 100, 3, 2)[-2:]))

    def test_exact_fraction_and_unknown_side(self):
        data = row(1, 1, 2, 10, 1)
        result = zone_summary([data])
        self.assertEqual(result["known_nominal_good"], "10/3")
        self.assertEqual(result["known_nominal_evil"], "20/3")
        data[5] = "1"
        self.assertIsNone(zone_summary([data])["observed_nominal_evil_pct"])


if __name__ == "__main__":
    unittest.main()
