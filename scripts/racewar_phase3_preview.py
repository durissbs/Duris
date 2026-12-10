#!/usr/bin/env python3
"""Read-only Phase 3 preview; never publishes live authority."""
import argparse
from dataclasses import asdict
import json
import time

from racewar_assistance import active_tier, economy_candidate, evaluate, initial, sparse_stones_verified
from racewar_phase2_readiness import account_evidence, shadow_score, window_evidence
from racewar_score_job import (HOUR, LAG, WINDOW, account_hour_rows, between, consistent_snapshot,
                               eligible, observation_start, run_sql, season)


def cargo_candidate(tier, start, end):
    # Only ordinary realized cargo sales with an actual recorded cost basis.
    # Account identity uses the same immutable attribution as progression.
    rows = run_sql(
        "SELECT c.racewar,SUM(c.crates),SUM(c.amount_copper-c.cost_basis_copper) "
        f"FROM cargo_trade c WHERE {between('c.occurred_at', start, end)} "
        f"AND {eligible('c')} AND c.action=2 AND c.goods=1 AND c.crates>0 "
        "AND c.amount_copper>0 AND c.cost_basis_copper>0 GROUP BY c.racewar")
    measures = {int(side): (int(crates), int(profit)) for side, crates, profit in rows}
    good, gp = measures.get(1, (0, 0))
    evil, ep = measures.get(2, (0, 0))
    identity = account_evidence(account_hour_rows(start, end, cargo_only=True), start, end)
    routes = run_sql(
        "SELECT COUNT(DISTINCT c.port,c.commodity) FROM cargo_trade c "
        f"WHERE {between('c.occurred_at', start, end)} AND {eligible('c')} "
        "AND c.action=2 AND c.goods=1 AND c.crates>0 "
        "AND c.amount_copper>0 AND c.cost_basis_copper>0")
    return economy_candidate(tier, good, evil, gp, ep, identity["unique_accounts"],
                             int(routes[0][0]), not identity["ambiguous_rows"]
                             and not identity["mixed_faction_accounts"])


def replay(now, hours, bootstrap=False):
    if not 1 <= hours <= 168:
        raise ValueError("replay hours must be 1 through 168")
    end = (now - LAG) // HOUR * HOUR
    with consistent_snapshot():
        current, observed = season(), observation_start()
        if current is None or observed is None:
            return {"observation_only": True, "available": False,
                    "reason": "no active observed season"}
        epoch, start = current
        begun = max(start, observed)
        controller = initial(epoch)
        trace = []
        health = {}
        for stop in range(end - (hours - 1) * HOUR, end + HOUR, HOUR):
            begin = stop - WINDOW
            hour = stop // HOUR - 1
            if begin < begun:
                continue
            stones, activity, health, verified = window_evidence(begin, stop, exclude_quest_epics=True)
            score = shadow_score(stones, activity, full_window=True, verified=verified)["score"]
            controller = evaluate(
                controller, hour=hour, score=score, full_window=True,
                good_hours=activity["good_hours"], evil_hours=activity["evil_hours"],
                population_verified=health["population"] == "verified"
                and not activity["ambiguous_rows"] and activity["unique_accounts"] >= 10,
                bootstrap=bootstrap and stop == end,
                sparse_verified=sparse_stones_verified(stones, activity, verified))
            trace.append({"window_end": stop, "good_score": str(score.good)
                          if score.good is not None else None,
                          "state": asdict(controller)})
        tier = active_tier(controller, epoch=epoch, now=now, enabled=True)
        economy = False
        if tier and not controller.population_only and health.get("cargo") == "verified":
            economy = cargo_candidate(tier, end - WINDOW, end)
        return {"observation_only": True, "season_epoch": epoch, "as_of": end,
                "available": controller.state.available, "would_apply_tier": tier,
                "economic_candidate": economy, "economic_eligible": False,
                "bootstrap_preview": bootstrap,
                "trace": trace}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hours", type=int, default=168)
    parser.add_argument("--now", type=int, default=None)
    parser.add_argument("--bootstrap-preview", action="store_true")
    args = parser.parse_args()
    try:
        result = replay(int(time.time()) if args.now is None else args.now,
                        args.hours, args.bootstrap_preview)
    except ValueError as error:
        parser.error(str(error))
    print(json.dumps(result, sort_keys=True, indent=2))


if __name__ == "__main__":
    main()
