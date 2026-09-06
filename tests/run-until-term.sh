#!/bin/sh
# Starts an application, waits until it handles SIGTERM - SDL's handler, which asks it to close as the end
# of a desktop session does - lets it run, then sends it one: it must end by itself, with status 0.
#
#   run-until-term.sh <executable> [seconds it runs]
set -u
"$1" &
pid=$!

# Still running: not ended, nor a zombie waiting to be reaped.
running() {
	if [ -r "/proc/$pid/status" ]; then
		grep -q '^State:[[:space:]]*[^Z]' "/proc/$pid/status" 2>/dev/null
	else
		state=$(ps -o state= -p "$pid" 2>/dev/null | tr -d '[:space:]')
		[ -n "$state" ] && [ "${state#Z}" = "$state" ]
	fi
}

# SIGTERM, signal 15, is bit 14 of the mask of signals the process has a handler for on Linux.
# On macOS/BSD without /proc, allow the process a brief startup window before sending SIGTERM.
handles_term() {
	if [ -r "/proc/$pid/status" ]; then
		mask=$(sed -n 's/^SigCgt:[[:space:]]*//p' "/proc/$pid/status" 2>/dev/null)
		[ -n "$mask" ] && [ $((0x$mask & 0x4000)) -ne 0 ]
	else
		[ "$tries" -ge 5 ]
	fi
}

fail() {
	kill -KILL "$pid" 2>/dev/null
	wait "$pid"
	echo "$1: $2" >&2
	exit 1
}

tries=0
while running && ! handles_term; do
	[ "$tries" -lt 600 ] || fail "$1" "never handled SIGTERM"
	tries=$((tries + 1))
	sleep 0.1
done
running || fail "$1" "ended before it handled SIGTERM"

sleep "${2:-2}"
kill -TERM "$pid"
tries=0
while running; do
	[ "$tries" -lt 100 ] || fail "$1" "did not end on SIGTERM"
	tries=$((tries + 1))
	sleep 0.1
done
wait "$pid"
