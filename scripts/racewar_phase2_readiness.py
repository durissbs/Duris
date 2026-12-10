#!/usr/bin/env python3
"""Staff-only Phase 2 diagnostic and candidate replay. No writes or activation.

All times are UTC epoch seconds; the optional telemetry scope must be the
production environment/season configured for the independent telemetry stream.
Matching observations do not prove complete collection.
"""

import argparse
from collections import defaultdict
from fractions import Fraction
import json
import sys
import time

from racewar_score_job import (HOUR, DAY, WINDOW, LAG, account_hour_rows, between, cargo,
                               consistent_snapshot, domain_health, land_pvp, naval_pvp,
                               observation_start, run_sql, season)
from racewar_stone_values import read_snapshot, zone_summary
from racewar_scoring import Score, State, advance, target

POLICY = 6  # shadow only; never the persisted hourly scorer's policy revision
WEIGHTS = {"nominal_stone_epics": 75, "active_account_hours": 25}
SIDES = (1, 2)


def account_evidence(rows, start, end):
    """Anchor observed cohorts once; later faction switches remain in the original cohort."""
    hours = defaultdict(set)
    invalid = 0
    for side, hour, account, previous, identities in rows:
        side, hour = int(side), int(hour)
        if side not in SIDES or not start <= hour * HOUR < end:
            raise ValueError("account-hour outside requested window")
        if (account in ("", "NULL", "?") or previous not in ("NULL", account)
                or int(identities) > 1):
            invalid += 1
            continue
        hours[(account, hour)].add(side)
    credit = {side: Fraction(0) for side in SIDES}
    days = defaultdict(set)
    day_sides = defaultdict(set)
    factions = defaultdict(set)
    for (account, hour), sides in hours.items():
        for side in sides:
            credit[side] += Fraction(1, len(sides))
        day = hour // 24
        days[account].add(day)
        day_sides[(account, day)].update(sides)
        factions[account].update(sides)
    # The first observed *complete UTC day* in this window is a cohort anchor,
    # not an account creation/first-ever login. Ongoing sessions count when
    # their outcomes are observed; missing activity never establishes departure.
    first_day = (start + DAY - 1) // DAY
    end_day = end // DAY
    retention = {}
    anchors = {}
    for account, observed in days.items():
        complete_days = sorted(day for day in observed if first_day <= day < end_day)
        if complete_days:
            anchors[account] = complete_days[0]
    for side, label in ((1, "good"), (2, "evil")):
        cohort = [(account, day) for account, day in anchors.items()
                  if day_sides[(account, day)] == {side}]
        windows = {}
        for offset in (1, 3, 7):
            mature = [(account, day + offset) for account, day in cohort
                      if day + offset < end_day]
            same = cross = both = 0
            for account, day in mature:
                observed = day_sides.get((account, day), set())
                if observed == {side}:
                    same += 1
                elif observed == {3 - side}:
                    cross += 1
                elif observed == {1, 2}:
                    both += 1
            returned = same + cross + both
            windows[str(offset)] = {"eligible": len(mature), "returned": returned,
                                    "same_side_only": same, "other_side_only": cross,
                                    "both_sides": both,
                                    "no_observed_return": len(mature) - returned,
                                    "observed_rate": returned / len(mature) if mature else None}
        retention[label] = {"observed_accounts": len(cohort),
                            "multiple_observed_days": sum(
                                any(anchor < day < end_day for day in days[account])
                                for account, anchor in cohort),
                            "complete_day_cohort": len(cohort), "exact_day_returns": windows}
    return {"good_hours": str(credit[1]), "evil_hours": str(credit[2]),
            "unique_accounts": len(days), "ambiguous_rows": invalid,
            "mixed_faction_accounts": sum(len(sides) > 1 for sides in factions.values()),
            "mixed_at_anchor": sum(len(day_sides[(a, d)]) > 1 for a, d in anchors.items()),
            "retention": retention, "source_health": "unknown",
            "retention_method": "first observed complete UTC day; outcome-based, not churn or session duration"}


