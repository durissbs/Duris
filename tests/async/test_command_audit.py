#!/usr/bin/env python3
"""Tests for scripts/command_audit.py: what is published, redaction and the hash chain."""

from __future__ import annotations

import datetime
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import command_audit as audit  # noqa: E402

KEY = b"k" * 32
FINGERPRINT = "SHA256:abcDEF123"
NOW = int(datetime.datetime.now(datetime.UTC).timestamp())


def encode(arg: str) -> str:
    if any(c in arg for c in ' "\n') or not arg.isascii():
        return arg.encode().hex().upper()
    return f'"{arg}"'


def login(serial: int, pid: int, ses: int, auid: int = 0) -> str:
    return (f"type=LOGIN msg=audit({NOW}.000:{serial}): pid={pid} uid=0 old-auid=4294967295 "
            f"auid={auid} tty=(none) old-ses=4294967295 ses={ses} res=1\x1dAUID=\"root\"")


def execve(serial: int, pid: int, ppid: int, ses: int, exe: str, argv: list[str],
           uid: int = 0, auid: int = 0, cwd: str = "/root") -> list[str]:
    stamp = f"msg=audit({NOW}.000:{serial}):"
    args = " ".join(f"a{i}={encode(a)}" for i, a in enumerate(argv))
    return [
        f"type=SYSCALL {stamp} arch=c000003e syscall=59 success=yes exit=0 items=2 ppid={ppid} "
        f"pid={pid} auid={auid} uid={uid} gid=0 euid={uid} tty=pts0 ses={ses} "
        f'comm="x" exe={encode(exe)} key="duris_cmd"\x1dARCH=x86_64 SYSCALL=execve',
        f"type=EXECVE {stamp} argc={len(argv)} {args}",
        f"type=CWD {stamp} cwd={encode(cwd)}",
        f'type=PATH {stamp} item=0 name="{exe}"',
        f"type=EOE {stamp}",
    ]


