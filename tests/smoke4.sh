#!/bin/sh
# smoke4.sh -- mouse selection, pastes, border drags and the fixes from the
# security review, driven through a real client connection
# (build/test_mouse.exe; build/count_resize.exe counts a program's resizes).
#
#   sh tests/smoke4.sh           run from the project root after `make test`
#
# Uses its own socket and build/home4.  The test config turns the Windows
# clipboard off (set-clipboard off, paste-from-clipboard off), so the tests
# never read or replace what is on the clipboard.  Every check prints ok or
# FAIL to build/smoke4.log; the exit code is the number of failures.

W=./build/wtmux.exe
TM=./build/test_mouse.exe
S=smoke4
L="-L $S"
OUT=build/smoke4.log
WTMUX_HOME="$(pwd -W 2>/dev/null || pwd)/build/home4"
WTMUX_DEBUG_LOG="$WTMUX_HOME/debug.log"
export WTMUX_HOME WTMUX_DEBUG_LOG

rm -rf build/home4
mkdir -p build/home4
: > "$OUT"
fails=0
oks=0

cat > build/home4/wtmux.conf <<'EOF'
set -g set-clipboard off
set -g paste-from-clipboard off
EOF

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

has() {
	# has TEXT PATTERN: 0 if the fixed string occurs
	printf '%s\n' "$1" | grep -qF -- "$2"
	echo $?
}

tm() {
	timeout 30 "$TM" $S "$@"
}

nbuf() {
	w list-buffers | grep -c '^buffer'
}

if [ ! -x "$TM" ]; then
	echo "build $TM first (make test)" >> "$OUT"
	exit 1
fi

w new-session -d -s m -x 100 -y 30 -S cmd > /dev/null
sleep 3
w send-keys -t m "cls" Enter
sleep 1
w send-keys -t m "echo MOUSEWORD here" Enter
sleep 2
row=$(( $(w capture-pane -p -t m | grep -n '^MOUSEWORD here' | cut -d: -f1) - 1 ))
echo "### text on row $row" >> "$OUT"

# --- mouse-copy enter (default): a selection waits for Enter -----------------
tm m drag 0 $row 4 $row
check "drag leaves the selection waiting (copy mode, no buffer)" \
	$( [ "$(w display -p -t m '#{pane_in_mode}')" = 1 ] && [ "$(nbuf)" = 0 ]; echo $? )
tm m key enter
check "Enter copies the selection" $( [ "$(w show-buffer)" = MOUSE ]; echo $? )
check "Enter leaves copy mode" $( [ "$(w display -p -t m '#{pane_in_mode}')" = 0 ]; echo $? )

tm m dclick 2 $row key enter
check "double click + Enter copies the word" $( [ "$(w show-buffer)" = MOUSEWORD ]; echo $? )

n=$(nbuf)
tm m drag 0 $row 4 $row key x
sleep 1
check "another key drops the selection, no copy" $( [ "$(nbuf)" = "$n" ]; echo $? )
check "... leaves copy mode" $( [ "$(w display -p -t m '#{pane_in_mode}')" = 0 ]; echo $? )
check "... and reaches the shell" $(has "$(w capture-pane -p -t m)" 'tmux>x')
w send-keys -t m Escape
sleep 1

tm m drag 0 $row 4 $row key esc
check "Esc drops the selection, no copy" $( [ "$(nbuf)" = "$n" ]; echo $? )
check "... and leaves copy mode" $( [ "$(w display -p -t m '#{pane_in_mode}')" = 0 ]; echo $? )

tm m drag 5 $row 8 $row rclick 6 $row
check "right click copies a waiting selection" $( [ "$(w show-buffer)" = WORD ]; echo $? )
check "... instead of pasting" $( [ "$(w capture-pane -p -t m | grep -c 'tmux>.*WORD')" = 1 ]; echo $? )

w set -g mouse-copy release > /dev/null
tm m drag 10 $row 13 $row
check "mouse-copy release copies at once" $( [ "$(w show-buffer)" = here ]; echo $? )
check "... and leaves copy mode" $( [ "$(w display -p -t m '#{pane_in_mode}')" = 0 ]; echo $? )
w set -g mouse-copy enter > /dev/null