def coverage_checks(start, end, telemetry_scope=None):
    """Independent durable witnesses. These checks cannot certify a crash-free source."""
    # The durable Divine trade parent records aggregate payment before the
    # callback which writes per-slot cargo facts. Compare only a global lower
    # bound, never assign historical faction from current player_data.
    rows = run_sql(
        "SELECT 'cargo',COUNT(*),COALESCE(SUM(amount_copper),0) FROM cargo_trade "
        f"WHERE {between('occurred_at', start, end)} AND action=2 AND amount_copper>0 "
        "UNION ALL SELECT 'divine',COUNT(*),"
        "COALESCE(SUM(CAST(CONV(HEX(REVERSE(SUBSTRING(result_payload,33,8))),16,10)"
        " AS UNSIGNED)),0) FROM critical_operation_inbox WHERE command_type=19 "
        "AND status=1 AND result_code=0 AND OCTET_LENGTH(result_payload)=48 "
        "AND HEX(SUBSTRING(result_payload,37,4))='00000000' "
        "AND HEX(SUBSTRING(result_payload,33,4))<>'00000000' "
        f"AND {between('committed_at', start, end)} "
        "UNION ALL SELECT 'xp',COALESCE(SUM(gains),0),COALESCE(SUM(applied_xp),0) "
        f"FROM xp_gain_hour WHERE {between('hour_start', start, end)}")
    evidence = {kind: {"count": int(count), "amount": int(amount)}
                for kind, count, amount in rows}
    cargo, divine = evidence["cargo"], evidence["divine"]
    result = {"cargo": cargo, "durable_divine_sale_receipts": divine,
              "incomparable_clock_totals": True,
              "unmatched_divine_operations": None,
              "cargo_health": "unknown", "xp_hour_totals": evidence["xp"],
              "xp_health": "unknown", "telemetry": None,
              "limitations": ["Divine receipt commit and cargo callback use different timestamps; "
                              "ordinary cargo has no durable settlement witness; totals cannot establish a missing operation.",
                              "XP batches in memory or a failed writer can be lost; independent telemetry "
                              "also has explicit loss and scope limitations. No automatic reconciliation."]}
    if telemetry_scope is not None:
        environment, season_id = telemetry_scope
        if any(type(value) is not int or value <= 0 for value in telemetry_scope):
            raise ValueError("invalid telemetry scope")
        # Scope every fact; use immutable progression evidence, not current
        # character ownership. Cross-check only counts/amounts, not equality.
        scope = f"environment_id={environment} AND season_id={season_id}"
        window = f"occurrence_utc_usec >= {start * 1000000} AND occurrence_utc_usec < {end * 1000000}"
        rows = run_sql(
            "SELECT CONCAT('progression_',COALESCE(progression_observation_status,0)),"
            "COUNT(*),COALESCE(SUM(progression_applied_xp),0) "
            "FROM telemetry_interval WHERE record_kind=6 AND progression_kind=1 "
            "AND progression_source NOT IN (4,6) AND progression_before_level BETWEEN 1 AND 56 "
            f"AND {scope} AND {window} GROUP BY progression_observation_status "
            "UNION ALL SELECT 'scope_gaps',COUNT(*),COALESCE(SUM(dropped_records),0) "
            "FROM telemetry_interval WHERE record_kind=4 "
            f"AND (COALESCE(start_utc_usec,0)=0 OR start_utc_usec < {end * 1000000}) "
            f"AND (COALESCE(end_utc_usec,0)=0 OR end_utc_usec > {start * 1000000}) "
            f"AND (COALESCE(environment_id,0) IN (0,{environment})) "
            f"AND (COALESCE(season_id,0) IN (0,{season_id}))")
        result["telemetry"] = {"environment": environment, "season": season_id,
                               **{kind: {"count": int(count), "amount": int(amount)}
                                  for kind, count, amount in rows}}
    return result


def shadow_score(stones, activity, *, full_window, verified):
    """Candidate: 75% configured epic value, 25% population; combat/economy separate.

    No bonus-inflated actual rewards enter this recommendation. Each required
    source must have sufficient samples and independently attested coverage.
    """
    if type(full_window) is not bool or type(verified) is not bool:
        raise ValueError("explicit coverage state required")
    nominal = (Fraction(stones["known_nominal_good"]), Fraction(stones["known_nominal_evil"]))
    accounts = (Fraction(activity["good_hours"]), Fraction(activity["evil_hours"]))
    if min(*nominal, *accounts) < 0:
        raise ValueError("negative measure")
    ready = (full_window and verified and stones["all_observed_eligible_touches_have_metadata"]
             and stones["known_touches"] - stones.get("paired_other_only", 0) >= 10 and activity["unique_accounts"] >= 10
             and activity["ambiguous_rows"] == 0 and sum(nominal) > 0 and sum(accounts) > 0)
    arithmetic = (75 * nominal[0] / sum(nominal) + 25 * accounts[0] / sum(accounts)
                  if sum(nominal) and sum(accounts) else None)
    score = Score(arithmetic if ready else None, 100 if ready else 0)
    return {"weights": WEIGHTS, "qualified": ready,
            "known_subset_good_pct": float(arithmetic) if arithmetic is not None else None,
            "good_pct": float(score.good) if ready else None,
            "target_tier": target(score), "score": score}


def replay_step(state, *, season_epoch, hour, stones, activity, full_window, verified):
    result = shadow_score(stones, activity, full_window=full_window, verified=verified)
    return advance(state, season=season_epoch + 1, revision=POLICY, hour=hour,
                   score=result["score"], full_window=full_window)


