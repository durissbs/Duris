#!/usr/bin/env python3
"""Focused tests of observation-only faction scoring and tier transitions."""

from fractions import Fraction
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_scoring import DOMAINS, Domain, Score, State, advance, calculate, target


def observations(good=30, evil=70):
    return {name: Domain(good, evil, 10, True) for name in DOMAINS}


class ScoringTests(unittest.TestCase):
    def test_normalization(self):
        data = observations()
        data["naval_pvp"] = Domain(0, 0, 0, True)
        data["land_pvp"] = Domain(1, 2, 10, True)
        score = calculate(data)
        self.assertEqual(score.coverage, 92)
        self.assertEqual(score.good, Fraction(715, 23))
        self.assertEqual(score.good + score.evil, 100)

    def test_unknown_and_sparse(self):
        data = observations()
        data["naval_pvp"] = Domain(0, 100, 9, True)
        data["cargo"] = Domain(0, 0, 10, True)
        data["progression"] = Domain(0, 100, 10, False)
        self.assertIsNone(calculate(data).good)
        data = observations()
        data["population"] = Domain(0, 100, 10, False)
        self.assertIsNone(calculate(data).good)
        self.assertEqual(calculate(observations(0, 10)).good, 0)
        self.assertIsNone(calculate(observations(0, 0)).good)

    def test_invalid_inputs(self):
        for weights in ((30, 25, 20, 8, 7, 9), (True, 24, 20, 8, 7, 40), (-1, 46, 20, 18, 7, 10),
                        (30, 25, 20, 15, 10)):
            with self.assertRaises(ValueError):
                calculate(observations(), weights)
        data = observations()
        data["cargo"] = Domain(-1, 2, 10, True)
        with self.assertRaises(ValueError):
            calculate(data)
        del data["cargo"]
        with self.assertRaises(ValueError):
            calculate(data)

    def test_exact_boundaries(self):
        for value, tier in ((45, 0), (40, 1), (35, 2), (25, 3), (Fraction(24999, 1000), 4)):
            self.assertEqual(target(Score(value, 100)), tier)
            self.assertEqual(target(Score(100 - value, 100)), -tier)
        self.assertIsNone(target(Score(None, 0)))

    def test_hysteresis_and_side_switch(self):
        state = State(1, 1)
        for hour in range(24):
            state = advance(state, season=1, revision=1, hour=hour,
                            score=Score(Fraction(20), 100), full_window=True)
        self.assertEqual(state.tier, 1)
        for hour in range(24, 48):
            state = advance(state, season=1, revision=1, hour=hour,
                            score=Score(Fraction(20), 100), full_window=True)
        self.assertEqual(state.tier, 2)
        for hour in range(48, 144):
            state = advance(state, season=1, revision=1, hour=hour,
                            score=Score(Fraction(80), 100), full_window=True)
        self.assertEqual(state.tier, 0)
        for hour in range(144, 168):
            state = advance(state, season=1, revision=1, hour=hour,
                            score=Score(Fraction(80), 100), full_window=True)
        self.assertEqual(state.tier, -1)

    def test_gaps_revision_and_stale_slots(self):
        state = State(1, 1)
        for hour in range(23):
            state = advance(state, season=1, revision=1, hour=hour,
                            score=Score(Fraction(20), 100), full_window=True)
        state = advance(state, season=1, revision=1, hour=24,
                        score=Score(Fraction(20), 100), full_window=True)
        self.assertEqual((state.tier, state.streak), (0, 1))
        state = advance(state, season=1, revision=2, hour=25,
                        score=Score(Fraction(20), 100), full_window=True)
        self.assertEqual(state.streak, 1)
        state = advance(state, season=1, revision=2, hour=26,
                        score=Score(Fraction(20), 100), full_window=False)
        self.assertFalse(state.available)
        self.assertEqual(state.streak, 0)
        for season, revision, hour in ((1, 2, 26), (1, 1, 27), (2, 2, 27)):
            with self.assertRaises(ValueError):
                advance(state, season=season, revision=revision, hour=hour,
                        score=Score(Fraction(20), 100), full_window=True)


if __name__ == "__main__":
    unittest.main()
