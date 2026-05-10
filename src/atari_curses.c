/*
 * atari_curses.c - Curses based port code
 *
 * Copyright (c) 1995-1998 David Firth
 * Copyright (c) 1998-2014 Atari800 development team (see DOC/CREDITS)

 * This file is part of the Atari800 emulator project which emulates
 * the Atari 400, 800, 800XL, 130XE, and 5200 8-bit computers.
 *
 * Atari800 is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Atari800 is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Atari800; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "config.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#ifdef USE_NCURSES
#include <ncurses.h>
#else
#include <curses.h>
#endif

#include "antic.h" /* ypos */
#include "atari.h"
#include "binload.h"
#include "gtia.h" /* GTIA_COLPFx */
#include "input.h"
#include "akey.h"
#include "log.h"
#include "monitor.h"
#include "platform.h"
#include "ui.h" /* UI_alt_function */

#ifdef SOUND
#include "sound.h"
#endif

#define CURSES_LEFT 0
#define CURSES_CENTRAL 1
#define CURSES_RIGHT 2
#define CURSES_WIDE_1 3
#define CURSES_WIDE_2 4

static int curses_mode = CURSES_LEFT;

static int curses_screen[24][40];

/* ===================================================================
 * keypipe support — read keystrokes / console buttons from a FIFO.
 *
 * When -keypipe <path> is given on the CLI, atari_curses.c bypasses
 * the curses terminal-takeover entirely (no initscr/endwin, no display
 * refresh) so the controlling subprocess can speak to the built-in
 * monitor over stdin/stdout without curses fighting for the TTY. Keys
 * and console buttons arrive as text lines on the FIFO instead.
 *
 * Protocol (one command per line):
 *   KEY <ch>          single ASCII char (case-sensitive: A vs a)
 *   KEY <NAME>        special: SPACE RETURN ENTER ESC BACKSPACE TAB
 *                              UP DOWN LEFT RIGHT
 *   BUTTON START      hold START (until BUTTON RELEASE)
 *   BUTTON SELECT     hold SELECT
 *   BUTTON OPTION     hold OPTION
 *   BUTTON RESET      one-shot warm-reset
 *   BUTTON RELEASE    release all console buttons
 * =================================================================== */
static int keypipe_active = 0;
static int keypipe_fd = -1;
static char keypipe_buf[1024];
static int keypipe_buf_len = 0;
static int keypipe_consol = INPUT_CONSOL_NONE;
#define KEYPIPE_QUEUE_MAX 64
static int keypipe_queue[KEYPIPE_QUEUE_MAX];
static int keypipe_qhead = 0;
static int keypipe_qcount = 0;

static void keypipe_enqueue(int akey)
{
	if (keypipe_qcount < KEYPIPE_QUEUE_MAX) {
		keypipe_queue[(keypipe_qhead + keypipe_qcount) % KEYPIPE_QUEUE_MAX] = akey;
		keypipe_qcount++;
	}
}

static int keypipe_dequeue(void)
{
	int k;
	if (keypipe_qcount == 0) return AKEY_NONE;
	k = keypipe_queue[keypipe_qhead];
	keypipe_qhead = (keypipe_qhead + 1) % KEYPIPE_QUEUE_MAX;
	keypipe_qcount--;
	return k;
}

/* Map an ASCII letter/digit/punct to its AKEY_* code. Mirrors the
   getch() switch below; kept separate so we can dispatch from a
   one-character "KEY x" without hitting curses. */
