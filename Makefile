# wtmux -- a tmux-style terminal multiplexer for the Windows console.
#
# Build from MSYS2 (MINGW64 or UCRT64 shell) or any POSIX shell with a
# MinGW-w64 compiler:
#
#   make                 build build/wtmux.exe
#   make test            build and run the unit tests
#   make release         build and copy what to deploy into release/
#   make icon            redraw res/wtmux.ico (tools/mkicon.c)
#   make clean
#
# Cross-compiling from Linux or macOS works the same way with
#   make CC=x86_64-w64-mingw32-gcc

CC      = gcc
BUILD   = build
OBJDIR  = $(BUILD)/obj
EXE     = $(BUILD)/wtmux.exe

CFLAGS  = -std=c99 -O2 -g -Wall -Wextra -pedantic

# ConPTY (CreatePseudoConsole) needs the Windows 10 API level; the functions
# are still looked up at run time so an older Windows gets an error message
# instead of a loader failure.
CFLAGS += -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00

# msvcrt's printf has no %zu / %lld; this makes MinGW use its own conforming
# implementation.
CFLAGS += -D__USE_MINGW_ANSI_STDIO=1

# wmain() receives the command line as UTF-16, so arguments containing
# non-ASCII paths survive intact.
LDFLAGS = -municode

# Static libgcc so the .exe can be copied anywhere without MinGW DLLs.
LDFLAGS += -static

LIBS    = -luser32 -ladvapi32

# The icon and version resource (res/wtmux.rc).  windres comes with MinGW's
# binutils and is named like the compiler: x86_64-w64-mingw32-windres beside
# x86_64-w64-mingw32-gcc.  Anything else can be given as make WINDRES=...
WINDRES = $(if $(filter %gcc,$(CC)),$(patsubst %gcc,%windres,$(CC)),windres)
RES     = $(OBJDIR)/wtmux_rc.o

# make icon runs a program on the build machine, so when cross-compiling it
# needs a native compiler: make icon HOSTCC=cc
HOSTCC  = $(CC)

# gcc's cc1.exe loads libmpfr/libgmp/... by walking PATH.  Other toolchains
# (embedded vendor GCCs, for one) ship their own copies of those DLLs; if they
# come first, cc1 dies with no message and make just reports "Error 1".
# Putting the compiler's own directory first makes it load the versions it
# was built against.
ifeq ($(OS),Windows_NT)
  CC_BIN := $(shell command -v $(CC) 2>/dev/null)
  ifneq ($(CC_BIN),)
    CC_DIR := $(patsubst %/,%,$(dir $(CC_BIN)))
    export PATH := $(CC_DIR):$(PATH)
  endif
endif

SRCS = \
	src/util.c \
	src/vt.c \
	src/layout.c \
	src/pty.c \
	src/clip.c \
	src/options.c \
	src/format.c \
	src/keys.c \
	src/shells.c \
	src/server.c \
	src/input.c \
	src/cmd.c \
	src/cmds.c \
	src/copy.c \
	src/menu.c \
	src/render.c \
	src/save.c \
	src/client.c \
	src/main.c

OBJS = $(SRCS:src/%.c=$(OBJDIR)/%.o)

HDRS = $(wildcard src/*.h)

TESTS = $(BUILD)/test_vt.exe $(BUILD)/test_layout.exe $(BUILD)/test_keys.exe $(BUILD)/test_shells.exe

# Not unit tests: a protocol-level client that sends mouse and key events
# to a running server (tests/smoke4.sh, smoke5.sh), a stand-in for ssh
# (smoke5.sh) that needs no network, and a program that counts the resizes
# its pane gives it (smoke4.sh).
TOOLS = $(BUILD)/test_mouse.exe $(BUILD)/fakessh/ssh.exe $(BUILD)/count_resize.exe

all: $(EXE)

$(EXE): $(OBJS) $(RES)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(RES) $(LDFLAGS) $(LIBS)

$(OBJDIR)/%.o: src/%.c $(HDRS)
	@mkdir -p $(OBJDIR)
	$(CC) $(CFLAGS) -c -o $@ $<

# windres runs the C preprocessor on the .rc (for version.h) and looks for
# wtmux.ico through the include path.
$(RES): res/wtmux.rc res/wtmux.ico src/version.h
	@mkdir -p $(OBJDIR)
	$(WINDRES) -I res -I src -O coff -o $@ res/wtmux.rc

# Unit tests link only the modules they exercise, so each can be built and
# run before the rest of the program exists.
$(BUILD)/test_vt.exe: tests/test_vt.c src/vt.c src/util.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_vt.c src/vt.c src/util.c -static

$(BUILD)/test_layout.exe: tests/test_layout.c src/layout.c src/util.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_layout.c src/layout.c src/util.c -static

$(BUILD)/test_keys.exe: tests/test_keys.c src/keys.c src/util.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_keys.c src/keys.c src/util.c -static $(LIBS)

# shells.c reads two options; the test supplies them, so options.c stays out.
$(BUILD)/test_shells.exe: tests/test_shells.c src/shells.c src/util.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_shells.c src/shells.c src/util.c -static $(LIBS)

$(BUILD)/test_mouse.exe: tests/test_mouse.c src/proto.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_mouse.c -static $(LIBS)

$(BUILD)/fakessh/ssh.exe: tests/fake_ssh.c
	@mkdir -p $(BUILD)/fakessh
	$(CC) $(CFLAGS) -o $@ tests/fake_ssh.c -static

$(BUILD)/count_resize.exe: tests/count_resize.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/count_resize.c -static

test: $(TESTS) $(TOOLS)
	$(BUILD)/test_vt.exe
	$(BUILD)/test_layout.exe
	$(BUILD)/test_keys.exe
	$(BUILD)/test_shells.exe

# A folder to copy wherever wtmux should live.  The exe is static, so it needs
# nothing else; the files are the same as in the GitHub release zip.  Built
# afresh each time so nothing stale is left in it.
RELEASE = release

release: $(EXE)
	rm -rf $(RELEASE)
	mkdir -p $(RELEASE)
	cp $(EXE) README.md LICENSE wtmux.conf.example $(RELEASE)/

# The icon is committed, so only a change to the drawing needs this.  It also
# writes build/icon-preview.png: every size, magnified, on a light and a dark
# background.
icon:
	@mkdir -p $(BUILD) res
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -pedantic -o $(BUILD)/mkicon.exe tools/mkicon.c -lm
	$(BUILD)/mkicon.exe res/wtmux.ico $(BUILD)/icon-preview.png

clean:
	rm -rf $(OBJDIR) $(EXE) $(TESTS) $(TOOLS) $(BUILD)/mkicon.exe

.PHONY: all test release icon clean
