#!/usr/bin/env python3
"""Score racewar balance for each completed UTC hour (Phase 1, observation only).

Run hourly (deploy/systemd/duris-racewar-score.timer). Each run scores every
completed hour after the last stored one, at most a week per run, and inserts one
staff-only row per hour into racewar_score. Nothing here changes gameplay.

Each hour is scored over the day ending at that hour. Facts come from the
rows the game commits with the faction and level of the time:

  land_pvp     combat_outcome_participant  kills of the other side, one per
                                           killer/victim pair per UTC day
  zones        zone_touch_outcome(+participant)  epic stone touches weighted by
                                           difficulty, a group's touch split by
                                           faction, one per zone and side per day
  epics        epic_ledger                 epics earned (awards, not purchases,
                                           refunds, staff or bartender awards)
  population   active account-hours: hours in which an account gained XP, touched
               a stone, took part in a kill, traded cargo or earned epics
  naval_pvp    ship_sink_event             sinkings of the other side's player
                                           ships, one per owner pair per day
  cargo        cargo_trade                 gross sale receipts

Major artifacts held by each side are recorded beside them as a cross-check; they
are not scored.

Staff (level 57 and above, or flagged staff) and factions other than good (1)
and evil (2) are left out. Policy, tiers and hysteresis are in racewar_scoring.py.

Connection settings come only from the environment, as for login_stats_export.py:

  RACEWAR_SCORE_DB_HOST      (default localhost, which uses the local socket)
  RACEWAR_SCORE_DB_PORT      (default 3306)
  RACEWAR_SCORE_DB_DATABASE
  RACEWAR_SCORE_DB_USER
  RACEWAR_SCORE_DB_PASSWORD

The account needs SELECT on the fact tables, season_reset_state, artifacts and a
few player_data columns, and SELECT and INSERT on
racewar_score; see docs/operations/ADAPTIVE_RACEWAR_ANALYTICS.md.
"""

from __future__ import annotations

import argparse
import contextlib
import json
import os
import subprocess
import tempfile
import threading
import sys
import time
from collections import defaultdict
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from racewar_scoring import DOMAINS, Domain, State, advance, calculate, target  # noqa: E402

# The optional Phase 3 scorer imports this module; share the live SQL snapshot
# when this file was launched as a script rather than imported as a module.
if __name__ == "__main__":
    sys.modules["racewar_score_job"] = sys.modules[__name__]

ENV = "RACEWAR_SCORE_DB_"
POLICY_REVISION = 6
HOUR = 3600
DAY = 24 * HOUR
HISTORICAL_PHASE3_SECONDS = 3 * DAY
WINDOW = DAY
LAG = 10 * 60  # let hourly XP flushes and queued writes land first
MAX_HOURS_PER_RUN = 7 * 24
FACTIONS = (1, 2)  # RACEWAR_GOOD, RACEWAR_EVIL
STAFF_LEVEL = 57  # MINLVLIMMORTAL
KILLER, VICTIM = 1, 3  # combat_participant_role
SALE = 2  # cargo_trade.action
# Exclude reason 9 (bottle redemption): existing epics are transferred, not earned.
EARNED_EPICS = "1,2,3,4,5,6,7,8,10,11,22,23"
# Fixed bartender rewards are assistance, not comparable progression evidence.
SCORED_EPICS = "1,2,3,4,6,7,8,10,11,22,23"
MAJOR_ARTIFACT, ON_PLAYER = 1, 3  # artifacts.type, artifacts.locType


def mysql_command(*arguments: str) -> tuple[list[str], dict[str, str]]:
    missing = [ENV + name for name in ("DATABASE", "USER", "PASSWORD") if not os.environ.get(ENV + name)]
    if missing:
        raise SystemExit("missing environment: " + ", ".join(missing))
    command = [
        "mysql", "--no-defaults", "--batch", "--skip-column-names",
        "--skip-reconnect", "--connect-timeout=10",
        "--host=" + os.environ.get(ENV + "HOST", "localhost"),
        "--port=" + os.environ.get(ENV + "PORT", "3306"),
        "--user=" + os.environ[ENV + "USER"],
        os.environ[ENV + "DATABASE"], *arguments,
    ]
    return command, dict(os.environ, MYSQL_PWD=os.environ[ENV + "PASSWORD"])


_snapshot = None  # the open client session while consistent_snapshot() is active
SNAPSHOT_TIMEOUT = 300
QUERY_TIMEOUT = 60


