#!/bin/bash
# Root setup for the public server command log. Safe to run again; run it again
# after updating scripts/command_audit.py to install the new copy.
#
#   sudo ~/duris/deploy/audit/setup-command-audit.sh [--allow-forwarding]
#
# Installs auditd with the rules in duris-commands.rules, creates the
# duris-audit system user that alone can read the audit log and write the
# published log, installs a root-owned copy of the publisher, turns off SSH
# forwarding (unless --allow-forwarding), and starts duris-command-audit.service.
# See docs/operations/SERVER_COMMAND_AUDIT.md.
set -euo pipefail

allow_forwarding=0
case ${1:-} in
    "") ;;
    --allow-forwarding) allow_forwarding=1 ;;
    *) echo "usage: sudo $0 [--allow-forwarding]" >&2; exit 2 ;;
esac
[[ $(id -u) -eq 0 ]] || { echo "run with sudo" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
state=/var/lib/duris-audit

apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install --yes auditd

id duris-audit >/dev/null 2>&1 ||
    useradd --system --user-group --home-dir "$state" --no-create-home --shell /usr/sbin/nologin duris-audit

# Only duris-audit reads the raw log, which holds every command unredacted.
# Keep up to 500 MB, and on a full disk drop the oldest audit files rather than
# stop recording.
sed -i -E \
    -e 's/^#?[[:space:]]*log_group[[:space:]]*=.*/log_group = duris-audit/' \
    -e 's/^#?[[:space:]]*max_log_file[[:space:]]*=.*/max_log_file = 50/' \
    -e 's/^#?[[:space:]]*num_logs[[:space:]]*=.*/num_logs = 10/' \
    -e 's/^#?[[:space:]]*max_log_file_action[[:space:]]*=.*/max_log_file_action = ROTATE/' \
    -e 's/^#?[[:space:]]*admin_space_left_action[[:space:]]*=.*/admin_space_left_action = ROTATE/' \
    -e 's/^#?[[:space:]]*disk_full_action[[:space:]]*=.*/disk_full_action = ROTATE/' \
    /etc/audit/auditd.conf
chgrp duris-audit /var/log/audit
chmod 0750 /var/log/audit
install -m 0640 "$here/duris-commands.rules" /etc/audit/rules.d/99-duris-commands.rules
auditctl --signal reload
auditctl --signal rotate # start a file owned by the new log group
if auditctl -s | grep -q '^enabled 2'; then
    echo "Audit rules are locked until the next reboot; the installed rules load then."
else
    augenrules --load
fi

# public: the published log, world-readable for the website.
# private: state, the secret for the [secret:...] tags, and the key names.
install -d -m 0755 -o duris-audit -g duris-audit "$state" "$state/public"
install -d -m 0700 -o duris-audit -g duris-audit "$state/private"
if [[ ! -s $state/private/hmac.key ]]; then
    (umask 077 && head -c 32 /dev/urandom | base64 >"$state/private/hmac.key")
fi
# Public names for the SSH keys that can log in. Edit keys.tsv to rename a
# key; an existing file is kept.
if [[ ! -s $state/private/keys.tsv ]]; then
    {
        echo "# SHA256 fingerprint<TAB>name shown on the public log"
        for keys in /root/.ssh/authorized_keys /home/*/.ssh/authorized_keys; do
            [[ -f $keys ]] || continue
            # "256 SHA256:... comment (ED25519)": the name is the whole comment
            # (user@machine identifies the device), and the publisher adds the short
            # fingerprint. The AI agent's key is named for what it is.
            account=$(basename "$(dirname "$(dirname "$keys")")")
            ssh-keygen -lf "$keys" | awk -v account="$account" '{
                name = ""
                for (i = 3; i < NF; i++) name = name (name ? " " : "") $i
                if (name == "aibot") name = "Claude AI agent (aibot)"
                printf "%s\t%s\n", $2, (name ? name : "unnamed key for " account)
            }' || echo "warning: could not read every key in $keys" >&2
        done
    } >"$state/private/keys.tsv"
fi
chown duris-audit:duris-audit "$state/private/hmac.key" "$state/private/keys.tsv"
chmod 0600 "$state/private/hmac.key" "$state/private/keys.tsv"

# A root-owned copy, so the checkout's owner cannot change what runs.
install -D -m 0644 -o root -g root "$root/scripts/command_audit.py" /usr/local/lib/duris-audit/command_audit.py
install -m 0644 -o root -g root "$root/deploy/systemd/duris-command-audit.service" /etc/systemd/system/

dropin=/etc/ssh/sshd_config.d/10-duris-no-forwarding.conf
if ((allow_forwarding)); then
    rm -f "$dropin"
else
    install -m 0644 "$here/10-duris-no-forwarding.conf" "$dropin"
fi
if ! sshd -t; then
    rm -f "$dropin"
    echo "sshd rejected the configuration; forwarding settings left unchanged" >&2
    exit 1
fi
systemctl reload ssh # existing sessions stay open

systemctl daemon-reload
systemctl enable duris-command-audit.service
systemctl restart duris-command-audit.service

echo "Published log: $state/public (set SERVER_COMMAND_LOG_DIR to this in the website's backend/.env)"
echo "Key names on the public log ($state/private/keys.tsv):"
grep -v '^#' "$state/private/keys.tsv"
