# Public server command log

Every command run on the production server is published on the website at
`/server-commands`, so players can see what staff and agents do on the machine.
This covers the server's shell (all accounts: `root`, `linuxuser`, `durissbs`),
not commands typed in the game.

## How it works

1. **auditd** records each program started inside a login session
   (`deploy/audit/duris-commands.rules`). A login session is an SSH connection,
   a console login or a cron job; `su` and `sudo` keep the original login, so a
   command run as root still names who logged in. Services started by systemd
   (the MUD, the website, backups, timers) are not login sessions and are not
   recorded. The rules are locked (`-e 2`): changing or removing them needs a
   reboot, and a reboot appears on the log.
2. **`scripts/command_audit.py`** (`duris-command-audit.service`, running as the
   website account) follows `/var/log/audit/audit.log` every two seconds and
   appends entries to `~/.local/share/duris-audit/log/YYYY-MM-DD.jsonl` (UTC).
3. **The website** reads those files and shows them publicly
   (DurisWeb `SERVER_COMMAND_LOG_DIR`).

### What is published

| Kind | When |
|------|------|
| `login` | Someone logged in. Names the account and the SSH key, by the names in `keys.tsv`. A login with no SSH key (cron, console) says so. |
| `command` | A command someone ran: the text of a one-shot `ssh host 'command'`, each line typed at an interactive shell (including a root shell from `sudo -i`), an `scp` or `sftp` transfer. The programs a command starts in turn (the compiler under `make`, the lines of a script) are not listed. Shell built-ins such as `cd` and `echo` start no program and do not appear. |
| `notice` | The server booted, or audit records were lost before they were read. |

Each entry has the account that logged in (`account`), the SSH key name
(`key`), the account the command ran as (`user`, for example `root` after
`sudo`), the working directory, and the time. IP addresses are never published.

### Secrets

Before publishing, secrets are replaced with `[secret:<tag>]`, where the tag is
an HMAC-SHA256 of the secret under the key in `~/.config/duris-audit/hmac.key`.
The same secret always gets the same tag, so reuse is visible, but without the
key a tag can be neither reversed nor confirmed by guessing. Recognised:
`mysql -p…`, `--password`/`--token`/`--secret`/`--api-key` options,
`…PASSWORD=`/`…TOKEN=`/`…SECRET=`/`…KEY=` assignments, `Authorization`/`Cookie`
headers, passwords in URLs, `echo … | sudo -S`, private key blocks, GitHub,
Slack, AWS, OpenAI-style and JWT tokens, and any other run of 32 or more mixed
letters and digits (this includes 40-character Git commit hashes).

A secret that matches none of these, such as a short password passed as a plain
argument, is published as typed. Pass secrets through files or environment
files rather than on the command line. If one leaks, rotate it: the entry is
already public and is part of the hash chain.

### Hash chain

Every entry carries `prev` (the previous entry's hash) and `hash`, the SHA-256
of the entry's canonical JSON (keys sorted, no spaces, `hash` itself left out).
The website checks the chain and shows whether it holds. Removing or editing an
entry breaks the chain, and the boot notice shows any reboot that unlocked the
rules. The account running the website could still rewrite the files and
recompute every hash. The chain shows that kind of rewrite only to someone who
kept an earlier hash, so the log is tamper-evident, not tamper-proof.

Day files older than 31 days are deleted. The oldest remaining entry's `prev`
then points to a deleted entry; the website treats it as the start of the chain.

## Setup

Run once as root from the production checkout, after merging:

```bash
sudo ~/duris/deploy/audit/setup-command-audit.sh durissbs
```

It installs auditd, sets `log_group = adm` and keeps up to 10 × 50 MB of audit
log, loads the rules, creates `~/.config/duris-audit/hmac.key` and `keys.tsv`
(fingerprints and names of every key in the accounts' `authorized_keys`, named
by the key comment), and installs and starts `duris-command-audit.service`. It
does not change the SSH server's configuration. Running it again keeps the
existing secret key and key names; once the rules are locked it leaves loading
them to the next reboot.

To rename a key on the public log, edit `keys.tsv` and run
`sudo systemctl restart duris-command-audit`. A key not in the file shows as
`unlisted key`. After updating `scripts/command_audit.py`, restart the service
the same way.

## Checks

```bash
systemctl status duris-command-audit
sudo auditctl -l            # the duris_cmd rules
sudo auditctl -s | grep enabled   # 2 = locked
tail -n 3 ~/.local/share/duris-audit/log/$(date -u +%F).jsonl
```

Tests: `python3 tests/async/test_command_audit.py`.
