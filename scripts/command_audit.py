#!/usr/bin/env python3
"""Publish the commands people run on this server as a hash-chained log.

auditd records every program started inside a login session (the rules are in
deploy/audit/duris-commands.rules). This script follows the audit log and
appends one JSON line per published entry to <output-dir>/YYYY-MM-DD.jsonl.
The website shows those files publicly.

Kinds of entry:

  login    someone logged in: the account, and the name of the SSH key used
  command  a command a person or agent ran: a one-shot `ssh host 'cmd'`, a
           line typed at an interactive shell, a line of a shell script
           (including one started by those), an `exec`, an scp or sftp
           transfer. What other programs start in turn (the compiler under
           make, a Python program's subprocesses) is not published.
  notice   the server booted, auditd stopped or started, or audit records
           were lost before being read

Two kinds of session activity are left out on purpose. Ubuntu's login banner
(the /etc/update-motd.d scripts sshd runs as root in every login) is part of
logging in. A systemd user manager has a session of its own that its services
and timers inherit; there only commands typed into an interactive shell (such
as the website's admin terminal) are published, labelled `systemd services`.

Secrets in commands are replaced with [secret:<tag>]. The tag is a keyed hash
(HMAC-SHA256 with the key in --hmac-key): the same secret always gets the same
tag, and without the key a tag can be neither reversed nor confirmed by
guessing.

Each entry holds `prev`, the hash of the entry before it, and `hash`, the
SHA-256 of its own canonical JSON (sorted keys, no spaces, `hash` left out).
Editing or removing an entry breaks the chain. Entries go into the file of the
UTC day they are written (never an earlier file than the last one written), so
files are always appended in chain order. Day files older than --keep-days are
deleted.

deploy/audit/setup-command-audit.sh installs a root-owned copy of this script
and runs it as the duris-audit system user, so the accounts being audited can
neither change it nor rewrite what it has published.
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
# Redaction looks this far past MAX_COMMAND so a secret cut by truncation is still caught.
REDACT_MARGIN = 512
GENESIS = "0" * 64

# What a process is, which decides whether the programs it starts are published.
INTERACTIVE = "interactive"  # a shell reading commands from a person
SHELL_C = "shell -c"  # a shell running one command string, already shown as text
SCRIPT = "script"  # a shell running a script file
OTHER = "other"

RECORD = re.compile(r"type=(\w+) msg=audit\((\d+)\.\d+:(\d+)\): ?(.*)")
FIELD = re.compile(r'([\w\[\]-]+)=("[^"]*"|\S+)')
ACCEPTED = re.compile(r"Accepted (\w+) for \S+ from \S+ port \d+ ssh2(?:: \S+ (SHA256:\S+))?")

# (pattern, group holding the secret). Group 0 hashes the whole match.
# Quantifiers are bounded so no pattern can backtrack quadratically.
NOT_TAGGED = r"(?!\[secret:)"
VALUE = NOT_TAGGED + r"([^\s\"']{1,512})"
NAMES = r"(?:pass(?:word|wd)?|pwd|secret|token|api[-_]?key|private[-_]?key|credentials?|auth)"
SECRET_PATTERNS = [
    (re.compile(r"-----BEGIN [A-Z ]{0,40}PRIVATE KEY-----.{0,20000}?-----END [A-Z ]{0,40}PRIVATE KEY-----", re.S), 0),
    (
        re.compile(
            r"\b(?:gh[pousr]_[A-Za-z0-9]{20,255}|github_pat_\w{20,255}|xox[abprs]-[\w-]{10,255}"
            r"|AKIA[0-9A-Z]{16}|sk-[\w-]{20,255}|eyJ[\w-]{1,4096}\.[\w-]{1,4096}\.[\w-]{1,4096}"
            r"|[MN][\w-]{23,25}\.[\w-]{6}\.[\w-]{27,40})"
        ),
        0,
    ),
    # scheme://user:password@host
    (re.compile(r"://[^/\s:@]{1,256}:" + NOT_TAGGED + r"([^@\s/]{1,512})@"), 1),
    (
        re.compile(
            r"(?i)\b(?:authorization|proxy-authorization|x-api-key|x-auth-key|x-auth-token|cookie):\s{0,8}"
            r"(?:bearer\s{1,8}|basic\s{1,8}|token\s{1,8})?" + VALUE
        ),
        1,
    ),
    # mysql -pSECRET, -p'SECRET'
    (
        re.compile(
            r"\b(?:mysql|mariadb|mysqldump|mariadb-dump|mysqladmin|mariadb-admin)\b"
            r"[^|;&\n]{0,512}?\s-p(?!\s)([\"']?)" + VALUE + r"\1"
        ),
        2,
    ),
    # curl -u user:SECRET, wget --user=user:SECRET
    (re.compile(r"(?<!\S)(?:-u|--user)(?:\s{1,8}|=)([\"']?)[^\s:\"']{1,256}:" + VALUE + r"\1"), 2),
    (re.compile(r"\bsshpass\b[^|;&\n]{0,512}?\s-p\s{0,8}([\"']?)" + VALUE + r"\1"), 2),
    (re.compile(r"\bredis-cli\b[^|;&\n]{0,512}?\s-a\s{1,8}([\"']?)" + VALUE + r"\1"), 2),
    # echo SECRET | sudo -S, echo user:SECRET | chpasswd
    (
        re.compile(r"\b(?:echo|printf)\s{1,8}([\"']?)" + VALUE + r"\1\s{0,8}\|\s{0,8}sudo\s{1,8}(?:-\w{1,8}\s{1,8}){0,8}-S\b"),
        2,
    ),
    (
        re.compile(
            r"\b(?:echo|printf)\s{1,8}([\"']?)[\w.-]{1,64}:" + NOT_TAGGED + r"([^\s\"':]{1,512})\1"
            r"\s{0,8}\|\s{0,8}(?:sudo\s{1,8}(?:-\w{1,8}\s{1,8}){0,8})?chpasswd\b"
        ),
        2,
    ),
    # htpasswd -b file user SECRET
    (
        re.compile(
            r"\bhtpasswd\s{1,8}(?=(?:-\w{1,8}\s{1,8}){0,8}?-\w{0,8}b)(?:-\w{1,8}\s{1,8}){1,8}"
            r"\S{1,512}\s{1,8}\S{1,256}\s{1,8}([\"']?)" + VALUE + r"\1"
        ),
        2,
    ),
    # --password=SECRET, --token SECRET
    (
        re.compile(
            r"(?i)(?<![\w-])--?[\w-]{0,64}" + NAMES + r"[\w-]{0,64}[= ]([\"']?)" + VALUE + r"\1"
        ),
        2,
    ),
    # DB_PASSWORD=SECRET, MYSQL_PWD=SECRET
    (re.compile(r"(?i)\b[A-Z0-9_]{0,64}" + NAMES + r"[A-Z0-9_]{0,64}=([\"']?)" + VALUE + r"\1"), 2),
    # "password": "SECRET", password: 'SECRET', password = "SECRET"
    (
        re.compile(
            r"(?i)[\"']?\b[\w-]{0,64}" + NAMES + r"[\w-]{0,64}[\"']?\s{0,8}[:=]\s{0,8}([\"'])"
            + NOT_TAGGED + r"([^\"'\n]{1,512})\1"
        ),
        2,
    ),
    # Anything else that looks like a generated key: 32+ letters and digits, mixed.
    (re.compile(r"(?<![A-Za-z0-9+=])(?=[A-Za-z0-9+=]{0,4096}[0-9])(?=[A-Za-z0-9+=]{0,4096}[A-Za-z])[A-Za-z0-9+=]{32,4096}"), 0),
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
    """Cut to MAX_COMMAND, redact, and remove control characters other than newline and tab.

    Cutting first bounds the work, whatever the length of the command. The
    last, possibly partial, token of a cut command is dropped so no fragment
    of a secret that crossed the cut is shown.
    """
    truncated = len(text) > MAX_COMMAND
    if truncated:
        text = text[: MAX_COMMAND + REDACT_MARGIN]
    text = redact(text, key)
    text = re.sub(r"[\x00-\x08\x0b-\x1f\x7f]", "?", text)
    if truncated:
        text = re.sub(r"\S*$", "", text[:MAX_COMMAND]) + "…[truncated]"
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


def shell_kind(exe: str, argv: list[str]) -> tuple[str, str]:
    """(kind, command string for SHELL_C) of a program started with argv."""
    if os.path.basename(exe) not in SHELLS:
        return OTHER, ""
    has_c = False
    for arg in argv[1:]:
        if arg == "--":
            continue
        if arg.startswith("-") or arg.startswith("+"):
            has_c = has_c or (arg.startswith("-") and not arg.startswith("--") and "c" in arg[1:])
            continue
        return (SHELL_C, arg) if has_c else (SCRIPT, "")
    return (SHELL_C, "") if has_c else (INTERACTIVE, "")


def command_text(kind: str, shell_command: str, argv: list[str]) -> str:
    """`bash -c 'cmd'` (or -lc, -ec) is shown as cmd; anything else as its quoted argument list."""
    return shell_command if kind == SHELL_C and shell_command else shlex.join(argv)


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


def scan_processes() -> tuple[bool, dict[int, str]]:
    """(whether auditd runs, audit session -> account for each systemd user manager).

    Ubuntu's auditd writes no pid file, so look for the process. A user
    manager (`systemd --user`) gets a login session from PAM, and every user
    service and timer it runs inherits that session.
    """
    running, managers = False, {}
    for process in Path("/proc").glob("[0-9]*"):
        try:
            comm = (process / "comm").read_text().strip()
            if comm == "auditd":
                running = True
            elif comm == "systemd" and b"--user" in (process / "cmdline").read_bytes():
                session = int((process / "sessionid").read_text())
                if session != UNSET_ID:
                    managers[session] = user_name(int((process / "loginuid").read_text()))
        except (OSError, ValueError):
            continue
    return running, managers


def entry_hash(entry: dict) -> str:
    body = {k: v for k, v in entry.items() if k != "hash"}
    canonical = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(canonical.encode()).hexdigest()


class Shipper:
    def __init__(self, audit_log: Path, output_dir: Path, state_path: Path,
                 hmac_key: bytes, key_names: dict[str, str], keep_days: int,
                 login_method=ssh_login_method, scan=scan_processes):
        self.audit_log = audit_log
        self.output_dir = output_dir
        self.state_path = state_path
        self.hmac_key = hmac_key
        self.key_names = key_names
        self.keep_days = keep_days
        self.login_method = login_method
        self.scan = scan
        # Audit sessions of systemd user managers: services and timers, not logins.
        self.services: dict[int, str] = {}
        # Logins whose banner is running: from pam_motd's start until the
        # user's own first process (pam_motd runs before the session starts).
        self.banner_sessions: set[int] = set()
        self.state = self._load_state()
        self.seq, self.last_hash, self.last_day = self._chain_tail()
        # serial -> (byte offset of its first line in the current log, or None
        # when it started in a rotated file; its records so far)
        self.pending: dict[int, tuple[int | None, list[tuple[str, dict[str, str]]]]] = {}
        # Events already published whose lines lie after the saved offset: on a
        # restart they are read again and must not be published twice.
        self.skip: set[int] = set(self.state["skip"])
        self.handled: list[tuple[int, int]] = []  # (start offset, serial) during one read
        # (session, pid) -> (kind of the program that process last ran, whether
        # it belongs to the login banner). Not saved: after a restart, commands
        # already running count as new.
        self.procs: dict[tuple[int, int], tuple[str, bool]] = {}

    def _load_state(self) -> dict:
        state = {"inode": None, "offset": 0, "boot_id": None, "sessions": {}, "skip": [], "auditd": True}
        try:
            state.update(json.loads(self.state_path.read_text()))
        except FileNotFoundError:
            pass
        return state

    def _save_state(self) -> None:
        self.state_path.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.state_path.with_suffix(".tmp")
        temporary.write_text(json.dumps(self.state))
        os.replace(temporary, self.state_path)

    def _chain_tail(self) -> tuple[int, str, str]:
        """Files are written in chain order, so the newest file's last line is the last entry."""
        days = sorted(self.output_dir.glob("*.jsonl"))
        for day in reversed(days):
            lines = day.read_text().splitlines()
            if lines:
                last = json.loads(lines[-1])
                return last["seq"], last["hash"], days[-1].stem
        return 0, GENESIS, days[-1].stem if days else ""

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
        # The day it is written, and never a file older than the last one written,
        # even when the clock steps back.
        today = datetime.datetime.now(datetime.UTC).strftime("%Y-%m-%d")
        self.last_day = max(today, self.last_day)
        self.output_dir.mkdir(parents=True, exist_ok=True)
        with open(self.output_dir / f"{self.last_day}.jsonl", "a", encoding="utf-8") as day:
            day.write(json.dumps(entry, ensure_ascii=False) + "\n")

    def notice(self, text: str) -> None:
        self.publish(int(time.time()), "notice", command=text)

    def forget_sessions(self) -> None:
        """Audit session ids restart after a boot; a missed login must show as unknown."""
        self.state["sessions"] = {}

    def handle_login(self, when: int, fields: dict[str, str]) -> None:
        auid, session = int(fields.get("auid", UNSET_ID)), int(fields.get("ses", UNSET_ID))
        if auid == UNSET_ID or session == UNSET_ID or fields.get("res") != "1":
            return
        method, fingerprint = self.login_method(int(fields["pid"]), when)
        if method == "publickey":
            # The short fingerprint ties the entry to one key, whatever its name.
            key = f"{self.key_names.get(fingerprint, 'unlisted key')} · {fingerprint[:15]}"
        elif method:
            key = method
        else:
            key = "no SSH login (cron or console)"
        self.state["sessions"][str(session)] = key
        if len(self.state["sessions"]) > 500:
            for name in sorted(self.state["sessions"], key=int)[:-500]:
                del self.state["sessions"][name]
        self.publish(when, "login", account=user_name(auid), key=key, session=session)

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
        kind, shell_command = shell_kind(exe, argv)

        previous = self.procs.get((session, pid))
        parent = self.procs.get((session, ppid))
        uid, auid = int(syscall["uid"]), int(syscall["auid"])
        # Ubuntu's login banner: sshd's PAM session runs /etc/update-motd.d as
        # root inside every login. It is part of logging in, not the user's doing.
        # Its scripts' $(a | b) pipelines run in forked subshells the log never
        # sees, so during the banner a root process without a logged parent is
        # part of it too.
        unlogged_root = previous is None and parent is None and uid == 0 and auid != 0
        if unlogged_root and any("/etc/update-motd.d" in arg for arg in argv):
            self.banner_sessions.add(session)
            if len(self.banner_sessions) > 1000:
                self.banner_sessions.clear()
        banner = (previous or parent or (OTHER, False))[1] or (
            unlogged_root and session in self.banner_sessions
        )
        if uid == auid:
            self.banner_sessions.discard(session)
        self.procs[(session, pid)] = (kind, banner)
        if len(self.procs) > 200_000:
            for old in list(self.procs)[:100_000]:
                del self.procs[old]
        if previous is not None:
            # The process ran exec. `bash -c 'ls'` becoming ls was already shown
            # as text; `exec cmd` typed at a prompt or written in a script was not.
            started_by = previous[0]
            publish = started_by in (INTERACTIVE, SCRIPT)
        else:
            # What sshd or cron started (no logged parent), and what an
            # interactive shell or a script started.
            started_by = parent[0] if parent else None
            publish = started_by in (None, INTERACTIVE, SCRIPT)
        service_account = self.services.get(session)
        if service_account is not None:
            # Services and timers run their scripts all day; publish only what
            # someone types into a shell there, such as the website's admin terminal.
            publish = started_by == INTERACTIVE
        if banner or not publish:
            return
        if service_account is not None:
            key = f"systemd services ({service_account})"
        else:
            key = self.state["sessions"].get(str(session), "unknown key (login not recorded)")
        self.publish(
            when, "command", account=user_name(int(syscall["auid"])),
            key=key,
            user=user_name(int(syscall["uid"])), cwd=clean(cwd, self.hmac_key),
            command=clean(command_text(kind, shell_command, argv), self.hmac_key), session=session,
        )

    def read_line(self, line: str, start: int | None) -> None:
        record = parse_record(line)
        if record is None:
            return
        record_type, serial, when, fields = record
        if record_type == "LOGIN":
            self._finish(serial, start, lambda: self.handle_login(when, fields))
        elif record_type == "EOE" or (record_type == "PROCTITLE" and serial in self.pending):
            # auditd's log files carry no EOE record; PROCTITLE is the last
            # record of every syscall event. EOE is honoured where it appears.
            first, records = self.pending.pop(serial, (start, []))
            self._finish(serial, first, lambda: self.handle_exec(when, records))
        elif record_type in ("SYSCALL", "EXECVE", "CWD"):
            self.pending.setdefault(serial, (start, []))[1].append((record_type, fields))

    def _finish(self, serial: int, start: int | None, handle) -> None:
        if serial not in self.skip:
            handle()
        if start is not None:
            self.handled.append((start, serial))

    def _read_from(self, path: Path, offset: int, resumable: bool) -> int:
        """Process complete lines from offset; return the offset to resume from.

        That is the first line of the oldest event still waiting for its last
        record, so an event cut by a restart is read whole again.
        """
        with open(path, "rb") as log:
            log.seek(offset)
            data = log.read()
        complete = data[: data.rfind(b"\n") + 1]
        self.handled = []
        position = offset
        for raw in complete.splitlines(keepends=True):
            self.read_line(raw.decode("utf-8", "replace"), position if resumable else None)
            position += len(raw)
        if len(self.pending) > 1000:
            dropped = sorted(self.pending)[:-1000]
            for serial in dropped:
                del self.pending[serial]
            self.notice(f"Audit records were lost: {len(dropped)} incomplete events were skipped.")
        starts = [start for start, _ in self.pending.values() if start is not None]
        resume = min(starts, default=offset + len(complete))
        # Everything finished after `resume` is read again next time; skip it then.
        self.skip = {serial for start, serial in self.handled if start >= resume}
        return resume

    def check_boot(self, boot_id: str) -> None:
        if self.state["boot_id"] != boot_id:
            if self.state["boot_id"] is not None:
                self.forget_sessions()
                self.notice("The server booted.")
            self.state["boot_id"] = boot_id

    def check_processes(self) -> None:
        running, self.services = self.scan()
        if running != self.state["auditd"]:
            self.notice("auditd is running again: commands are recorded." if running
                        else "auditd is not running: commands are not being recorded.")
            self.state["auditd"] = running

    def lost(self, why: str) -> None:
        self.forget_sessions()
        self.pending.clear()
        self.skip.clear()
        self.notice(f"Audit records were lost: {why}")

    def poll(self) -> None:
        self.check_processes()
        stat = self.audit_log.stat()
        inode, offset = self.state["inode"], self.state["offset"]
        if inode is not None and inode != stat.st_ino:
            # auditd rotated the log: finish the old file under its new name first.
            rotated = next(
                (p for p in self.audit_log.parent.glob(self.audit_log.name + ".*") if p.stat().st_ino == inode),
                None,
            )
            if rotated:
                self._read_from(rotated, offset, resumable=False)
                self.skip.clear()
            else:
                self.lost("the log rotated before they were read.")
            offset = 0
        elif offset > stat.st_size:
            self.lost("the log was truncated before they were read.")
            offset = 0
        self.state["inode"] = stat.st_ino
        self.state["offset"] = self._read_from(self.audit_log, offset, resumable=True)
        self.state["skip"] = sorted(self.skip)[-1000:]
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
    # Drain what was recorded before this start first, so the boot notice
    # follows the entries from before the boot in the chain.
    shipper.poll()
    shipper.check_boot(Path("/proc/sys/kernel/random/boot_id").read_text().strip())
    while True:
        shipper.poll()
        time.sleep(args.interval)


if __name__ == "__main__":
    main()
