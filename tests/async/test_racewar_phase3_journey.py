#!/usr/bin/env python3
"""Phase 3 racewar assistance and the bartender epic payout on a real server.

Boots the server against a disposable MariaDB schema and the minimal world, then
plays world quests and staff commands over telnet: the fixed bartender award with
and without a published tier, ask and kill quests, the account's daily cap, login
recovery of a lost save, an epic stone touch with its assistance bonus recorded
apart, the durable staff override across a restart, and
revocation by a malformed score row.

Run: tests/async/with_disposable_mariadb.sh python3 tests/async/test_racewar_phase3_journey.py
"""
from __future__ import annotations

import argparse
import json
import os
import re
import pathlib
import signal
import subprocess
import sys
import tempfile
import time

import test_mariadb_combat_journey as journey
from test_mariadb_combat_journey import require

ROOT = journey.ROOT
MORTAL = journey.CHARACTER  # Taverek: human, Good
ALT = "Merivan"             # the same account's second character
STAFF = "Ostrand"           # another account, raised to OVERLORD offline
STAFF_ACCOUNT = "Staffacct"
ZONE = 1                    # the minimal world's zone
# Each completion needs its own quest target: a character completes a target once.
TARGETS = {"raoul": 11, "christine": 12, "robin": 405, "finch": 406, "crow": 407,
           "snake": 411}


def add_targets(run_root: pathlib.Path) -> None:
    """Load every quest target into The Regression Arena."""
    zone = run_root / "areas_mini/mini.zon"
    resets = "".join(f"M 0 {vnum} 1 22800 100 0 0 0 * quest target\n"
                     for name, vnum in TARGETS.items() if name != "raoul")
    zone.write_text(zone.read_text().replace("\nS\n", "\n" + resets + "S\n"))


class Server:
    def __init__(self, binary: pathlib.Path, run_root: pathlib.Path, environment: dict) -> None:
        self.binary, self.run_root, self.environment = binary, run_root, dict(environment)
        if "LD_PRELOAD" in os.environ:  # sanitizer runtimes or a sandbox socket shim
            self.environment["LD_PRELOAD"] = os.environ["LD_PRELOAD"]
        self.process = None
        self.output = None
        self.boots = 0
        self.plain_port, tls_port, websocket_port = journey.available_ports()
        self.environment.update({"DURIS_TLS_PORT": str(tls_port),
                                 "DURIS_WEBSOCKET_PORT": str(websocket_port),
                                 "CRITICAL_COMMAND_JOURNAL_DIR": str(run_root / "journals/critical")})

    def properties(self, **values: int) -> None:
        """Set lib/duris.properties entries; read at the next boot."""
        path = self.run_root / "lib/duris.properties"
        lines = [line for line in path.read_text().splitlines()
                 if line.split("=", 1)[0] not in values]
        lines += [f"{key.replace('_', '.')}={value}" for key, value in values.items()]
        path.write_text("\n".join(lines) + "\n")

    def boot(self) -> None:
        self.boots += 1
        self.output_path = self.run_root / f"server{self.boots}.out"
        self.output = self.output_path.open("w", encoding="utf-8")
        self.process = subprocess.Popen(
            [str(self.binary), "--minimal", "-d", str(self.run_root), str(self.plain_port)],
            cwd=self.run_root, env=self.environment, text=True, stdout=self.output,
            stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 120
        while "Entering game loop." not in self.text():
            require(self.process.poll() is None and time.monotonic() < deadline,
                    "server did not boot:\n" + self.text()[-6000:])
            time.sleep(0.1)

    def text(self) -> str:
        self.output.flush()
        return self.output_path.read_text(errors="replace")

    def shutdown(self) -> None:
        self.process.send_signal(signal.SIGTERM)
        self.process.wait(timeout=60)
        text = self.text()
        require(self.process.returncode == 0 and "Normal termination of game." in text,
                f"shutdown failed ({self.process.returncode}):\n{text[-6000:]}")
        require("FATAL:" not in text and "assert:" not in text, text[-6000:])
        self.output.close()

    def kill(self) -> None:
        self.process.kill()
        self.process.wait(timeout=30)
        self.output.close()

    def stop(self) -> None:
        if self.process and self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=30)


