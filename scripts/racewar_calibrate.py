#!/usr/bin/env python3
"""Compare observation-only racewar policies using exact, reviewed JSONL exports.

Use racewar_score_job.py --export-start START --export-end END to export raw
fact windows (UTC Unix seconds). Exports have unknown source health by default.
A reviewer may attest each domain as verified only with independent collection
health evidence; a duration override never overrides missing source coverage.
No database writes, tier updates or gameplay changes.
"""

import argparse
import json
import sys
from fractions import Fraction

from racewar_scoring import DOMAINS, DEFAULT_WEIGHTS

CANDIDATE_WEIGHTS = (15, 0, 40, 22, 8, 15)
COMBAT = frozenset(("land_pvp", "naval_pvp"))
ACTIVITY = frozenset(("epics", "population", "cargo"))
WINDOW = 7 * 86400


def observations(row, allow_partial=False):
    for key in ("season_epoch", "policy_revision", "window_start", "window_end"):
        if type(row[key]) is not int or row[key] < 0:
            raise ValueError(f"invalid {key}")
    duration = row["window_end"] - row["window_start"]
    if not 0 < duration <= WINDOW or row["policy_revision"] < 1:
        raise ValueError("invalid window or policy revision")
    if type(row["full_window"]) is not bool or row["full_window"] != (duration == WINDOW):
        raise ValueError("full_window does not match duration")
    if not isinstance(row["label"], str) or not row["label"]:
        raise ValueError("label required")
    domains = row["domains"]
    if set(domains) != set(DOMAINS):
        raise ValueError("explicit observation required for every domain")
    values = {}
    for name in DOMAINS:
        detail = domains[name]
        good, evil = detail["good"], detail["evil"]
        samples, valid = detail["samples"], detail["valid"]
        health, evidence = detail["source_health"], detail["health_evidence"]
        if (type(samples) is not int or samples < 0 or type(valid) is not bool or
                health not in ("verified", "unknown", "gap") or not isinstance(evidence, str) or
                any(type(value) not in (int, Fraction, str) for value in (good, evil))):
            raise ValueError(f"invalid observation: {name}")
        if health == "verified" and not evidence.strip():
            raise ValueError(f"verified source needs evidence: {name}")
        good, evil = Fraction(good), Fraction(evil)
        if good < 0 or evil < 0:
            raise ValueError(f"negative observation: {name}")
        # valid indicates fact/sample eligibility, independent of window duration.
        eligible = (valid and health == "verified" and samples >= 10 and good + evil > 0
                    and (row["full_window"] or allow_partial))
        values[name] = (good, evil, eligible)
    return values


def index(values, weights, names, required=()):
    total_weight = sum(weight for name, weight in zip(DOMAINS, weights) if name in names)
    covered = 0
    weighted = Fraction(0)
    for name, weight in zip(DOMAINS, weights):
        good, evil, valid = values[name]
        if name in names and weight and valid:
            covered += weight
            weighted += weight * evil / (good + evil)
    coverage = Fraction(100 * covered, total_weight)
    required_present = all(values[name][2] for name in required)
    qualified = coverage >= 80 and required_present
    evil = 100 * weighted / covered if covered and required_present else None
    return {
        "covered_weight": covered,
        "total_weight": total_weight,
        "coverage_pct": float(coverage),
        "qualified": qualified,
        "evil_pct": float(evil) if qualified else None,
        "good_pct": float(100 - evil) if qualified else None,
        "provisional_evil_pct": float(evil) if evil is not None else None,
    }


def compare(row, allow_partial=False):
    values = observations(row, allow_partial)
    full = row["full_window"]
    result = {key: row[key] for key in ("label", "season_epoch", "policy_revision",
                                      "window_start", "window_end", "full_window")}
    result["reviewed_partial"] = not full and allow_partial and any(v[2] for v in values.values())
    result["candidate_weights"] = dict(zip(DOMAINS, CANDIDATE_WEIGHTS))
    result["source_health"] = {name: row["domains"][name]["source_health"] for name in DOMAINS}
    result["original"] = index(values, DEFAULT_WEIGHTS, set(DOMAINS), ("population", "epics"))
    result["candidate"] = index(values, CANDIDATE_WEIGHTS, set(DOMAINS), ("population", "epics"))
    result["activity"] = index(values, CANDIDATE_WEIGHTS, ACTIVITY, ("population", "epics"))
    result["combat"] = index(values, CANDIDATE_WEIGHTS, COMBAT)
    if not full:
        for name in ("original", "candidate", "activity", "combat"):
            result[name]["qualified"] = False
            result[name]["evil_pct"] = result[name]["good_pct"] = None
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--allow-partial", action="store_true",
                        help="include provisional values from independently verified partial windows")
    args = parser.parse_args()
    series = None
    for number, line in enumerate(sys.stdin, 1):
        if not line.strip():
            continue
        try:
            result = compare(json.loads(line, parse_float=Fraction), args.allow_partial)
            identity = (result["season_epoch"], result["policy_revision"])
            if series is not None and identity != series:
                raise ValueError("mixed season or source policy; replay separately")
            series = identity
        except (KeyError, TypeError, ValueError, ZeroDivisionError) as error:
            parser.exit(2, f"line {number}: {error}\n")
        print(json.dumps(result, sort_keys=True, allow_nan=False))


if __name__ == "__main__":
    main()