class ShipperCase(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.log = self.dir / "audit.log"
        self.log.write_text("")
        self.out = self.dir / "out"

    def shipper(self) -> audit.Shipper:
        return audit.Shipper(self.log, self.out, self.dir / "state.json", KEY,
                             {FINGERPRINT: "Claude (aibot)"}, 31,
                             login_method=lambda pid, when: ("publickey", FINGERPRINT) if pid == 500 else ("", ""))

    def append(self, lines: list[str]) -> None:
        with open(self.log, "a") as log:
            log.write("\n".join(lines) + "\n")

    def entries(self) -> list[dict]:
        return [json.loads(line) for day in sorted(self.out.glob("*.jsonl")) for line in day.read_text().splitlines()]


class PublishingTest(ShipperCase):
    def test_one_shot_ssh_command_is_published_once_with_its_key(self):
        self.append([login(1, 500, 7)]
                    + execve(2, 600, 500, 7, "/usr/bin/bash", ["bash", "-c", "ls -la ~/duris"])
                    # bash execs ls in the same process: already shown
                    + execve(3, 600, 500, 7, "/usr/bin/ls", ["ls", "-la", "/root/duris"]))
        self.shipper().poll()
        entries = self.entries()
        self.assertEqual([e["kind"] for e in entries], ["login", "command"])
        self.assertEqual(entries[0]["key"], "Claude (aibot)")
        self.assertEqual(entries[1]["command"], "ls -la ~/duris")
        self.assertEqual(entries[1]["key"], "Claude (aibot)")
        self.assertEqual(entries[1]["account"], "root")

    def test_typed_commands_are_published_but_not_what_they_start(self):
        self.append([login(1, 501, 8)]
                    + execve(2, 700, 501, 8, "/usr/bin/bash", ["-bash"])
                    + execve(3, 701, 700, 8, "/usr/bin/make", ["make", "-C", "src"])
                    + execve(4, 702, 701, 8, "/usr/bin/g++", ["g++", "-c", "comm.c"])
                    + execve(5, 703, 700, 8, "/usr/bin/sudo", ["sudo", "-i"])
                    + execve(6, 704, 703, 8, "/usr/bin/bash", ["-bash"], uid=0)
                    + execve(7, 705, 704, 8, "/usr/bin/apt-get", ["apt-get", "install", "auditd"], uid=0))
        self.shipper().poll()
        commands = [e["command"] for e in self.entries() if e["kind"] == "command"]
        self.assertEqual(commands, ["-bash", "make -C src", "sudo -i", "apt-get install auditd"])
        self.assertEqual(self.entries()[0]["key"], "no SSH login (cron or console)")

    def test_hex_and_split_arguments_are_decoded(self):
        lines = execve(1, 800, 1, 9, "/usr/bin/echo", ["echo", "héllo world"])
        long = ("x" * 40).encode().hex()
        lines[1] = (f"type=EXECVE msg=audit({NOW}.000:1): argc=3 a0=\"echo\" a1=6869207468657265 "
                    f"a2_len=40 a2[0]={long[:40]} a2[1]={long[40:]}")
        self.append(lines)
        self.shipper().poll()
        self.assertEqual(self.entries()[0]["command"], "echo 'hi there' " + "x" * 40)

    def test_partial_event_waits_for_the_rest(self):
        lines = execve(1, 900, 1, 9, "/usr/bin/id", ["id"])
        with open(self.log, "a") as log:
            log.write("\n".join(lines[:3]) + "\ntype=PATH msg=audit(")
        shipper = self.shipper()
        shipper.poll()
        self.assertEqual(self.entries(), [])
        with open(self.log, "a") as log:
            log.write(f"{NOW}.000:1): item=0\n" + lines[4] + "\n")
        shipper.poll()
        self.assertEqual([e["command"] for e in self.entries()], ["id"])


class ChainTest(ShipperCase):
    def test_entries_chain_across_restarts_and_rotation(self):
        self.append(execve(1, 10, 1, 3, "/usr/bin/id", ["id"]))
        self.shipper().poll()
        self.append(execve(2, 11, 1, 3, "/usr/bin/whoami", ["whoami"]))
        os.rename(self.log, self.dir / "audit.log.1")
        self.log.write_text("")
        self.append(execve(3, 12, 1, 3, "/usr/bin/uptime", ["uptime"]))
        self.shipper().poll()  # a fresh process continues the chain from the files

        entries = self.entries()
        self.assertEqual([e["command"] for e in entries], ["id", "whoami", "uptime"])
        self.assertEqual([e["seq"] for e in entries], [1, 2, 3])
        previous = audit.GENESIS
        for entry in entries:
            self.assertEqual(entry["prev"], previous)
            self.assertEqual(entry["hash"], audit.entry_hash(entry))
            previous = entry["hash"]

    def test_lost_rotation_is_published(self):
        self.append(execve(1, 10, 1, 3, "/usr/bin/id", ["id"]))
        self.shipper().poll()
        os.rename(self.log, self.dir / "gone")
        self.log.write_text("")
        self.shipper().poll()
        self.assertIn("were lost", self.entries()[-1]["command"])

    def test_boot_is_published_but_first_start_is_not(self):
        shipper = self.shipper()
        shipper.check_boot("boot-a")
        shipper.check_boot("boot-a")
        shipper.check_boot("boot-b")
        self.assertEqual([e["command"] for e in self.entries()], ["The server booted."])

    def test_old_days_are_deleted(self):
        self.out.mkdir()
        (self.out / "2000-01-01.jsonl").write_text("")
        today = self.out / f"{datetime.datetime.now(datetime.UTC):%Y-%m-%d}.jsonl"
        today.write_text("")
        self.shipper().poll()
        self.assertFalse((self.out / "2000-01-01.jsonl").exists())
        self.assertTrue(today.exists())


class RedactionTest(unittest.TestCase):
    def tag(self, secret: str) -> str:
        return audit.redact(f"TOKEN={secret}", KEY).split("=", 1)[1]

    def test_secrets_are_replaced(self):
        cases = {
            "mysql -u duris -pHunter2! duris": "Hunter2!",
            "mariadb-dump --password=Hunter2 duris": "Hunter2",
            "tool --api-key 'Hunter2' run": "Hunter2",
            "DB_PASSWORD=Hunter2 ./start.sh": "Hunter2",
            "curl -H 'Authorization: Bearer Hunter2xyz' https://x": "Hunter2xyz",
            "git clone https://bot:Hunter2@github.com/a/b": "Hunter2",
            "echo Hunter2 | sudo -S true": "Hunter2",
            "gh auth login --with-token ghp_" + "a1" * 18: "ghp_" + "a1" * 18,
            "export KEYVAL=" + "Zx9" * 12: "Zx9" * 12,
        }
        for command, secret in cases.items():
            with self.subTest(command=command):
                redacted = audit.redact(command, KEY)
                self.assertNotIn(secret, redacted)
                self.assertIn("[secret:", redacted)

    def test_private_key_block_is_replaced_whole(self):
        block = "-----BEGIN OPENSSH PRIVATE KEY-----\nabc\ndef\n-----END OPENSSH PRIVATE KEY-----"
        redacted = audit.redact(f"cat > k <<EOF\n{block}\nEOF", KEY)
        self.assertNotIn("abc", redacted)
        self.assertRegex(redacted, r"^cat > k <<EOF\n\[secret:[0-9a-f]{12}\]\nEOF$")

    def test_same_secret_same_tag_and_tag_depends_on_key(self):
        self.assertEqual(audit.redact("mysql -pHunter2", KEY), audit.redact("mysql -pHunter2", KEY))
        self.assertNotEqual(audit.redact("mysql -pHunter2", KEY), audit.redact("mysql -pHunter2", b"j" * 32))
        self.assertEqual(audit.redact("A_TOKEN=Hunter2", KEY), "A_TOKEN=" + self.tag("Hunter2"))

    def test_ordinary_commands_are_unchanged(self):
        for command in [
            "git status",
            "make -C src -j4",
            "ls ~/backups/20261118/full",
            "systemctl --user restart duris-mud-production.service",
            "journalctl --user -u duris-mud-production.service --since '30 minutes ago'",
            "ssh -p 22 host",
            "python3 tests/async/test_command_audit.py",
        ]:
            with self.subTest(command=command):
                self.assertEqual(audit.redact(command, KEY), command)

    def test_control_characters_and_length_are_limited(self):
        self.assertEqual(audit.clean("a\x1b[31mb\nc", KEY), "a?[31mb\nc")
        self.assertTrue(audit.clean("y" * 5000, KEY).endswith("…[truncated]"))


if __name__ == "__main__":
    unittest.main()
