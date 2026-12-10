#!/usr/bin/env python3
"""Phase 3 controller regression tests (no database)."""
from fractions import Fraction
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_assistance import HOUR, active_tier, economy_candidate, evaluate, initial, sparse_stones_verified
from racewar_scoring import Score


def step(state, hour, good=20, population=25, valid=True, bootstrap=False):
    return evaluate(state, hour=hour, score=Score(Fraction(good), 100) if valid else Score(None, 0),
                    full_window=True, good_hours=population, evil_hours=100-population,
                    population_verified=valid, bootstrap=bootstrap)


class AssistanceTests(unittest.TestCase):
    def test_normal_escalation(self):
        state = initial(2)
        for hour in range(24):
            state = step(state, hour, population=40)
        self.assertEqual(state.state.tier, 1)
        for hour in range(24, 48):
            state = step(state, hour, population=40)
        self.assertEqual(state.state.tier, 2)

    def test_severe_population_accelerates(self):
        state = initial(2)
        for hour in range(48):
            state = step(state, hour)
        self.assertEqual(state.state.tier, 3)
        self.assertEqual(state.state.last_transition, 47)
        state = step(state, 48)
        self.assertEqual(state.state.tier, 3)

    def test_bootstrap_and_expiry(self):
        state = initial(2)
        for hour in range(48):
            state = step(state, hour, bootstrap=hour == 47)
        self.assertEqual(state.state.tier, 4)
        now = 48 * HOUR
        self.assertEqual(active_tier(state, epoch=2, now=now, enabled=True), 4)
        self.assertEqual(active_tier(state, epoch=3, now=now, enabled=True), 0)
        self.assertEqual(active_tier(state, epoch=2, now=now+2*HOUR, enabled=True), 0)
        self.assertEqual(active_tier(state, epoch=2, now=now, enabled=False), 0)
        state = step(state, 48, valid=False)
        self.assertEqual(active_tier(state, epoch=2, now=49*HOUR, enabled=True), 0)
        self.assertEqual(state.severe, 0)
        self.assertEqual(state.stable_hours, 0)

    def test_economic_gate(self):
        self.assertTrue(economy_candidate(4, 30, 70, 30, 70, 10, 2, True))
        self.assertFalse(economy_candidate(4, 30, 70, 70, 30, 10, 2, True))
        self.assertFalse(economy_candidate(4, 30, 70, 30, 70, 9, 2, True))
        self.assertFalse(economy_candidate(4, 30, 70, 30, 70, 10, 1, True))
        self.assertFalse(economy_candidate(4, 30, 70, 30, 70, 10, 2, False))

    def test_sparse_population_and_unverified_data(self):
        state = initial(2)
        for hour in range(48):
            state = evaluate(state, hour=hour, score=Score(None, 0), full_window=True,
                             population_verified=True, good_hours=20, evil_hours=80,
                             sparse_verified=True)
        self.assertEqual(state.state.tier, 3)
        self.assertTrue(state.population_only)
        state = step(state, 48, valid=False)
        self.assertEqual(state.state.tier, 0)
        self.assertFalse(state.state.available)

    def test_population_only_gap_requires_new_severe_streak(self):
        state = initial(2)
        for hour in range(48):
            state = evaluate(state, hour=hour, score=Score(None, 0), full_window=True,
                             population_verified=True, good_hours=20, evil_hours=80,
                             sparse_verified=True)
        self.assertTrue(state.population_only)
        state = step(state, 49)
        self.assertEqual(state.state.tier, 0)
        self.assertEqual(active_tier(state, epoch=2, now=50*HOUR, enabled=True), 0)
        self.assertFalse(state.population_only)

    def test_sparse_evidence_requires_complete_receipts(self):
        stones = dict(known_touches=0, unknown_attribution=0,
                      unknown_configuration=0, unmatched_awards=0)
        activity = dict(unique_accounts=10, ambiguous_rows=0)
        self.assertTrue(sparse_stones_verified(stones, activity, True))
        stones["unmatched_awards"] = 1
        self.assertFalse(sparse_stones_verified(stones, activity, True))

    def test_outage_cannot_restore_tier(self):
        state = initial(2)
        for hour in range(48):
            state = step(state, hour, bootstrap=hour == 47)
        state = step(state, 48, valid=False)
        state = step(state, 49, good=50)
        self.assertEqual(state.state.tier, 0)
        state = step(state, 100)
        self.assertEqual(state.state.tier, 0)
        self.assertTrue(state.bootstrap_used)

    def test_short_outage_retains_tier_but_requires_requalification(self):
        state = initial(2)
        for hour in range(48):
            state = step(state, hour, bootstrap=hour == 47)
        state = step(state, 48, valid=False)
        self.assertEqual(state.state.tier, 4)
        self.assertFalse(state.state.available)
        state = step(state, 49)
        self.assertEqual(active_tier(state, epoch=2, now=50*HOUR, enabled=True), 0)
        state = step(state, 50)
        self.assertEqual(active_tier(state, epoch=2, now=51*HOUR, enabled=True), 4)
        state = step(state, 51, valid=False)
        state = step(state, 52, good=40)
        state = step(state, 53, good=40)
        self.assertEqual(state.state.tier, 1)
        self.assertTrue(state.state.available)

    def test_collector_gap_window_retains_tier(self):
        # One gap marks every overlapping one-day window unavailable.
        for unavailable, expected in ((24, 4), (30, 4), (48, 0)):
            state = initial(2)
            for hour in range(48):
                state = step(state, hour, bootstrap=hour == 47)
            hour = 48
            for hour in range(48, 48 + unavailable):
                state = step(state, hour, valid=False)
            state = step(state, hour + 1)
            state = step(state, hour + 2)
            self.assertEqual(state.state.tier, expected, unavailable)

    def test_long_outage_and_opposite_target_discard_tier(self):
        for resume in (100, 49):
            state = initial(2)
            for hour in range(48):
                state = step(state, hour, bootstrap=hour == 47)
            state = step(state, 48, valid=False)
            state = step(state, resume, good=20 if resume == 100 else 80)
            self.assertEqual(state.state.tier, 0)
            self.assertTrue(state.bootstrap_used)

    def test_spike_cannot_jump_tiers(self):
        state = initial(2)
        for hour in range(47):
            state = step(state, hour, good=42)
        state = step(state, 47)
        self.assertEqual(state.severe, 1)
        self.assertEqual(state.state.tier, 1)


if __name__ == "__main__":
    unittest.main()
