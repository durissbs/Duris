#!/usr/bin/env python3
"""Run the hourly scorer and automatically bootstrap only verified Tier evidence."""
import argparse
import os
import sys
from pathlib import Path
import tempfile
import time

import racewar_score_job as job
from racewar_assistance import SUSTAINED_HOURS, initial
from racewar_phase3_history import attach_history, bootstrap_history
from racewar_phase3_publish import (PHASE3_FAILED, evaluate_hour, guarded_insert,
                                    load_controller, publish, publish_with_fallback)
from racewar_scoring import State


SWITCH = b"RACEWAR_SCORE_PHASE3=1\n"


def qualifies(controller):
    """Keep both existing readiness paths and the sustained-evidence gate."""
    tier = controller.state.tier
    if not controller.state.available or not tier:
        return False
    if controller.population_only:
        return abs(tier) == 3 and controller.severe == (1 if tier > 0 else -1) * SUSTAINED_HOURS
    return controller.stable_target == tier and controller.stable_hours >= SUSTAINED_HOURS


def write_switch(path):
    """Persist publication only after the one-time transaction has committed."""
    if path.is_symlink():
        raise ValueError("refusing to write a symlink activation environment")
    if path.exists():
        if path.read_bytes() != SWITCH:
            raise ValueError("activation environment has unexpected contents")
        return
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".racewar-phase3-", delete=False) as f:
        pending = Path(f.name)
        try:
            f.write(SWITCH)
            f.flush()
            os.fsync(f.fileno())
            f.close()
            pending.replace(path)
            if os.name == "posix":
                parent = os.open(path.parent, os.O_RDONLY)
                try:
                    os.fsync(parent)
                finally:
                    os.close(parent)
        finally:
            pending.unlink(missing_ok=True)


def prior_automatic_bootstrap_tier(epoch):
    rows = job.run_sql(
        "SELECT COALESCE(JSON_EXTRACT(domains,'$.phase3.historical_assistance.tier'),"
        "JSON_EXTRACT(domains,'$.phase3.controller.state.tier')) FROM racewar_score WHERE "
        f"season_epoch={epoch} AND JSON_VALID(domains) AND "
        "JSON_EXTRACT(domains,'$.phase3.automatic_bootstrap')=true AND "
        "JSON_EXTRACT(domains,'$.phase3.bootstrap_requested')=true AND "
        "JSON_EXTRACT(domains,'$.phase3.controller.bootstrap_used')=true AND "
        "((JSON_EXTRACT(domains,'$.phase3.controller.state.available')=true AND "
        "JSON_EXTRACT(domains,'$.phase3.controller.state.tier') BETWEEN -4 AND 4 AND "
        "JSON_EXTRACT(domains,'$.phase3.controller.state.tier')<>0) OR "
        "(JSON_EXTRACT(domains,'$.phase3.historical_assistance.eligible')=true AND "
        "JSON_EXTRACT(domains,'$.phase3.historical_assistance.tier') IN (-3,3))) "
        "ORDER BY hour_start DESC LIMIT 1")
    return int(rows[0][0]) if rows else 0


def prepare(now, *, historical=False):
    """Return a qualified row and its lease from a single read-only snapshot."""
    with job.consistent_snapshot():
        active, observed = job.season(), job.observation_start()
        if active is None or observed is None:
            print("Phase 3 readiness: no active observed season")
            return None
        epoch, season_start = active
        _, exists = load_controller(epoch)
        if exists:
            tier = prior_automatic_bootstrap_tier(epoch)
            if tier:
                return epoch, None, None, tier
            raise ValueError("Phase 3 controller already exists without an automatic bootstrap receipt")

        latest = (now - job.LAG) // job.HOUR * job.HOUR - job.HOUR
        old = job.last_state(epoch)
        expected = old.hour if old is not None else None
        if expected is not None and latest // job.HOUR <= expected:
            print("Phase 3 readiness: no new settled hour")
            return None
        if expected is not None and latest // job.HOUR != expected + 1:
            print("Phase 3 readiness: observation journal must catch up")
            return None
        begun = max(observed, season_start)
        controller = initial(epoch)
        history = range(latest - (SUSTAINED_HOURS - 1) * job.HOUR, latest + job.HOUR, job.HOUR)
        detail = None
        for start in history:
            if start >= 0:
                controller, detail = evaluate_hour(controller, start, begun, bootstrap=start == latest)
        ready = detail is not None and qualifies(controller)
        print(f"Phase 3 readiness: progression={controller.stable_hours}/{SUSTAINED_HOURS}, "
              f"severe population={abs(controller.severe)}/{SUSTAINED_HOURS}, ready={ready}")
        # The one-time historical exception is independently authorized, and
        # is never a substitute for a currently qualified normal decision.
        legacy = None
        if historical and not ready and detail is not None and detail.get("good_score") is None \
                and not controller.state.available:
            legacy = bootstrap_history(latest + job.HOUR, begun)
            print(f"Historical Tier 3 readiness: {bool(legacy)}")
        if not ready and legacy is None:
            return None

        state = old or State(season=epoch + 1, revision=job.POLICY_REVISION,
                             hour=latest // job.HOUR - 1)
        # Explicit bootstrap is consumed only for the ready first authority row.
        detail["controller"]["bootstrap_used"] = True
        detail["bootstrap_requested"] = True
        detail["automatic_bootstrap"] = True
        if legacy is not None:
            attach_history(detail, legacy)
        _, row = job.score_hour(epoch, state, latest, begun, job.artifacts(), assistance=detail,
                                historical_start=legacy is not None)
        return epoch, expected, row, legacy.tier if legacy is not None else controller.state.tier


def run(now, activation_env, *, readiness_only=False):
    if not readiness_only and os.environ.get("RACEWAR_SCORE_PHASE3") == "1":
        publish_with_fallback(now)
        return
    try:
        candidate = prepare(now, historical=os.environ.get("RACEWAR_SCORE_PHASE3_HISTORICAL_TIER3") == "1")
    except (Exception, SystemExit) as error:
        if readiness_only:
            raise
        # The failed preparation snapshot has closed. Preserve the observation
        # journal using the guarded publisher; never create an activation switch.
        print(f"Phase 3 readiness unavailable: {error}", file=sys.stderr)
        publish(now, observation_only=True, reason=type(error).__name__)
        raise SystemExit(PHASE3_FAILED) from error
    if readiness_only:
        print("Phase 3 readiness check made no database or environment changes")
        return
    if candidate is None:
        job.run(now)
        return
    epoch, expected, row, tier = candidate
    faction = "Good" if tier > 0 else "Evil"
    if row is not None:
        guarded_insert(epoch, expected, [row])
        committed_at = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        print(f"Phase 3 automatic bootstrap committed for season {epoch}: "
              f"{faction} Tier {abs(tier)} at {committed_at}")
    else:
        # Recover the switch after an interruption between database commit and file write.
        print(f"Recovering Phase 3 publication from season {epoch}'s {faction} Tier {abs(tier)} bootstrap")
    write_switch(activation_env)
    print("Persistent hourly Phase 3 publication enabled")
    if row is None:
        publish_with_fallback(now)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--activation-env", type=Path, required=True)
    parser.add_argument("--readiness-only", action="store_true")
    args = parser.parse_args()
    run(int(time.time()), args.activation_env, readiness_only=args.readiness_only)


if __name__ == "__main__":
    main()
