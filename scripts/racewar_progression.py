"""Permanent Phase 3 progression evidence read inside the publication snapshot."""

from collections import defaultdict
from fractions import Fraction
import struct

import racewar_score_job as job
from racewar_phase2_readiness import account_evidence
from racewar_scoring import Score
from racewar_stone_values import configured_values

POLICY = "progression-v1"
MIN_HOURS = 72
MAX_HOURS = 168
MIN_TOUCHES = 10
MIN_ACCOUNTS = 10
SIDES = (1, 2)


def covered_hours(segments, begun, end):
    """Clip and merge durable frontiers, excluding any partially observed hour."""
    if not segments:
        return end, set(), 0, "no collector segments"
    hour = job.HOUR
    rounded = -(-max(begun, min(a for a, _ in segments)) // hour) * hour
    start = max(end - MAX_HOURS * hour, rounded)
    if end - start < MIN_HOURS * hour:
        return start, set(), 0, "fewer than 72 hours since verified collection began"
    merged = []
    for a, b in sorted(segments):
        left, right = max(a, start), min(b, end)
        if left >= right:
            continue
        if merged and left <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(right, merged[-1][1]))
        else:
            merged.append((left, right))

    hours = {h for a, b in merged for h in range(int(-(-a // hour)), int(b // hour))}
    seconds = sum(b - a for a, b in merged)
    if merged and merged[-1][1] == end:
        for candidate in range(int(start), end - MIN_HOURS * hour + 1, hour):
            accepted = [(max(a, candidate), b) for a, b in merged if b > candidate]
            gaps = [a[0] - b[1] for b, a in zip(accepted, accepted[1:])]
            covered = sum(b - a for a, b in accepted)
            matched = {h for h in hours if h * hour >= candidate}
            if (max(accepted[0][0] - candidate, *gaps, 0) <= hour and
                    covered * 100 >= 95 * (end - candidate) and
                    len(matched) * 100 >= 94 * ((end - candidate) // hour)):
                return candidate, matched, covered, None
    return start, hours, seconds, "insufficient witnessed time or collector frontier"


def stone_rows(start, end):
    child = ("UNHEX(LEFT(SHA2(CONCAT(p.operation_id,UNHEX('3241545A'),"
             "REVERSE(UNHEX(LPAD(HEX(p.pid),16,'0')))),256),32))")
    return job.run_sql(
        "SELECT HEX(p.operation_id),FLOOR(UNIX_TIMESTAMP(p.created_at)/3600),"
        "p.zone_number,p.group_size,p.receipt_version,p.receipt_size,p.receipt_header,"
        "p.receipt_metadata,p.receipt_flags,p.receipt_zone,p.receipt_group,"
        "p.participant_index,p.pid,p.racewar,p.level,p.assist_bonus,"
        "p.receipt_pid,p.receipt_amount,p.receipt_bonus,"
        "e.pid,e.racewar,e.level,e.reason_type,e.reason_id,e.delta "
        "FROM racewar_stone_receipt p "
        f"LEFT JOIN epic_ledger e ON e.operation_id={child} "
        f"WHERE {job.between('p.created_at', start, end)}")


def number(value):
    return None if value in ("NULL", "") else int(value)


def stone_totals(rows, hours):
    """Reconcile parent, participants and exact child ledger identities.

    A legacy payload has no configured reward but still commits each prepared
    award. Missing evidence for a competitive touch invalidates the window.
    """
    groups = defaultdict(list)
    for operation, hour, *values in rows:
        if int(hour) in hours:
            groups[operation].append(values)
    actual = [0, 0]
    nominal = [Fraction(0), Fraction(0)]
    touches = normalized = bonus_total = 0
    for entries in groups.values():
        zone, size, version, receipt_size = map(number, entries[0][:4])
        header, metadata = entries[0][4:6]
        flags, receipt_zone, receipt_group = map(number, entries[0][6:9])
        if not 1 <= size <= 15 or len(entries) != size:
            raise ValueError("incomplete stone participant set")
        paid = [0, 0]
        competitive = [0, 0]
        participants = 0
        indexes = set()
        identities = set()
        for entry in entries:
            if entry[:9] != entries[0][:9]:
                raise ValueError("inconsistent stone receipt")
            index, pid, side, level, bonus, receipt_pid, amount, receipt_bonus, *ledger = map(
                number, entry[9:])
            if (index is None or not 0 <= index < size or index in indexes or not pid
                    or pid != receipt_pid or pid in identities or level is None or level <= 0):
                raise ValueError("invalid stone participant attribution")
            indexes.add(index)
            identities.add(pid)
            if level >= job.STAFF_LEVEL:
                continue
            if side not in (1, 2, 3, 4):
                raise ValueError("unattributed stone participant")
            participants += 1
            if side not in SIDES:
                continue
            competitive[side - 1] += 1
            if amount is None or bonus is None or bonus != receipt_bonus or not 0 <= bonus <= amount:
                raise ValueError("stone receipt awarded amount or bonus did not reconcile")
            expected = [pid, side, level, 23 if flags is not None and flags & 1 else 1, zone, amount]
            if ledger != expected and not (amount == 0 and all(v is None for v in ledger)):
                raise ValueError("stone award did not reconcile with the ledger")
            paid[side - 1] += amount - bonus
            bonus_total += bonus
        if not sum(competitive):
            continue
        try:
            header_version, payload_size = struct.unpack("<HH", bytes.fromhex(header))
        except (ValueError, struct.error) as error:
            raise ValueError("invalid stone receipt header") from error
        if version == 4:
            expected_size = 40 + 29 * size
        elif version in (5, 6) and flags in (0, 1, 3) and (version == 5 or flags & 1):
            expected_size = (47 + (13 + (16 if flags & 1 else 0) + (4 if version == 6 else 0)) * size
                             + (2 if flags & 2 else 0))
        else:
            raise ValueError("unsupported stone receipt")
        if (header_version != version or payload_size != expected_size or receipt_size != 1024
                or receipt_zone != zone or receipt_group != size):
            raise ValueError("stone receipt does not identify its committed outcome")
        if not sum(paid):
            continue
        touches += 1
        values = configured_values(size, receipt_size, header, metadata) if version >= 5 else None
        if version >= 5 and values is None:
            base, intended = struct.unpack("<ii", bytes.fromhex(metadata)[1:])
            if version != 6 or (base, intended) != (0, 0):
                raise ValueError("invalid stone configuration metadata")
        if values:
            normalized += 1
        for i in range(2):
            actual[i] += paid[i]
            if values:
                nominal[i] += Fraction(values[0] * values[1] * competitive[i], participants)
    return touches, normalized, actual, nominal, bonus_total


def score_window(end, begun):
    segments = [(Fraction(a), min(Fraction(b), Fraction(c)) if c != "NULL" else Fraction(b))
                for a, b, c in job.run_sql(
                    "SELECT UNIX_TIMESTAMP(started_at),UNIX_TIMESTAMP(confirmed_through),"
                    "UNIX_TIMESTAMP(ended_at) FROM racewar_collector_run")]
    start, hours, seconds, unavailable = covered_hours(segments, begun, end)
    detail = {"policy": POLICY, "window_start": int(start), "window_end": end,
              "verified_seconds": float(seconds), "verified_hours": len(hours)}
    if unavailable:
        detail["unavailable"] = unavailable
        return Score(None, 0), detail
    # Use exactly the same covered hours for both metrics.
    population = account_evidence(
        (row for row in job.account_hour_rows(start, end, exclude_quest_epics=True,
                                             historical_identity=True) if int(row[1]) in hours),
        start, end)
    touches, normalized, actual, nominal, bonus = stone_totals(stone_rows(start, end), hours)
    use_nominal = touches == normalized
    values = nominal if use_nominal else actual
    account_hours = [Fraction(population[key]) for key in ("good_hours", "evil_hours")]
    detail.update(stone_touches=touches, normalized_touches=normalized, stone_epics=actual,
                  excluded_assist_epics=bonus, progression_basis="normalized" if use_nominal else "actual",
                  progression=list(map(str, values)), account_hours=list(map(str, account_hours)),
                  unique_accounts=population["unique_accounts"],
                  ambiguous_rows=population["ambiguous_rows"])
    if (touches < MIN_TOUCHES or population["unique_accounts"] < MIN_ACCOUNTS
            or population["ambiguous_rows"] or not sum(values) or not sum(account_hours)):
        detail["unavailable"] = "insufficient samples or unresolved account attribution"
        return Score(None, 0), detail
    good = 75 * Fraction(values[0], sum(values)) + 25 * account_hours[0] / sum(account_hours)
    return Score(good, 100), detail
