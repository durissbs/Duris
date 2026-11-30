#!/bin/bash
# Root setup for the public server command log. Safe to run again.
#
#   sudo ~/duris/deploy/audit/setup-command-audit.sh durissbs
#
# Installs auditd with the rules in duris-commands.rules, lets the adm group
# read the audit log, creates the publisher's secret key and SSH key names, and
# installs and starts duris-command-audit.service as <account>. See
# docs/operations/SERVER_COMMAND_AUDIT.md.
set -euo pipefail

account=${1:?usage: sudo $0 <account that runs the website>}
[[ $(id -u) -eq 0 ]] || { echo "run with sudo" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
home=$(getent passwd "$account" | cut -d: -f6)
[[ -n $home ]] || { echo "no such account: $account" >&2; exit 1; }
config=$home/.config/duris-audit

DEBIAN_FRONTEND=noninteractive apt-get install --yes auditd

# The publisher reads the log through the adm group; keep up to 500 MB of it.
sed -i -E \
    -e 's/^#?[[:space:]]*log_group[[:space:]]*=.*/log_group = adm/' \
    -e 's/^#?[[:space:]]*max_log_file[[:space:]]*=.*/max_log_file = 50/' \
    -e 's/^#?[[:space:]]*num_logs[[:space:]]*=.*/num_logs = 10/' \
    -e 's/^#?[[:space:]]*max_log_file_action[[:space:]]*=.*/max_log_file_action = ROTATE/' \
    /etc/audit/auditd.conf
chgrp adm /var/log/audit
chmod 0750 /var/log/audit
install -m 0640 "$here/duris-commands.rules" /etc/audit/rules.d/99-duris-commands.rules
auditctl --signal reload
auditctl --signal rotate # start a file owned by the new log group
if auditctl -s | grep -q '^enabled 2'; then
    echo "Audit rules are locked until the next reboot; the installed rules load then."
else
    augenrules --load
fi

# The secret for the [secret:...] tags, and public names for the SSH keys
# that can log in. Edit keys.tsv to rename a key; existing files are kept.
install -d -m 0700 -o "$account" -g "$account" "$config"
if [[ ! -s $config/hmac.key ]]; then
    head -c 32 /dev/urandom | base64 >"$config/hmac.key"
fi
if [[ ! -s $config/keys.tsv ]]; then
    {
        echo "# SHA256 fingerprint<TAB>name shown on the public log"
        for keys in /root/.ssh/authorized_keys /home/*/.ssh/authorized_keys; do
            [[ -f $keys ]] || continue
            # "256 SHA256:... comment (ED25519)": the name is the comment before any @host.
            ssh-keygen -lf "$keys" | awk '{
                name = ""
                for (i = 3; i < NF; i++) name = name (name ? " " : "") $i
                sub(/@.*/, "", name)
                printf "%s\t%s\n", $2, (name ? name : "unnamed key")
            }'
        done
    } >"$config/keys.tsv"
fi
chown "$account:$account" "$config/hmac.key" "$config/keys.tsv"
chmod 0600 "$config/hmac.key" "$config/keys.tsv"

sed -e "s|@DURIS_USER@|$account|g" -e "s|@DURIS_HOME@|$home|g" -e "s|@DURIS_ROOT@|$root|g" \
    "$root/deploy/systemd/duris-command-audit.service.in" >/etc/systemd/system/duris-command-audit.service
systemctl daemon-reload
systemctl enable duris-command-audit.service
systemctl restart duris-command-audit.service

echo "Key names on the public log ($config/keys.tsv):"
grep -v '^#' "$config/keys.tsv"
