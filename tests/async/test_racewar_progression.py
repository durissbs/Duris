"""Permanent progression scoring, receipt integrity and startup boundaries."""

from dataclasses import asdict, replace
from fractions import Fraction
import json
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import racewar_phase3_publish as publication
import racewar_progression as progression
from racewar_assistance import initial
from racewar_scoring import Score

H = 3600


def award(op, side, amount=100, version=4, bonus=0, receipt_bonus=None):
    flags = 3
    header = struct.pack("<HH", version, {4: 69, 5: 78, 6: 82}[version]).hex()
    metadata = struct.pack("<Bii", flags, 100, 4).hex()
    fields = (op, 72, 25, 1, version, 1024, header, metadata, flags, 25, 1,
              0, 7, side, 40, bonus, 7, amount, bonus if receipt_bonus is None else receipt_bonus,
              7, side, 40, 23, 25, amount)
    return list(map(str, fields))


class ProgressionTest(unittest.TestCase):
    def test_aligned_window_and_proportionate_coverage(self):
        self.assertIsNotNone(progression.covered_hours([(0, 71*H)], 0, 71*H)[3])
        start, hours, seconds, error = progression.covered_hours(
            [(0, 20*H+20), (20*H+71, 72*H)], 0, 72*H)
        self.assertEqual(start, 0)
        self.assertIsNone(error)
        self.assertEqual((len(hours), seconds), (71, 72*H-51))
        self.assertNotIn(20, hours)
        for segments in ([(0, 72*H-1)], [(0, 20*H), (22*H, 72*H)],
                         [(0, 20*H), (20*H+1, 30*H), (30*H+1, 40*H),
                          (40*H+1, 50*H), (50*H+1, 60*H), (60*H+1, 72*H)]):
            self.assertIsNotNone(progression.covered_hours(segments, 0, 72*H)[3])
        self.assertEqual(progression.covered_hours([(0, 200*H)], 0, 200*H)[0], 32*H)
        # Overlapping runs must not double count observed time.
        result = progression.covered_hours([(0, 50*H), (10*H, 72*H)], 0, 72*H)
        self.assertEqual((len(result[1]), result[2]), (72, 72*H))
        result = progression.covered_hours([(0, 20*H), (22*H, 100*H)], 0, 100*H)
        self.assertEqual((result[0], len(result[1])), (21*H, 78))

    def test_old_actual_and_new_receipt_bonus_are_verified_independently(self):
        outside = award("outside", 1, 700)
        outside[1] = "71"
        report = progression.stone_totals(
            [award("a", 1, 120, 6, 20), award("b", 2, 900), outside], {72})
        self.assertEqual(report, (2, 1, [100, 900], [400, 0], 20))
        report = progression.stone_totals(
            [award("a", 1, 120, 6, 20), award("b", 2, 900)], set())
        self.assertEqual(report, (0, 0, [0, 0], [0, 0], 0))
        with self.assertRaisesRegex(ValueError, "bonus"):
            progression.stone_totals([award("a", 1, 120, 6, 20, receipt_bonus=0)], {72})
        bad = award("a", 1)
        bad[-1] = "101"
        with self.assertRaisesRegex(ValueError, "ledger"):
            progression.stone_totals([bad], {72})
        with self.assertRaisesRegex(ValueError, "participant"):
            progression.stone_totals([award("a", 1), award("a", 1)], {72})

    def test_uniform_fallback_and_no_population_share_prerequisite(self):
        people = [["1", "72", f"g{n}", "NULL", "1"] for n in range(11)]
        people += [["2", "72", f"e{n}", "NULL", "1"] for n in range(10)]
        stone_data = [award(f"x{n}", 2, 1000) for n in range(9)] + [award("mixed", 1, 100, 5)]
        with patch.object(progression.job, "run_sql", return_value=[["3600", str(73*H), "NULL"]]), \
                patch.object(progression.job, "account_hour_rows", return_value=people), \
                patch.object(progression, "stone_rows", return_value=stone_data):
            score, detail = progression.score_window(73*H, 0)
        self.assertEqual(score.good, 75*Fraction(100, 9100) + 25*Fraction(11, 21))
        self.assertEqual(detail["progression_basis"], "actual")
        self.assertEqual(detail["progression"], ["100", "9000"])
        self.assertEqual(detail["normalized_touches"], 1)
        with patch.object(publication, "score_window", return_value=(score, detail)):
            seeded, _ = publication.evaluate_hour(initial(2), 72*H, 0, bootstrap=True)
            gradual, _ = publication.evaluate_hour(initial(2), 72*H, 0)
        self.assertEqual(seeded.state.tier, 4)
        self.assertTrue(seeded.bootstrap_used)
        self.assertEqual(seeded.state.last_transition, 72)
        self.assertEqual(gradual.state.tier, 0)
        self.assertEqual(gradual.state.streak, 1)
        with patch.object(publication, "score_window", return_value=(Score(Fraction(50), 100), detail)):
            recovering, _ = publication.evaluate_hour(seeded, 73*H, 0, bootstrap=True)
        self.assertEqual(recovering.state.tier, 4)
        self.assertEqual(recovering.state.streak, 1)

    def test_policy_change_preserves_tier_but_restarts_transition_evidence(self):
        prior = initial(2)
        prior = replace(prior, state=replace(prior.state, hour=72, tier=3, available=True,
                                             candidate=4, streak=23, last_transition=40),
                        stable_target=4, stable_hours=47, bootstrap_used=True)
        record = [json.dumps(asdict(prior)), str(72*H)]
        with patch.object(progression.job, "run_sql", return_value=[record+["NULL"]]):
            updated, exists = publication.load_controller(2)
        self.assertTrue(exists and updated.bootstrap_used)
        self.assertEqual((updated.state.tier, updated.state.last_transition), (3, 40))
        self.assertEqual((updated.state.candidate, updated.state.streak, updated.stable_hours), (0, 0, 0))
        with patch.object(progression.job, "run_sql", return_value=[record+[progression.POLICY]]):
            self.assertEqual(publication.load_controller(2), (prior, True))


if __name__ == "__main__":
    unittest.main()
