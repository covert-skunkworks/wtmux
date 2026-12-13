#!/bin/sh
# smoke.sh -- end-to-end smoke test of wtmux against a private server.
#
# Uses its own socket name and keeps all state (save file, debug log) under
# build/home, so it never touches a real session or the user profile.
#
#   sh tests/smoke.sh            run from the project root after `make`
#
# Each step has a timeout so a hang shows up as a failed step rather than a
# stuck script.  Output is collected in build/smoke.log.

W=./build/wtmux.exe
L="-L smoke"
OUT=build/smoke.log
WTMUX_HOME="$(pwd -W 2>/dev/null || pwd)/build/home"
WTMUX_DEBUG_LOG="$WTMUX_HOME/debug.log"
export WTMUX_HOME WTMUX_DEBUG_LOG

mkdir -p build/home
: > "$OUT"
rm -f build/home/debug.log build/home/sessions.wtmux

step() {
	echo "### $*" >> "$OUT"
	timeout 15 "$W" $L "$@" >> "$OUT" 2>&1
	echo "### rc=$?" >> "$OUT"
}

step new-session -d -s test -x 100 -y 30 -S cmd
sleep 2
step ls
step list-shells
step send-keys -t test "echo hello from wtmux" Enter
sleep 2
step capture-pane -p -t test
step split-window -h -t test -S cmd
sleep 2
step send-keys -t test "cd build" Enter
sleep 1
step list-panes -t test
step capture-screen -p -t test
step save-session
cat build/home/sessions.wtmux >> "$OUT" 2>&1
step kill-server
sleep 2
step start-server
sleep 3
step ls
step list-panes -a
step capture-screen -p -t test
step kill-server
echo "### done" >> "$OUT"
