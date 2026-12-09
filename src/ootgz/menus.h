/* The menu tree (port of ootmenu.pyw's build_menus). */
#ifndef MENUS_H
#define MENUS_H

#include "menu.h"

extern menu_t menu_root;
void menus_build(void);
void menus_splash(void); /* gz's start-up splash */

/* defined in ootgz.c */
extern bool frame_advance, frame_advance_in_pause, pause_display;
/* the watches, the input display and the log are hidden while the game's pause screen or map is open,
 * and while its item wheel is */
extern bool hide_in_game_menus, hide_over_item_wheel;
/* settings > menu settings > watches / input display while exploring: shown while the free camera, the explorer, look
 * at actors or placing has the controller (hidden there at first) */
extern bool tools_show_watches, tools_show_input;
/* watches > show in free camera: the watches kept on screen in the free camera alone (debug > free camera, not the
 * explorer or the actor browser), whatever watches while exploring says (off at first) */
extern bool freecam_show_watches;
/* the world overlays (air walls, void out, save positions, the hookshot's hook, enemy health) are hidden while the
 * game's pause screen or map is open, and while its item wheel is with this (on at first; they fade out and in, so
 * they don't flash; off: they stay over the wheel as they were when it opened) */
extern bool hide_world_over_item_wheel;
/* the game paused in a way that hides the world overlays (see above) */
bool world_overlays_hidden(void);

void watches_sync(void);         /* rebuild the watches menu if the list changed */
void replay_sync(void);          /* rebuild debug > replay > snapshots if the ring changed */
/* remote "replay": everything the replay tab's two records are doing, a line each (watchlog.c, memring.c,
 * recordgate.c); how many lines were written */
int replay_report(char *out, int len);
void menus_research_frame(void); /* debug > pause research: logging, every frame */

#endif