static int keypipe_ascii_to_akey(int c)
{
	switch (c) {
		case 'a': return AKEY_a; case 'b': return AKEY_b; case 'c': return AKEY_c;
		case 'd': return AKEY_d; case 'e': return AKEY_e; case 'f': return AKEY_f;
		case 'g': return AKEY_g; case 'h': return AKEY_h; case 'i': return AKEY_i;
		case 'j': return AKEY_j; case 'k': return AKEY_k; case 'l': return AKEY_l;
		case 'm': return AKEY_m; case 'n': return AKEY_n; case 'o': return AKEY_o;
		case 'p': return AKEY_p; case 'q': return AKEY_q; case 'r': return AKEY_r;
		case 's': return AKEY_s; case 't': return AKEY_t; case 'u': return AKEY_u;
		case 'v': return AKEY_v; case 'w': return AKEY_w; case 'x': return AKEY_x;
		case 'y': return AKEY_y; case 'z': return AKEY_z;
		case 'A': return AKEY_A; case 'B': return AKEY_B; case 'C': return AKEY_C;
		case 'D': return AKEY_D; case 'E': return AKEY_E; case 'F': return AKEY_F;
		case 'G': return AKEY_G; case 'H': return AKEY_H; case 'I': return AKEY_I;
		case 'J': return AKEY_J; case 'K': return AKEY_K; case 'L': return AKEY_L;
		case 'M': return AKEY_M; case 'N': return AKEY_N; case 'O': return AKEY_O;
		case 'P': return AKEY_P; case 'Q': return AKEY_Q; case 'R': return AKEY_R;
		case 'S': return AKEY_S; case 'T': return AKEY_T; case 'U': return AKEY_U;
		case 'V': return AKEY_V; case 'W': return AKEY_W; case 'X': return AKEY_X;
		case 'Y': return AKEY_Y; case 'Z': return AKEY_Z;
		case '0': return AKEY_0; case '1': return AKEY_1; case '2': return AKEY_2;
		case '3': return AKEY_3; case '4': return AKEY_4; case '5': return AKEY_5;
		case '6': return AKEY_6; case '7': return AKEY_7; case '8': return AKEY_8;
		case '9': return AKEY_9;
		case ' ':  return AKEY_SPACE;
		case '!':  return AKEY_EXCLAMATION;
		case '"':  return AKEY_DBLQUOTE;
		case '#':  return AKEY_HASH;
		case '$':  return AKEY_DOLLAR;
		case '%':  return AKEY_PERCENT;
		case '&':  return AKEY_AMPERSAND;
		case '\'': return AKEY_QUOTE;
		case '(':  return AKEY_PARENLEFT;
		case ')':  return AKEY_PARENRIGHT;
		case '*':  return AKEY_ASTERISK;
		case '+':  return AKEY_PLUS;
		case ',':  return AKEY_COMMA;
		case '-':  return AKEY_MINUS;
		case '.':  return AKEY_FULLSTOP;
		case '/':  return AKEY_SLASH;
		case ':':  return AKEY_COLON;
		case ';':  return AKEY_SEMICOLON;
		case '<':  return AKEY_LESS;
		case '=':  return AKEY_EQUAL;
		case '>':  return AKEY_GREATER;
		case '?':  return AKEY_QUESTION;
		case '@':  return AKEY_AT;
		case '[':  return AKEY_BRACKETLEFT;
		case '\\': return AKEY_BACKSLASH;
		case ']':  return AKEY_BRACKETRIGHT;
		case '^':  return AKEY_CIRCUMFLEX;
		case '_':  return AKEY_UNDERSCORE;
		case '`':  return AKEY_CAPSTOGGLE;
		case '|':  return AKEY_BAR;
		default:   return AKEY_NONE;
	}
}

static int keypipe_named_to_akey(const char *name)
{
	if (strcmp(name, "SPACE") == 0)     return AKEY_SPACE;
	if (strcmp(name, "RETURN") == 0)    return AKEY_RETURN;
	if (strcmp(name, "ENTER") == 0)     return AKEY_RETURN;
	if (strcmp(name, "ESC") == 0)       return AKEY_ESCAPE;
	if (strcmp(name, "ESCAPE") == 0)    return AKEY_ESCAPE;
	if (strcmp(name, "BACKSPACE") == 0) return AKEY_BACKSPACE;
	if (strcmp(name, "TAB") == 0)       return AKEY_TAB;
	if (strcmp(name, "UP") == 0)        return AKEY_UP;
	if (strcmp(name, "DOWN") == 0)      return AKEY_DOWN;
	if (strcmp(name, "LEFT") == 0)      return AKEY_LEFT;
	if (strcmp(name, "RIGHT") == 0)     return AKEY_RIGHT;
	if (strcmp(name, "BREAK") == 0)     return AKEY_BREAK;
	if (strcmp(name, "HELP") == 0)      return AKEY_HELP;
	if (strcmp(name, "CLEAR") == 0)     return AKEY_CLEAR;
	return AKEY_NONE;
}