@contextlib.contextmanager
def consistent_snapshot():
    """One read-only snapshot, with a hard deadline and no undrained stderr pipe."""
    global _snapshot
    if _snapshot is not None:
        raise RuntimeError("nested snapshot")
    command, env = mysql_command("--unbuffered")
    with tempfile.TemporaryFile(mode="w+t") as errors:
        client = subprocess.Popen(command, env=env, text=True, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=errors)
        expired = threading.Event()

        def abort():
            expired.set()
            client.kill()

        watchdog = threading.Timer(SNAPSHOT_TIMEOUT, abort)
        watchdog.daemon = True
        _snapshot = client
        watchdog.start()
        try:
            run_sql("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ; "
                    "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY")
            yield
            if expired.is_set() or client.poll() is not None:
                raise SystemExit("snapshot interrupted")
        finally:
            _snapshot = None
            watchdog.cancel()
            watchdog.join()
            try:
                client.stdin.close()
            except BrokenPipeError:
                pass
            try:
                client.wait(timeout=5)
            except subprocess.TimeoutExpired:
                client.kill()
                client.wait()
            client.stdout.close()
        if expired.is_set() or client.returncode != 0:
            errors.seek(0)
            raise SystemExit("snapshot failed: " + errors.read(4096).strip())


def run_sql(sql: str) -> list[list[str]]:
    """Run statements through the mysql client; return the last result's rows."""
    if _snapshot is not None:
        marker = "racewar_end_of_result"
        try:
            _snapshot.stdin.write(f"SET time_zone='+00:00'; {sql};\nSELECT '{marker}';\n")
            _snapshot.stdin.flush()
        except BrokenPipeError as error:
            raise SystemExit("snapshot client disconnected") from error
        rows = []
        for line in _snapshot.stdout:
            if line.rstrip("\n") == marker:
                return rows
            rows.append(line.rstrip("\n").split("\t"))
        raise SystemExit("snapshot query failed or timed out")
    command, env = mysql_command()
    try:
        result = subprocess.run(command, env=env, capture_output=True, text=True, check=False,
                                input="SET time_zone='+00:00'; " + sql + ";\n",
                                timeout=QUERY_TIMEOUT)
    except subprocess.TimeoutExpired as error:
        raise SystemExit("query timed out") from error
    if result.returncode != 0:
        raise SystemExit("query failed: " + result.stderr.strip())
    return [line.split("\t") for line in result.stdout.splitlines()]


def between(column: str, start: int, end: int) -> str:
    return f"{column} >= FROM_UNIXTIME({start}) AND {column} < FROM_UNIXTIME({end})"


def eligible(alias: str) -> str:
    return f"{alias}.racewar IN (1,2) AND {alias}.level > 0 AND {alias}.level < {STAFF_LEVEL}"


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


def epics(start: int, end: int, complete: bool) -> Domain:
    rows = run_sql(
        "SELECT e.racewar, SUM(e.delta), COUNT(DISTINCT e.pid) FROM epic_ledger e "
        f"WHERE {between('e.created_at', start, end)} AND {eligible('e')} AND e.delta>0 "
        f"AND e.reason_type IN ({SCORED_EPICS}) GROUP BY e.racewar")
    earned = {int(side): (int(amount), int(players)) for side, amount, players in rows}
    # Phase 3 stone assistance is paid inside the zone award: leave it out, or the
    # controller would score its own assistance as the assisted side's earnings.
    assist = {int(side): int(amount) for side, amount in run_sql(
        "SELECT p.racewar, SUM(p.assist_bonus) FROM zone_touch_outcome o "
        "JOIN zone_touch_outcome_participant p ON p.operation_id=o.operation_id "
        f"WHERE {between('o.created_at', start, end)} AND {eligible('p')} "
        "AND p.assist_bonus>0 GROUP BY p.racewar")}
    good, evil = (max(0, earned.get(side, (0, 0))[0] - assist.get(side, 0)) for side in (1, 2))
    return share(good, evil, sum(players for _amount, players in earned.values()), complete)


# An account incarnation: its name and creation time as the login audit committed them.
# A deleted and recreated account is a different incarnation; an audit without the
# creation time (recorded before migration 0064, or erased) is unknown, never guessed.
ACCOUNT_INCARNATION = ("IF(s.account_name IS NULL OR s.account_name='' OR s.account_created_at IS NULL,'?',"
                       "CONCAT(HEX(LOWER(s.account_name)),'@',UNIX_TIMESTAMP(s.account_created_at)))")


