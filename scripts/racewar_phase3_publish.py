#!/usr/bin/env python3
"""Publish one immutable controller decision per existing racewar_score hour.

Reuse the Phase 1 aggregate journal rather than add mutable duplicate state.
This module has no gameplay side effects. Caller must explicitly enable it.
"""
from dataclasses import asdict, replace
import json
import sys

import racewar_score_job as job
from racewar_assistance import REVISION, Controller, evaluate, initial
from racewar_phase3_history import attach_history, load_history, revalidate_history
from racewar_progression import POLICY as PROGRESSION_POLICY, score_window
from racewar_scoring import State, target

PHASE3_BATCH_HOURS = 6
# Exit status after the observation fallback; the service does not retry it.
PHASE3_FAILED = 3

COLUMNS = ("season_epoch,hour_start,policy_revision,coverage,good_score,target_tier,tier,"
           "candidate,streak,last_transition_hour,available,domains")


def load_controller(epoch):
    rows = job.run_sql(
        "SELECT JSON_EXTRACT(domains,'$.phase3.controller'),UNIX_TIMESTAMP(hour_start),"
        "JSON_UNQUOTE(JSON_EXTRACT(domains,'$.phase3.progression_evidence.policy')) "
        f"FROM racewar_score WHERE season_epoch={epoch} AND "
        "JSON_VALID(domains) AND JSON_EXTRACT(domains,'$.phase3.controller') IS NOT NULL "
        "ORDER BY hour_start DESC LIMIT 1")
    if not rows:
        return initial(epoch), False
    payload, timestamp, progression_policy = rows[0]
    data = json.loads(payload)
    state = State(**data.pop("state"))
    if state.season != epoch + 1 or state.revision != REVISION:
        # An old revision cannot authorize assistance or a second bootstrap.
        return replace(initial(epoch), bootstrap_used=True), True
    controller = Controller(state, **data)
    if state.hour != int(timestamp) // job.HOUR or not -4 <= state.tier <= 4:
        raise ValueError("invalid persisted Phase 3 controller")
    if progression_policy != PROGRESSION_POLICY:
        # Keep already granted authority and its cooldown. Older evidence
        # cannot contribute observations to the new policy's next transition.
        controller = replace(controller, state=replace(state, candidate=0, streak=0),
                             severe=0, stable_target=0, stable_hours=0,
                             recovery_target=0, recovery_hours=0)
    return controller, True


def evaluate_hour(controller, start, begun, bootstrap=False):
    score, evidence = score_window(start + job.HOUR, begun)
    hour = start // job.HOUR
    state = evaluate(controller, hour=hour, score=score, full_window=score.good is not None,
                     population_verified=False, good_hours=0, evil_hours=0)
    wanted = target(score)
    if bootstrap and wanted and controller.state.hour == -1 and not controller.bootstrap_used:
        state = replace(state, state=replace(state.state, tier=wanted, candidate=0, streak=0,
                                             last_transition=hour), bootstrap_used=True)
    return state, {"controller": asdict(state), "good_score": str(score.good) if score.good is not None else None,
                   "progression_evidence": evidence,
                   "economic_candidate": False, "economic_eligible": False}


def guarded_insert(epoch, expected, rows):
    """Serialize with season reset and refuse a concurrent or obsolete publisher."""
    if not rows:
        return 0
    expected_hour = "NULL" if expected is None else str(expected * job.HOUR)
    sql = ["START TRANSACTION",
           "SELECT state_id FROM season_reset_state WHERE state_id=1 FOR UPDATE",
           "SET @publish=(SELECT COUNT(*) FROM season_reset_state WHERE state_id=1 "
           f"AND season_epoch={epoch} AND reset_status='active')=1 AND "
           f"(SELECT UNIX_TIMESTAMP(MAX(hour_start)) FROM racewar_score WHERE season_epoch={epoch}) "
           f"<=> {expected_hour}",
           "SET @inserted=0"]
    for row in rows:
        sql.append(f"INSERT INTO racewar_score({COLUMNS}) SELECT {row[1:-1]} WHERE @publish")
        sql.append("SET @inserted=@inserted+ROW_COUNT()")
    sql.extend(("COMMIT", "SELECT @inserted"))
    result = job.run_sql("; ".join(sql))
    count = int(result[-1][0])
    if count != len(rows):
        raise SystemExit("Phase 3 publication lost its season or hourly lease; nothing published")
    return count


def publish(now, *, bootstrap=False, observation_only=False, reason=None):
    with job.consistent_snapshot():
        current, observed = job.season(), job.observation_start()
        if current is None or observed is None:
            print("no active observed season; nothing published")
            return 0
        epoch, season_start = current
        begun = max(observed, season_start)
        latest = (now - job.LAG) // job.HOUR * job.HOUR - job.HOUR
        if latest < 0:
            raise ValueError("no completed UTC hour")
        old = job.last_state(epoch)
        expected = old.hour if old is not None else None
        state = old or State(season=epoch + 1, revision=job.POLICY_REVISION,
                             hour=latest // job.HOUR - 1)
        controller, exists = (initial(epoch), False) if observation_only else load_controller(epoch)
        history = None if observation_only or not exists else load_history(epoch, now)
        if bootstrap and exists:
            print("Phase 3 bootstrap refused: a durable decision already exists")
            bootstrap = False
        first = max((state.hour + 1) * job.HOUR,
                    latest - (job.MAX_HOURS_PER_RUN - 1) * job.HOUR)
        if first > latest:
            print("no new completed hour; no Phase 3 publication")
            return 0
        last = min(latest, first + (PHASE3_BATCH_HOURS - 1) * job.HOUR)
        if bootstrap and first != latest:
            raise ValueError("observation journal must catch up before first Phase 3 publication")
        rows = []
        held = job.artifacts()
        for start in range(first, last + 1, job.HOUR):
            if observation_only:
                detail = {"unavailable": True, "reason": reason, "economic_candidate": False,
                          "economic_eligible": False, "good_score": None}
            else:
                controller, detail = evaluate_hour(controller, start, begun,
                                                   bootstrap=bootstrap and start == first)
                if history is not None:
                    history = revalidate_history(history, detail, start + job.HOUR, now)
                    attach_history(detail, history)
            if bootstrap and not observation_only:
                if not controller.bootstrap_used:
                    raise ValueError("no qualified first Phase 3 decision")
                detail["bootstrap_requested"] = True
            state, row = job.score_hour(epoch, state, start, begun, held, assistance=detail)
            rows.append(row)
    count = guarded_insert(epoch, expected, rows)
    print(f"published {count} {'observation' if observation_only else 'Phase 3 recommendation'} hour(s) for season {epoch}")
    return count


def publish_with_fallback(now, *, bootstrap=False):
    """A failed Phase 3 snapshot must not block the observation journal."""
    try:
        return publish(now, bootstrap=bootstrap)
    except (Exception, SystemExit) as error:
        # Never reuse a failed snapshot or publish partially evaluated grants.
        # Re-read the lease and season in a new snapshot before ordinary scoring.
        print(f"Phase 3 unavailable: {error}", file=sys.stderr)
        # Record only the class name: the row's JSON is embedded in SQL unescaped.
        publish(now, observation_only=True, reason=type(error).__name__)
        # Observations are saved, but staff must see that assistance stopped.
        raise SystemExit(PHASE3_FAILED) from error