static void keypipe_process_line(char *line)
{
	int n;
	int k;
	/* Strip CR/LF/whitespace */
	n = (int)strlen(line);
	while (n > 0 && (line[n-1] == ' ' || line[n-1] == '\t' || line[n-1] == '\r')) {
		line[--n] = 0;
	}
	if (n == 0) return;
	if (strncmp(line, "KEY ", 4) == 0) {
		const char *arg = line + 4;
		while (*arg == ' ' || *arg == '\t') arg++;
		if (arg[0] != 0 && arg[1] == 0) {
			k = keypipe_ascii_to_akey((unsigned char)arg[0]);
		} else {
			k = keypipe_named_to_akey(arg);
		}
		if (k != AKEY_NONE) keypipe_enqueue(k);
	} else if (strcmp(line, "BUTTON START") == 0) {
		keypipe_consol &= ~INPUT_CONSOL_START;
	} else if (strcmp(line, "BUTTON SELECT") == 0) {
		keypipe_consol &= ~INPUT_CONSOL_SELECT;
	} else if (strcmp(line, "BUTTON OPTION") == 0) {
		keypipe_consol &= ~INPUT_CONSOL_OPTION;
	} else if (strcmp(line, "BUTTON RESET") == 0) {
		keypipe_enqueue(AKEY_WARMSTART);
	} else if (strcmp(line, "BUTTON COLDSTART") == 0) {
		keypipe_enqueue(AKEY_COLDSTART);
	} else if (strcmp(line, "BUTTON RELEASE") == 0) {
		keypipe_consol = INPUT_CONSOL_NONE;
	}
	/* Unknown lines silently ignored. */
}

static void keypipe_poll(void)
{
	int start;
	int i;
	if (keypipe_fd < 0) return;
	while (keypipe_buf_len < (int)sizeof(keypipe_buf) - 1) {
		ssize_t n = read(keypipe_fd, keypipe_buf + keypipe_buf_len,
		                 sizeof(keypipe_buf) - 1 - keypipe_buf_len);
		if (n > 0) {
			keypipe_buf_len += (int)n;
		} else if (n == 0) {
			/* Writer closed; reopen non-blocking to keep listening. */
			break;
		} else {
			/* EAGAIN/EWOULDBLOCK — no data right now. */
			break;
		}
	}
	keypipe_buf[keypipe_buf_len] = 0;
	start = 0;
	for (i = 0; i < keypipe_buf_len; i++) {
		if (keypipe_buf[i] == '\n') {
			keypipe_buf[i] = 0;
			keypipe_process_line(keypipe_buf + start);
			start = i + 1;
		}
	}
	if (start > 0) {
		memmove(keypipe_buf, keypipe_buf + start, keypipe_buf_len - start);
		keypipe_buf_len -= start;
	} else if (keypipe_buf_len >= (int)sizeof(keypipe_buf) - 1) {
		/* No newline seen and buffer full — drop, avoid wedging. */
		keypipe_buf_len = 0;
	}
}
/* ============== end keypipe support =============================== */

int PLATFORM_Initialise(int *argc, char *argv[])
{
	int i;
	int j;
	const char *keypipe_path = NULL;

	for (i = j = 1; i < *argc; i++) {
		int help_only = (strcmp(argv[i], "-help") == 0);
		if (strcmp(argv[i], "-left") == 0)
			curses_mode = CURSES_LEFT;
		else if (strcmp(argv[i], "-central") == 0)
			curses_mode = CURSES_CENTRAL;
		else if (strcmp(argv[i], "-right") == 0)
			curses_mode = CURSES_RIGHT;
		else if (strcmp(argv[i], "-wide1") == 0)
			curses_mode = CURSES_WIDE_1;
		else if (strcmp(argv[i], "-wide2") == 0)
			curses_mode = CURSES_WIDE_2;
		else if (strcmp(argv[i], "-keypipe") == 0) {
			if (i + 1 >= *argc) {
				Log_print("Missing argument for -keypipe");
				return FALSE;
			}
			keypipe_path = argv[++i];
		}
		else {
			if (help_only) {
				Log_print("\t-central         Center emulated screen\n"
				       "\t-left            Align left\n"
				       "\t-right           Align right (on 80 columns)\n"
				       "\t-wide1           Use 80 columns\n"
				       "\t-wide2           Use 80 columns, display twice\n"
				       "\t-keypipe <path>  Read key/button cmds from FIFO; suppress curses display"
				      );
			}
			argv[j++] = argv[i];
		}
	}

	*argc = j;

	if (keypipe_path != NULL) {
		keypipe_fd = open(keypipe_path, O_RDONLY | O_NONBLOCK);
		if (keypipe_fd < 0) {
			fprintf(stderr, "atari800: -keypipe: cannot open '%s': %s\n",
			        keypipe_path, strerror(errno));
			return FALSE;
		}
		keypipe_active = 1;
	}

	if (!keypipe_active) {
		initscr();
		noecho();
		cbreak();					/* Don't wait for carriage return */
		keypad(stdscr, TRUE);
		curs_set(0);				/* Disable Cursor */
		nodelay(stdscr, 1);			/* Don't block for keypress */
	}

#ifdef SOUND
	if (!Sound_Initialise(argc, argv))
		return FALSE;
#endif

	return TRUE;
}