# --- pastes ------------------------------------------------------------------
w send-keys -t m "cls" Enter
sleep 1
# Off unless asked for; the rest checks the question for those who turn it on.
check "multi-line pastes do not ask by default" $(has "$(w show-options -g paste-confirm)" 'off')
w set -g paste-confirm on
# $( ) drops the final newline: the second line is typed but not run.
w set-buffer "$(printf 'echo PASTE-ONE\necho PASTE-TWO')"
tm m key ctrl-b key ']' wait 600 key n
sleep 1
check "multi-line paste answered n pastes nothing" $( [ "$(w capture-pane -p -t m | grep -c PASTE-)" = 0 ]; echo $? )

tm m key ctrl-b key ']' wait 2500 key y wait 800 &
pid=$!
sleep 1.5
check "multi-line paste from a key asks first" $(has "$(w capture-screen -p -t m)" 'Paste 2 lines?')
check "... and pastes nothing before the answer" $( [ "$(w capture-pane -p -t m | grep -c PASTE-)" = 0 ]; echo $? )
wait $pid
sleep 1
screen=$(w capture-pane -p -t m)
check "... answered y pastes: the first line runs" $( [ "$(printf '%s\n' "$screen" | grep -cx PASTE-ONE)" = 1 ]; echo $? )
check "... and the last one waits at the prompt" $(has "$screen" 'tmux>echo PASTE-TWO')

w send-keys -t m "cls" Enter
sleep 1
w set-buffer "$(printf 'echo A\033[201~B')"
w paste-buffer -t m
w send-keys -t m Enter
sleep 1
check "ESC is dropped from pasted text" $(has "$(w capture-pane -p -t m)" 'A[201~B')

# --- formats, commands and limits ---------------------------------------------
check "#{==:} compares" $( [ "$(w display -p '#{==:a,a}#{==:a,b}#{!=:a,b}')" = 101 ]; echo $? )
w select-pane -t m -T '#[reverse]TITLE' > /dev/null
check "a pane title is not read as a style" $(has "$(w capture-screen -p -t m)" '"#[reverse]TITLE"')
w kill-session -C -t m > /dev/null
check "kill-session -C keeps the session" $(w has-session -t m > /dev/null; echo $?)
start=$(date +%s)
w capture-pane -p -t m -S 2147483647 > /dev/null
check "capture-pane -S 2147483647 returns at once" $( [ $(( $(date +%s) - start )) -lt 5 ]; echo $? )
check "unknown -S profile is an error" $(has "$(w new-window -d -t m -S nosuch)" 'unknown shell profile')
check "huge window index is an error" $(has "$(w new-window -d -t m:2147483647 -S cmd)" 'window index too large')
long=$(printf '%5000s' '' | tr ' ' 'x')
cat > build/home4/test.conf <<EOF
if -F 1 {
  # a comment inside a block
  set -g @after-comment yes
}
set -g @long "$long"
EOF
w source-file "$WTMUX_HOME/test.conf"
check "a comment in a { } block keeps the rest" $( [ "$(w show -gv @after-comment)" = yes ]; echo $? )
check "a 5000-character config line stays whole" $( [ "$(w show -gv @long | tr -d '\n' | wc -c)" -eq 5000 ]; echo $? )

# --- a border dragged by hand gives the program a few sizes, not one a column --
# Each size is a resize signal for the program (SIGWINCH under MSYS2, whose ssh
# has quit with "poll: No error" while borders were dragged), and a burst of
# them leaves Windows 10's console with a wrong window size.
w new-session -d -s r -x 100 -y 30 -S cmd > /dev/null
w split-window -h -t r -S cmd > /dev/null
w select-pane -t r:0.0 > /dev/null
sleep 2
w send-keys -t r:0.0 "$(pwd -W)\\build\\count_resize.exe 6" Enter
sleep 1.5
x=$(w display -p -t r:0.0 '#{pane_width}')
tm r slide "$x" 10 $(( x - 30 )) 10 wait 300
sleep 5
got=$(w capture-pane -p -t r:0.0 -J | grep -a '^RESIZES' | tail -1)
size=$(w display -p -t r:0.0 '#{pane_width}x#{pane_height}')
n=$(printf '%s\n' "$got" | awk '{ print $2 }')
check "a 30-column border drag resizes the program a few times ($got)" $( [ -n "$n" ] && [ "$n" -le 6 ]; echo $? )
check "... and leaves it the pane's size ($size)" $(has "$got" "SIZE $size")
w kill-session -t r > /dev/null

w kill-server > /dev/null
echo "### $oks ok, $fails failed" >> "$OUT"
exit $fails
