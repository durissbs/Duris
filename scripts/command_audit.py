#!/usr/bin/env python3
"""Publish the commands people run on this server as a hash-chained log.

auditd records every program started inside a login session (the rules are in
deploy/audit/duris-commands.rules). This script follows the audit log and
appends one JSON line per published entry to <output-dir>/YYYY-MM-DD.jsonl
(UTC dates). The website shows those files publicly.

Kinds of entry:

  login    someone logged in: the account, and the name of the SSH key used
  command  a command a person or agent ran: a one-shot `ssh host 'cmd'`, a
           line typed at an interactive shell, an scp or sftp transfer. The
           programs a command starts in turn (the compiler under make, the
           lines of a script) are not published.
  notice   the server booted, or audit records were lost before being read

Secrets in commands are replaced with [secret:<tag>]. The tag is a keyed hash
(HMAC-SHA256 with the key in --hmac-key): the same secret always gets the same
tag, and without the key a tag can be neither reversed nor confirmed by
guessing.

Each entry holds `prev`, the hash of the entry before it, and `hash`, the
SHA-256 of its own canonical JSON (sorted keys, no spaces, `hash` left out).
Editing or removing an entry breaks the chain. Day files older than
--keep-days are deleted.

Example (the checked-in user service runs this):

  python3 scripts/command_audit.py --audit-log /var/log/audit/audit.log \\
      --output-dir ~/.local/share/duris-audit/log \\
      --state ~/.local/state/duris-audit/state.json \\
      --hmac-key ~/.config/duris-audit/hmac.key \\
      --keys ~/.config/duris-audit/keys.tsv
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import hmac
import json
import os
import pwd
import re
import shlex
import subprocess
import time
from pathlib import Path

AUDIT_KEY = "duris_cmd"
UNSET_ID = 4294967295
SHELLS = {"bash", "sh", "dash", "zsh", "rbash"}
MAX_COMMAND = 4000
GENESIS = "0" * 64

RECORD = re.compile(r"type=(\w+) msg=audit\((\d+)\.\d+:(\d+)\): ?(.*)")
FIELD = re.compile(r'([\w\[\]-]+)=("[^"]*"|\S+)')
ACCEPTED = re.compile(r"Accepted (\w+) for \S+ from \S+ port \d+ ssh2(?:: \S+ (SHA256:\S+))?")

# (pattern, group holding the secret). Group 0 hashes the whole match.
NOT_TAGGED = r"(?!\[secret:)"
SECRET_PATTERNS = [
    (re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----.*?-----END [A-Z ]*PRIVATE KEY-----", re.S), 0),
    (
        re.compile(
            r"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_\w{20,}|xox[abprs]-[\w-]{10,}"
            r"|AKIA[0-9A-Z]{16}|sk-[\w-]{20,}|eyJ[\w-]+\.[\w-]+\.[\w-]+)"
        ),
        0,
    ),
    (re.compile(r"://[^/\s:@]+:" + NOT_TAGGED + r"([^@\s/]+)@"), 1),
    (
        re.compile(
            r"(?i)\b(?:authorization|proxy-authorization|x-api-key|cookie):\s*"
            r"(?:bearer\s+|basic\s+|token\s+)?" + NOT_TAGGED + r"([^\s\"']+)"
        ),
        1,
    ),
    (
        re.compile(
            r"\b(?:mysql|mariadb|mysqldump|mariadb-dump|mysqladmin|mariadb-admin)\b"
            r"[^|;&\n]*?\s-p(?![\s\"'])" + NOT_TAGGED + r"([^\s\"']+)"
        ),
        1,
    ),
    (
        re.compile(r"\b(?:echo|printf)\s+([\"']?)" + NOT_TAGGED + r"([^\s\"']+)\1\s*\|\s*sudo\s+(?:-\w+\s+)*-S\b"),
        2,
    ),
    (
        re.compile(
            r"(?i)(?<![\w-])--?[\w-]*(?:pass(?:word|wd)?|secret|token|api[-_]?key)[\w-]*[= ]"
            r"([\"']?)" + NOT_TAGGED + r"([^\s\"']+)\1"
        ),
        2,
    ),
    (
        re.compile(
            r"(?i)\b[A-Z0-9_]*(?:PASS(?:WORD|WD)?|SECRET|TOKEN|API_?KEY|PRIVATE_KEY|CREDENTIALS?)"
            r"[A-Z0-9_]*=([\"']?)" + NOT_TAGGED + r"([^\s\"']+)\1"
        ),
        2,
    ),
    # Anything else that looks like a generated key: 32+ letters and digits, mixed.
    (re.compile(r"(?<![A-Za-z0-9+=])(?=[A-Za-z0-9+=]*[0-9])(?=[A-Za-z0-9+=]*[A-Za-z])[A-Za-z0-9+=]{32,}"), 0),
]


def redact(text: str, key: bytes) -> str:
    """Replace each secret in text with its keyed-hash tag."""

    def tag(secret: str) -> str:
        return "[secret:" + hmac.new(key, secret.encode(), hashlib.sha256).hexdigest()[:12] + "]"

    for pattern, group in SECRET_PATTERNS:

        def replace(match: re.Match[str]) -> str:
            start, end = match.span(group)
            offset = match.start()
            whole = match.group(0)
            return whole[: start - offset] + tag(match.group(group)) + whole[end - offset :]

        text = pattern.sub(replace, text)
    return text


def clean(text: str, key: bytes) -> str:
    """Redact, then make the text safe to show: no control characters except newline and tab."""
    text = redact(text, key)
    text = re.sub(r"[\x00-\x08\x0b-\x1f\x7f]", "?", text)
    if len(text) > MAX_COMMAND:
        text = text[:MAX_COMMAND] + " …[truncated]"
    return text


def parse_record(line: str) -> tuple[str, int, int, dict[str, str]] | None:
    """Split one raw audit line into (type, serial, epoch seconds, fields)."""
    match = RECORD.match(line)
    if not match:
        return None
    # auditd's ENRICHED format appends resolved names after a group separator.
    body = match.group(4).split("\x1d", 1)[0]
    return match.group(1), int(match.group(3)), int(match.group(2)), dict(FIELD.findall(body))


def field_bytes(value: str) -> bytes:
    """auditd writes a value quoted when printable, otherwise as hex."""
    if value.startswith('"'):
        return value[1:-1].encode()
    if value == "(null)":
        return b""
    try:
        return bytes.fromhex(value)
    except ValueError:
        return value.encode()


def field_text(value: str) -> str:
    return field_bytes(value).decode("utf-8", "replace")


def execve_argv(fields: dict[str, str]) -> list[str]:
    argv = []
    for i in range(int(fields.get("argc", "0"))):
        if f"a{i}" in fields:
            argv.append(field_text(fields[f"a{i}"]))
            continue
        # A long argument is split across a{i}[0], a{i}[1], ...
        parts = []
        while f"a{i}[{len(parts)}]" in fields:
            parts.append(field_bytes(fields[f"a{i}[{len(parts)}]"]))
        argv.append(b"".join(parts).decode("utf-8", "replace"))
    return argv


def is_interactive_shell(exe: str, argv: list[str]) -> bool:
    """A shell with only option arguments reads commands from a person."""
    return os.path.basename(exe) in SHELLS and all(a.startswith("-") and a != "-c" for a in argv[1:])


def command_text(argv: list[str]) -> str:
    """`bash -c 'cmd'` is shown as cmd; anything else as its quoted argument list."""
    if len(argv) >= 3 and os.path.basename(argv[0]).lstrip("-") in SHELLS and argv[1] == "-c":
        return argv[2]
    return shlex.join(argv)


def user_name(uid: int) -> str:
    try:
        return pwd.getpwuid(uid).pw_name
    except KeyError:
        return str(uid)


def ssh_login_method(pid: int, when: int) -> tuple[str, str]:
    """(method, fingerprint) from the sshd line that accepted this login, or ("", "")."""
    result = subprocess.run(
        ["journalctl", "--no-pager", "--quiet", "-o", "cat", f"_PID={pid}",
         f"--since=@{when - 120}", f"--until=@{when + 5}"],
        capture_output=True, text=True, check=False,
    )
    for line in result.stdout.splitlines():
        match = ACCEPTED.search(line)
        if match:
            return match.group(1), match.group(2) or ""
    return "", ""


def entry_hash(entry: dict) -> str:
    body = {k: v for k, v in entry.items() if k != "hash"}
    canonical = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(canonical.encode()).hexdigest()


class Shipper:
    def __init__(self, audit_log: Path, output_dir: Path, state_path: Path,
                 hmac_key: bytes, key_names: dict[str, str], keep_days: int,
                 login_method=ssh_login_method):
        self.audit_log = audit_log
        self.output_dir = output_dir
        self.state_path = state_path
        self.hmac_key = hmac_key
        self.key_names = key_names
        self.keep_days = keep_days
        self.login_method = login_method
        self.state = self._load_state()
        self.seq, self.last_hash = self._chain_tail()
        self.pending: dict[int, list[tuple[str, dict[str, str]]]] = {}
        # (session, pid) -> whether that process is an interactive shell. Not
        # saved: after a restart, commands already running are treated as new.
        self.procs: dict[tuple[int, int], bool] = {}

    def _load_state(self) -> dict:
        try:
            return json.loads(self.state_path.read_text())
        except FileNotFoundError:
            return {"inode": None, "offset": 0, "boot_id": None, "sessions": {}}

    def _save_state(self) -> None:
        self.state_path.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.state_path.with_suffix(".tmp")
        temporary.write_text(json.dumps(self.state))
        os.replace(temporary, self.state_path)

    def _chain_tail(self) -> tuple[int, str]:
        """The newest written entry is the source of truth for seq and hash."""
        for day in sorted(self.output_dir.glob("*.jsonl"), reverse=True):
            lines = day.read_text().splitlines()
            if lines:
                last = json.loads(lines[-1])
                return last["seq"], last["hash"]
        return 0, GENESIS

    def publish(self, when: int, kind: str, *, account: str = "", key: str = "",
                user: str = "", cwd: str = "", command: str = "", session: int = 0) -> None:
        self.seq += 1
        moment = datetime.datetime.fromtimestamp(when, datetime.UTC)
        entry = {
            "seq": self.seq, "time": moment.strftime("%Y-%m-%dT%H:%M:%SZ"), "kind": kind,
            "account": account, "key": key, "user": user, "cwd": cwd,
            "command": command, "session": session, "prev": self.last_hash,
        }
        entry["hash"] = self.last_hash = entry_hash(entry)
        self.output_dir.mkdir(parents=True, exist_ok=True)
        with open(self.output_dir / f"{moment:%Y-%m-%d}.jsonl", "a", encoding="utf-8") as day:
            day.write(json.dumps(entry, ensure_ascii=False) + "\n")

    def handle_login(self, when: int, fields: dict[str, str]) -> None:
        auid, session = int(fields.get("auid", UNSET_ID)), int(fields.get("ses", UNSET_ID))
        if auid == UNSET_ID or session == UNSET_ID or fields.get("res") != "1":
            return
        method, fingerprint = self.login_method(int(fields["pid"]), when)
        if method == "publickey":
            key = self.key_names.get(fingerprint, "unlisted key")
        elif method:
            key = method
        else:
            key = "no SSH login (cron or console)"
        account = user_name(auid)
        self.state["sessions"][str(session)] = key
        if len(self.state["sessions"]) > 500:
            oldest = sorted(self.state["sessions"], key=int)[:-500]
            for name in oldest:
                del self.state["sessions"][name]
        self.publish(when, "login", account=account, key=key, session=session)

    def handle_exec(self, when: int, records: list[tuple[str, dict[str, str]]]) -> None:
        syscall = next((f for t, f in records if t == "SYSCALL"), None)
        if not syscall or syscall.get("key") != f'"{AUDIT_KEY}"' or syscall.get("success") != "yes":
            return
        execve: dict[str, str] = {}
        for record_type, fields in records:
            if record_type == "EXECVE":
                execve.update(fields)
        cwd = next((field_text(f["cwd"]) for t, f in records if t == "CWD" and "cwd" in f), "")
        session, pid, ppid = int(syscall["ses"]), int(syscall["pid"]), int(syscall["ppid"])
        exe = field_text(syscall.get("exe", '""'))
        argv = execve_argv(execve) or [exe]

        # A process running exec again (bash -c 'ls' becoming ls) was already shown.
        seen_before = (session, pid) in self.procs
        parent = self.procs.get((session, ppid))
        self.procs[(session, pid)] = is_interactive_shell(exe, argv)
        if len(self.procs) > 200_000:
            for old in list(self.procs)[:100_000]:
                del self.procs[old]
        # Published: what sshd or cron started (no logged parent), and what was
        # typed at an interactive shell.
        if seen_before or parent is False:
            return
        self.publish(
            when, "command", account=user_name(int(syscall["auid"])),
            key=self.state["sessions"].get(str(session), "unknown"),
            user=user_name(int(syscall["uid"])), cwd=clean(cwd, self.hmac_key),
            command=clean(command_text(argv), self.hmac_key), session=session,
        )

    def read_lines(self, lines: list[str]) -> None:
        for line in lines:
            record = parse_record(line)
            if record is None:
                continue
            record_type, serial, when, fields = record
            if record_type == "LOGIN":
                self.handle_login(when, fields)
            elif record_type == "EOE":
                self.handle_exec(when, self.pending.pop(serial, []))
            elif record_type in ("SYSCALL", "EXECVE", "CWD"):
                self.pending.setdefault(serial, []).append((record_type, fields))
        if len(self.pending) > 1000:
            for serial in sorted(self.pending)[:-1000]:
                del self.pending[serial]

    def _read_from(self, path: Path, offset: int) -> int:
        """Process complete lines from offset; return the offset after the last one."""
        with open(path, "rb") as log:
            log.seek(offset)
            data = log.read()
        complete = data[: data.rfind(b"\n") + 1]
        self.read_lines(complete.decode("utf-8", "replace").splitlines())
        return offset + len(complete)

    def check_boot(self, boot_id: str) -> None:
        if self.state["boot_id"] != boot_id:
            if self.state["boot_id"] is not None:
                self.publish(int(time.time()), "notice", command="The server booted.")
            self.state["boot_id"] = boot_id

    def poll(self) -> None:
        stat = self.audit_log.stat()
        inode, offset = self.state["inode"], self.state["offset"]
        if inode is not None and inode != stat.st_ino:
            # auditd rotated the log: finish the old file under its new name first.
            rotated = next(
                (p for p in self.audit_log.parent.glob(self.audit_log.name + ".*") if p.stat().st_ino == inode),
                None,
            )
            if rotated:
                self._read_from(rotated, offset)
            else:
                self.publish(int(time.time()), "notice",
                             command="Audit records were lost: the log rotated before they were read.")
            offset = 0
        elif offset > stat.st_size:
            self.publish(int(time.time()), "notice",
                         command="Audit records were lost: the log was truncated before they were read.")
            offset = 0
        self.state["inode"] = stat.st_ino
        self.state["offset"] = self._read_from(self.audit_log, offset)
        self.prune()
        self._save_state()

    def prune(self) -> None:
        cutoff = datetime.datetime.now(datetime.UTC).date() - datetime.timedelta(days=self.keep_days)
        for day in self.output_dir.glob("*.jsonl"):
            try:
                if datetime.date.fromisoformat(day.stem) < cutoff:
                    day.unlink()
            except ValueError:
                continue


def load_key_names(path: Path) -> dict[str, str]:
    """keys.tsv: one `SHA256:<fingerprint><TAB><public name>` per line."""
    names = {}
    for line in path.read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            fingerprint, name = line.split("\t", 1)
            names[fingerprint.strip()] = name.strip()
    return names


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--audit-log", type=Path, default=Path("/var/log/audit/audit.log"))
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--state", type=Path, required=True)
    parser.add_argument("--hmac-key", type=Path, required=True)
    parser.add_argument("--keys", type=Path, required=True)
    parser.add_argument("--keep-days", type=int, default=31)
    parser.add_argument("--interval", type=float, default=2.0)
    args = parser.parse_args()

    hmac_key = args.hmac_key.read_bytes().strip()
    if len(hmac_key) < 32:
        raise SystemExit(f"{args.hmac_key} must hold at least 32 bytes")
    shipper = Shipper(args.audit_log, args.output_dir, args.state, hmac_key,
                      load_key_names(args.keys), args.keep_days)
    shipper.check_boot(Path("/proc/sys/kernel/random/boot_id").read_text().strip())
    while True:
        shipper.poll()
        time.sleep(args.interval)


if __name__ == "__main__":
    main()