int PLATFORM_Exit(int run_monitor)
{
	if (!keypipe_active) {
		curs_set(1);
		endwin();
	}
	Log_flushlog();

	if (run_monitor && MONITOR_Run()) {
		if (!keypipe_active) curs_set(0);
		return TRUE;
	}
	return FALSE;
}

void curses_clear_screen(void)
{
	int x;
	int y;
	for (y = 0; y < 24; y++)
		for (x = 0; x < 40; x++)
			curses_screen[y][x] = ' ';
}

void curses_clear_rectangle(int x1, int y1, int x2, int y2)
{
	int x;
	int y;
	for (y = y1; y <= y2; y++)
		for (x = x1; x <= x2; x++)
			curses_screen[y][x] = ' ';
}

void curses_putch(int x, int y, int ascii, UBYTE fg, UBYTE bg)
{
	/* handle line drawing chars */
	switch (ascii) {
	case 18:
		ascii = '-';
		break;
	case 17:
	case 3:
		ascii = '/';
		break;
	case 26:
	case 5:
		ascii = '\\';
		break;
	case 124:
		ascii = '|';
		break;
	default:
		break;
	}
	if ((bg & 0xf) > (fg & 0xf))
		curses_screen[y][x] = ascii + A_REVERSE;
	else
		curses_screen[y][x] = ascii;
}

void curses_display_line(int anticmode, const UBYTE *screendata)
{
	int y;
	int *p;
	int w;
	if (ANTIC_ypos < 32 || ANTIC_ypos >= 224)
		return;
	y = (ANTIC_ypos >> 3) - 4;
	p = &(curses_screen[y][0]);
	switch (anticmode) {
	case 2:
	case 3:
	case 4:
	case 5:
		switch (ANTIC_DMACTL & 3) {
		case 1:
			p += 4;
			w = 32;
			break;
		case 2:
			w = 40;
			break;
		case 3:
			screendata += 4;
			w = 40;
			break;
		default:
			return;
		}
		do {
			static const int offset[8] = {
				0x20,                       /* 0x00-0x1f: Numbers + !"$% etc. */
				0x20,                       /* 0x20-0x3f: Upper Case Characters */
				A_BOLD,                     /* 0x40-0x5f: Control Characters */
				0,                          /* 0x60-0x7f: Lower Case Characters */
				-0x80 + 0x20 + A_REVERSE,   /* 0x80-0x9f: Numbers + !"$% etc. */
				-0x80 + 0x20 + A_REVERSE,   /* 0xa0-0xbf: Upper Case Characters */
				-0x80 + A_BOLD + A_REVERSE, /* 0xc0-0xdf: Control Characters */
				-0x80 + A_REVERSE           /* 0xe0-0xff: Lower Case Characters */
			};
			UBYTE c = *screendata++;
			/* PDCurses prints '\x7f' as "^?".
			   This causes problems if this is the last character in line.
			   Use bold '>' for Atari's Tab symbol (filled right-pointing triangle). */
			if (c == 0x7f)
				*p = '>' + A_BOLD;
			else if (c == 0xff)
				*p = '>' + A_BOLD + A_REVERSE;
			else
				*p = c + offset[c >> 5];
			p++;
		} while (--w);
		break;
	case 6:
	case 7:
		switch (ANTIC_DMACTL & 3) {
		case 1:
			p += 12;
			w = 16;
			break;
		case 2:
			p += 10;
			w = 20;
			break;
		case 3:
			p += 8;
			w = 24;
			break;
		default:
			return;
		}
		{
#define LIGHT_THRESHOLD 0x0c
			int light[4];
			light[0] = (GTIA_COLPF0 & 0x0e) >= LIGHT_THRESHOLD ? 0x20 + A_BOLD : 0x20;
			light[1] = (GTIA_COLPF1 & 0x0e) >= LIGHT_THRESHOLD ? -0x40 + 0x20 + A_BOLD : -0x40 + 0x20;
			light[2] = (GTIA_COLPF2 & 0x0e) >= LIGHT_THRESHOLD ? -0x80 + 0x20 + A_BOLD : -0x80 + 0x20;
			light[3] = (GTIA_COLPF3 & 0x0e) >= LIGHT_THRESHOLD ? -0xc0 + 0x20 + A_BOLD : -0xc0 + 0x20;
			do {
				*p++ = *screendata + light[*screendata >> 6];
				screendata++;
			} while (--w);
		}
		break;
	default:
		break;
	}
}

