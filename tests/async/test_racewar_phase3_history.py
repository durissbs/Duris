#!/usr/bin/env python3
"""Check the legacy Tier 3 exception and hard transition boundary."""
from dataclasses import asdict, replace
from fractions import Fraction
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import racewar_phase3_history as history  # noqa: E402


class HistoricalPhase3(unittest.TestCase):
    def test_three_disjoint_windows_and_no_per_side_minimum(self):
        end = 10 * history.job.DAY
        with patch.object(history, "population_hours",
                          return_value=(Fraction(0), Fraction(100))) as read:
            self.assertEqual(history.bootstrap_history(end, 0), history.HistoricalAssistance(3))
        self.assertEqual([args.args[0] for args in read.call_args_list],
                         [end - 2 * history.job.DAY, end - history.job.DAY, end])
        with patch.object(history, "population_hours", return_value=None):
            self.assertIsNone(history.bootstrap_history(end, 0))
        with patch.object(history, "population_hours") as read:
            self.assertIsNone(history.bootstrap_history(end, end - history.TRANSITION_SECONDS + 1))
            read.assert_not_called()

    def test_weighted_bootstrap_share_and_daily_boundaries(self):
        end = 10 * history.job.DAY
        cases = [
            ("production replay", [(69, 106), (41, 100), (44, 82)], 3),
            ("Evil disadvantaged", [(106, 69), (100, 41), (82, 44)], -3),
            ("inclusive older daily 40 percent", [(40, 60), (29, 71), (30, 70)], 3),
            ("older daily window at 35 percent", [(29, 71), (35, 65), (30, 70)], 3),
            ("combined share exactly 35 percent", [(40, 60), (34, 66), (31, 69)], None),
            ("weight by account-hours", [(390, 610), (1, 99), (30, 70)], None),
            ("only one day below 35 percent", [(35, 65), (39, 61), (20, 80)], None),
            ("daily share above 40 percent", [(41, 59), (10, 90), (20, 80)], None),
            ("missing middle window", [(10, 90), None, (20, 80)], None),
        ]
        for name, windows, tier in cases:
            with self.subTest(name=name):
                hours = [tuple(map(Fraction, window)) if window else None for window in windows]
                with patch.object(history, "population_hours", side_effect=hours):
                    result = history.bootstrap_history(end, 0)
                self.assertEqual(result, history.HistoricalAssistance(tier) if tier else None)

    def test_bootstrap_and_continuation_agree_on_latest_window(self):
        end = 10 * history.job.DAY
        now = end + history.job.LAG
        ordinary = {"good_score": None, "controller": {"state": {"available": False}}}
        for side in (1, -1):
            for latest_share in (34, 35, 40):
                with self.subTest(side=side, latest_share=latest_share):
                    shares = (29, 30, latest_share)
                    windows = [(Fraction(s), Fraction(100 - s)) for s in shares]
                    if side == -1:
                        windows = [pair[::-1] for pair in windows]
                    with patch.object(history, "population_hours", side_effect=windows):
                        grant = history.bootstrap_history(end, 0)
                    if latest_share >= 35:
                        self.assertIsNone(grant)
                        continue
                    self.assertEqual(grant, history.HistoricalAssistance(3 * side))
                    grant = replace(grant, activated_at=now, expires_at=now + history.TRANSITION_SECONDS)
                    # Unchanged rolling evidence at the next publication stays eligible.
                    with patch.object(history, "population_hours", return_value=windows[-1]):
                        result = history.revalidate_history(grant, ordinary, end + history.job.HOUR,
                                                            now + history.job.HOUR)
                    self.assertEqual(result, grant)

    def test_population_boundary_and_invalid_evidence(self):
        with patch.object(history.job, "domain_health", return_value={"population": "verified"}), \
                patch.object(history.job, "run_sql", return_value=[["1"]]) as frontier, \
                patch.object(history.job, "account_hour_rows"), \
                patch.object(history, "account_evidence") as evidence:
            cases = [
                ("0", "100", 10, 0, 1), ("34", "66", 10, 0, 1),
                ("35", "65", 10, 0, 0), ("66", "34", 10, 0, -1),
                ("0", "100", 9, 0, None), ("0", "100", 10, 1, None),
            ]
            for good, evil, accounts, unknown, expected in cases:
                evidence.return_value = dict(good_hours=good, evil_hours=evil,
                                             unique_accounts=accounts, ambiguous_rows=unknown)
                self.assertEqual(history.population_side(history.job.DAY), expected)
            frontier.return_value = [["0"]]
            evidence.reset_mock()
            self.assertIsNone(history.population_side(history.job.DAY))
            evidence.assert_not_called()

    def test_transition_is_bounded_suspends_and_never_overrides_normal_authority(self):
        end = 1000 * history.job.HOUR
        now = end + history.job.LAG
        old = history.HistoricalAssistance(3, now, now + history.TRANSITION_SECONDS)
        ordinary = {"good_score": None, "controller": {"state": {"available": False}}}
        with patch.object(history, "population_side", return_value=1):
            self.assertTrue(history.revalidate_history(old, ordinary, end, now).eligible)
            self.assertFalse(history.revalidate_history(old, ordinary, end - history.job.HOUR, now).eligible)
            self.assertTrue(history.revalidate_history(old, ordinary, end, old.expires_at).retired)
        with patch.object(history, "population_side", return_value=None):
            suspended = history.revalidate_history(old, ordinary, end, now)
        self.assertFalse(suspended.eligible)
        self.assertFalse(suspended.retired)
        self.assertEqual(suspended.expires_at, old.expires_at)
        with patch.object(history, "population_side", return_value=0):
            self.assertTrue(history.revalidate_history(old, ordinary, end, now).retired)
        for qualified in [
            {"good_score": "50", "controller": {"state": {"available": False}}},
            {"good_score": None, "controller": {"state": {"available": True}}},
        ]:
            with patch.object(history, "population_side") as population:
                self.assertTrue(history.revalidate_history(old, qualified, end, now).retired)
                population.assert_not_called()

    def test_persisted_authority_requires_all_fields(self):
        record = asdict(history.HistoricalAssistance(3, 360000, 360000 + history.TRANSITION_SECONDS))
        for key in record:
            with self.subTest(key=key):
                incomplete = dict(record)
                del incomplete[key]
                with self.assertRaises(ValueError):
                    history.parse_history(incomplete)
        for key, value in (("eligible", 1), ("retired", None), ("tier", True)):
            with self.assertRaises(ValueError):
                history.parse_history(dict(record, **{key: value}))
        self.assertEqual(history.parse_history(record), history.HistoricalAssistance(**record))

    def test_durable_chain_does_not_resurrect_after_rollback_or_revision(self):
        epoch = 2
        start = 100 * history.job.HOUR
        grant = history.HistoricalAssistance(3, start + history.job.HOUR + 600,
                                             start + history.job.HOUR + 600 + history.TRANSITION_SECONDS)
        suspended = replace(grant, eligible=False)
        retired = replace(grant, eligible=False, retired=True)

        def row(offset, record=grant, *, initial=False, revision=history.REVISION, ordinary=False):
            detail = {"controller": {"state": {"season": epoch + 1, "revision": revision,
                                               "hour": 100 + offset, "available": ordinary},
                                     "bootstrap_used": True},
                      "good_score": "50" if ordinary else None, "economic_eligible": False}
            if record is not None:
                detail["historical_assistance"] = asdict(record)
            if initial:
                detail.update(automatic_bootstrap=True, bootstrap_requested=True)
            return [str(start + offset * history.job.HOUR), json.dumps(detail)]

        first = row(0, initial=True)
        fallback = [str(start + history.job.HOUR), json.dumps(
            {"unavailable": True, "reason": "ValueError", "economic_eligible": False})]
        for chain in ([first, row(1, suspended), row(2)], [first, fallback, row(2)]):
            with patch.object(history.job, "run_sql",
                              side_effect=[[[json.dumps(asdict(grant))]], chain]):
                self.assertEqual(history.load_history(epoch, grant.activated_at + 7200), grant)
        for chain in ([first, row(1, None, ordinary=True), row(2, None), row(3)],
                      [first, row(1, None), row(2)],
                      [row(0, initial=True, revision=history.REVISION - 1), row(1)],
                      [first, row(1, retired), row(2)],
                      [row(0), row(1)]):
            with patch.object(history.job, "run_sql",
                              side_effect=[[[json.dumps(asdict(grant))]], chain]):
                self.assertEqual(history.load_history(epoch, grant.activated_at + 10800), retired)
        with patch.object(history.job, "run_sql", return_value=[[json.dumps(asdict(retired))]]) as sql:
            self.assertEqual(history.load_history(epoch, grant.activated_at), retired)
            sql.assert_called_once()

    def test_historical_identity_is_opt_in_and_rejects_conflicting_anchors(self):
        with patch.object(history.job, "run_sql", return_value=[]) as select:
            history.job.account_hour_rows(0, history.job.HOUR)
            self.assertNotIn("COUNT(DISTINCT v.account_created_at)", select.call_args.args[0])
            history.job.account_hour_rows(0, history.job.HOUR, historical_identity=True)
            sql = select.call_args.args[0]
            self.assertIn("COUNT(DISTINCT v.account_created_at)=1", sql)
            self.assertIn("v.account_created_at<=s.occurred_at", sql)
            self.assertIn("v.occurred_at>=s.occurred_at", sql)
            self.assertNotIn("FROM account_characters", sql)


if __name__ == "__main__":
    unittest.main()
