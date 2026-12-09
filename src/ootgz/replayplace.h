/* Put Link back where a watch log row had him: his position and facing, the speed he had, the item on ZR, the camera
 * and the ground probe.
 *
 * The move itself is **not** done here: it is `position_goto_facing()` (position.c) — the same writes, settle, locks,
 * retry and facing turn that **save / load position** makes, which is the path known to work in game. This file only
 * orchestrates around it: retry the place when the game refuses the spot (tools/macro.py's nudge, from the PC side of
 * the same limit), and, once he is there, put back what the teleport cannot: his speed, the item buttons, the camera's
 * view and orbit and pose, and the ground probe (which is cleared so the game rescans the ground where he is now).
 *
 * Everything it does is logged with the numbers it read, so a placement that doesn't take says where it stopped. */
#ifndef REPLAYPLACE_H
#define REPLAYPLACE_H

#include <stdbool.h>

#include "memfile.h" /* MEMFILE_CAMERA_BYTES: the camera's view and orbit a placement puts back */

/* what a row knows: the fields it can put back (a "-" in the table is one it couldn't read) */
enum {
  RP_POS = 1u << 0, RP_FACING = 1u << 1, RP_SPEED = 1u << 2, RP_VY = 1u << 3, RP_CAMERA = 1u << 4,
  RP_BUTTONS = 1u << 5,      /* the four item buttons (so the item on ZR is the one he had) */
  RP_CAMERA_STATE = 1u << 6, /* the player camera's own view and orbit fields (RP_CAMERA is its pose) */
};

typedef struct {
  float    x, y, z;            /* Link's feet */
  float    facing_deg;         /* 0 = +z */
  float    speed;              /* his speed across, in the direction he faces (the row has no velocity direction) */
  float    vy;                 /* his speed up */
  float    cam_eye[3], cam_at[3]; /* the render camera's own eye and look-at points, as they were (watches_camera_look) */
  unsigned known;              /* the RP_* bits that can be put back */
  char     map[24];            /* the map the row was in: it is only put back there */
  uint32_t buttons[4];         /* the item buttons then, each a choice's murmur3 (pouch_button) */
  uint8_t  camera[MEMFILE_CAMERA_BYTES]; /* the player camera's view and orbit (memfile_camera_put) */
} replay_place_t;

typedef enum {
  RP_OK,
  RP_BUSY,       /* a placement, a position load or a memfile is under way */
  RP_OTHER_MAP,  /* the row was in another map */
  RP_NO_LINK,    /* Link or his physics record isn't there (a load, the title screen), or position.c won't move him */
} replay_place_result_t;

/* game thread: start putting Link back where `want` had him; RP_OK when it is under way (then it runs on the frame
 * hook; the menu may stay open) */
replay_place_result_t replay_place_start(const replay_place_t *want);
void replay_place_frame(void); /* the frame hook, after memfile_frame */
bool replay_place_busy(void);

#endif
