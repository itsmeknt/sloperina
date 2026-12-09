/* The watch log: one CSV row a frame while the watch box's values, the player's input or the map change, with the
 * frame, the game's own clock and Link's state on it, so what happened can be read back afterwards without a video.
 *
 * It runs from watches.c, right after the box's values are made (so a row says exactly what the box showed, and it
 * still records while the box is hidden). Which rows:
 *   - any watch's value (every entry in the list, hidden ones and memory watches too),
 *   - the box itself (a watch added, removed or retyped),
 *   - the map or spawn point (a load),
 *   - the player's input: a button pressed or let go, a stick pushed past a rest (or pushed from one of its eight
 *     directions to another, which the table shows by its cardinal letters beside its L or R, as "L.UR", fitted to
 *     the cell whole — the dots go when both sticks are shown, so both directions fit), or a button that went down
 *     and up within one frame (the "prs" column, which "inp" can't show).
 * Nothing is recorded while recordgate.h says the world isn't live.
 *
 * Columns: t (wall-clock seconds during which the world ran), ltime (the game's own frames; an emulator presenting
 * frames at another rate shows up as t differing from ltime/60), frame (the game's counter), map, spawn, link (AutoSaveMgr's
 * name for what Link is doing), x, y, z, facing, speed, act (his main action's id), wpn, gnd, lock, hand, zr,
 * dlg, evt, scr (the game's menu screen), wheel, inp (buttons held), prs (the ones that went down this frame), lx,
 * ly, rx, ry (the sticks, raw), and watches (the box, "name=value" pairs, in one quoted field). A "-" is a value
 * that can't be read. "#" lines describe the box each time it changes, so a reader can tell which watch is which.
 *
 * Files: sd:/sloperinaGZ/watchlog/watch-NNN.csv, rotated at 5 MB with the two newest kept (10 MB in all); the
 * newest is added to across sessions, as the flag log's flags-NNN.csv is. */
#ifndef WATCHLOG_H
#define WATCHLOG_H

#include <stdbool.h>
#include <stdint.h>

#include "replayplace.h"

extern bool watchlog_enabled;  /* settings.ini watch_log; debug > replay > watch log */
extern int  watchlog_file_mb; /* how big a file gets before the next one (settings.ini watch_log_mb; 5 at first) */

/* game thread: from watches_frame, once a frame, after the box's values are made */
void watchlog_frame(void);

/* The last rows, for debug > replay > watch log's box (newest first), one shape for every row: the game's frame,
 * where Link was, which way he faced, how fast he went, what was on ZR, and what the player's pad did on that frame
 * ("+A+L" pressed, "-A" let go, "stick L R" a stick moved). Which of the box's values changed, and to what, is in the
 * file's `watches` column (the box is the user's, so there is no fixed set of value columns). */
/* the rows kept in RAM for the table's scrollback: 3600 is a minute of a frame-by-frame trace at 60 fps (the entry is
 * ~330 B, so this is ~1.1 MiB of BSS; the file keeps every row whatever this says) */
#define WATCHLOG_LINES 3600
typedef struct {
  uint32_t frame;
  char     x[10], y[10], z[10];
  char     facing[10]; /* degrees, 0 = +z, or "-" */
  char     hs[10];     /* his speed across, as the speed watch measures it, or "-" */
  char     vy[10];     /* his speed up, as the y speed watch shows it, or "-" */
  char     act[6];     /* his main action id, or "-" */
  char     zr[6];      /* the item on ZR, or "-" */
  char     input[16]; /* what the table's input column shows: its summary (menus.c) */
  /* the same numbers, and the map, for "put Link back where this row had him" (replayplace.h) */
  char           map[24];
  replay_place_t place;
} watchlog_line_t;
int watchlog_line_count(void);                 /* how many are kept: 0 when nothing is recorded */
const watchlog_line_t *watchlog_line(int i);   /* 0 the newest, or 0 past the end */

/* the menu's line: "watch log: watch-003.csv, 412 rows, 1.2 of 5.0 MB" (or off, not started, no SD card, failed) */
/* The table's input cell, in cells (menus.c's WLOG_W_INPUT): the summary is made to fit it, so a direction is never
 * cut in half — a piece that doesn't fit whole is left out, and the file keeps both sticks' raw values anyway. */
#define WATCHLOG_INPUT_COLS 6

void watchlog_status(char *buf, int len);

/* for remote "replay": what it is doing, in one line ("enabled=1 open=1 failed=0 file=... rows=0 bytes=0 lines=0") */
void watchlog_report(char *buf, int len);

#endif
