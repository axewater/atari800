# Fork patch: `-keypipe` for headless subprocess driving

This is a fork of [atari800/atari800](https://github.com/atari800/atari800),
adding **one** CLI flag (`-keypipe <path>`) to support the
[`mcp-atari800`](https://github.com/axewater/alternate-reality/tree/master/reverse/tools/mcp-atari800)
MCP server in the
[Alternate Reality reverse-engineering project](https://github.com/axewater/alternate-reality).

The patch is **not intended for upstream merge** — it solves a niche
problem (driving the emulator from a Python subprocess for Claude Code
debugging sessions) and changes platform-layer behaviour that the
upstream curses build doesn't need.

## What changed

**Files:** `src/atari_curses.c` (one file, +271 / -12).

**Branch:** `mcp-keypipe`. `master` tracks upstream verbatim; do not
work on master.

When `-keypipe <path>` is passed:

- the curses TTY takeover (`initscr`/`endwin`/display refresh) is
  bypassed, so the controlling subprocess can speak to the built-in
  `-monitor` over stdin/stdout without curses fighting for the TTY;
- `PLATFORM_Keyboard()` reads line-based commands from a Unix FIFO
  instead of `getch()` — see "Protocol" below;
- `stdout`/`stderr` are switched to unbuffered in `main()` before any
  I/O so the `> ` monitor prompt (no trailing newline) reaches the
  parent over a pipe immediately;
- `Atari800_start_in_monitor` is honoured at startup, mirroring
  `sdl/main.c:179`. The curses build was setting this flag from
  `-monitor` but never reading it, leaving the prompt invisible to
  subprocess drivers.

When `-keypipe` is **not** set, the binary behaves exactly as upstream:
interactive curses TTY, getch keyboard, etc.

## Build (this fork's recommended config)

```bash
./autogen.sh
./configure \
    --target=default \
    --with-video=ncurses \
    --with-sound=no \
    --disable-netsio \
    --disable-cursesbasic \
    --enable-monitorbreakpoints
make -j$(nproc)
```

System deps (Debian/Ubuntu): `autoconf automake build-essential libncurses-dev`.

The `--with-video=ncurses --disable-cursesbasic` combo is deliberate:
- `ncurses` keeps `input.c` / `INPUT_Frame` / proper `INPUT_key_consol`
  handling intact (`--with-video=no` strips them out);
- `--disable-cursesbasic` keeps `screen.c` linked (otherwise
  `UI_Run` references `Screen_SetStatusText` which doesn't exist);
- `--enable-monitorbreakpoints` enables the `B`-listing/clearing
  commands; without it, only the bare `BPC <addr>` works.

`--disable-netsio` avoids an unrelated upstream build break (`netsio.c`
references `clock_gettime`/`CLOCK_REALTIME` which aren't exposed under
the strict `-ansi` build flags).

## Protocol on the FIFO

One command per line, ASCII-only:

```
KEY <ch>          # single ASCII char (case-sensitive: A vs a)
KEY <NAME>        # special: SPACE RETURN ENTER ESC BACKSPACE TAB
                  #          UP DOWN LEFT RIGHT BREAK HELP CLEAR
BUTTON START      # hold START until BUTTON RELEASE
BUTTON SELECT     # hold SELECT
BUTTON OPTION     # hold OPTION
BUTTON RESET      # one-shot warm-reset (returns AKEY_WARMSTART)
BUTTON COLDSTART  # one-shot cold-reset
BUTTON RELEASE    # release all held console buttons
```

Unknown lines are silently ignored. Buffer is 1 KB; no command should
ever come close to that.

## Maintaining the fork

- `master` mirrors upstream. Pull regularly:
  `git fetch upstream && git checkout master && git merge --ff-only upstream/master`.
- `mcp-keypipe` carries the patch. Rebase as needed:
  `git checkout mcp-keypipe && git rebase master`.
- The patch touches one file; rebases should be mostly painless unless
  upstream rewrites `src/atari_curses.c`.

## Why a separate FIFO and not stdin?

The monitor already owns stdin of the atari800 subprocess (that's how
the parent issues `M`, `D`, `BPC`, `CONT`, etc.). Keystrokes need a
second, in-band-during-emulation channel. A Unix FIFO is the simplest
non-blocking option that works without pulling in a real X server.

## Why not patch the BASIC build (`--with-video=no`) instead?

Looked into that first. The BASIC build is fundamentally crippled for
keyboard input: `input.c` is excluded from the link, `Atari800_Frame()`
skips `INPUT_Frame()` entirely (`atari.c:1392-1394` is `#ifndef BASIC`),
and `gtia.c:420-423` hardcodes `consol = 0xf` (all console buttons
released) under `#ifdef BASIC`. Making it accept keys would have meant
patching `Makefile.am`, `atari.c`, `gtia.c`, **and** `atari_basic.c` —
four files of cross-cutting changes. The `ncurses` build has all that
infrastructure intact, so we patched only the bypass path.
