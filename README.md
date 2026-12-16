# wtmux

A tmux-style terminal multiplexer for Windows, written in C. It runs natively in any Windows console window
(conhost, Windows Terminal, the VS Code / Claude terminal panels) and hosts **MSYS2 bash, cmd, Windows
PowerShell, PowerShell 7, Git Bash or WSL** in its panes, through the Windows pseudo console (ConPTY). No
Cygwin, MSYS2 or bash is needed to run it.

It keeps tmux's model, key bindings, commands, config syntax and look (green status line, box-drawn pane
borders), and adds what tmux on Windows lacks:

- **Windows clipboard** in both directions: select with the mouse and press Enter (or right-click) to copy,
  as in the Windows console; copy mode copies too; `prefix ]` and the right mouse button paste.
- **Shell chooser**: a new window (`prefix c`) or split (`prefix %`, `prefix "`) asks which shell to start,
  or which AI coding assistant (Claude Code, Codex, Gemini CLI, ...) if one is installed.
- **Save and restore**: windows, layouts, window names and each pane's shell and current directory are saved
  automatically and come back when wtmux starts again (even after a reboot). One `wtmux` opens every
  console window you had open, and ssh logins in the panes reconnect.

## Building

From an MSYS2 MINGW64 / UCRT64 shell, or any POSIX shell with MinGW-w64 gcc:

```sh
make            # builds build/wtmux.exe (static, no DLLs needed)
make release    # ... and copies it with README.md, LICENSE and wtmux.conf.example into release/
make icon       # redraws res/wtmux.ico from tools/mkicon.c (only after changing the drawing)
make test       # unit tests: terminal emulator, layout tree, keys, shell quoting
sh tests/smoke.sh && cat build/smoke.log      # end-to-end tests against a private server
sh tests/smoke2.sh && cat build/smoke2.log
sh tests/smoke3.sh && cat build/smoke3.log    # regression tests (window replacement, run-shell, pane exit)
sh tests/smoke4.sh; cat build/smoke4.log      # mouse selection, pastes, border drags, security fixes (exit code = failures)
sh tests/smoke5.sh; cat build/smoke5.log      # going back to sessions, save and restore, ssh disconnect (exit code = failures)
```

Cross-compiling from Linux or macOS: `make CC=x86_64-w64-mingw32-gcc` (the matching
`x86_64-w64-mingw32-windres` compiles the icon and version resource; `make icon HOSTCC=cc` if you
change the icon).

On GitHub, `.github/workflows/build.yml` runs on every push and pull request: it builds with MSYS2 UCRT64,
runs `make test` and a short end-to-end test, and keeps `wtmux-windows-x64.zip` (the exe, this README,
`LICENSE` and `wtmux.conf.example`) as a run artifact. To publish a release, set the version in
`src/version.h`, commit, and push a matching tag (`git tag v1.2 && git push origin v1.2`); the build fails
if the tag and `WT_VERSION` differ.

Windows 10 1809 or later is required (ConPTY).

## Running

Copy `build/wtmux.exe` anywhere (for example next to your other tools) and run it from cmd, PowerShell or
Windows Terminal, or double-click it. Started from MSYS2's mintty (which has no Windows console) it opens
its own console window. In a classic console window wtmux draws on a screen of its own, kept the size of
the window, so no scroll bars appear (they would cover the status line), and the window's earlier
contents come back when you detach.

| command | what it does |
|---|---|
| `wtmux` | opens every window you had open last time (else the session used last; a new one if there is none) |
| `wtmux new` / `wtmux new -s work` | always a new session (named `work`) |
| `wtmux attach -t work` / `wtmux a` | attach to a running session |
| `wtmux ls` | list sessions |
| `wtmux kill-server` | save everything and stop |
| `wtmux list-keys -N` | key bindings with descriptions |
| `wtmux list-commands` | all commands |

