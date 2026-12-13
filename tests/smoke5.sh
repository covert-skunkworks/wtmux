#!/bin/sh
# smoke5.sh -- going back to sessions: what a plain "wtmux" attaches to,
# that panes, layouts, directories and the session used last come back
# after kill-server, and that ssh is ended while no window is open and
# typed in again when one is.  Driven through real client connections
# (build/test_mouse.exe, whose session "-" sends no command, like a plain
# "wtmux", and "+" sends new-session); build/fakessh/ssh.exe stands in for
# ssh, so no network is needed.
#
#   sh tests/smoke5.sh           run from the project root after `make test`
#
# Uses its own socket and build/home5.  Every check prints ok or FAIL to
# build/smoke5.log; the exit code is the number of failures.

W=./build/wtmux.exe
TM=./build/test_mouse.exe
S=smoke5
L="-L $S"
OUT=build/smoke5.log
ROOT="$(pwd -W 2>/dev/null || pwd)"
WTMUX_HOME="$ROOT/build/home5"
WTMUX_DEBUG_LOG="$WTMUX_HOME/debug.log"
export WTMUX_HOME WTMUX_DEBUG_LOG
SAVE=build/home5/sessions.wtmux

rm -rf build/home5
mkdir -p build/home5/a build/home5/b
: > "$OUT"
fails=0
oks=0

w() {
	timeout 20 "$W" $L "$@" 2>&1 | tr -d '\r'
}

check() {
	# check NAME CONDITION-RESULT(0 = pass)
	if [ "$2" -eq 0 ]; then
		echo "ok   $1" >> "$OUT"
		oks=$(( oks + 1 ))
	else
		echo "FAIL $1" >> "$OUT"
		fails=$(( fails + 1 ))
	fi
}

tm() {
	timeout 30 "$TM" $S "$@"
}

# The sessions the attached clients show, sorted, on one line.
shown() {
	w list-clients -F '#{client_session}' | sort | tr '\n' ' ' | sed 's/ $//'
}

# Every pane: where it is, its size and its directory.
panes() {
	w list-panes -a -F '#{session_name}:#{window_index}.#{pane_index} #{pane_width}x#{pane_height} #{pane_current_path}'
}

if [ ! -x "$TM" ]; then
	echo "build $TM first (make test)" >> "$OUT"
	exit 1
fi

w new-session -d -s one -x 100 -y 30 -c "$WTMUX_HOME/a" -S cmd > /dev/null
w new-session -d -s two -x 100 -y 30 -c "$WTMUX_HOME/b" -S cmd > /dev/null
w split-window -h -t two -c "$WTMUX_HOME/a" -S cmd > /dev/null
w split-window -v -t two -S cmd > /dev/null
w new-session -d -s three -x 100 -y 30 -S cmd > /dev/null
sleep 2

# --- a plain "wtmux" goes back instead of starting a new session -------------
n=$(w ls | wc -l)
tm - wait 2500 &
pid=$!
sleep 1.5
check "plain wtmux attaches to the newest session" $( [ "$(shown)" = three ]; echo $? )
wait $pid
check "... and starts no new one" $( [ "$(w ls | wc -l)" -eq "$n" ]; echo $? )

tm two wait 300
tm - wait 2500 &
pid=$!
sleep 1.5
check "plain wtmux attaches to the session used last" $( [ "$(shown)" = two ]; echo $? )
wait $pid

tm two wait 5000 &
pid=$!
sleep 1.5
tm - wait 2500 &
pid2=$!
sleep 1.5
check "... skipping one shown in another window" $( [ "$(shown)" = "three two" ]; echo $? )
wait $pid $pid2

tm + wait 1500
new=$(w ls -F '#{session_name}' | grep -vx 'one' | grep -vx 'two' | grep -vx 'three')
check "wtmux new still starts a new session" $( [ -n "$new" ] && [ "$(w ls | wc -l)" -eq $(( n + 1 )) ]; echo $? )
[ -n "$new" ] && w kill-session -t "=$new" > /dev/null

# --- save and restore ----------------------------------------------------------
tm two wait 300
before=$(panes)
w kill-server > /dev/null
sleep 1
check "kill-server saves every session" $( [ "$(grep -c '^session ' "$SAVE")" -eq 3 ]; echo $? )
check "... marking the one used last" $(grep -q "^session two .* l\$" "$SAVE"; echo $?)

w start-server > /dev/null
sleep 3
after=$(panes)
check "panes, sizes and directories come back" $( [ "$after" = "$before" ]; echo $? )
check "... including a pane's own directory" $(printf '%s\n' "$after" | grep -q '^two:0\.1 .*home5[\\/]a$'; echo $?)
tm - wait 2500 &
pid=$!
sleep 1.5
check "plain wtmux after a restart goes back to the session used last" $( [ "$(shown)" = two ]; echo $? )
wait $pid

# --- a save that cannot be read is reported, not ignored ---------------------
w kill-server > /dev/null
sleep 1
printf "session 'never closed\n" > "$SAVE"
w new-session -d -s keep -S cmd > /dev/null
check "an unreadable save is reported" $(w show-messages | grep -q 'cannot restore the saved sessions'; echo $?)

