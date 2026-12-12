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
ASSIST_VERSION = 6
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
    if version not in (BASE_VERSION, ASSIST_VERSION) or flags not in (0, 1, 3):
        return None
    if version == ASSIST_VERSION and not flags & 1:
        return None
    # The committed projection omits artifact child descriptors (count=0).
    expected_size = 47 + 13 * group
    if flags & 1:
        expected_size += 16 * group
    if flags & 2:
        expected_size += 2
    if version == ASSIST_VERSION:
        expected_size += 4 * group
    if payload_size != expected_size or base <= 0 or intended <= 0:
        return None
    return base, intended


def zone_summary(rows):
    """One row per participant (or one NULL row for a missing participant set).

    The database joins the deterministic child ledger identity and verifies the
    receipt participant and amount. Unknown or mismatched facts never qualify.
    """
    touches = defaultdict(list)
    for row in rows:
        touches[row[0]].append(row[1:])
    totals = {side: Fraction(0) for side in (1, 2, 3, 4)}
    actual = {side: 0 for side in totals}
    by_zone = defaultdict(lambda: {"touches": 0, "paired_touches": 0,
                                  "nominal_good": Fraction(0), "nominal_evil": Fraction(0),
                                  "committed_good": 0, "committed_evil": 0})
    counts = {"touches": len(touches), "known_touches": 0, "unknown_configuration": 0,
              "unknown_attribution": 0, "unmatched_awards": 0,
              "staff_only": 0, "other_faction_only": 0, "other_faction_unpaired": 0,
              "paired_other_only": 0}
    for entries in touches.values():
        zone, group, size, header, metadata = entries[0][:5]
        zone, group, size = int(zone), int(group), int(size)
        detail = by_zone[zone]
        detail["touches"] += 1
        indexes = set()
        eligible_players = []
        attribution_ok = 1 <= group <= 15 and len(entries) == group
        for entry in entries:
            if entry[:5] != entries[0][:5]:
                attribution_ok = False
                continue
            index, side, level, award = entry[5:]
            if "NULL" in (index, side, level):
                attribution_ok = False
                continue
            index, side, level = int(index), int(side), int(level)
            if index in indexes or not 0 <= index < group or level <= 0:
                attribution_ok = False
                continue
            indexes.add(index)
            if level >= STAFF_LEVEL:
                continue
            if side not in totals:
                attribution_ok = False
                continue
            eligible_players.append((side, award))
        if not attribution_ok or len(indexes) != group:
            counts["unknown_attribution"] += 1
            continue
        if not eligible_players:
            counts["staff_only"] += 1
            continue
        other_only = not any(side in SIDES for side, _ in eligible_players)
        if other_only:
            counts["other_faction_only"] += 1
        values = configured_values(group, size, header, metadata)
        if values is None:
            counts["other_faction_unpaired" if other_only else "unknown_configuration"] += 1
            continue
        if any(award == "NULL" or int(award) <= 0 for _, award in eligible_players):
            counts["other_faction_unpaired" if other_only else "unmatched_awards"] += 1
            continue
        base, intended = values
        credit = Fraction(base * intended, len(eligible_players))
        counts["known_touches"] += 1
        counts["paired_other_only"] += int(other_only)
        detail["paired_touches"] += 1
        for side, award in eligible_players:
            totals[side] += credit
            actual[side] += int(award)
            if side in SIDES:
                label = "good" if side == 1 else "evil"
                detail["nominal_" + label] += credit
                detail["committed_" + label] += int(award)
    complete = (not any(counts[key] for key in ("unknown_attribution", "unknown_configuration",
                                                "unmatched_awards"))
                and totals[1] + totals[2] > 0)
    total = totals[1] + totals[2]
    actual_total = actual[1] + actual[2]
    return {
        **counts,
        "all_observed_eligible_touches_have_metadata": complete,
        "known_nominal_good": str(totals[1]),
        "known_nominal_evil": str(totals[2]),
        "known_nominal_other": str(totals[3] + totals[4]),
        "paired_committed_good": actual[1],
        "paired_committed_evil": actual[2],
        "paired_committed_other": actual[3] + actual[4],
        "observed_nominal_evil_pct": float(100 * totals[2] / total) if complete and total else None,
        "paired_committed_evil_pct": float(Fraction(100 * actual[2], actual_total))
        if complete and actual_total else None,
        "source_health": "unknown",
        "qualified": False,
        "zones": {str(zone): {k: str(v) if isinstance(v, Fraction) else v
                              for k, v in detail.items()} for zone, detail in sorted(by_zone.items())},
    }