def account_hour_rows(start: int, end: int, *, cargo_only=False, exclude_quest_epics=False,
                      historical_identity=False):
    """Return observed outcome/account-hour attribution; never expose rows publicly."""
    hour = "FLOOR(UNIX_TIMESTAMP({})/3600)"
    quest_filter = " AND e.reason_type<>5" if exclude_quest_epics else ""
    sources = " UNION ".join((
        f"SELECT x.pid, x.racewar, {hour.format('x.hour_start')} h FROM xp_gain_hour x "
        f"WHERE {between('x.hour_start', start, end)} AND x.racewar IN (1,2) AND x.gains>0",
        f"SELECT p.pid, p.racewar, {hour.format('o.created_at')} FROM zone_touch_outcome o "
        "JOIN zone_touch_outcome_participant p ON p.operation_id=o.operation_id "
        f"WHERE {between('o.created_at', start, end)} AND {eligible('p')}",
        f"SELECT p.pid, p.racewar, {hour.format('o.created_at')} FROM combat_outcome o "
        "JOIN combat_outcome_participant p ON p.operation_id=o.operation_id "
        f"WHERE {between('o.created_at', start, end)} AND {eligible('p')}",
        f"SELECT c.pid, c.racewar, {hour.format('c.occurred_at')} FROM cargo_trade c "
        f"WHERE {between('c.occurred_at', start, end)} AND {eligible('c')}",
        f"SELECT e.pid, e.racewar, {hour.format('e.created_at')} FROM epic_ledger e "
        f"WHERE {between('e.created_at', start, end)} AND {eligible('e')} AND e.delta>0 "
        f"AND e.reason_type IN ({EARNED_EPICS}){quest_filter}",
    ))
    if cargo_only:
        sources = (f"SELECT c.pid,c.racewar,{hour.format('c.occurred_at')} h FROM cargo_trade c "
                   f"WHERE {between('c.occurred_at', start, end)} AND {eligible('c')} "
                   "AND c.action=2 AND c.goods=1 AND c.crates>0 "
                   "AND c.amount_copper>0 AND c.cost_basis_copper>0")
    # Resolve ownership from immutable login observations, not today's character map.
    # Facts here are already grouped by hour (including XP batches). If ownership
    # changed during that hour, the original actor cannot be resolved safely.
    identity = ACCOUNT_INCARNATION
    if historical_identity:
        # A later immutable login can prove exactly one incarnation spanning the
        # old login. Never use today's character owner or guess across a name reuse.
        anchor = ("(SELECT IF(COUNT(DISTINCT v.account_created_at)=1,MAX(v.account_created_at),NULL) "
                  "FROM session_audit_outcome v WHERE v.account_name=s.account_name "
                  "AND v.event_type=1 AND v.is_staff=0 AND v.occurred_at>=s.occurred_at "
                  "AND v.account_created_at<=s.occurred_at)")
        created = f"COALESCE(s.account_created_at,{anchor})"
        identity = (f"IF(s.account_name IS NULL OR s.account_name='' OR {created} IS NULL,'?',"
                    f"CONCAT(HEX(LOWER(s.account_name)),'@',UNIX_TIMESTAMP({created})))")

    def account_at(boundary):
        return (f"(SELECT {identity} FROM session_audit_outcome s "
                "WHERE s.pid=u.pid AND s.event_type=1 "
                f"AND s.occurred_at < FROM_UNIXTIME({boundary}) "
                "ORDER BY s.occurred_at DESC, s.operation_id DESC LIMIT 1)")

    return run_sql(
        f"SELECT u.racewar, u.h, {account_at('(u.h+1)*3600')}, "
        f"{account_at('u.h*3600')}, "
        f"(SELECT COUNT(DISTINCT {identity}) "
        "FROM session_audit_outcome s WHERE s.pid=u.pid AND s.event_type=1 "
        "AND s.occurred_at >= FROM_UNIXTIME(u.h*3600) "
        "AND s.occurred_at < FROM_UNIXTIME((u.h+1)*3600)) "
        f"FROM ({sources}) u")


def population(start: int, end: int, complete: bool) -> Domain:
    """Active account-hours: logging in and idling does not count."""
    return account_hour_credit(account_hour_rows(start, end), complete)


