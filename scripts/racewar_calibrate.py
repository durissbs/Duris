#!/usr/bin/env python3
"""Read-only comparison of racewar scoring candidates using exported aggregates.

Read JSON Lines from stdin (one row per completed observation window). Each row
has a label, full_window boolean and domains object containing the six stored
scorer domains (good, evil, samples, valid). The optional --allow-partial flag
is for staff-reviewed collection windows only; it does not establish source
health. No database access, tier updates, or gameplay changes.
"""

import argparse
import json
import sys
from fractions import Fraction

from racewar_scoring import DOMAINS, DEFAULT_WEIGHTS

# Keep the original 23% combat allocation and the 80% overall coverage rule.
# Zone counts remain diagnostic: zone epics are already in earned epics.
CANDIDATE_WEIGHTS = (15, 0, 40, 22, 8, 15)
COMBAT = frozenset(("land_pvp", "naval_pvp"))
ACTIVITY = frozenset(("epics", "population", "cargo"))


def observations(row, allow_partial=False):
    if type(row["full_window"]) is not bool:
        raise ValueError("full_window must be boolean")
    if not isinstance(row["label"], str) or not row["label"]:
        raise ValueError("label required")
    domains = row["domains"]
    values = {}
    for name in DOMAINS:
        detail = domains[name]
        good, evil = detail["good"], detail["evil"]
        samples, valid = detail["samples"], detail["valid"]
        if (type(samples) is not int or samples < 0 or type(valid) is not bool or
                any(type(value) not in (int, float, Fraction) for value in (good, evil))):
            raise ValueError(f"invalid observation: {name}")
        good, evil = Fraction(str(good)), Fraction(str(evil))
        if good < 0 or evil < 0:
            raise ValueError(f"negative observation: {name}")
        # The Phase 1 writer marks every domain invalid during initial warm-up.
        # Only an explicitly reviewed partial window can bypass that time gate.
        eligible = samples >= 10 and good + evil > 0 and (
            valid and row["full_window"] or allow_partial and not row["full_window"]
        )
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
    # Exact arithmetic; coverage is relative to the index's own total weight.
    coverage = Fraction(100 * covered, total_weight)
    qualified = coverage >= 80 and all(values[name][2] for name in required)
    evil = 100 * weighted / covered if covered else None
    return {
        "covered_weight": covered,
        "total_weight": total_weight,
        "coverage_pct": float(coverage),
        "qualified": qualified,
        "evil_pct": float(evil) if qualified else None,
        "good_pct": float(100 - evil) if qualified else None,
        # A below-threshold calculation is explicitly marked provisional, never official.
        "provisional_evil_pct": float(evil) if evil is not None else None,
    }


def compare(row, allow_partial=False):
    values = observations(row, allow_partial)
    full = row["full_window"]
    result = {"label": row["label"], "full_window": full,
              "reviewed_partial": not full and allow_partial,
              "candidate_weights": dict(zip(DOMAINS, CANDIDATE_WEIGHTS))}
    result["original"] = index(values, DEFAULT_WEIGHTS, set(DOMAINS), ("population",))
    result["candidate"] = index(values, CANDIDATE_WEIGHTS, set(DOMAINS), ("population",))
    result["activity"] = index(values, CANDIDATE_WEIGHTS, ACTIVITY, ("population", "epics"))
    result["combat"] = index(values, CANDIDATE_WEIGHTS, COMBAT)
    # A partial observation never qualifies as a seven-day overall score.
    if not full:
        for name in ("original", "candidate", "activity", "combat"):
            result[name]["qualified"] = False
            result[name]["evil_pct"] = result[name]["good_pct"] = None
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--allow-partial", action="store_true",
                        help="include provisional values from manually reviewed partial windows")
    args = parser.parse_args()
    for number, line in enumerate(sys.stdin, 1):
        if not line.strip():
            continue
        try:
            result = compare(json.loads(line, parse_float=Fraction), args.allow_partial)
        except (KeyError, TypeError, ValueError, ZeroDivisionError) as error:
            parser.exit(2, f"line {number}: {error}\n")
        print(json.dumps(result, sort_keys=True, allow_nan=False))


if __name__ == "__main__":
    main()
