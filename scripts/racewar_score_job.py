#!/usr/bin/env python3
"""Score racewar balance for each completed UTC hour (Phase 1, observation only).

Run hourly (deploy/systemd/duris-racewar-score.timer). Each run scores every
completed hour after the last stored one, at most a week per run, and inserts one
staff-only row per hour into racewar_score. Nothing here changes gameplay.

Each hour is scored over the seven days ending at that hour. Facts come from the
rows the game commits with the faction and level of the time:

  land_pvp     combat_outcome_participant  kills of the other side, one per
                                           killer/victim pair per UTC day
  zones        zone_touch_outcome(+participant)  epic stone touches weighted by
                                           difficulty, a group's touch split by
                                           faction, one per zone and side per day
  population   session_audit_outcome       online account minutes (idle included)
  naval_pvp    ship_sink_event             sinkings of the other side's player
                                           ships, one per owner pair per day
  cargo        cargo_trade                 gross sale receipts
  progression  xp_gain_hour                XP before modifiers

Staff (level 57 and above, or flagged staff) and factions other than good (1)
and evil (2) are left out. Policy, tiers and hysteresis are in racewar_scoring.py.

Connection settings come only from the environment, as for login_stats_export.py:

  RACEWAR_SCORE_DB_HOST      (default localhost, which uses the local socket)
  RACEWAR_SCORE_DB_PORT      (default 3306)
  RACEWAR_SCORE_DB_DATABASE
  RACEWAR_SCORE_DB_USER
  RACEWAR_SCORE_DB_PASSWORD

The account needs SELECT on the fact tables and season_reset_state, and SELECT
and INSERT on racewar_score; see docs/operations/ADAPTIVE_RACEWAR_ANALYTICS.md.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from collections import defaultdict
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from racewar_scoring import DOMAINS, Domain, State, advance, calculate, target  # noqa: E402

ENV = "RACEWAR_SCORE_DB_"
POLICY_REVISION = 1
HOUR = 3600
DAY = 24 * HOUR
WINDOW = 7 * DAY
LAG = 10 * 60  # let hourly XP flushes and queued writes land first
MAX_HOURS_PER_RUN = 7 * 24
SESSION_CAP = 8 * HOUR  # a login with no later event (crash) counts at most this long
FACTIONS = (1, 2)  # RACEWAR_GOOD, RACEWAR_EVIL
STAFF_LEVEL = 57  # MINLVLIMMORTAL
KILLER, VICTIM = 1, 3  # combat_participant_role
LOGIN, LOGOUT = 1, 2  # session_audit_event
SALE = 2  # cargo_trade.action


def run_sql(sql: str) -> list[list[str]]:
    """Run statements through the mysql client; return the last result's rows."""
    missing = [ENV + name for name in ("DATABASE", "USER", "PASSWORD") if not os.environ.get(ENV + name)]
    if missing:
        raise SystemExit("missing environment: " + ", ".join(missing))
    command = [
        "mysql", "--no-defaults", "--batch", "--skip-column-names",
        "--host=" + os.environ.get(ENV + "HOST", "localhost"),
        "--port=" + os.environ.get(ENV + "PORT", "3306"),
        "--user=" + os.environ[ENV + "USER"],
        os.environ[ENV + "DATABASE"],
        "-e", "SET time_zone='+00:00'; " + sql,
    ]
    result = subprocess.run(command, env=dict(os.environ, MYSQL_PWD=os.environ[ENV + "PASSWORD"]),
                            capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise SystemExit("query failed: " + result.stderr.strip())
    return [line.split("\t") for line in result.stdout.splitlines()]


def between(column: str, start: int, end: int) -> str:
    return f"{column} >= FROM_UNIXTIME({start}) AND {column} < FROM_UNIXTIME({end})"


def eligible(alias: str) -> str:
    return f"{alias}.racewar IN (1,2) AND {alias}.level < {STAFF_LEVEL}"


def share(good, evil, samples, complete) -> Domain:
    return Domain(Fraction(good), Fraction(evil), samples, complete)


def land_pvp(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT k.racewar, COUNT(DISTINCT k.pid, v.pid, DATE(o.created_at)) "
        "FROM combat_outcome o "
        f"JOIN combat_outcome_participant k ON k.operation_id=o.operation_id AND k.role={KILLER} "
        f"JOIN combat_outcome_participant v ON v.operation_id=o.operation_id AND v.role={VICTIM} "
        f"WHERE {between('o.created_at', start, end)} AND {eligible('k')} AND {eligible('v')} "
        "AND k.racewar<>v.racewar AND k.frag_delta>0 GROUP BY k.racewar")
    credit = {int(side): int(count) for side, count in rows}
    return share(credit.get(1, 0), credit.get(2, 0), sum(credit.values()), complete)


def zone_credit(rows) -> tuple[dict[int, Fraction], int]:
    """rows: (operation, zone, day, difficulty, racewar, participants). Return credit, touches.

    A touch is split between the factions present; each zone and side earns at most
    one completion per UTC day, weighted by the zone's difficulty (at least 1).
    """
    touches: dict[str, dict[int, int]] = defaultdict(dict)
    meta = {}
    for operation, zone, day, difficulty, racewar, count in rows:
        touches[operation][int(racewar)] = int(count)
        meta[operation] = (zone, day, max(int(difficulty), 1))
    daily: dict[tuple, Fraction] = defaultdict(Fraction)
    for operation, sides in touches.items():
        zone, day, weight = meta[operation]
        total = sum(sides.values())
        for side, count in sides.items():
            daily[(zone, day, side, weight)] += Fraction(count, total)
    credit = {side: Fraction(0) for side in FACTIONS}
    for (_zone, _day, side, weight), value in daily.items():
        credit[side] += min(value, Fraction(1)) * weight
    return credit, len(touches)


def zones(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT HEX(o.operation_id), o.zone_number, DATE(o.created_at), o.difficulty, p.racewar, "
        "COUNT(*) FROM zone_touch_outcome o "
        "JOIN zone_touch_outcome_participant p ON p.operation_id=o.operation_id "
        f"WHERE {between('o.created_at', start, end)} AND {eligible('p')} "
        "GROUP BY o.operation_id, o.zone_number, DATE(o.created_at), o.difficulty, p.racewar")
    credit, touches = zone_credit(rows)
    return share(credit[1], credit[2], touches, complete)


def online_minutes(events, start: int, end: int) -> tuple[dict[int, Fraction], int]:
    """events: (pid, when, event, account, racewar, level, staff), ordered by pid then time.

    A login lasts until that character's next event, at most SESSION_CAP. Each
    account's time on a side is the union of its characters' sessions on that side.
    """
    spans: dict[tuple[str, int], list[tuple[int, int]]] = defaultdict(list)
    for index, (pid, when, event, account, racewar, level, staff) in enumerate(events):
        if event != LOGIN or account is None or staff or racewar not in FACTIONS or level >= STAFF_LEVEL:
            continue
        following = events[index + 1] if index + 1 < len(events) else None
        stop = when + SESSION_CAP
        if following and following[0] == pid:
            stop = min(stop, following[1])
        begin, finish = max(when, start), min(stop, end)
        if finish > begin:
            spans[(account, racewar)].append((begin, finish))
    minutes = {side: Fraction(0) for side in FACTIONS}
    for (_account, side), intervals in spans.items():
        covered, reach = 0, None
        for begin, finish in sorted(intervals):
            if reach is None or begin > reach:
                covered += finish - begin
                reach = finish
            elif finish > reach:
                covered += finish - reach
                reach = finish
        minutes[side] += Fraction(covered, 60)
    return minutes, len({account for account, _side in spans})


def population(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT pid, UNIX_TIMESTAMP(occurred_at), event_type, LOWER(NULLIF(account_name,'')), "
        "racewar, level, COALESCE(is_staff,0) FROM session_audit_outcome "
        f"WHERE {between('occurred_at', start - SESSION_CAP, end)} ORDER BY pid, occurred_at, operation_id")
    events = [(int(pid), int(when), int(event), None if account == "NULL" else account,
               int(racewar), int(level), int(staff))
              for pid, when, event, account, racewar, level, staff in rows]
    minutes, accounts = online_minutes(events, start, end)
    return share(minutes[1], minutes[2], accounts, complete)


def naval_pvp(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT attacker_racewar, COUNT(DISTINCT attacker_pid, owner_pid, DATE(occurred_at)) "
        f"FROM ship_sink_event WHERE {between('occurred_at', start, end)} "
        "AND attacker_racewar IN (1,2) AND ship_racewar IN (1,2) AND attacker_racewar<>ship_racewar "
        "AND attacker_pid>0 AND owner_pid>0 GROUP BY attacker_racewar")
    credit = {int(side): int(count) for side, count in rows}
    return share(credit.get(1, 0), credit.get(2, 0), sum(credit.values()), complete)


def cargo(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT c.racewar, SUM(c.amount_copper), COUNT(*) FROM cargo_trade c "
        f"WHERE {between('c.occurred_at', start, end)} AND c.action={SALE} AND {eligible('c')} "
        "AND c.amount_copper>0 GROUP BY c.racewar")
    receipts = {int(side): (int(amount), int(count)) for side, amount, count in rows}
    return share(receipts.get(1, (0, 0))[0], receipts.get(2, (0, 0))[0],
                 sum(count for _amount, count in receipts.values()), complete)


def progression(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT racewar, SUM(GREATEST(requested_xp,0)), COUNT(DISTINCT pid) FROM xp_gain_hour "
        f"WHERE {between('hour_start', start, end)} AND racewar IN (1,2) GROUP BY racewar")
    xp = {int(side): (int(amount), int(players)) for side, amount, players in rows}
    return share(xp.get(1, (0, 0))[0], xp.get(2, (0, 0))[0],
                 sum(players for _amount, players in xp.values()), complete)


MEASURES = {"land_pvp": land_pvp, "zones": zones, "population": population,
            "naval_pvp": naval_pvp, "cargo": cargo, "progression": progression}
assert tuple(MEASURES) == DOMAINS


def season() -> tuple[int, int] | None:
    """Return (epoch, start time) of the active season, or None during a reset."""
    rows = run_sql("SELECT season_epoch, reset_status, COALESCE(FLOOR(UNIX_TIMESTAMP(reset_completed_at)),0) "
                   "FROM season_reset_state WHERE state_id=1")
    if not rows or rows[0][1] != "active":
        return None
    return int(rows[0][0]), int(rows[0][2])


def observation_start() -> int | None:
    """The first login recorded with a faction: collection began then."""
    rows = run_sql("SELECT UNIX_TIMESTAMP(MIN(occurred_at)) FROM session_audit_outcome WHERE racewar IN (1,2)")
    return None if rows[0][0] == "NULL" else int(rows[0][0])


def last_state(epoch: int) -> State | None:
    rows = run_sql(
        "SELECT UNIX_TIMESTAMP(hour_start), policy_revision, tier, candidate, streak, "
        "COALESCE(last_transition_hour,-1), available FROM racewar_score "
        f"WHERE season_epoch={epoch} ORDER BY hour_start DESC LIMIT 1")
    if not rows:
        return None
    start, revision, tier, candidate, streak, last, available = (int(value) for value in rows[0])
    return State(season=epoch + 1, revision=revision, hour=start // HOUR, tier=tier,
                 candidate=candidate, streak=streak, last_transition=None if last < 0 else last,
                 available=bool(available))


def score_hour(epoch: int, state: State, hour_start: int, begun: int) -> tuple[State, str]:
    end = hour_start + HOUR
    start = end - WINDOW
    full = start >= begun
    domains = {name: measure(start, end, full) for name, measure in MEASURES.items()}
    score = calculate(domains)
    state = advance(state, season=epoch + 1, revision=POLICY_REVISION, hour=hour_start // HOUR,
                    score=score, full_window=full)
    wanted = target(score) if full else None
    detail = {name: {"good": float(d.good), "evil": float(d.evil), "samples": d.samples}
              for name, d in domains.items()}
    good = "NULL" if score.good is None else f"{float(score.good):.6f}"
    row = (f"({epoch},FROM_UNIXTIME({hour_start}),{POLICY_REVISION},{score.coverage},{good},"
           f"{'NULL' if wanted is None else wanted},{state.tier},{state.candidate},{state.streak},"
           f"{'NULL' if state.last_transition is None else state.last_transition},"
           f"{int(state.available)},'{json.dumps(detail, sort_keys=True)}')")
    return state, row


def run(now: int) -> int:
    current = season()
    if current is None:
        print("season reset in progress; nothing scored")
        return 0
    epoch, season_start = current
    begun = observation_start()
    if begun is None:
        print("no faction-tagged logins yet; nothing scored")
        return 0
    begun = max(begun, season_start)
    latest = (now - LAG) // HOUR * HOUR - HOUR  # last hour that has fully ended
    # The policy's season counter must be positive; the stored epoch may be zero.
    state = last_state(epoch) or State(season=epoch + 1, revision=POLICY_REVISION,
                                      hour=latest // HOUR - 1)
    first = (state.hour + 1) * HOUR
    if first < latest - (MAX_HOURS_PER_RUN - 1) * HOUR:
        first = latest - (MAX_HOURS_PER_RUN - 1) * HOUR
    rows = []
    for hour_start in range(first, latest + 1, HOUR):
        state, row = score_hour(epoch, state, hour_start, begun)
        rows.append(row)
    if rows:
        run_sql("INSERT INTO racewar_score(season_epoch,hour_start,policy_revision,coverage,good_score,"
                "target_tier,tier,candidate,streak,last_transition_hour,available,domains) VALUES "
                + ",".join(rows))
    print(f"scored {len(rows)} hour(s) for season {epoch}")
    return len(rows)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--now", type=int, default=None, help="UNIX time to score up to (tests)")
    arguments = parser.parse_args()
    run(arguments.now if arguments.now is not None else int(time.time()))


if __name__ == "__main__":
    main()