def account_hour_credit(rows, complete: bool) -> Domain:
    """Unknown or conflicting identity is a coverage gap, not a new account."""
    hours = defaultdict(set)
    for side, hour, account, previous, identities in rows:
        if (account in ("", "NULL", "?") or int(identities) > 1 or
                previous not in ("NULL", account)):
            complete = False
            continue
        hours[(account, hour)].add(int(side))
    credit = {side: Fraction(0) for side in FACTIONS}
    for sides in hours.values():
        for side in sides:
            credit[side] += Fraction(1, len(sides))
    return share(credit[1], credit[2], len({account for account, _ in hours}), complete)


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


def collector_health(start: int, end: int) -> str:
    """XP and cargo coverage from collection segments (migration 0064).

    verified: every segment overlapping the window confirmed all its facts through the
    window's end (or its own clean end). gap: one did not, such as a crash, a lost fact
    or a fact still in memory. unknown: collection began after the window started.
    """
    rows = run_sql(
        "SELECT COALESCE(UNIX_TIMESTAMP(MIN(started_at)),0),"
        "COALESCE(SUM(started_at < FROM_UNIXTIME({end}) AND "
        "(ended_at IS NULL OR ended_at > FROM_UNIXTIME({start})) AND "
        "confirmed_through < LEAST(FROM_UNIXTIME({end}),COALESCE(ended_at,FROM_UNIXTIME({end})))),0) "
        "FROM racewar_collector_run".format(start=start, end=end))
    began, unconfirmed = int(float(rows[0][0])), int(rows[0][1])
    if not began or began > start:
        return "unknown"
    return "gap" if unconfirmed else "verified"


# Where each domain's facts come from, and so what proves their coverage. Combat, zone
# and epic facts commit in the same critical transaction as the gameplay they record;
# ship sinkings are written beside the sinking with no coverage evidence.
TRANSACTIONAL, COLLECTED, UNWITNESSED = "critical transaction", "collector segments", ""
DOMAIN_EVIDENCE = {"land_pvp": TRANSACTIONAL, "zones": TRANSACTIONAL, "epics": TRANSACTIONAL,
                   "population": COLLECTED, "naval_pvp": UNWITNESSED, "cargo": COLLECTED}


def domain_health(start: int, end: int) -> dict[str, str]:
    collected = collector_health(start, end)
    return {name: "verified" if evidence == TRANSACTIONAL else
            collected if evidence == COLLECTED else "unknown"
            for name, evidence in DOMAIN_EVIDENCE.items()}


MEASURES = {"land_pvp": land_pvp, "zones": zones, "epics": epics, "population": population,
            "naval_pvp": naval_pvp, "cargo": cargo}
assert tuple(MEASURES) == DOMAINS


def artifacts() -> dict[str, int]:
    """Major artifacts now held by mortals of each side: a cross-check, not scored."""
    rows = run_sql(
        "SELECT p.racewar, COUNT(*) FROM artifacts a JOIN player_data p ON p.pid=a.location "
        f"WHERE a.type={MAJOR_ARTIFACT} AND a.locType={ON_PLAYER} AND {eligible('p')} "
        "GROUP BY p.racewar")
    held = {int(side): int(count) for side, count in rows}
    return {"good": held.get(1, 0), "evil": held.get(2, 0)}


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