# --- ssh is ended while no window is open (disconnect-programs) --------------
# build/fakessh/ssh.exe stands in for ssh; it comes first in the PATH the
# server, and so every pane's shell, starts with.
w kill-server > /dev/null
sleep 1
rm -f "$SAVE"
FAKEPATH="$(pwd)/build/fakessh:$PATH"
PATH="$FAKEPATH" timeout 20 "$W" $L new-session -d -s net -x 100 -y 30 -S cmd > /dev/null 2>&1
sleep 3

# How many times the stand-in has connected in the pane, and what runs there.
fake() {
	w capture-pane -p -t net -S -200 | grep -c '^FAKESSH-CONNECTED -p 2222 fake@example'
}
running() {
	w display -p -t net '#{pane_current_command}'
}

tm net wait 9000 &
pid=$!
sleep 1.5
w send-keys -t net "ssh -p 2222 fake@example" Enter
sleep 3
check "ssh runs while a window is open" $( [ "$(running)" = ssh ] && [ "$(fake)" = 1 ]; echo $? )
wait $pid
sleep 2
check "closing the last window ends ssh" $( [ "$(running)" = cmd ]; echo $? )
sleep 3
check "... and does not start it again with no window open" $( [ "$(running)" = cmd ] && [ "$(fake)" = 1 ]; echo $? )
tm net wait 5000 &
pid=$!
sleep 3
check "opening the session types ssh in again" $( [ "$(running)" = ssh ] && [ "$(fake)" = 2 ]; echo $? )
wait $pid
sleep 2
check "... and closing it ends ssh again" $( [ "$(running)" = cmd ]; echo $? )
w kill-server > /dev/null
sleep 1
check "the save keeps the ssh command" $(grep -q 'ssh -p 2222 fake@example' "$SAVE"; echo $?)

# After a restart the saved ssh waits for a window, even past the 10 s after
# which other restore-programs are typed in regardless.
PATH="$FAKEPATH" timeout 20 "$W" $L start-server > /dev/null 2>&1
sleep 12
check "after a restart ssh waits for a window" $( [ "$(running)" = cmd ] && [ "$(fake)" = 0 ]; echo $? )
tm - wait 7000 &
pid=$!
sleep 3
check "... and connects when one opens" $( [ "$(running)" = ssh ] && [ "$(fake)" = 1 ]; echo $? )
w set -g disconnect-programs "" > /dev/null
wait $pid
sleep 2
check "disconnect-programs \"\" leaves ssh running" $( [ "$(running)" = ssh ]; echo $? )

# --- MSYS2's ssh is asked to quit, so the shell still shows typing ------------
# Ended by force at a password prompt (or logged in, in raw mode), MSYS2's
# ssh leaves echo off and bash then shows nothing that is typed.
# ssh-keygen's passphrase prompt turns echo off the same way.
if MSYS=$(cygpath -w / 2>/dev/null) && [ -x /usr/bin/ssh-keygen ]; then
	w kill-server > /dev/null
	sleep 1
	rm -f "$SAVE" build/home5/key build/home5/key.pub
	/usr/bin/ssh-keygen -q -t ed25519 -N secret -f build/home5/key
	cat > build/home5/wtmux.conf <<'EOF'
set -g disconnect-programs "ssh-keygen"
set -g restore-programs ""
EOF
	WTMUX_MSYS2_ROOT="$MSYS" timeout 20 "$W" $L new-session -d -s msys -x 100 -y 30 -S msys > /dev/null 2>&1
	sleep 4
	tm msys wait 6000 &
	pid=$!
	sleep 1.5
	w send-keys -t msys "ssh-keygen -y -f $(pwd)/build/home5/key" Enter
	sleep 2.5
	check "MSYS2: a no-echo passphrase prompt is up" $(w capture-pane -p -t msys | grep -q 'Enter passphrase'; echo $?)
	wait $pid
	sleep 3
	check "... is asked to quit when the window closes" $(grep -q 'ending pid .*ssh-keygen.*: SIGTERM' "$WTMUX_DEBUG_LOG"; echo $?)
	check "... and has quit" $( [ "$(w display -p -t msys '#{pane_current_command}')" = bash ]; echo $? )
	w send-keys -t msys "echo STILL-ECHOES"
	sleep 1.5
	check "... and what is typed next still shows" $(w capture-pane -p -t msys | grep -q 'echo STILL-ECHOES'; echo $?)
	rm -f build/home5/wtmux.conf
else
	echo "skip MSYS2 checks: no MSYS2 or no /usr/bin/ssh-keygen" >> "$OUT"
fi

w kill-server > /dev/null
echo "### $oks ok, $fails failed" >> "$OUT"
echo "--- before restore" >> "$OUT"
printf '%s\n' "$before" >> "$OUT"
echo "--- after restore" >> "$OUT"
printf '%s\n' "$after" >> "$OUT"
exit $fails
