/* Putting Link on a spot: **one** implementation of the game's own path, shared by remote control's `place` verb and by
 * the watch log's "put Link back". The verb is what the clients (tools/macro.py, well_replay.py) drive, and the client's
 * own repeats and comparison (macro.py's _check_place) live here too, so neither caller can drift from the contract the
 * clients proved against the game.
 *
 *   place_job_t        one place: what the verb is (position_set + position_load, re-issued while he isn't there, and the
 *                  verb's own "there" test — PLACE_NEAR_ENOUGH across x and z, and position.c done with its writes).
 *   place_until_t  the client's loop around one place: up to PLACE_TRIES of them, each read back on the place's own
 *                  frame and compared as macro.py compares it (all four numbers to PLACE_RESOLUTION, widened by
 *                  PLACE_RELATIVE for a far spot), and a metre and a degree off between two places that came back the
 *                  same, to shake a stuck place loose.
 *
 * Both run once a game frame, and both read the spot the way remote control's `status` does (link_drawn_pos and the
 * facing), because that is what the client compares. */
#ifndef PLACE_H
#define PLACE_H

#include <stdbool.h>

#include "link.h" /* vec3f_t */

/* the verb's own numbers (remote.c's place) */
#define PLACE_NEAR_ENOUGH 0.3  /* metres (across x and z) from the spot that count as there */
#define PLACE_RETRY       20   /* frames between loads of the position while he isn't */
#define PLACE_MAX         120  /* frames before one place gives up */
/* the client's own (macro.py) */
#define PLACE_TRIES       8    /* places of the spot asked for before it says it would not take */
#define PLACE_NUDGE       1.0  /* m and °: how far off the request he is put to shake a stuck place loose */
#define PLACE_RESOLUTION  1e-4 /* how close counts as the spot asked for */
#define PLACE_RELATIVE    1e-6 /* ... widened by this much of the number for a far spot (an f32's grid) */

typedef struct {
  bool   active;  /* the place is under way */
  bool   ok;      /* set when it finished: true if he was there */
  double x, y, z, facing;
  int    frames;
} place_job_t;

/* One place of Link at that spot: position_set() (which holds the spot and the facing) then position_load(). */
void place_begin(place_job_t *p, double x, double y, double z, double facing);

/* Once a game frame: true when it finished (p->ok says whether he was there). While he isn't, the load is issued again
 * every PLACE_RETRY frames (load position's first use after a map load may only find his record), for PLACE_MAX. */
bool place_step(place_job_t *p);

/* the spot and facing as remote control's `status` reads them: what the clients compare against */
bool place_spot(vec3f_t *pos, float *facing);

/* macro.py's comparison of one number, and of all four (PLACE_RESOLUTION, widened by PLACE_RELATIVE of the number) */
bool place_close(double asked, double got);
bool place_placed(const double want[4], const vec3f_t *got, float facing);

typedef struct {
  place_job_t place;        /* the place under way */
  double  want[4];      /* x, y, z, facing */
  int     places;       /* places made so far, the nudged ones too (as the client counts them) */
  bool    active;
  bool    ok;           /* set when it finished: true if he is on the spot */
  bool    nudging;      /* the place under way asks for the nudged spot, and its reading is dropped */
  bool    have_last;    /* last/last_facing: the place before this one's reading */
  vec3f_t last;
  float   last_facing;
} place_until_t;

/* the client's loop (macro.py's _check_place), started: the first place of the spot asked for */
void place_until_begin(place_until_t *u, double x, double y, double z, double facing);

/* Once a game frame: true when it finished (u->ok says whether he is on the spot). A place that read back short is
 * asked again, and when two places come back on the same spot he is put a metre and a degree off first. */
bool place_until_step(place_until_t *u);

/* the spot asked for against his, in words, for the log and the screen */
void place_until_text(const place_until_t *u, char *out, int len);

#endif