def score_hour(epoch: int, state: State, hour_start: int, begun: int,
               held: dict[str, int], *, assistance=None, historical_start=False) -> tuple[State, str]:
    end = hour_start + HOUR
    start = end - WINDOW
    full = start >= begun
    # Health first: a segment confirms a time only after its facts have committed, so
    # facts read afterwards include everything the health vouches for.
    health = domain_health(start, end)
    domains = {name: measure(start, end, full) for name, measure in MEASURES.items()}
    # Duration alone cannot certify coverage: a domain counts only with verified sources.
    score = calculate({name: Domain(d.good, d.evil, d.samples,
                                    d.complete and health[name] == "verified")
                       for name, d in domains.items()})
    state = advance(state, season=epoch + 1, revision=POLICY_REVISION, hour=hour_start // HOUR,
                    score=score, full_window=full)
    wanted = target(score) if full else None
    detail = {}
    for name, d in domains.items():
        eligible = d.complete and d.samples >= 10 and d.good + d.evil > 0
        detail[name] = {"good": float(d.good), "evil": float(d.evil), "samples": d.samples,
                        "valid": eligible and health[name] == "verified",
                        "source_health": health[name], "sample_eligible": eligible}
    detail["artifacts"] = {**held, "scored": False}
    if assistance is not None:
        detail["phase3"] = assistance
    domains = f"'{json.dumps(detail, sort_keys=True)}'"
    if historical_start:
        # The database timestamps the grant in the same statement that publishes it.
        path = "$.phase3.historical_assistance"
        domains = (f"JSON_SET({domains},'{path}.activated_at',UNIX_TIMESTAMP(),"
                   f"'{path}.expires_at',UNIX_TIMESTAMP()+{HISTORICAL_PHASE3_SECONDS})")
    good = "NULL" if score.good is None else f"{float(score.good):.6f}"
    row = (f"({epoch},FROM_UNIXTIME({hour_start}),{POLICY_REVISION},{score.coverage},{good},"
           f"{'NULL' if wanted is None else wanted},{state.tier},{state.candidate},{state.streak},"
           f"{'NULL' if state.last_transition is None else state.last_transition},"
           f"{int(state.available)},{domains})")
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
    held = artifacts()
    for hour_start in range(first, latest + 1, HOUR):
        state, row = score_hour(epoch, state, hour_start, begun, held)
        rows.append(row)
    if rows:
        run_sql("INSERT INTO racewar_score(season_epoch,hour_start,policy_revision,coverage,good_score,"
                "target_tier,tier,candidate,streak,last_transition_hour,available,domains) VALUES "
                + ",".join(rows))
    print(f"scored {len(rows)} hour(s) for season {epoch}")
    return len(rows)


def export_window(start: int, end: int, now: int) -> dict:
    """Read raw facts, not rounded stored scores; source health needs independent evidence."""
    current = season()
    begun = observation_start()
    if current is None or begun is None:
        raise ValueError("no active observation season")
    epoch, season_start = current
    if start % HOUR or end % HOUR:
        raise ValueError("export bounds must be whole UTC hours (XP is hourly)")
    if not max(begun, season_start) <= start < end <= now - LAG or end - start > WINDOW:
        raise ValueError("window outside the active, settled observation period")
    health = domain_health(start, end)  # before the facts, as in score_hour
    domains = {name: measure(start, end, True) for name, measure in MEASURES.items()}
    if season() != current:
        raise ValueError("season changed during export")
    return {
        "label": f"{epoch}:{start}:{end}",
        "season_epoch": epoch,
        "policy_revision": POLICY_REVISION,
        "window_start": start,
        "window_end": end,
        "full_window": end - start == WINDOW,
        "domains": {
            name: {"good": str(d.good), "evil": str(d.evil), "samples": d.samples,
                   "valid": d.complete and d.samples >= 10 and d.good + d.evil > 0,
                   "source_health": health[name],
                   "health_evidence": DOMAIN_EVIDENCE[name] if health[name] == "verified" else ""}
            for name, d in domains.items()
        },
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--now", type=int, default=None, help="UNIX time to score up to (tests)")
    parser.add_argument("--export-start", type=int, help="read-only replay start, UTC Unix seconds")
    parser.add_argument("--export-end", type=int, help="read-only replay end, UTC Unix seconds")
    parser.add_argument("--phase3", action="store_true", help="publish Phase 3 recommendation alongside observation")
    parser.add_argument("--phase3-bootstrap", action="store_true",
                        help="one-time authorized initialization from verified history")
    arguments = parser.parse_args()
    now = arguments.now if arguments.now is not None else int(time.time())
    if arguments.export_start is not None or arguments.export_end is not None:
        if arguments.export_start is None or arguments.export_end is None:
            parser.error("both export bounds are required")
        try:
            print(json.dumps(export_window(arguments.export_start, arguments.export_end, now),
                             sort_keys=True))
        except ValueError as error:
            parser.error(str(error))
        return
    phase3 = arguments.phase3 or os.environ.get("RACEWAR_SCORE_PHASE3") == "1"
    if arguments.phase3_bootstrap and not phase3:
        parser.error("--phase3-bootstrap requires Phase 3 publication")
    if phase3:
        from racewar_phase3_publish import publish_with_fallback
        publish_with_fallback(now, bootstrap=arguments.phase3_bootstrap)
    else:
        run(now)


if __name__ == "__main__":
    main()