def enter(server: Server, character: str = MORTAL, account: str = journey.ACCOUNT,
          room: str | None = "The Regression Arena") -> journey.MudClient:
    client = journey.MudClient(server.plain_port)
    entry, _ = client.expect_any(("term type", "account name"))
    if entry == "term type":
        client.send("9")
        client.expect("account name")
    client.send(account)
    client.expect("enter your password")
    client.send(journey.PASSWORD)
    client.expect("PRESS RETURN")
    client.send("")
    client.expect("Please select an option")
    client.send("1")
    client.expect(character)
    client.send(character)
    entry, _ = client.expect_any(("Play as", "Reconnecting...", "Overriding old connection..."))
    if entry == "Play as":
        client.send("y")
    if room:
        client.expect(room, timeout=30)
    client.expect("Pos:", timeout=30)
    drain(client)
    return client


def drain(client: journey.MudClient, settle: float = 1.5) -> str:
    """Everything the server sends within `settle` seconds (async replies included)."""
    deadline = time.monotonic() + settle
    while time.monotonic() < deadline:
        client._receive()
    text = client.pending.decode(errors="replace")
    client.pending.clear()
    return text


def ask(client: journey.MudClient, text: str, first: str, timeout: float = 20) -> str:
    """Send a command, wait for `first`, then collect the rest of the reply."""
    client.send(text)
    return client.expect(first, timeout=timeout) + drain(client)


def command(client: journey.MudClient, text: str, until: str = "Pos:", timeout: float = 15) -> str:
    client.send(text)
    return client.expect(until, timeout=timeout)


def leave(client: journey.MudClient, character: str = MORTAL) -> None:
    command(client, "save", f"Saving {character}.")
    client.send("quit")
    client.expect("ACCOUNT MENU", timeout=30)
    client.send("0")
    client.close()


def give_quest(sql, kind: str, target: str, name: str = MORTAL, level: int = 40) -> None:
    """A level-40 quest on `target`, set while the character is offline."""
    quest_type = {"ask": 2, "kill": 1}[kind]
    vnum = TARGETS[target]
    sql(f"UPDATE player_data SET level={level},highest_level={level},quest_active=1,"
        f"quest_mob_vnum={vnum},quest_type={quest_type},quest_accomplished=0,"
        f"quest_started=UNIX_TIMESTAMP()+FLOOR(RAND()*1000000),quest_zone_number={ZONE},"
        f"quest_giver={vnum},quest_level={level},quest_receiver=pid,quest_shares_left=0,"
        f"quest_kill_how_many=0,quest_kill_original=1,quest_reward_item_count=1 "
        f"WHERE name='{name}'")


def state(sql, name: str = MORTAL) -> dict:
    row = sql("SELECT pid,epics,divine_boon_delivery_seq,epic_revision,quest_active,"
              f"quest_accomplished FROM player_data WHERE name='{name}'").split()
    keys = ("pid", "epics", "watermark", "revision", "quest_active", "accomplished")
    return dict(zip(keys, map(int, row)))


def receipts(sql, name: str = MORTAL) -> list[tuple[int, int]]:
    rows = sql("SELECT r.amount,r.epic_revision FROM bartender_epic_receipt r JOIN player_data p "
               f"ON p.pid=r.pid WHERE p.name='{name}' ORDER BY r.created_at,r.epic_revision")
    return [tuple(map(int, line.split())) for line in rows.splitlines() if line]


def complete(server: Server, sql, kind: str, target: str, name: str = MORTAL, *,
             expect_epics: int | None) -> str:
    """Play one quest to completion and return what the player saw."""
    give_quest(sql, kind, target, name)
    client = enter(server, name)
    try:
        return play(server, sql, client, kind, target, name, expect_epics)
    finally:
        pathlib.Path("/tmp/phase3_transcript.txt").write_bytes(bytes(client.transcript))


