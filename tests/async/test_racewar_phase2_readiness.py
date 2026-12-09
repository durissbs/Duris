#!/usr/bin/env python3
"""Phase 2 readiness and recommendation regression tests (no database)."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from racewar_phase2_readiness import account_evidence, coverage_checks, shadow_score, replay_step
from racewar_scoring import State

H = 3600
D = H * 24


def row(side, day, account, offset=0, previous=None, identities=1):
    return (str(side), str(day * 24 + offset), account,
            account if previous is None else previous, str(identities))


class ReadinessTests(unittest.TestCase):
    def test_retention_dedup_and_censor(self):
        records = [row(1, 0, "a"), row(1, 0, "a"), row(1, 1, "a"), row(1, 3, "a"),
                   row(1, 3, "b"), row(2, 0, "c"), row(2, 1, "c"),
                   row(1, 0, "mixed"), row(2, 0, "mixed"), row(1, 0, "?")]
        report = account_evidence(records, 0, 4 * D)
        self.assertEqual(report["unique_accounts"], 4)
        self.assertEqual(report["mixed_faction_accounts"], 1)
        self.assertEqual(report["ambiguous_rows"], 1)
        self.assertEqual(report["good_hours"], "9/2")
        good = report["retention"]["good"]["exact_day_returns"]
        self.assertEqual(good["1"], {"eligible": 1, "returned": 1, "same_side_only": 1,
                                     "other_side_only": 0, "both_sides": 0,
                                     "no_observed_return": 0, "observed_rate": 1.0})
        self.assertEqual(good["3"]["returned"], 1)
        self.assertIsNone(good["7"]["observed_rate"])

    def test_switch_preserves_anchor_denominator(self):
        records = [row(2, 0, "switcher"), row(1, 1, "switcher"),
                   row(2, 0, "stays"), row(2, 1, "stays")]
        first = account_evidence(records, 0, 2 * D)
        later = account_evidence(records + [row(1, 2, "stays")], 0, 3 * D)
        self.assertEqual(first["retention"]["evil"]["exact_day_returns"]["1"],
                         later["retention"]["evil"]["exact_day_returns"]["1"])
        returned = later["retention"]["evil"]["exact_day_returns"]["1"]
        self.assertEqual((returned["eligible"], returned["same_side_only"],
                          returned["other_side_only"]), (2, 1, 1))

    def test_partial_days_and_first_observed(self):
        report = account_evidence([row(1, 0, "a", 2), row(1, 1, "a"),
                                   row(1, 2, "a"), row(1, 3, "a")], H, 3 * D + H)
        self.assertEqual(report["retention"]["good"]["complete_day_cohort"], 1)
        self.assertEqual(report["retention"]["good"]["exact_day_returns"]["1"]["returned"], 1)
        self.assertEqual(report["retention"]["good"]["exact_day_returns"]["3"]["eligible"], 0)

    def test_shadow_gates_and_bonus_independence(self):
        stones = {"known_nominal_good": "20", "known_nominal_evil": "80",
                  "known_touches": 12, "all_observed_eligible_touches_have_metadata": True,
                  "paired_committed_good": 999999}
        accounts = {"good_hours": "40", "evil_hours": "60", "unique_accounts": 12,
                    "ambiguous_rows": 0}
        self.assertEqual(shadow_score(stones, accounts, full_window=True, verified=True)["good_pct"], 25)
        for full, verified in [(False, True), (True, False)]:
            self.assertIsNone(shadow_score(stones, accounts, full_window=full, verified=verified)["target_tier"])
        stones["paired_other_only"] = 3
        self.assertFalse(shadow_score(stones, accounts, full_window=True, verified=True)["qualified"])
        stones["paired_other_only"] = 0
        accounts["ambiguous_rows"] = 1
        self.assertFalse(shadow_score(stones, accounts, full_window=True, verified=True)["qualified"])

    def test_hysteresis_and_gap(self):
        stones = {"known_nominal_good": "10", "known_nominal_evil": "90",
                  "known_touches": 12, "all_observed_eligible_touches_have_metadata": True}
        accounts = {"good_hours": "10", "evil_hours": "90", "unique_accounts": 12,
                    "ambiguous_rows": 0}
        state = State(season=1, revision=3)
        for hour in range(23):
            state = replay_step(state, season_epoch=0, hour=hour, stones=stones,
                                activity=accounts, full_window=True, verified=True)
        self.assertEqual(state.tier, 0)
        state = replay_step(state, season_epoch=0, hour=23, stones=stones,
                            activity=accounts, full_window=True, verified=False)
        self.assertFalse(state.available)
        for hour in range(24, 48):
            state = replay_step(state, season_epoch=0, hour=hour, stones=stones,
                                activity=accounts, full_window=True, verified=True)
        self.assertEqual(state.tier, 1)

    def test_independent_witness_never_certifies_coverage(self):
        with patch("racewar_phase2_readiness.run_sql", side_effect=[
            [["cargo", "2", "10"], ["divine", "1", "20"], ["xp", "10", "100"]],
            [["progression", "11", "120"], ["scope_gaps", "1", "2"]],
        ]) as query:
            result = coverage_checks(0, H, (1, 2))
        self.assertTrue(result["incomparable_clock_totals"])
        self.assertIsNone(result["unmatched_divine_operations"])
        self.assertEqual(result["cargo_health"], "unknown")
        self.assertEqual(result["xp_health"], "unknown")
        self.assertEqual(result["telemetry"]["scope_gaps"]["count"], 1)
        sql = query.call_args.args[0]
        self.assertIn("environment_id=1 AND season_id=2", sql)
        self.assertIn("start_utc_usec < 3600000000", sql)
        self.assertIn("end_utc_usec > 0", sql)
        self.assertIn("COALESCE(environment_id,0) IN (0,1)", sql)
        self.assertIn("GROUP BY progression_observation_status", sql)


if __name__ == "__main__":
    unittest.main()