void PLATFORM_DisplayScreen(void)
{
	int x;
	int y;
	if (keypipe_active) return;
	for (y = 0; y < 24; y++) {
		for (x = 0; x < 40; x++) {
			int ch = curses_screen[y][x];
			switch (curses_mode) {
			default:
			case CURSES_LEFT:
				move(y, x);
				break;
			case CURSES_CENTRAL:
				move(y, 20 + x);
				break;
			case CURSES_RIGHT:
				move(y, 40 + x);
				break;
			case CURSES_WIDE_1:
				move(y, x + x);
				break;
			case CURSES_WIDE_2:
				move(y, x + x);
				addch(ch);
				ch = ' ' + (ch & A_REVERSE);
				break;
			}
			addch(ch);
		}
	}
	refresh();
}

int PLATFORM_Keyboard(void)
{
	int keycode;
	if (keypipe_active) {
		keypipe_poll();
		INPUT_key_consol = keypipe_consol;
		BINLOAD_pause_loading = FALSE;
		return keypipe_dequeue();
	}
	keycode = getch();

#if 0
	/* for debugging */
	if (keycode > 0) {
		Atari800_ErrExit();
		printf("keycode == %d (0x%x)\n", keycode, keycode);
		exit(1);
	}
#endif

	BINLOAD_pause_loading = FALSE;

	INPUT_key_consol = INPUT_CONSOL_NONE;

	switch (keycode) {
	case 0x01:
		keycode = AKEY_CTRL_a;
		break;
	case 0x02:
		keycode = AKEY_CTRL_b;
		break;
	case 0x03 :
		keycode = AKEY_CTRL_c;
		break;
	case 0x04:
		keycode = AKEY_CTRL_d;
		break;
	case 0x05:
		keycode = AKEY_CTRL_e;
		break;
	case 0x06:
		keycode = AKEY_CTRL_f;
		break;
	case 0x07:
		keycode = AKEY_CTRL_g;
		break;
/*
	case 0x08:
		keycode = AKEY_CTRL_h;
		break;
 */
	case 0x09:
		keycode = AKEY_TAB;
		break;
/*
	case 0x0a:
		keycode = AKEY_CTRL_j;
		break;
 */
	case 0x0b:
		keycode = AKEY_CTRL_k;
		break;
	case 0x0c:
		keycode = AKEY_CTRL_l;
		break;
/*
	case 0x0d:
		keycode = AKEY_CTRL_m;
		break;
 */
	case 0x0e:
		keycode = AKEY_CTRL_n;
		break;
	case 0x0f:
		keycode = AKEY_CTRL_o;
		break;
	case 0x10:
		keycode = AKEY_CTRL_p;
		break;
	case 0x11:
		keycode = AKEY_CTRL_q;
		break;
	case 0x12:
		keycode = AKEY_CTRL_r;
		break;
	case 0x13:
		keycode = AKEY_CTRL_s;
		break;
	case 0x14:
		keycode = AKEY_CTRL_t;
		break;
	case 0x15:
		keycode = AKEY_CTRL_u;
		break;
	case 0x16:
		keycode = AKEY_CTRL_v;
		break;
	case 0x17:
		keycode = AKEY_CTRL_w;
		break;
	case 0x18:
		keycode = AKEY_CTRL_x;
		break;
	case 0x19:
		keycode = AKEY_CTRL_y;
		break;
	case 0x1a:
		keycode = AKEY_CTRL_z;
		break;
	case '`':
		keycode = AKEY_CAPSTOGGLE;
		break;
	case '!':
		keycode = AKEY_EXCLAMATION;
		break;
	case '"':
		keycode = AKEY_DBLQUOTE;
		break;
	case '#':
		keycode = AKEY_HASH;
		break;
	case '$':
		keycode = AKEY_DOLLAR;
		break;
	case '%':
		keycode = AKEY_PERCENT;
		break;
	case '&':
		keycode = AKEY_AMPERSAND;
		break;
	case '\'':
		keycode = AKEY_QUOTE;
		break;
	case '@':
		keycode = AKEY_AT;
		break;
	case '(':
		keycode = AKEY_PARENLEFT;
		break;
	case ')':
		keycode = AKEY_PARENRIGHT;
		break;
	case '[':
		keycode = AKEY_BRACKETLEFT;
		break;
	case ']':
		keycode = AKEY_BRACKETRIGHT;
		break;
	case '<':
		keycode = AKEY_LESS;
		break;
	case '>':
		keycode = AKEY_GREATER;
		break;
	case '=':
		keycode = AKEY_EQUAL;
		break;
	case '?':
		keycode = AKEY_QUESTION;
		break;
#ifdef PADMINUS
	case PADMINUS:
#endif
	case '-':
		keycode = AKEY_MINUS;
		break;
#ifdef PADPLUS
	case PADPLUS:
#endif
	case '+':
		keycode = AKEY_PLUS;
		break;
#ifdef PADSTAR
	case PADSTAR:
#endif
	case '*':
		keycode = AKEY_ASTERISK;
		break;
#ifdef PADSLASH
	case PADSLASH:
#endif
	case '/':
		keycode = AKEY_SLASH;
		break;
	case ':':
		keycode = AKEY_COLON;
		break;
	case ';':
		keycode = AKEY_SEMICOLON;
		break;
	case ',':
		keycode = AKEY_COMMA;
		break;
	case '.':
		keycode = AKEY_FULLSTOP;
		break;
	case '_':
		keycode = AKEY_UNDERSCORE;
		break;
	case '^':
		keycode = AKEY_CIRCUMFLEX;
		break;
	case '\\':
		keycode = AKEY_BACKSLASH;
		break;
	case '|':
		keycode = AKEY_BAR;
		break;
	case ' ':
		keycode = AKEY_SPACE;
		break;
	case '0':
		keycode = AKEY_0;
		break;
	case '1':
		keycode = AKEY_1;
		break;
	case '2':
		keycode = AKEY_2;
		break;
	case '3':
		keycode = AKEY_3;
		break;
	case '4':
		keycode = AKEY_4;
		break;
	case '5':
		keycode = AKEY_5;
		break;
	case '6':
		keycode = AKEY_6;
		break;
	case '7':
		keycode = AKEY_7;
		break;
	case '8':
		keycode = AKEY_8;
		break;
	case '9':
		keycode = AKEY_9;
		break;
	case 'a':
		keycode = AKEY_a;
		break;
	case 'b':
		keycode = AKEY_b;
		break;
	case 'c':
		keycode = AKEY_c;
		break;
	case 'd':
		keycode = AKEY_d;
		break;
	case 'e':
		keycode = AKEY_e;
		break;
	case 'f':
		keycode = AKEY_f;
		break;
	case 'g':
		keycode = AKEY_g;
		break;
	case 'h':
		keycode = AKEY_h;
		break;
	case 'i':
		keycode = AKEY_i;
		break;
	case 'j':
		keycode = AKEY_j;
		break;
	case 'k':
		keycode = AKEY_k;
		break;
	case 'l':
		keycode = AKEY_l;
		break;
	case 'm':
		keycode = AKEY_m;
		break;
	case 'n':
		keycode = AKEY_n;
		break;
	case 'o':
		keycode = AKEY_o;
		break;
	case 'p':
		keycode = AKEY_p;
		break;
	case 'q':
		keycode = AKEY_q;
		break;
	case 'r':
		keycode = AKEY_r;
		break;
	case 's':
		keycode = AKEY_s;
		break;
	case 't':
		keycode = AKEY_t;
		break;
	case 'u':
		keycode = AKEY_u;
		break;
	case 'v':
		keycode = AKEY_v;
		break;
	case 'w':
		keycode = AKEY_w;
		break;
	case 'x':
		keycode = AKEY_x;
		break;
	case 'y':
		keycode = AKEY_y;
		break;
	case 'z':
		keycode = AKEY_z;
		break;
	case 'A':
		keycode = AKEY_A;
		break;
	case 'B':
		keycode = AKEY_B;
		break;
	case 'C':
		keycode = AKEY_C;
		break;
	case 'D':
		keycode = AKEY_D;
		break;
	case 'E':
		keycode = AKEY_E;
		break;
	case 'F':
		keycode = AKEY_F;
		break;
	case 'G':
		keycode = AKEY_G;
		break;
	case 'H':
		keycode = AKEY_H;
		break;
	case 'I':
		keycode = AKEY_I;
		break;
	case 'J':
		keycode = AKEY_J;
		break;
	case 'K':
		keycode = AKEY_K;
		break;
	case 'L':
		keycode = AKEY_L;
		break;
	case 'M':
		keycode = AKEY_M;
		break;
	case 'N':
		keycode = AKEY_N;
		break;
	case 'O':
		keycode = AKEY_O;
		break;
	case 'P':
		keycode = AKEY_P;
		break;
	case 'Q':
		keycode = AKEY_Q;
		break;
	case 'R':
		keycode = AKEY_R;
		break;
	case 'S':
		keycode = AKEY_S;
		break;
	case 'T':
		keycode = AKEY_T;
		break;
	case 'U':
		keycode = AKEY_U;
		break;
	case 'V':
		keycode = AKEY_V;
		break;
	case 'W':
		keycode = AKEY_W;
		break;
	case 'X':
		keycode = AKEY_X;
		break;
	case 'Y':
		keycode = AKEY_Y;
		break;
	case 'Z':
		keycode = AKEY_Z;
		break;
	case 0x1b:
		keycode = AKEY_ESCAPE;
		break;
	case KEY_F0 + 1:
		keycode = AKEY_UI;
		break;
	case KEY_F0 + 2:
		INPUT_key_consol &= ~INPUT_CONSOL_OPTION;
		keycode = AKEY_NONE;
		break;
	case KEY_F0 + 3:
		INPUT_key_consol &= ~INPUT_CONSOL_SELECT;
		keycode = AKEY_NONE;
		break;
	case KEY_F0 + 4:
		INPUT_key_consol &= ~INPUT_CONSOL_START;
		keycode = AKEY_NONE;
		break;
	case KEY_F0 + 5:
		keycode = AKEY_WARMSTART;
		break;
#ifdef KEY_HELP
	case KEY_HELP:
#endif
#ifdef KEY_SHELP
	case KEY_SHELP:
#endif
#ifdef KEY_LHELP
	case KEY_LHELP:
#endif
	case KEY_F0 + 6:
		keycode = AKEY_HELP;
		break;
#ifdef KEY_BREAK
	case KEY_BREAK:
#endif
	case KEY_F0 + 7:
		if (BINLOAD_wait_active) {
			BINLOAD_pause_loading = TRUE;
			keycode = AKEY_NONE;
		}
		else
			keycode = AKEY_BREAK;
		break;
	case KEY_F0 + 8:
		keycode = PLATFORM_Exit(TRUE) ? AKEY_NONE : AKEY_EXIT;
		break;
	case KEY_F0 + 9:
		keycode = AKEY_EXIT;
		break;
	case KEY_F0 + 10:
		keycode = AKEY_SCREENSHOT;
		break;
	case KEY_DOWN:
		keycode = AKEY_DOWN;
		break;
	case KEY_LEFT:
		keycode = AKEY_LEFT;
		break;
	case KEY_RIGHT:
		keycode = AKEY_RIGHT;
		break;
	case KEY_UP:
		keycode = AKEY_UP;
		break;
	case 8:
	case 127:
#ifdef KEY_BACKSPACE
# if KEY_BACKSPACE != 8 && KEY_BACKSPACE != 127
	case KEY_BACKSPACE:
# endif
#endif
		keycode = AKEY_BACKSPACE;
		break;
#ifdef PADENTER
	case PADENTER:
#endif
	case KEY_ENTER:
	case '\n':
		keycode = AKEY_RETURN;
		break;
#ifdef KEY_HOME
	case KEY_HOME:
		keycode = AKEY_CLEAR;
		break;
#endif
#ifdef KEY_CLEAR
	case KEY_CLEAR:
		keycode = AKEY_CLEAR;
		break;
#endif
#ifdef KEY_IC
	case KEY_IC:
		keycode = AKEY_INSERT_CHAR;
		break;
#endif
#ifdef KEY_IL
	case KEY_IL:
		keycode = AKEY_INSERT_LINE;
		break;
#endif
#ifdef KEY_DC
	case KEY_DC:
		keycode = AKEY_DELETE_CHAR;
		break;
#endif
#ifdef KEY_DL
	case KEY_DL:
		keycode = AKEY_DELETE_LINE;
		break;
#endif
#ifdef KEY_STAB
	case KEY_STAB:
		keycode = AKEY_SETTAB;
		break;
#endif
#ifdef KEY_CTAB
	case KEY_CTAB:
		keycode = AKEY_CLRTAB;
		break;
#endif
#ifdef ALT_A
	/* PDCurses specific */
	case ALT_A:
		UI_alt_function = UI_MENU_ABOUT;
		keycode = AKEY_UI;
		break;
	case ALT_C:
		UI_alt_function = UI_MENU_CARTRIDGE;
		keycode = AKEY_UI;
		break;
	case ALT_D:
		UI_alt_function = UI_MENU_DISK;
		keycode = AKEY_UI;
		break;
	case ALT_L:
		UI_alt_function = UI_MENU_LOADSTATE;
		keycode = AKEY_UI;
		break;
	case ALT_O:
		UI_alt_function = UI_MENU_SOUND;
		keycode = AKEY_UI;
		break;
	case ALT_R:
		UI_alt_function = UI_MENU_RUN;
		keycode = AKEY_UI;
		break;
	case ALT_S:
		UI_alt_function = UI_MENU_SAVESTATE;
		keycode = AKEY_UI;
		break;
	case ALT_T:
		UI_alt_function = UI_MENU_CASSETTE;
		keycode = AKEY_UI;
		break;
	case ALT_W:
		UI_alt_function = UI_MENU_SOUND_RECORDING;
		keycode = AKEY_UI;
		break;
	case ALT_Y:
		UI_alt_function = UI_MENU_SYSTEM;
		keycode = AKEY_UI;
		break;
#endif
	default:
		keycode = AKEY_NONE;
		break;
	}
	return keycode;
}

