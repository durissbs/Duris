#!/usr/bin/env python3
"""Phase 3 controller regression tests (no database)."""
from fractions import Fraction
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_assistance import HOUR, active_tier, economy_eligible, evaluate, initial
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
        self.assertTrue(economy_eligible(4, 30, 70, 10, True))
        self.assertFalse(economy_eligible(4, 40, 60, 10, True))
        self.assertFalse(economy_eligible(4, 30, 70, 9, True))
        self.assertFalse(economy_eligible(4, 30, 70, 10, False))


if __name__ == "__main__":
    unittest.main()