def read_snapshot(start, end):
    """One InnoDB SELECT (including all aggregates) observes one statement snapshot."""
    # SQL uses the same SHA-256 derivation as critical_operation_id_derive:
    # parent bytes || domain 0x5a544132 (LE32) || participant pid (LE64).
    # Fixed receipt offsets are covered by the C++ codec regression.
    pid_bytes = "REVERSE(UNHEX(LPAD(HEX(p.pid),16,'0')))"
    child = ("UNHEX(LEFT(SHA2(CONCAT(t.operation_id,UNHEX('3241545A'),"
             + pid_bytes + "),256),32))")
    flags = "ORD(SUBSTRING(t.receipt,43+4*t.group_size,1))"
    stride = f"IF(({flags} & 1)<>0,25,9)+IF(t.receipt_version={ASSIST_VERSION},4,0)"
    amount = ("CAST(CONV(HEX(REVERSE(SUBSTRING(t.receipt,"
              f"52+4*t.group_size+p.participant_index*({stride}),4))),16,10) AS UNSIGNED)")
    receipt_pid = ("CAST(CONV(HEX(REVERSE(SUBSTRING(t.receipt,"
                   "23+4*p.participant_index,4))),16,10) AS UNSIGNED)")
    return run_sql(
        "WITH touches AS (SELECT o.operation_id,o.zone_number,o.group_size,"
        "i.result_payload receipt,i.payload_version receipt_version "
        "FROM zone_touch_outcome o LEFT JOIN critical_operation_inbox i "
        "ON i.operation_id=o.operation_id AND i.status=1 AND i.result_code=0 "
        f"AND i.payload_version IN ({BASE_VERSION},{ASSIST_VERSION}) "
        f"WHERE {between('o.created_at', start, end)}) "
        "SELECT 'zone',HEX(t.operation_id),t.zone_number,t.group_size,"
        "COALESCE(OCTET_LENGTH(t.receipt),0),COALESCE(HEX(SUBSTRING(t.receipt,1,4)),''),"
        "COALESCE(HEX(SUBSTRING(t.receipt,43+4*t.group_size,9)),''),"
        "p.participant_index,p.racewar,p.level,"
        f"CASE WHEN e.pid=p.pid AND p.pid={receipt_pid} AND e.delta={amount} "
        f"AND e.delta>0 AND e.reason_type=IF(({flags} & 1)<>0,23,1) "
        "AND e.reason_id=t.zone_number AND e.racewar=p.racewar AND e.level=p.level "
        "THEN e.delta ELSE NULL END "
        "FROM touches t LEFT JOIN zone_touch_outcome_participant p ON p.operation_id=t.operation_id "
        f"LEFT JOIN epic_ledger e ON e.operation_id={child} "
        "UNION ALL SELECT 'epic',e.reason_type,e.racewar,SUM(e.delta),"
        "NULL,NULL,NULL,NULL,NULL,NULL,NULL FROM epic_ledger e "
        f"WHERE {between('e.created_at', start, end)} AND {eligible('e')} AND e.delta>0 "
        f"AND e.reason_type IN ({EARNED_EPICS},9) GROUP BY e.reason_type,e.racewar")


def actual_epics(rows):
    by_reason = defaultdict(lambda: {"good": 0, "evil": 0})
    earned = {"good": 0, "evil": 0}
    for reason, side, amount, *_ in rows:
        label = {1: "good", 2: "evil"}[int(side)]
        by_reason[int(reason)][label] += int(amount)
        if int(reason) != 9:
            earned[label] += int(amount)
    return {"committed_earned_excluding_bottles": earned, "positive_by_reason": dict(by_reason),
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
    rows = read_snapshot(args.start, args.end)
    zones = zone_summary(row[1:] for row in rows if row[0] == "zone")
    earned = actual_epics(row[1:] for row in rows if row[0] == "epic")
    if season() != current:
        parser.error("season changed during report")
    print(json.dumps({"season_epoch": current[0], "window_start": args.start,
                      "window_end": args.end, "configured_stones": zones,
                      "actual_epics": earned, "observation_only": True}, sort_keys=True, indent=2))


if __name__ == "__main__":
    main()
