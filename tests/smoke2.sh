#!/bin/sh
# smoke2.sh -- shells, directory tracking, copy mode, layouts and windows.
#
#   sh tests/smoke2.sh           run from the project root after `make`
#
# Output goes to build/smoke2.log.  Uses its own socket and build/home.

W=./build/wtmux.exe
L="-L smoke2"
OUT=build/smoke2.log
ROOT="$(pwd)"                          # this checkout, as bash in a pane names it
WROOT="$(pwd -W 2>/dev/null || pwd)"   # ... and as Windows programs do
WTMUX_HOME="$WROOT/build/home"
WTMUX_DEBUG_LOG="$WTMUX_HOME/debug2.log"
export WTMUX_HOME WTMUX_DEBUG_LOG

mkdir -p build/home
: > "$OUT"
# A save left by an earlier run (kill-server saves) would be restored at
# start and make new-session a duplicate.
rm -f build/home/debug2.log build/home/sessions.wtmux

step() {
	echo "### $*" >> "$OUT"
	timeout 15 "$W" $L "$@" >> "$OUT" 2>&1
	echo "### rc=$?" >> "$OUT"
}

# MSYS2 bash: directory tracking through the process's Win32 directory.
step new-session -d -s t2 -x 120 -y 30 -S msys2
sleep 4
step send-keys -t t2 "cd '$ROOT/tests' && echo COPYTEST-line-one" Enter
sleep 2

# PowerShell: the prompt hook keeps the process directory in step.
step split-window -h -t t2 -S powershell
sleep 6
step send-keys -t t2 "Set-Location '$WROOT/src'" Enter
sleep 3
step list-panes -t t2 -F "#{pane_index} #{pane_profile} #{pane_current_command} #{pane_current_path}"
step capture-screen -p -t t2

# Copy mode on the bash pane: find the marker line and copy it.
step copy-mode -t t2.0
step send-keys -t t2.0 -X search-backward COPYTEST
step send-keys -t t2.0 -X begin-selection
step send-keys -t t2.0 -X end-of-line
step send-keys -t t2.0 -X copy-selection-and-cancel
step show-buffer

# Windows and layouts.
step new-window -d -t t2 -n third -S cmd
step list-windows -t t2
step select-layout -t t2 even-vertical
step list-panes -t t2
step resize-pane -t t2.0 -D 4
step list-panes -t t2
step resize-pane -t t2.0 -Z
step list-windows -t t2 -F "#{window_index} #{window_name} #{window_flags} #{window_zoomed_flag}"
step display-message -p -t t2 "#{session_name}:#{window_index}.#{pane_index} #{window_layout}"
step kill-server
echo "### done" >> "$OUT"
