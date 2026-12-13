"""Owner-authorized, one-time Tier 3 from verified historical population."""
from dataclasses import asdict, dataclass, replace
from fractions import Fraction
import json

import racewar_score_job as job
from racewar_phase2_readiness import account_evidence


TRANSITION_SECONDS = job.HISTORICAL_PHASE3_SECONDS
MIN_ACCOUNTS = 10


@dataclass(frozen=True)
class HistoricalAssistance:
    tier: int
    activated_at: int = 0
    expires_at: int = 0
    eligible: bool = True
    retired: bool = False


def population_side(end):
    """Return the disadvantaged side, zero if balanced, or None if unverified."""
    start = end - job.DAY
    if job.domain_health(start, end)["population"] != "verified":
        return None
    frontier = job.run_sql(
        "SELECT COUNT(*) FROM racewar_collector_run WHERE "
        f"started_at<FROM_UNIXTIME({end}) AND confirmed_through>=FROM_UNIXTIME({end}) AND "
        f"(ended_at IS NULL OR ended_at>=FROM_UNIXTIME({end}))")
    if int(frontier[0][0]) == 0:
        return None
    evidence = account_evidence(
        job.account_hour_rows(start, end, exclude_quest_epics=True, historical_identity=True),
        start, end)
    if evidence["unique_accounts"] < MIN_ACCOUNTS or evidence["ambiguous_rows"]:
        return None
    good, evil = Fraction(evidence["good_hours"]), Fraction(evidence["evil_hours"])
    total = good + evil
    if not total:
        return None
    return 1 if 20 * good < 7 * total else -1 if 20 * evil < 7 * total else 0


def bootstrap_history(end, begun):
    """Three non-overlapping, complete 24-hour windows; no per-side minimum."""
    if end - TRANSITION_SECONDS < begun:
        return None
    sides = [population_side(end - days * job.DAY) for days in (2, 1, 0)]
    if sides[0] in (-1, 1) and sides.count(sides[0]) == len(sides):
        return HistoricalAssistance(3 * sides[0])
    return None


def load_history(epoch):
    rows = job.run_sql(
        "SELECT JSON_EXTRACT(domains,'$.phase3.historical_assistance') FROM racewar_score "
        f"WHERE season_epoch={epoch} AND JSON_VALID(domains) AND "
        "JSON_EXTRACT(domains,'$.phase3.historical_assistance') IS NOT NULL "
        "ORDER BY hour_start DESC LIMIT 1")
    if not rows:
        return None
    data = json.loads(rows[0][0])
    result = HistoricalAssistance(**data)
    if (type(result.tier) is not int or result.tier not in (-3, 3)
            or type(result.activated_at) is not int or type(result.expires_at) is not int
            or result.activated_at <= 0
            or result.expires_at != result.activated_at + TRANSITION_SECONDS
            or type(result.eligible) is not bool or type(result.retired) is not bool
            or (result.retired and result.eligible)):
        raise ValueError("invalid historical Phase 3 authority")
    return result


def revalidate_history(history, detail, hour_end, now):
    if history.retired or now >= history.expires_at:
        return replace(history, eligible=False, retired=True)
    if detail["good_score"] is not None or detail["controller"]["state"]["available"]:
        return replace(history, eligible=False, retired=True)
    side = population_side(hour_end)
    if side is None:
        return replace(history, eligible=False)
    if history.tier != 3 * side:
        return replace(history, eligible=False, retired=True)
    # Catch-up rows must not grant a lease derived from an earlier window.
    eligible = hour_end == (now - job.LAG) // job.HOUR * job.HOUR
    return replace(history, eligible=eligible)


def attach_history(detail, history):
    detail["historical_assistance"] = asdict(history)