def play(server, sql, client, kind, target, name, expect_epics) -> str:
    if kind == "ask":
        seen = command(client, f"ask {target} quest", "Pos:", timeout=20)
        seen += client.expect_any(("You gain some experience", "Pos:"), timeout=20)[1]
    else:
        client.send(f"kill {target}")
        seen = ""
        deadline = time.monotonic() + 60
        while "QUEST COMPLETE" not in seen:
            require(time.monotonic() < deadline, "the kill quest did not complete:\n" + seen[-3000:])
            got, text = client.expect_any(("QUEST COMPLETE", "Pos:"), timeout=30)
            seen += text
            if got == "Pos:" and "is dead!" not in seen:
                client.send(f"kill {target}")
        seen += client.expect("finished your quest", timeout=20)
    if expect_epics:
        try:
            seen += client.expect(f"You have gained {expect_epics} epic points.", timeout=20)
        except AssertionError as error:
            raise AssertionError(
                f"{error}\nstate={state(sql, name)} receipts={receipts(sql, name)} history="
                + sql("SELECT COUNT(*) FROM world_quest_accomplished") + " days="
                + sql("SELECT GROUP_CONCAT(CONCAT(account_name,':',utc_day,':',credited)) "
                      "FROM bartender_epic_day")) from error
    time.sleep(1)
    seen += command(client, "look")
    leave(client, name)
    return seen


def publish(sql, tier: int, *, hours_ago: int = 1, raw: str | None = None) -> None:
    """Insert a racewar_score row for the running season, as the hourly scorer would."""
    epoch = int(sql("SELECT COALESCE(MAX(season_epoch),0) FROM season_reset_state") or 0)
    hour = int(time.time()) // 3600 - hours_ago
    state = {"available": True, "candidate": 0, "hour": hour, "last_transition": hour,
             "revision": 8, "season": epoch + 1, "streak": 0, "tier": tier}
    domains = raw if raw is not None else json.dumps(
        {"phase3": {"controller": {"population_only": False, "state": state},
                    "economic_eligible": False}})
    sql("SET time_zone='+00:00';INSERT INTO racewar_score(season_epoch,hour_start,policy_revision,coverage,tier,"
        f"candidate,streak,available,domains) VALUES({epoch},FROM_UNIXTIME({hour * 3600}),6,100,0,0,0,0,"
        f"'{domains}') ON DUPLICATE KEY UPDATE domains=VALUES(domains)")


