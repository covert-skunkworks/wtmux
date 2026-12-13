#!/bin/sh
# smoke3.sh -- regression tests for window replacement, run-shell, pane exit,
# respawn edge cases and restoring programs typed into a shell.
#
#   sh tests/smoke3.sh           run from the project root after `make`
#
# Output goes to build/smoke3.log.  Uses its own socket and build/home3t.

W=./build/wtmux.exe
L="-L smoke3"
OUT=build/smoke3.log
WROOT="$(pwd -W 2>/dev/null || pwd)"   # this checkout, as Windows programs name it
WTMUX_HOME="$WROOT/build/home3t"
WTMUX_DEBUG_LOG="$WTMUX_HOME/debug.log"
export WTMUX_HOME WTMUX_DEBUG_LOG

mkdir -p build/home3t
: > "$OUT"
rm -f build/home3t/debug.log build/home3t/sessions.wtmux

step() {
	echo "### $*" >> "$OUT"
	timeout 20 "$W" $L "$@" >> "$OUT" 2>&1
	echo "### rc=$?" >> "$OUT"
}

# move-window -k into a session whose only window is replaced.
step new-session -d -s a -S cmd
step new-window -d -t a -S cmd -n moved
step new-session -d -s b -S cmd
step move-window -k -s a:1 -t b:0
step list-windows -a -F "#{session_name}:#{window_index} #{window_name}"

# new-window -k replacing the only window of a session.
step new-session -d -s c -S cmd
step new-window -k -t c:0 -S cmd -n replaced
step list-windows -t c -F "#{window_index} #{window_name}"

# run-shell must return (and the server stay responsive) despite a slow command.
start=$(date +%s)
step run-shell "ping -n 30 127.0.0.1 > nul"
echo "### run-shell took $(( $(date +%s) - start ))s (limit 10)" >> "$OUT"
step run-shell "echo run-shell-output"
step ls

# The last output of an exiting pane survives with remain-on-exit.
step set -g remain-on-exit on
step new-window -d -t a -n dying -S cmd "echo LASTLINE-OUTPUT"
sleep 3
step capture-pane -p -t a:dying
step list-panes -t a:dying -F "dead=#{pane_dead} status=#{pane_dead_status}"

# A respawn that cannot start leaves a dead pane, not a zombie.
step shell-profile bogus "$WROOT/build/does-not-exist.exe"
step new-window -d -t a -n plain -S cmd
step respawn-pane -k -t a:plain -S bogus
step list-panes -t a:plain -F "dead=#{pane_dead}"
step capture-pane -p -t a:plain

# move-window -k with renumber-windows must not duplicate indexes.
step set -g renumber-windows on
step new-session -d -s r -S cmd
step new-window -d -t r -S cmd
step new-window -d -t r -S cmd
step move-window -k -s r:0 -t r:2
step list-windows -t r -F "#{window_index}"

# A restore-programs program typed into a shell is saved with the pane and
# typed in again after a restart (ping stands in for ssh: no network).
step kill-server
rm -f build/home3t/sessions.wtmux
echo 'set -g restore-programs "ssh ping"' > build/home3t/wtmux.conf
step new-session -d -s keep -S cmd
sleep 3
step send-keys -t keep "ping -n 60 127.0.0.1" Enter
sleep 3
step kill-server
echo "### saved: $(grep '^pane' build/home3t/sessions.wtmux)" >> "$OUT"
step start-server
sleep 6
step list-panes -t keep -F "after restore: #{pane_current_command}"
rm -f build/home3t/wtmux.conf

step kill-server
echo "### done" >> "$OUT"
