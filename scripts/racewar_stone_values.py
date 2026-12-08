#!/usr/bin/env python3
"""Staff-only, read-only comparison of configured stone rewards and actual epics.

The configured values are captured in the original committed zone receipt, not
reconstructed from today's world files. Nothing here changes the live score.
Use an explicitly read-only staff database account; never export receipt blobs.
"""

import argparse
from collections import defaultdict
from fractions import Fraction
import json
import struct
import time

from racewar_score_job import (EARNED_EPICS, HOUR, LAG, STAFF_LEVEL, WINDOW,
                               between, eligible, run_sql, season, observation_start)

BASE_VERSION = 5
RECEIPT_BYTES = 1024
SIDES = (1, 2)


def configured_values(group, receipt_size, header, metadata):
    """Read just the versioned, non-personal analytics fields of a zone receipt."""
    if not 1 <= group <= 15 or receipt_size != RECEIPT_BYTES:
        return None
    try:
        version, payload_size = struct.unpack("<HH", bytes.fromhex(header))
        flags, base, intended = struct.unpack("<Bii", bytes.fromhex(metadata))
    except (ValueError, struct.error):
        return None
    if version != BASE_VERSION or flags not in (0, 1, 3):
        return None
    # The committed projection omits artifact child descriptors (count=0).
    expected_size = 47 + 13 * group
    if flags & 1:
        expected_size += 16 * group
    if flags & 2:
        expected_size += 2
    if payload_size != expected_size or base <= 0 or intended <= 0:
        return None
    return base, intended


def zone_summary(rows):
    totals = {side: Fraction(0) for side in SIDES}
    by_zone = defaultdict(lambda: {"touches": 0, "known_touches": 0,
                                  "good": Fraction(0), "evil": Fraction(0)})
    counts = {"touches": 0, "known_touches": 0, "unknown_configuration": 0,
              "unknown_attribution": 0, "staff_only": 0}
    for row in rows:
        zone, group, participants, good, evil, unknown, size = map(int, row[:7])
        header, metadata = row[7:]
        detail = by_zone[zone]
        detail["touches"] += 1
        counts["touches"] += 1
        if (not 1 <= group <= 15 or participants != group or
                min(good, evil, unknown) < 0 or good + evil + unknown > participants or unknown):
            counts["unknown_attribution"] += 1
            continue
        if good + evil == 0:
            counts["staff_only"] += 1
            continue
        values = configured_values(group, size, header, metadata)
        if values is None:
            counts["unknown_configuration"] += 1
            continue
        base, intended = values
        nominal = base * intended
        counts["known_touches"] += 1
        detail["known_touches"] += 1
        # A single configured group reward per touch, divided among eligible factions.
        # Actual group size and personal bonuses do not increase the nominal amount.
        for side, players, label in ((1, good, "good"), (2, evil, "evil")):
            credit = Fraction(nominal * players, good + evil)
            totals[side] += credit
            detail[label] += credit
    complete = (counts["unknown_attribution"] == 0 and counts["unknown_configuration"] == 0
                and counts["known_touches"] > 0)
    total = sum(totals.values())
    return {
        **counts,
        "all_observed_eligible_touches_have_metadata": complete,
        "known_nominal_good": str(totals[1]),
        "known_nominal_evil": str(totals[2]),
        "observed_nominal_evil_pct": float(100 * totals[2] / total) if complete and total else None,
        "source_health": "unknown",
        "qualified": False,
        "zones": {str(zone): {k: str(v) if isinstance(v, Fraction) else v
                              for k, v in detail.items()} for zone, detail in sorted(by_zone.items())},
    }


def zone_rows(start, end):
    # Receipt layout: 4-byte result header, 38-byte stone prefix, 4 bytes per
    # participant, then 9 analytics bytes. SQL extracts only these small fields.
    return run_sql(
        "SELECT o.zone_number,o.group_size,COALESCE(p.participants,0),"
        "COALESCE(p.good,0),COALESCE(p.evil,0),COALESCE(p.unknown_side,0),"
        "COALESCE(OCTET_LENGTH(i.result_payload),0),"
        "COALESCE(HEX(SUBSTRING(i.result_payload,1,4)),''),"
        "COALESCE(HEX(SUBSTRING(i.result_payload,43+4*o.group_size,9)),'') "
        "FROM zone_touch_outcome o "
        "LEFT JOIN critical_operation_inbox i ON i.operation_id=o.operation_id "
        "AND i.status=1 AND i.result_code=0 AND i.payload_version=5 "
        "LEFT JOIN (SELECT p.operation_id,COUNT(*) participants,"
        f"SUM(p.racewar=1 AND p.level BETWEEN 1 AND {STAFF_LEVEL - 1}) good,"
        f"SUM(p.racewar=2 AND p.level BETWEEN 1 AND {STAFF_LEVEL - 1}) evil,"
        f"SUM(p.level=0 OR (p.level<{STAFF_LEVEL} AND p.racewar NOT IN (1,2))) unknown_side "
        "FROM zone_touch_outcome_participant p JOIN zone_touch_outcome z "
        "ON z.operation_id=p.operation_id "
        f"WHERE {between('z.created_at', start, end)} GROUP BY p.operation_id) p "
        "ON p.operation_id=o.operation_id "
        f"WHERE {between('o.created_at', start, end)} ORDER BY o.zone_number,o.operation_id")


def actual_epics(start, end):
    rows = run_sql(
        "SELECT e.reason_type,e.racewar,SUM(e.delta) FROM epic_ledger e "
        f"WHERE {between('e.created_at', start, end)} AND {eligible('e')} AND e.delta>0 "
        f"AND e.reason_type IN ({EARNED_EPICS},9) GROUP BY e.reason_type,e.racewar")
    by_reason = defaultdict(lambda: {"good": 0, "evil": 0})
    earned = {"good": 0, "evil": 0}
    for reason, side, amount in rows:
        label = {1: "good", 2: "evil"}[int(side)]
        by_reason[int(reason)][label] += int(amount)
        if int(reason) != 9:
            earned[label] += int(amount)
    return {"earned_excluding_bottles": earned, "positive_by_reason": dict(by_reason),
            "stone_awards_reason_codes": [1, 23], "pvp_reason_codes": [2, 3, 22],
            "transfer_reason_code": 9}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--start", type=int, required=True, help="UTC Unix seconds")
    parser.add_argument("--end", type=int, required=True, help="UTC Unix seconds")
    args = parser.parse_args()
    current = season()
    begun = observation_start()
    if (current is None or begun is None or args.start % HOUR or args.end % HOUR or
            not max(current[1], begun) <= args.start < args.end <= int(time.time()) - LAG or
            args.end - args.start > WINDOW):
        parser.error("choose a settled, whole-hour window in the observed active season (max seven days)")
    zones = zone_summary(zone_rows(args.start, args.end))
    earned = actual_epics(args.start, args.end)
    if season() != current:
        parser.error("season changed during report")
    print(json.dumps({"season_epoch": current[0], "window_start": args.start,
                      "window_end": args.end, "configured_stones": zones,
                      "actual_epics": earned, "observation_only": True}, sort_keys=True, indent=2))


if __name__ == "__main__":
    main()