Like tmux, a background server owns the sessions: closing the console window or detaching (`prefix d`)
leaves everything running, and running `wtmux` again brings it back, together with every other window you
had open (see Saving and restoring). Sessions keep running until you end them: exit every pane of one,
`wtmux kill-session -t NAME`, or `wtmux kill-server` for all (which saves them first). Commands can be run
from inside a pane too (`wtmux split-window -h -S cmd`), they act on the pane they are run from.

**Updating wtmux.** With your wtmux windows open, stop the server (it saves everything), replace the exe
and start it again; your windows, layouts and ssh logins come back:

```powershell
& "C:\path\to\wtmux.exe" kill-server
Copy-Item .\release\wtmux.exe C:\path\to\wtmux.exe
& "C:\path\to\wtmux.exe"
```

## Keys

The prefix is **Ctrl+B**, as in tmux. All of tmux's default bindings are there; the most used:

| keys | action |
|---|---|
| `prefix c` | new window (shell chooser) |
| `prefix %` / `prefix "` | split left/right / top/bottom (shell chooser) |
| `prefix arrow` | move to the pane in that direction (repeatable) |
| `prefix Ctrl+arrow`, `prefix Alt+arrow` | resize pane by 1 / 5 |
| `prefix z` | zoom / unzoom pane |
| `prefix x`, `prefix &` | kill pane / window (asks first) |
| `prefix n`, `prefix p`, `prefix 0-9`, `prefix l` | next / previous / numbered / last window |
| `prefix w`, `prefix s` | choose window / session from a tree with preview |
| `prefix ,`, `prefix $` | rename window / session |
| `prefix Space`, `prefix Alt+1..5` | cycle / pick layout |
| `prefix {`, `prefix }`, `prefix Ctrl+O` | swap / rotate panes |
| `prefix !` | break pane out into its own window |
| `prefix q` | show pane numbers (type a number to jump) |
| `prefix [` / `prefix PgUp` | copy mode |
| `prefix ]` | paste the Windows clipboard |
| `prefix :` | command prompt (Tab completes command names) |
| `prefix ?` | list key bindings |
| `prefix d` | detach (the window opens again at the next start) |
| `prefix Q` | close this window for good (asks first; its session keeps running) |
| `prefix t` | clock |
| `prefix <` / `prefix >` | window / pane menus |
| `prefix Ctrl+S` / `prefix Ctrl+R` | save / restore sessions now |

Copy mode uses emacs keys by default, or vi keys with `set -g mode-keys vi` (vi is chosen automatically if
`EDITOR`/`VISUAL` mention vi). In vi mode: `Space` starts a selection, `v` toggles rectangle, `V` selects
lines, `y` or `Enter` copies to the Windows clipboard, `/` `?` `n` `N` search, `f` `F` `t` `T` jump, `w` `b`
`e` move by words, `q` quits. AltGr combinations on European keyboards type their characters normally.

## Mouse

On by default (`set -g mouse off` to disable). Click a pane to select it, drag a border to resize, wheel to
scroll back (enters copy mode), click a window in the status line to switch, right click to paste the
clipboard.

While a border is dragged, the pane follows the mouse at once, but the program in it is told its new size
at most every 250 ms, and always its final size, as tmux does. Each size is a resize signal (SIGWINCH for
MSYS2 and Git Bash programs). Sending one for every column crossed left Windows 10's console with the
wrong window size, and MSYS2's ssh has quit with `poll: No error` during such drags.

Selecting works like the Windows console: drag to select text (double/triple click selects a word/line),
then press **Enter** or **right-click** to copy it to the Windows clipboard; **Esc** drops the selection, and
any other key drops it and goes to the shell as usual, so typing never gets stuck in copy mode. To copy as
soon as the button is released, as tmux does, `set -g mouse-copy release`.

