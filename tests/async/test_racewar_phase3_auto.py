#!/usr/bin/env python3
"""Verify the one-time automatic bootstrap's publication and recovery ordering."""
from contextlib import nullcontext
from dataclasses import asdict
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import DEFAULT, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import racewar_phase3_auto as auto  # noqa: E402
from racewar_assistance import Controller, REVISION  # noqa: E402
from racewar_phase3_history import HistoricalAssistance  # noqa: E402
from racewar_scoring import State  # noqa: E402


class AutomaticPhase3(unittest.TestCase):
    def state(self, tier=4, available=True, **kwargs):
        return Controller(State(season=3, revision=REVISION, hour=100, tier=tier,
                                available=available), **kwargs)

    def test_requires_the_existing_sustained_targets(self):
        self.assertFalse(auto.qualifies(self.state(stable_target=4, stable_hours=47)))
        self.assertFalse(auto.qualifies(self.state(available=False, stable_target=4, stable_hours=48)))
        self.assertFalse(auto.qualifies(self.state(stable_target=3, stable_hours=48)))
        self.assertTrue(auto.qualifies(self.state(stable_target=4, stable_hours=48)))
        self.assertFalse(auto.qualifies(self.state(tier=3, population_only=True, severe=47)))
        self.assertFalse(auto.qualifies(self.state(tier=3, population_only=True, severe=-48)))
        self.assertTrue(auto.qualifies(self.state(tier=-3, population_only=True, severe=-48)))

    @patch.dict(auto.os.environ, {"RACEWAR_SCORE_PHASE3": "0"})
    def test_unqualified_and_readiness_only_never_bootstrap(self):
        with patch.multiple(auto, prepare=DEFAULT, guarded_insert=DEFAULT, write_switch=DEFAULT) as calls:
            with patch.object(auto.job, "run") as observation:
                calls["prepare"].return_value = None
                auto.run(3600, Path("/unused"))
                observation.assert_called_once_with(3600)
                calls["prepare"].return_value = (2, 0, "ready row", 4)
                auto.run(3600, Path("/unused"), readiness_only=True)
            calls["guarded_insert"].assert_not_called()
            calls["write_switch"].assert_not_called()

    @patch.dict(auto.os.environ, {"RACEWAR_SCORE_PHASE3": "0",
                                 "RACEWAR_SCORE_PHASE3_HISTORICAL_TIER3": "1"})
    def test_prepare_failure_preserves_observation_without_activation(self):
        with patch.multiple(auto, prepare=DEFAULT, publish=DEFAULT,
                            guarded_insert=DEFAULT, write_switch=DEFAULT) as calls:
            calls["prepare"].side_effect = ValueError("historical evidence query failed")
            with patch.object(auto.job, "run") as observation:
                with self.assertRaises(SystemExit) as failed:
                    auto.run(3600, Path("/unused"))
                self.assertEqual(failed.exception.code, auto.PHASE3_FAILED)
                calls["prepare"].assert_called_once_with(3600, historical=True)
                calls["publish"].assert_called_once_with(3600, observation_only=True, reason="ValueError")
                observation.assert_not_called()
                calls["guarded_insert"].assert_not_called()
                calls["write_switch"].assert_not_called()

                calls["publish"].reset_mock()
                with self.assertRaisesRegex(ValueError, "historical evidence"):
                    auto.run(3600, Path("/unused"), readiness_only=True)
                calls["publish"].assert_not_called()
                calls["publish"].side_effect = RuntimeError("observation failed")
                with self.assertRaisesRegex(RuntimeError, "observation failed"):
                    auto.run(3600, Path("/unused"))
                calls["guarded_insert"].assert_not_called()
                calls["write_switch"].assert_not_called()
                observation.assert_not_called()

    def test_prepare_only_builds_authority_from_the_exact_ready_hour(self):
        latest = 100 * auto.job.HOUR
        now = latest + auto.job.HOUR + auto.job.LAG
        previous = State(season=3, revision=auto.job.POLICY_REVISION, hour=99)
        for qualified in (47, 48):
            proposed = self.state(stable_target=4, stable_hours=qualified)
            details = {"controller": asdict(proposed)}
            with patch.object(auto.job, "consistent_snapshot", return_value=nullcontext()), \
                    patch.object(auto.job, "season", return_value=(2, 0)), \
                    patch.object(auto.job, "observation_start", return_value=0), \
                    patch.object(auto, "load_controller", return_value=(None, False)), \
                    patch.object(auto.job, "last_state", return_value=previous), \
                    patch.object(auto, "evaluate_hour", return_value=(proposed, details)) as evaluate, \
                    patch.object(auto.job, "artifacts", return_value={}), \
                    patch.object(auto.job, "score_hour", return_value=(None, "ready row")) as row:
                prepared = auto.prepare(now)
            self.assertEqual(evaluate.call_count, 48)
            self.assertEqual(evaluate.call_args_list[0].args[1], latest - 47 * auto.job.HOUR)
            self.assertEqual(evaluate.call_args.args[1], latest)
            self.assertTrue(evaluate.call_args.kwargs["bootstrap"])
            if qualified == 47:
                self.assertIsNone(prepared)
                row.assert_not_called()
                self.assertNotIn("bootstrap_requested", details)
            else:
                self.assertEqual(prepared, (2, 99, "ready row", 4))
                self.assertTrue(row.call_args.kwargs["assistance"]["controller"]["bootstrap_used"])
                self.assertTrue(row.call_args.kwargs["assistance"]["automatic_bootstrap"])

    def test_historical_path_requires_explicit_opt_in_and_leaves_normal_controller_unavailable(self):
        latest = 100 * auto.job.HOUR
        now = latest + auto.job.HOUR + auto.job.LAG
        previous = State(season=3, revision=auto.job.POLICY_REVISION, hour=99)
        proposed = self.state(tier=0, available=False)
        details = {"controller": asdict(proposed), "good_score": None, "economic_eligible": False}
        with patch.object(auto.job, "consistent_snapshot", return_value=nullcontext()), \
                patch.object(auto.job, "season", return_value=(2, 0)), \
                patch.object(auto.job, "observation_start", return_value=0), \
                patch.object(auto, "load_controller", return_value=(None, False)), \
                patch.object(auto.job, "last_state", return_value=previous), \
                patch.object(auto, "evaluate_hour", return_value=(proposed, details)), \
                patch.object(auto.job, "artifacts", return_value={}), \
                patch.object(auto, "bootstrap_history", return_value=HistoricalAssistance(3)) as legacy, \
                patch.object(auto.job, "score_hour", return_value=(None, "ready row")) as row:
            self.assertIsNone(auto.prepare(now))
            legacy.assert_not_called()
            row.assert_not_called()
            self.assertEqual(auto.prepare(now, historical=True), (2, 99, "ready row", 3))
            legacy.assert_called_once_with(latest + auto.job.HOUR, 0)
            self.assertTrue(row.call_args.kwargs["historical_start"])
            self.assertFalse(details["controller"]["state"]["available"])
            self.assertEqual(details["historical_assistance"]["activated_at"], 0)

    @patch.dict(auto.os.environ, {"RACEWAR_SCORE_PHASE3": "0"})
    def test_switch_follows_commit_and_interrupted_commit_can_be_recovered(self):
        with tempfile.TemporaryDirectory() as directory:
            switch = Path(directory) / "phase3.env"
            with patch.object(auto, "prepare", return_value=(2, 0, "ready row", 4)), \
                    patch.object(auto, "guarded_insert", side_effect=RuntimeError("lease lost")):
                with self.assertRaisesRegex(RuntimeError, "lease lost"):
                    auto.run(3600, switch)
            self.assertFalse(switch.exists())

            with patch.object(auto, "prepare", return_value=(2, 0, "ready row", 4)), \
                    patch.object(auto, "guarded_insert") as commit, patch("builtins.print") as log, \
                    patch.object(auto.time, "strftime", return_value="2026-12-16T18:00:00Z"):
                auto.run(3600, switch)
                commit.assert_called_once_with(2, 0, ["ready row"])
                log.assert_any_call("Phase 3 automatic bootstrap committed for season 2: "
                                    "Good Tier 4 at 2026-12-16T18:00:00Z")
            self.assertEqual(switch.read_bytes(), auto.SWITCH)

            switch.unlink()

            with patch.object(auto, "prepare", return_value=(2, None, None, -3)), \
                    patch.object(auto, "guarded_insert") as commit, \
                    patch.object(auto, "publish_with_fallback") as publisher:
                auto.run(7200, switch)
                commit.assert_not_called()
                publisher.assert_called_once_with(7200)
            self.assertEqual(switch.read_bytes(), auto.SWITCH)

    @patch.dict(auto.os.environ, {"RACEWAR_SCORE_PHASE3": "1"})
    def test_later_hours_use_normal_phase3_publisher(self):
        with patch.object(auto, "prepare") as prepare, \
                patch.object(auto, "publish_with_fallback") as publisher:
            auto.run(7200, Path("/unused"))
        prepare.assert_not_called()
        publisher.assert_called_once_with(7200)


if __name__ == "__main__":
    unittest.main()