int PLATFORM_PORT(int num)
{
	return 0xff;
}

int PLATFORM_TRIG(int num)
{
	return 1;
}

int main(int argc, char **argv)
{
	int i;
	/* If -keypipe is present, line-buffer stdout/stderr immediately so the
	   monitor prompt + module init logs reach the controlling subprocess
	   without sitting in stdio block buffers. setvbuf must run before any
	   I/O on the stream, so we can't defer this to PLATFORM_Initialise. */
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-keypipe") == 0) {
			setvbuf(stdout, NULL, _IONBF, 0);
			setvbuf(stderr, NULL, _IONBF, 0);
			break;
		}
	}

	/* initialise Atari800 core */
	if (!Atari800_Initialise(&argc, argv))
		return 3;

	/* If -monitor was passed, drop into the monitor before the first
	   frame. The SDL build does this in sdl/main.c; the curses build
	   was missing it (start_in_monitor was set but never honoured),
	   which left the prompt invisible to subprocess drivers. */
	if (Atari800_start_in_monitor) {
		if (!Atari800_Exit(TRUE))
			exit(0);
	}

	/* main loop */
	for (;;) {
		INPUT_key_code = PLATFORM_Keyboard();
		Atari800_Frame();
		if (Atari800_display_screen)
			PLATFORM_DisplayScreen();
	}
}
