/* When the game's world is live: the one test the watch log (watchlog.h) and the snapshot ring (memring.h) use to
 * decide whether to record this frame, and the two clocks they count with.
 *
 * Nothing is recorded while the sloperina menu is open, while the game is held (frame advance), on the game's pause
 * screen, item wheel, inventory, maps, save and game-over screens, during a map load or a warp, while a message
 * window is open (NPC dialogue) and during an event or cutscene. The emulator being paused needs nothing here: the
 * frame hook doesn't run then.
 *
 * The clocks stop while the gate is closed, so a pause doesn't use up a snapshot's interval or the watch log's time
 * column: "15 s" and "60 s" are 15 and 60 seconds of played game. */
#ifndef RECORDGATE_H
#define RECORDGATE_H

#include <stdbool.h>
#include <stdint.h>


typedef enum {
  RG_LIVE,          /* the world is running: record */
  RG_NO_SD,         /* the SD card isn't mounted: nothing can be written */
  RG_MENU,          /* the sloperina menu is open */
  RG_FRAME_ADVANCE, /* frame advance holds the game */
  RG_TITLE,         /* the title screen, or no map and no Link yet */
  RG_LOADING,       /* a map load or a warp is going on */
  RG_GAME_MENU,     /* the game's pause screen, inventory, map, save screen, game over... */
  RG_PAUSED,        /* the game's pause (the item wheel pauses this way too) */
  RG_DIALOG,        /* a message window is open (NPC dialogue) */
  RG_CUTSCENE,      /* an event or cutscene is running */
} recordgate_reason_t;

/* once per frame, from the frame hook, before anything is recorded */
void recordgate_frame(bool menu_open, bool frame_advance_paused);
bool recordgate_open(void);   /* false while the world isn't live */
recordgate_reason_t recordgate_reason(void);
const char *recordgate_reason_name(recordgate_reason_t reason);

/* Diagnosing it: one line of what the gate decided and what every test read (a value for each, not just the one that
 * decided). It is logged when the gate changes and when a recorder is turned on, and remote "replay" asks for it any
 * time; there is no periodic copy, so `log.txt` stays readable. */
void recordgate_report(char *buf, int len);
/* the reason of the last frame the sloperina menu wasn't open: what stopped the last recording, for the menu's
 * status lines (the menu itself always closes the gate, so the reason now is always "the menu is open") */
recordgate_reason_t recordgate_last_reason(void);
uint32_t recordgate_live_frames(void); /* frames of the game's world: doesn't advance while closed */
uint64_t recordgate_live_ticks(void);  /* sys_tick()s the same way, for seconds of played game */

#endif
