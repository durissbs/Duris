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
2. **`duris-command-audit.service`** runs a root-owned copy of
   `scripts/command_audit.py` (`/usr/local/lib/duris-audit/`) as the
   `duris-audit` system user. It follows `/var/log/audit/audit.log` every two
   seconds and appends entries to `/var/lib/duris-audit/public/YYYY-MM-DD.jsonl`.
   Only `duris-audit` can read the raw audit log (`log_group = duris-audit`),
   write the published files, or signal the process.
3. **The website** reads those files and shows them publicly
   (DurisWeb `SERVER_COMMAND_LOG_DIR=/var/lib/duris-audit/public`).

### What is published

| Kind | When |
|------|------|
| `login` | Someone logged in. Names the account and the SSH key: its name from `keys.tsv` (the key's comment, such as `adamr@DESKTOP-VB19AB9`; the AI agent's `aibot` key is shown as `Claude AI agent (aibot)`) and its short fingerprint, for example `adamr@DESKTOP-VB19AB9 · SHA256:Ab3dE9xK`. The fingerprint ties every entry to one key even if names change or repeat; a key missing from `keys.tsv` shows as `unlisted key · SHA256:…`. A login with no SSH key (cron, console) says so. |
| `command` | A command someone ran: the text of a one-shot `ssh host 'command'`, each line typed at an interactive shell (including a root shell from `sudo -i`), each command a shell script runs (including scripts started by those), an `exec` typed at a prompt or written in a script, an `scp` or `sftp` transfer. |
| `notice` | The server booted, auditd stopped or started again, or audit records were lost before they were read (including incomplete events that had to be skipped). |

Each entry has the account that logged in (`account`), the SSH key name
(`key`), the account the command ran as (`user`, for example `root` after
`sudo`), the working directory, and the time the command ran. IP addresses are
never published.

**Services and the login banner:** the systemd user manager that runs the
MUD, the website and their timers has a login session of its own, which every
service inherits. In that session only commands typed into an interactive
shell are published, labelled `systemd services (<account>)`: this covers the
website's admin terminal, while the scripts timers run all day are left out.
Ubuntu's login banner (the `/etc/update-motd.d` scripts sshd runs as root in
every login) is part of logging in and is not published. A command from a
session whose login was not recorded (one opened before the log started) shows
`unknown key (login not recorded)`.

**Not published:** what programs other than shells start (the compiler under
`make`, a Python program's subprocesses), what is typed inside an interactive
program such as `mysql` or `python3`, shell built-ins that start no program
(`cd`, `echo`), and the contents of files copied with `scp`/`sftp`. SSH
forwarding is turned off by the setup (see below), so a tunnel cannot be used
to reach the database or other local services unseen.

### Secrets

Before publishing, secrets are replaced with `[secret:<tag>]`, where the tag is
an HMAC-SHA256 of the secret under the key in
`/var/lib/duris-audit/private/hmac.key`. The same secret always gets the same
tag, so reuse is visible, but without the key a tag can be neither reversed
nor confirmed by guessing. Recognised:

- passwords on database and tool command lines: `mysql -p…` (quoted or not), `MYSQL_PWD=`, `sshpass -p`, `redis-cli -a`, `curl -u`/`wget --user user:…`, `htpasswd -b`, `echo … | sudo -S`, `echo user:… | chpasswd`
- `--password`/`--token`/`--secret`/`--api-key`/`--auth` options
- `…PASSWORD=`/`…PWD=`/`…TOKEN=`/`…SECRET=`/`…KEY=` assignments
- `"password": "…"`/`password = '…'` in JSON, YAML or code
- `Authorization`/`Cookie`/`X-Api-Key`/`X-Auth-Key` headers and passwords in URLs
- private key blocks, and GitHub, Slack, AWS, OpenAI-style, Discord and JWT tokens
- any other run of 32 or more mixed letters and digits (this includes 40-character Git commit hashes)

Commands longer than 4000 characters are cut before redaction, and the cut
token is dropped. A secret that matches none of these, such as a short
password passed as a plain argument, is published as typed. Pass secrets
through files or environment files rather than on the command line. If one
leaks, rotate it: the entry is already public and is part of the hash chain.

### Hash chain

Every entry carries `seq`, `prev` (the previous entry's hash) and `hash`, the
SHA-256 of the entry's canonical JSON (keys sorted, no spaces, `hash` itself
left out). Entries are written to the file of the UTC day they are written,
and never to an older file than the last one, so the files are a single chain
in order. The website checks it and shows whether it holds. Removing or
editing an entry breaks the chain; deleting whole days that are newer than the
31-day retention is reported as missing days.

Only root can rewrite the published files. The chain cannot show a rewrite by
root, or the removal of the very newest entries; the website shows the chain
head (`seq` and `hash`) so anyone who records it can detect that later.

Day files older than 31 days are deleted. The oldest remaining entry's `prev`
then points to a deleted entry; the website accepts that only for a day at the
edge of the retention window.

## Setup

Run as root from the production checkout, after merging, and again after any
change to `scripts/command_audit.py`:

```bash
sudo ~/duris/deploy/audit/setup-command-audit.sh
```

It installs auditd, creates the `duris-audit` system user, sets
`log_group = duris-audit`, keeps up to 10 × 50 MB of audit log and on a full
disk drops the oldest audit files instead of stopping, and loads the rules. It
creates `/var/lib/duris-audit/private/hmac.key` and `keys.tsv` (fingerprints
and names of every key in the accounts' `authorized_keys`, named by the full key
comment, with `aibot` shown as `Claude AI agent (aibot)`), installs the root-owned publisher and its unit, and starts it.

It also installs `/etc/ssh/sshd_config.d/10-duris-no-forwarding.conf`
(`AllowTcpForwarding no`, `AllowStreamLocalForwarding no`, `PermitTunnel no`),
checks it with `sshd -t` and reloads sshd; open sessions stay connected. Tools
that need forwarding, such as VS Code Remote-SSH, stop working. To keep
forwarding, accepting that tunnels are not logged, run the setup with
`--allow-forwarding`.

Running it again keeps the existing secret key and key names; once the rules
are locked it leaves loading them to the next reboot.

To rename a key on the public log, edit
`/var/lib/duris-audit/private/keys.tsv` as root and run
`sudo systemctl restart duris-command-audit`. A key not in the file shows as
`unlisted key`.

## Checks

```bash
systemctl status duris-command-audit
sudo auditctl -l                  # the duris_cmd rules
sudo auditctl -s | grep enabled   # 2 = locked
tail -n 3 /var/lib/duris-audit/public/$(date -u +%F).jsonl
```

Tests: `python3 tests/async/test_command_audit.py`.
