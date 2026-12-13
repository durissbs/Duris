"""Owner-authorized, one-time Tier 3 from verified historical population."""
from dataclasses import asdict, dataclass, replace
from fractions import Fraction
import json

import racewar_score_job as job
from racewar_phase2_readiness import account_evidence
from racewar_assistance import REVISION


TRANSITION_SECONDS = job.HISTORICAL_PHASE3_SECONDS
MIN_ACCOUNTS = 10
HISTORICAL_SHARE_LIMIT = Fraction(7, 20)
HISTORICAL_DAILY_MAX = Fraction(2, 5)


@dataclass(frozen=True)
class HistoricalAssistance:
    tier: int
    activated_at: int = 0
    expires_at: int = 0
    eligible: bool = True
    retired: bool = False


def population_hours(end):
    """Return both sides' account-hours for a verified 24-hour window."""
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
    return good, evil


def population_side(end):
    """Return the disadvantaged side, zero if balanced, or None if unverified."""
    hours = population_hours(end)
    if hours is None:
        return None
    good, evil = hours
    total = good + evil
    limit = HISTORICAL_SHARE_LIMIT * total
    return 1 if good < limit else -1 if evil < limit else 0


def bootstrap_history(end, begun):
    """Qualify the weaker faction across three complete 24-hour windows."""
    if end - TRANSITION_SECONDS < begun:
        return None
    windows = []
    for days in (2, 1, 0):
        hours = population_hours(end - days * job.DAY)
        if hours is None:
            return None
        windows.append(hours)

    good, evil = (sum(side_hours) for side_hours in zip(*windows))
    weaker = 0 if good < evil else 1
    if min(good, evil) / (good + evil) >= HISTORICAL_SHARE_LIMIT:
        return None
    daily_shares = [hours[weaker] / sum(hours) for hours in windows]
    # Do not consume the one-time grant if the continuation gate is already false.
    if (daily_shares[-1] >= HISTORICAL_SHARE_LIMIT
            or sum(share < HISTORICAL_SHARE_LIMIT for share in daily_shares) < 2
            or max(daily_shares) > HISTORICAL_DAILY_MAX):
        return None
    return HistoricalAssistance(3 if weaker == 0 else -3)


def parse_history(data):
    """Persisted authority must contain every field; candidate defaults are unsafe."""
    if not isinstance(data, dict) or set(data) != {
            "tier", "activated_at", "expires_at", "eligible", "retired"}:
        raise ValueError("incomplete historical Phase 3 authority")
    result = HistoricalAssistance(**data)
    if (type(result.tier) is not int or result.tier not in (-3, 3)
            or type(result.activated_at) is not int or type(result.expires_at) is not int
            or result.activated_at <= 0
            or result.expires_at != result.activated_at + TRANSITION_SECONDS
            or type(result.eligible) is not bool or type(result.retired) is not bool
            or (result.retired and result.eligible)):
        raise ValueError("invalid historical Phase 3 authority")
    return result


def validate_history_chain(rows, epoch, latest):
    """Never revive authority dropped by a rollback or another policy revision."""
    retired = replace(latest, eligible=False, retired=True)
    if not rows:
        return retired
    seen = False
    previous = None
    for timestamp, payload in rows:
        detail = json.loads(payload) if payload != "NULL" else None
        if not isinstance(detail, dict):
            return retired
        controller = detail.get("controller")
        if controller is None:
            # Only an explicit observation fallback can interrupt the chain.
            if (seen and detail.get("unavailable") is True
                    and detail.get("economic_eligible") is False
                    and "historical_assistance" not in detail):
                continue
            return retired
        if not isinstance(controller, dict) or "historical_assistance" not in detail:
            return retired
        state = controller.get("state")
        if (not isinstance(state, dict) or state.get("season") != epoch + 1
                or state.get("revision") != REVISION
                or state.get("hour") != int(timestamp) // job.HOUR
                or state.get("available") is not False
                or "good_score" not in detail or detail["good_score"] is not None
                or detail.get("economic_eligible") is not False
                or controller.get("bootstrap_used") is not True):
            return retired
        record = parse_history(detail["historical_assistance"])
        if (record.tier, record.activated_at, record.expires_at) != (
                latest.tier, latest.activated_at, latest.expires_at) or record.retired:
            return retired
        if not seen:
            if (detail.get("automatic_bootstrap") is not True
                    or detail.get("bootstrap_requested") is not True
                    or not record.eligible or int(timestamp) + job.HOUR > record.activated_at):
                return retired
            seen = True
        elif detail.get("automatic_bootstrap") is True or detail.get("bootstrap_requested") is True:
            return retired
        previous = record
    return latest if seen and previous == latest else retired


def load_history(epoch, now):
    rows = job.run_sql(
        "SELECT JSON_EXTRACT(domains,'$.phase3.historical_assistance') FROM racewar_score "
        f"WHERE season_epoch={epoch} AND JSON_VALID(domains) AND "
        "JSON_EXTRACT(domains,'$.phase3.historical_assistance') IS NOT NULL "
        "ORDER BY hour_start DESC LIMIT 1")
    if not rows:
        return None
    result = parse_history(json.loads(rows[0][0]))
    if result.retired or now >= result.expires_at:
        return replace(result, eligible=False, retired=True)
    # Include ALL rows since the first receipt, not only rows that retained
    # history. A controller-less observation fallback is the sole exception.
    chain = job.run_sql(
        "SELECT UNIX_TIMESTAMP(hour_start),"
        "IF(JSON_VALID(domains),JSON_EXTRACT(domains,'$.phase3'),NULL) "
        f"FROM racewar_score WHERE season_epoch={epoch} AND hour_start >= "
        f"(SELECT MIN(hour_start) FROM racewar_score WHERE season_epoch={epoch} "
        "AND JSON_VALID(domains) AND "
        "JSON_EXTRACT(domains,'$.phase3.historical_assistance') IS NOT NULL) "
        "ORDER BY hour_start")
    return validate_history_chain(chain, epoch, result)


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