The selection is wtmux's own, so it stays inside one pane and copies only that pane's text. It does not
clash with the terminal around wtmux, which keeps its own selection behind a modifier: in Windows Terminal
(and most other terminals) **Shift+drag** makes the terminal's selection, across the whole window, panes,
borders and status line included, copied with the terminal's own keys. Programs that use the mouse
themselves (vim, htop, mc) get the mouse events; in the classic console window, hold **Shift** to select
over them with wtmux's selection.

Pastes go straight in. A paste with line breaks runs each line as a command in a shell; to be asked first
when the text has more than one line, `set -g paste-confirm on`. Pasted text is always data: escape
characters and other control characters except tab and line ends are removed.

## Shells

The shells are detected when the server starts, and only those that are installed are offered
(`wtmux list-shells` shows them):

| profile | chooser key | offered when |
|---|---|---|
| `msys` | s | MSYS2 is installed |
| `ucrt64`, `clang64`, `mingw64`, `mingw32`, `clang32` | u, a, m, i, k | that MSYS2 environment has programs in its `bin` folder |
| `clangarm64` | r | as above, on an ARM64 PC |
| `cmd` | c | always |
| `pwsh` | p | PowerShell 7 is installed (standard folder or on PATH) |
| `powershell` | p (w with PowerShell 7) | Windows PowerShell is present |
| `gitbash` | g | Git for Windows is installed (installer, Scoop, or a portable Git on PATH) |
| `wsl` | l | a WSL distribution is installed |
| `claude`, `codex`, `gemini`, `copilot` | d, x, n, o | Claude Code, Codex CLI, Gemini CLI, GitHub Copilot CLI is installed |
| `aider`, `opencode`, `qwen` | e, z, q | Aider, OpenCode, Qwen Code is installed |

