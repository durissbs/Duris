#!/usr/bin/env python3
"""Candidate weights, sparse combat and partial-window guard regressions."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_calibrate import compare, CANDIDATE_WEIGHTS
from racewar_scoring import DOMAINS


def row(full=True):
    data = {name: {"good": 30, "evil": 70, "samples": 10, "valid": True,
                   "source_health": "verified", "health_evidence": "fixture"}
            for name in DOMAINS}
    return {"label": "test", "season_epoch": 1, "policy_revision": 2,
            "window_start": 0, "window_end": (7 if full else 6) * 86400,
            "full_window": full, "domains": data}


class CalibrationTests(unittest.TestCase):
    def test_weights_and_no_double_count(self):
        self.assertEqual(sum(CANDIDATE_WEIGHTS), 100)
        self.assertEqual(CANDIDATE_WEIGHTS[DOMAINS.index("zones")], 0)
        self.assertEqual(max(CANDIDATE_WEIGHTS), CANDIDATE_WEIGHTS[DOMAINS.index("epics")])
        data = row()
        before = compare(data)
        data["domains"]["zones"].update(good=1000, evil=1)
        after = compare(data)
        self.assertEqual(before["candidate"], after["candidate"])
        self.assertNotEqual(before["original"], after["original"])

    def test_sparse_combat_does_not_block_activity(self):
        data = row()
        for name in ("land_pvp", "naval_pvp"):
            data["domains"][name].update(samples=0, valid=False, good=0, evil=0)
        result = compare(data)
        self.assertEqual(result["candidate"]["covered_weight"], 77)
        self.assertIsNone(result["candidate"]["evil_pct"])
        self.assertIsNone(result["combat"]["evil_pct"])
        self.assertEqual(result["activity"]["evil_pct"], 70)

    def test_partial_explicit_and_never_qualified(self):
        data = row(False)
        self.assertIsNone(compare(data)["activity"]["provisional_evil_pct"])
        result = compare(data, True)
        self.assertEqual(result["activity"]["provisional_evil_pct"], 70)
        self.assertFalse(result["activity"]["qualified"])
        self.assertIsNone(result["candidate"]["evil_pct"])

    def test_required_domains_and_invalid_inputs(self):
        for name in ("epics", "population"):
            data = row()
            data["domains"][name]["valid"] = False
            self.assertIsNone(compare(data)["activity"]["evil_pct"])
        data = row()
        data["domains"]["cargo"]["good"] = -1
        with self.assertRaises(ValueError):
            compare(data)

    def test_partial_does_not_override_source_health(self):
        data = row(False)
        data["domains"]["epics"]["source_health"] = "gap"
        result = compare(data, True)
        self.assertIsNone(result["candidate"]["provisional_evil_pct"])
        self.assertIsNone(result["activity"]["provisional_evil_pct"])
        data["domains"]["epics"]["source_health"] = "unknown"
        self.assertIsNone(compare(data, True)["activity"]["provisional_evil_pct"])
        data["domains"]["epics"]["source_health"] = "verified"
        data["domains"]["epics"]["health_evidence"] = ""
        with self.assertRaises(ValueError):
            compare(data, True)

    def test_duration_and_exact_fractions(self):
        data = row()
        data["domains"]["zones"].update(good="1/3", evil="2/3")
        self.assertTrue(compare(data)["original"]["qualified"])
        data["window_end"] -= 1
        with self.assertRaises(ValueError):
            compare(data)

    def test_production_review(self):
        # Synthetic attestation to reproduce the published arithmetic, not proof of source health.
        data = row(False)
        for name, (g, e, n) in {
            "land_pvp": (0, 0, 0), "zones": (9, 17, 26),
            "epics": (7738, 87954, 66), "population": (333, 586, 40),
            "naval_pvp": (0, 0, 0), "cargo": (45028273, 845265040, 431),
        }.items():
            data["domains"][name].update(good=g, evil=e, samples=n)
        result = compare(data, True)
        self.assertAlmostEqual(result["original"]["provisional_evil_pct"], 76.26, places=2)
        self.assertGreater(result["candidate"]["provisional_evil_pct"], 80)
        self.assertIsNone(result["combat"]["provisional_evil_pct"])


if __name__ == "__main__":
    unittest.main()
