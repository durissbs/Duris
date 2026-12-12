#!/usr/bin/env bash
# Schedule or cancel the game's timed reboot from the host, with no staff login.
#
#   scripts/schedule_reboot.sh <minutes> [reason...]   # e.g. 30 Veridian has new code incoming
#   scripts/schedule_reboot.sh cancel
#
# Players see the same countdown and warnings as a staff "shutdown reboot", issued by
# REBOOT_ISSUER (default Veridian). It replaces a pending auto reboot or an earlier
# host countdown, never a countdown a player scheduled, and "cancel" cancels only a host
# countdown. Prints the game's answer; exits 1 if the game refused or did not answer.
set -euo pipefail

cd "$(dirname "$0")/.."
usage() {
	echo "usage: $0 <minutes 1-1440> [reason...] | cancel" >&2
	exit 2
}

case "${1:-}" in
cancel)
	(($# == 1)) || usage
	request="cancel"
	;;
[0-9]*)
	[[ $1 =~ ^[0-9]+$ ]] && (($1 >= 1 && $1 <= 1440)) || usage
	issuer="${REBOOT_ISSUER:-Veridian}"
	[[ $issuer =~ ^[A-Za-z]+$ ]] || usage
	request="reboot $1 $issuer ${*:2}"
	;;
*) usage ;;
esac

# The game process running from this checkout.
pid=
for candidate in $(pgrep -u "$(id -u)" -x dms || true); do
	if [[ $(readlink "/proc/$candidate/cwd" 2>/dev/null) == "$PWD" ]]; then
		pid=$candidate
		break
	fi
done
[[ -n $pid ]] || {
	echo "no running game (dms) found for $PWD" >&2
	exit 1
}

rm -f logs/reboot_request.result
printf '%s\n' "$request" >logs/reboot_request.tmp
mv -f logs/reboot_request.tmp logs/reboot_request
kill -s RTMIN+1 "$pid"

for _ in $(seq 1 100); do
	if [[ -f logs/reboot_request.result ]]; then
		result=$(<logs/reboot_request.result)
		echo "$result"
		[[ $result == scheduled* || $result == cancelled ]]
		exit
	fi
	sleep 0.1
done
echo "the game did not answer within 10 seconds" >&2
exit 1