The AI coding assistants are listed below the shells, after a separator line. They are found on PATH, in
`%USERPROFILE%\.local\bin` or in `%APPDATA%\npm` (npm's `.cmd` launchers run through cmd), and start
directly in the new pane, which closes when the assistant exits. Arguments go after `--`:
`split-window -h -S claude -- --continue`.

MSYS2 is found through Windows' list of installed programs, so an install in another folder or drive works;
`WTMUX_MSYS2_ROOT` overrides the search. Git Bash is found the same way through Git's installer entry, its
usual folders or `git.exe` on PATH, and starts with the `MSYSTEM` that matches the install (MINGW64, MINGW32
for 32-bit Git, CLANGARM64 for ARM64 Git); `WTMUX_GIT_ROOT` overrides the search. Each MSYS2 environment starts bash with its own `MSYSTEM`, exactly
like the MSYS2 start menu entries. The default for new sessions is MINGW64 (then UCRT64, CLANG64, ... if
missing); `msys2` names that default environment in commands and older save files. Change the default with
`set -g default-profile ucrt64`, turn the chooser off with `set -g shell-chooser off`, or add your own:

```
shell-profile -t "Developer PowerShell" -k d vsdev 'powershell.exe -NoLogo -NoExit -Command "& { ... }"'
```

Commands accept `-S profile`: `new-window -S cmd`, `split-window -h -S ucrt64 htop`.

Windows PowerShell panes use PowerShell's own colours, near-white on blue, whatever the window's colours
are; other panes use the window's. `shell-profile -s` sets the colours of any profile's panes (programs that
choose their own colours keep them): `shell-profile -s "bg=#300a24" ucrt64`, or `-s default` for the
window's own.

New panes start in the directory of the active pane (`set -g new-pane-path current|session|home`).
wtmux reads each shell's directory from the process itself. For PowerShell, which does not move its process
directory on `cd`, it wraps the prompt function so the directory follows `$PWD` (your own prompt still runs;
`set -g powershell-cwd-hook off` disables this). Shells that emit OSC 7 or OSC 9;9 are tracked too.

## Saving and restoring

Sessions are saved to `%USERPROFILE%\.wtmux\sessions.wtmux` whenever windows or panes change and every 30
seconds (directories), and restored when the server starts. Closing every pane on purpose deletes the save,
so the next start is fresh; `kill-server` keeps it. Options: `auto-save-interval` (seconds, 0 = off),
`auto-restore`, `save-file`. Restored panes start a fresh shell of the same kind in the same directory (the
scrollback and running programs are not restored). A save file that exists but cannot be read is reported
when you attach, rather than quietly starting with nothing.

**Your windows come back.** Closing a wtmux window only detaches, and the save notes which sessions had a
window. The first `wtmux` after a restart or reboot opens all of them again, each in its own console window
(`set -g reopen-windows off` to open only one; each further `wtmux` then opens the next).
- The window's **close button** closes it, then asks whether to open it again at the next start. A
  shutdown or logoff asks nothing and keeps every window.
- **`prefix Q`** closes the window for good, after a y/n question: it does not open at the next start.
- `prefix d` detaches and keeps the window for the next start.
- A window moved to another session (`prefix s`) no longer opens the session it showed before.

A session whose window is closed for good keeps running, with its programs, out of sight; `prefix s` still
lists it, and `kill-session` ends it. With no window to reopen and none open, `wtmux` opens the session
you used last, so running sessions are never hidden behind a new, empty one; once windows are open, it
starts a new session.

**ssh comes back too.** A program named in `restore-programs` (default `ssh`) that is running in a pane's
shell is saved with its arguments and typed into the new shell once its prompt is up (ssh, like the other
`disconnect-programs`, only once a window shows the session, and once the pane's size has stayed the same
for a second: MSYS2's bash drops keys that arrive while it handles a resize, which turned `ssh` into `sh`
when a window opened and was then maximized), so `ssh user@host` reconnects (asking for a password or
passphrase again as usual) and leaves you at the shell when it ends.
It works in cmd, PowerShell, MSYS2 and Git Bash panes, with the arguments quoted for each. An argument
that a shell cannot be handed unchanged (control characters, `"` `%` `!` for cmd, `"` for PowerShell) means
the command is not retyped at all, rather than typed in a form that could run something else. Add more
programs that are safe to start again with `set -g restore-programs "ssh mosh htop"`, or turn it off with
`set -g restore-programs ""`.
The remote side starts afresh; run tmux or screen there to keep remote programs across reconnects. ssh
inside WSL is not seen. A pane started with a command (`split-window "ssh host"`) simply runs that command
again.

**ssh is not left open while you are away.** Closing the console window only detaches, so without a
limit a login would stay open, unattended, for as long as the server runs. A program named in
`disconnect-programs` (default `ssh`) is ended as soon as no wtmux window is open at all; the pane keeps
its shell, and if the program is also in `restore-programs` it is typed in again when you next open
that session, so it reconnects with you there. Switching sessions with `prefix s` ends nothing while a
window is open. The ssh of MSYS2 and Git Bash is asked to quit (SIGTERM, through the `kill.exe` beside it),
so it puts the terminal back as it found it; forced, it would leave echo off and the shell would show
nothing you type. It is forced only if it is still running 3 seconds later, and Windows' own ssh is
forced at once (cmd and PowerShell reset the console for their prompt themselves). If a pane ever shows
nothing as you type, type `stty sane` and Enter in it (blind). A long job on the remote side ends with
the connection, unless it runs in tmux or screen there. Add programs with
`set -g disconnect-programs "ssh mosh telnet"` (not editors: ending one loses unsaved work), or keep
everything running with `set -g disconnect-programs ""`. A pane started with a command
(`split-window "ssh host"`) is not ended.

## Configuration

`%USERPROFILE%\.wtmux\wtmux.conf` (or `-f file`), in tmux syntax; see `wtmux.conf.example`. Setting
`WTMUX_HOME` moves both the config and the save file to another folder. Options are global (the `-g`, `-w`,
`-s` flags are accepted for compatibility). Formats (`#{session_name}`, `#{?cond,a,b}`, `#[fg=red]`, strftime
`%H:%M`) work in the status line options as in tmux.

## Security

What runs in a pane (a remote host over ssh, a file being printed) is not trusted:

- It cannot replace the Windows clipboard: `set-clipboard` is `external` as in tmux, so OSC 52 from programs
  is ignored (`set -g set-clipboard on` allows it, without control characters).
- The working directory it reports (OSC 7, OSC 9;9) is used for new panes only if it is a local drive path;
  a network share there would make wtmux open it and send your Windows credentials to that host.
- Titles cannot carry control characters to your terminal, or `#[...]` styles into the status line.

The server's pipe is owned by you and open only to you and SYSTEM, labelled with the server's integrity
level (a normal console cannot drive an elevated server), and refuses remote connections. The client checks
the owner before it sends anything, so a pipe created first by another user on the machine is refused
instead of receiving your keystrokes.

ssh logins (`disconnect-programs`) are ended while no wtmux window is open and reconnected when you open
their session again; see Saving and restoring.

## Differences from tmux

- Options have a single global scope.
- Mouse selections are copied on Enter or right-click (`mouse-copy enter`); `set -g mouse-copy release` is
  tmux's copy-on-release. `paste-confirm on` asks before a multi-line paste.
- No `pipe-pane`, `link-window`, `wait-for`, `customize-mode`, `%if` in config, or popups.
- `run-shell` / `if-shell` run through `cmd.exe` (synchronously, 10 s limit).
- A plain `wtmux` reopens a session that had a window when the windows were closed, instead of starting
  a new one (closing the console window only detaches); `wtmux new` starts one.
- ssh in a pane is ended while no window is open and reconnected when you return (`disconnect-programs`);
  tmux keeps it running.
- Restored panes get new shells; contents and running programs are not brought back, except the
  `restore-programs` (ssh), which are typed in again.
- Extra commands: `save-session`, `restore-session`, `shell-profile`, `list-shells`, `capture-screen -p`
  (the whole client view as text, handy for scripts and tests); `send-keys -K` feeds keys through a client's
  key bindings as in tmux 3.4.

## Source layout

| file | purpose |
|---|---|
| `src/main.c` | command line, client or server |
| `src/client.c` | console front end: raw input, VT output, detach |
| `src/server.c` | sessions, windows, panes, clients, main loop |
| `src/input.c` | key tables, prefix handling, mouse |
| `src/cmd.c`, `src/cmds.c` | command parser and targets, command implementations |
| `src/pty.c` | ConPTY child processes |
| `src/vt.c` | terminal emulator for each pane |
| `src/layout.c` | pane layout tree, presets, tmux layout strings |
| `src/render.c` | screen composition and diff output |
| `src/menu.c` | menus, prompt, choose-tree, display-panes, clock |
| `src/copy.c` | copy mode |
| `src/format.c` | formats and styles |
| `src/options.c`, `src/keys.c`, `src/shells.c`, `src/clip.c`, `src/save.c` | options, keys, shell profiles, clipboard, save files |
| `src/version.h` | the version number, also read by `res/wtmux.rc` |
| `res/wtmux.rc`, `res/wtmux.ico` | the exe's icon and the version Explorer shows |
| `tools/mkicon.c` | draws the icon at each size and writes the `.ico` (`make icon`) |

Debugging: set `WTMUX_DEBUG_LOG` to a file path before starting the server to get a log.

## Pricing

This tool is provided to everyone for free, however if you would like to say thanks or help support continued development of this and projects to come, feel free to send a coffee:

[<img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="BuyMeACoffee" width="100">](https://www.buymeacoffee.com/covert.skunkworks)

## License

wtmux is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
License, version 3, as published by the Free Software Foundation. It is distributed in the hope that it will
be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. The full text is in `LICENSE`.
