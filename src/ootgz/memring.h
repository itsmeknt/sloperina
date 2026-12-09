/* The snapshot ring: the memfile of every 15 seconds of play, the last four kept (a minute), written to the SD card
 * as ordinary .szm files, so one can be loaded from debug > memfiles > import afterwards.
 *
 * A snapshot is the same capture a memfile slot holds: the game's own GameData serialization plus the session fields,
 * the actors and the camera (memfile.c's memfile_capture_to). The slots are never touched: only the one capture
 * being taken is in memory, and it is freed as soon as the file is written.
 *
 * Issue source:
 *   sd:/sloperinaGZ/memfile-ring/ring-NNNN.szm   the newest four; NNNN counts up, so the highest is the newest and
 *                                               the one four back is deleted. What was there from before this
 *                                               switch was turned on is deleted first: an old snapshot is a lie
 *                                               about "the last minute".
 * Nothing is taken while recordgate.h says the world isn't live, and the 15 s is played time: a pause doesn't use
 * it up. A tick the game won't allow (a map load, an autosave, a cutscene, a memfile op of your own) is skipped and
 * taken as soon as it will. */
#ifndef MEMRING_H
#define MEMRING_H

#include <stdbool.h>
#include <stdint.h>

extern bool memring_enabled;     /* settings.ini snapshots; debug > replay > snapshots */
extern int  memring_interval_f;  /* the game's own frames between snapshots, whatever rate the emulator presents them at
                                  * (settings.ini snapshot_interval_frames; 900, 15 s, at first) */
#define MEMRING_KEEP 8           /* how many snapshots are kept (8 x the interval: two minutes at 15 s) */

/* game thread, once a frame: from the frame hook, after memfile_frame */
void memring_frame(void);

/* the menu's line: "snapshots: 12 taken, ring-0041.szm, 3 of 15 s, 4 kept" (or off, waiting, no SD card, failed) */
void memring_status(char *buf, int len);

/* What the replay menu shows: the last four, newest first (i = 0), each with its file. `version` goes up whenever
 * the ring changes, so the menu can be rebuilt (the slots in use). */
typedef struct {
  int      number;      /* the file is ring-NNNN.szm */
  uint32_t frame;       /* the game's frame when it was taken */
  char     clock[9];    /* the console's time then, "15:47:02" ("--:--:--" if it wasn't known) */
  unsigned left_f;      /* played frames until eight more push it out */
  unsigned ago_f;       /* ... and how many have been played since it was taken */
  float    x, y, z;     /* where Link was when it was taken */
  float    facing_deg;  /* ... and which way he faced (0..360, 0 = +z) */
  bool     have_pos, have_facing;
  char     map[64];
  char     path[64]; /* its .szm on the SD card: what debug > save / memfile management reads it from */
} memring_slot_t;
/* for remote "replay": what it is doing, in one line ("enabled=1 begun=1 failed=0 next=7 taken=6") */
void      memring_report(char *buf, int len);
uint32_t memring_version(void);
bool      memring_slot(int i, memring_slot_t *out); /* false: that one hasn't been taken yet */

#endif