def run(binary: pathlib.Path) -> None:
    with tempfile.TemporaryDirectory(prefix="duris-phase3-run-") as run_tmp, \
            journey.mariadb_authority() as (environment, sql):
        run_root = pathlib.Path(run_tmp)
        (run_root / "logs/log").mkdir(parents=True)
        journey.make_fixture(run_root)
        add_targets(run_root)
        journey.generate_certificate(run_root)
        (run_root / "journals/players").mkdir(parents=True, mode=0o700)
        (run_root / "journals/critical").mkdir(mode=0o700)
        server = Server(binary, run_root, environment)
        try:
            server.boot()
            client = journey.MudClient(server.plain_port)
            journey.create_character(client)
            client.send("toggle boon")
            leave(client)
            client = journey.MudClient(server.plain_port)
            journey.create_character(client, existing_account=True, character=ALT)
            leave(client, ALT)
            client = journey.MudClient(server.plain_port)
            journey.create_character(client, account=STAFF_ACCOUNT, character=STAFF,
                                     email="staff@example.invalid")
            leave(client, STAFF)
            server.shutdown()
            journey.make_overlord(sql, STAFF)

            # 1. Switch off: a level-40 quest pays no epics, as before (legacy 46+ only).
            server.boot()
            before = state(sql)
            complete(server, sql, "ask", "raoul", expect_epics=None)
            after = state(sql)
            require(after["epics"] == before["epics"] and not receipts(sql),
                    f"switch off paid epics: {before} -> {after}")
            require(after["quest_active"] == 0, f"quest did not finish: {after}")
            server.shutdown()
            print("1 switch off: legacy reward, no receipt", flush=True)

            # 2. Bartender on, assistance off: the baseline 25 epics, exactly once.
            server.properties(racewar_bartender_enabled=1)
            server.boot()
            before = state(sql)
            complete(server, sql, "ask", "christine", expect_epics=25)
            after = state(sql)
            require(after["epics"] == before["epics"] + 25, f"baseline award: {before} -> {after}")
            require([amount for amount, _ in receipts(sql)] == [25], receipts(sql))
            require(after["watermark"] == receipts(sql)[0][1], f"watermark not saved: {after}")
            print("2 bartender baseline: 25 epics, receipt, watermark saved", flush=True)

            # 3. A published Good tier 2 with assistance on pays 35, on an ask quest and
            #    a kill quest; `racewar` names the benefits.
            server.shutdown()
            server.properties(racewar_assist_enabled=1, racewar_assist_land=1,
                              racewar_assist_epics=1)
            # Zones are read at boot; an epic stone in this zone pays 200 to one toucher.
            sql(f"DELETE FROM zones WHERE number={ZONE}")
            sql(f"INSERT INTO zones(number,name,epic_payout,suggested_group_size) "
                f"VALUES({ZONE},'Regression',200,1)")
            publish(sql, 2)
            server.boot()
            time.sleep(12)  # the first refresh runs ten seconds after boot
            client = enter(server)
            seen = ask(client, "racewar", "Racewar balance")
            require("Good is receiving tier 2 assistance" in seen and
                    "Damage against creatures" in seen, seen)
            leave(client)
            before = state(sql)
            complete(server, sql, "ask", "robin", expect_epics=35)
            complete(server, sql, "kill", "finch", expect_epics=35)
            after = state(sql)
            require(after["epics"] == before["epics"] + 70, f"tier-2 awards: {before} -> {after}")
            print("3 tier 2: racewar lists benefits; ask and kill quests pay 35", flush=True)

            # 4. The account's daily cap is shared with the alt: 4 paid so far today,
            #    raise the count to 7, then the 8th pays and the 9th completes with 0.
            sql("UPDATE bartender_epic_day SET credited=7")
            alt_before = state(sql, ALT)
            complete(server, sql, "ask", "crow", ALT, expect_epics=35)
            seen = complete(server, sql, "ask", "snake", ALT, expect_epics=None)
            require("epic point" not in seen, "the capped completion announced epics")
            alt_after = state(sql, ALT)
            require(alt_after["epics"] == alt_before["epics"] + 35 and alt_after["quest_active"] == 0,
                    f"cap: {alt_before} -> {alt_after}")
            require([amount for amount, _ in receipts(sql, ALT)] == [35, 0], receipts(sql, ALT))
            require(sql("SELECT credited FROM bartender_epic_day") == "8", "cap counter")
            print("4 daily cap: alt's 8th pays, 9th completes with 0", flush=True)

            # 5. A lost save: rewind the balance and watermark to before the last
            #    award, as a crash before the checkpoint would; login recovers it.
            server.shutdown()
            last_amount, last_revision = receipts(sql)[-1]
            sql(f"UPDATE player_data SET epics=epics-{last_amount},"
                f"divine_boon_delivery_seq={receipts(sql)[-2][1]} WHERE name='{MORTAL}'")
            rewound = state(sql)
            server.boot()
            client = enter(server)
            time.sleep(2)
            leave(client)
            recovered = state(sql)
            require(recovered["epics"] == rewound["epics"] + last_amount and
                    recovered["watermark"] == last_revision, f"recovery: {rewound} -> {recovered}")
            client = enter(server)
            leave(client)
            require(state(sql)["epics"] == recovered["epics"], "recovery paid twice")
            print("5 login recovery: a lost save's award is paid once", flush=True)

            # 5b. An epic stone under tier 2 adds 5% of the eligible base, recorded apart
            #     so the scorer can leave it out of earned epics.
            before = state(sql)
            staff = enter(server, STAFF, STAFF_ACCOUNT)
            # Staff hold the stone (NPCs here scavenge) until its first periodic call,
            # about ten seconds, reads the zone's payout, then hand it over visible.
            client = enter(server)
            loaded = ask(staff, "load obj 358", "Pos:")
            loaded += ask(staff, "secret stone", "Pos:")
            if "SECRET bit set" in loaded:
                loaded += ask(staff, "secret stone", "Pos:")
            deadline = time.monotonic() + 40
            while True:
                values = re.search(r"Values 0-7:\D*(\d+)", ask(staff, "stat o stone", "Pos:"))
                if values and values.group(1) == "200":
                    break
                require(time.monotonic() < deadline, f"stone never read the zone payout: {values}")
                time.sleep(2)
            loaded += ask(staff, f"give stone {MORTAL}", "Pos:")
            client.expect("gives you", timeout=30)
            seen = ask(client, "touch stone", "You have gained", timeout=60) + drain(client, 3)
            leave(client)
            leave(staff, STAFF)
            after = state(sql)
            row = sql("SELECT o.epic_value,p.assist_bonus FROM zone_touch_outcome o "
                      "JOIN zone_touch_outcome_participant p ON p.operation_id=o.operation_id "
                      f"WHERE p.pid={after['pid']}").split()
            require(len(row) == 2, f"no stone outcome: {row}\n{loaded}\n{seen}")
            epic_value, assist = map(int, row)
            delta = after["epics"] - before["epics"]
            require(epic_value == 200 and assist == 10 and delta == epic_value + assist,
                    f"stone: base {epic_value}, assistance {assist}, credited {delta}")
            print(f"5b epic stone: base {epic_value} + assistance {assist} credited, recorded apart",
                  flush=True)

            # 6. The staff override survives a restart, then clears.
            client = enter(server, STAFF, STAFF_ACCOUNT)
            seen = ask(client, "world racewar override -3", "Override")
            require("Override set: tier 3 for Evil" in seen, seen)
            leave(client, STAFF)
            server.shutdown()
            require(sql("SELECT CONCAT(tier,':',set_by) FROM racewar_assist_override") == f"-3:{STAFF}",
                    "override not stored")
            server.boot()
            time.sleep(12)
            client = enter(server, STAFF, STAFF_ACCOUNT)
            seen = ask(client, "world racewar", "Assistance:")
            require("live tier 3 for Evil" in seen and "staff override" in seen, seen)
            seen = ask(client, "world racewar override clear", "Override")
            require("Override cleared" in seen, seen)
            leave(client, STAFF)
            require(sql("SELECT COUNT(*) FROM racewar_assist_override") == "0", "override not cleared")
            print("6 staff override: stored, survives restart, clears", flush=True)

            # 7. A malformed latest row revokes; it never revives the older grant.
            publish(sql, 0, hours_ago=0, raw="{not json")
            time.sleep(65)
            client = enter(server)
            seen = ask(client, "racewar", "Racewar balance")
            require("no faction is receiving assistance" in seen, seen)
            leave(client)
            print("7 malformed latest row: assistance revoked", flush=True)

            server.shutdown()
        except Exception as error:
            if os.environ.get("JOURNEY_KEEP"):
                import shutil
                shutil.copytree(run_root, os.environ["JOURNEY_KEEP"], symlinks=True,
                                dirs_exist_ok=True)
            text = server.text() if server.output else ""
            logs = journey.runtime_logs(run_root)
            raise AssertionError(f"{error}\n\n--- server ---\n{text[-12000:]}\n\n--- logs ---\n"
                                 f"{logs[-6000:]}") from error
        finally:
            server.stop()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=pathlib.Path, default=ROOT / "bin/server/dms_new")
    args = parser.parse_args()
    run(args.server.resolve())
    print("Phase 3 racewar journey passed")