def window_evidence(start, end, *, exclude_quest_epics=False):
    """The candidate's inputs and their verification for one window."""
    health = domain_health(start, end)  # inside the snapshot; read first regardless
    stones = zone_summary(row[1:] for row in read_snapshot(start, end) if row[0] == "zone")
    rows = (account_hour_rows(start, end, exclude_quest_epics=True) if exclude_quest_epics
            else account_hour_rows(start, end))
    activity = account_evidence(rows, start, end)
    # Stone touches and epic awards commit transactionally; account-hours also need the
    # XP and cargo collector, and a known identity for every row (ambiguous_rows == 0).
    verified = health["zones"] == health["epics"] == health["population"] == "verified"
    return stones, activity, health, verified


def replay(epoch, first_hour, hours, begun):
    """Ordered read-only replay of the candidate over consecutive whole hours."""
    state = State(season=epoch + 1, revision=POLICY, hour=first_hour // HOUR - 1)
    series = []
    for hour_start in range(first_hour, first_hour + hours * HOUR, HOUR):
        end = hour_start + HOUR
        start = end - WINDOW
        full = start >= begun
        stones, activity, health, verified = window_evidence(max(start, begun), end)
        state = replay_step(state, season_epoch=epoch, hour=hour_start // HOUR, stones=stones,
                            activity=activity, full_window=full, verified=verified)
        series.append({"hour_start": hour_start, "verified": verified, "full_window": full,
                       "collector_health": health["population"], "tier": state.tier,
                       "candidate": state.candidate, "streak": state.streak,
                       "available": state.available})
    return series


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--start", type=int, required=True)
    parser.add_argument("--end", type=int, required=True)
    parser.add_argument("--telemetry-environment", type=int)
    parser.add_argument("--telemetry-season", type=int)
    parser.add_argument("--now", type=int, default=None, help="UNIX time the window must settle by (tests)")
    parser.add_argument("--replay-hours", type=int, default=0,
                        help="also replay the candidate over the last N hours of the window")
    args = parser.parse_args()
    if not 0 <= args.replay_hours <= 7 * 24:
        parser.error("--replay-hours must be between 0 and 168")
    # Season, scope and every evidence query come from one consistent snapshot,
    # so a commit landing mid-report cannot reach some measures and not others.
    with consistent_snapshot():
        current, begun = season(), observation_start()
        start, end = args.start, args.end
        # Retention permits up to 30 observed days; the score uses the latest one.
        if (current is None or begun is None or start % HOUR or end % HOUR
                or not max(current[1], begun) <= start < end <= (args.now or int(time.time())) - LAG
                or end - start > 30 * DAY):
            parser.error("select a settled whole-hour observation window in the active season (max 30 days)")
        scope = (args.telemetry_environment, args.telemetry_season)
        if scope != (None, None) and any(value is None or value <= 0 for value in scope):
            parser.error("supply both positive telemetry scope IDs or neither")
        # Score uses at most the latest day, retention uses the requested history.
        score_start = max(start, end - WINDOW)
        stones, score_activity, health, verified = window_evidence(score_start, end)
        activity = score_activity if start == score_start else account_evidence(
            account_hour_rows(start, end), start, end)
        checks = coverage_checks(score_start, end, None if scope == (None, None) else scope)
        diagnostics = {}
        for name, measure in (("cargo", cargo), ("land_pvp", land_pvp), ("naval_pvp", naval_pvp)):
            domain = measure(score_start, end, False)
            diagnostics[name] = {"good": str(domain.good), "evil": str(domain.evil),
                                 "samples": domain.samples, "source_health": health[name]}
        series = replay(current[0], end - args.replay_hours * HOUR, args.replay_hours,
                        max(current[1], begun)) if args.replay_hours else []
    result = shadow_score(stones, score_activity, full_window=end - score_start == WINDOW,
                          verified=verified)
    del result["score"]
    print(json.dumps({"season_epoch": current[0], "window_start": start, "window_end": end,
                      "score_window_start": score_start,
                      "stone_recording": {"paired_touches": stones["known_touches"],
                                          "missing_configuration": stones["unknown_configuration"],
                                          "unknown_attribution": stones["unknown_attribution"],
                                          "unmatched_awards": stones["unmatched_awards"],
                                          "observed_paired_receipts": stones["known_touches"] > 0,
                                          "writer_setting_verified": False},
                      "retention_and_activity": activity, "coverage_checks": checks,
                      "candidate": result, "combat_and_economy": diagnostics,
                      "source_health": health, "replay": series,
                      "observation_only": True,
                      "snapshot": "one REPEATABLE READ consistent snapshot",
                      "assistance_enabled": False}, sort_keys=True, indent=2))


if __name__ == "__main__":
    main()
