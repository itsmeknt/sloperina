/* Drowning (FINDINGS 9.47): the actors that drown in deep water and come back (cuccos, dogs, horses and Epona), their
 * drown timer watch (watches.h W_DROWN) and where they come back, drawn with the air walls' lines (airwall.c). */
#ifndef DROWNVIEW_H
#define DROWNVIEW_H

#include <stdbool.h>
#include <stdint.h>

/* what its AI does when it drowns: none, or the cucco's, the dog's or the horse's way (game thread; looked up again
 * every second) */
enum { DV_NONE, DV_CUCCO, DV_DOG, DV_HORSE };
int drownview_kind(uintptr_t actor);
static inline bool drownview_has(uintptr_t actor) { return drownview_kind(actor) != 0; }

/* where it comes back: a cucco where it last landed safely (its blackboard's WarpPos) or else its home, a dog at
 * home, a horse where it last landed (if that spot's safe, else the nearest safe one, found when it drowns) */
enum { DV_AT_NONE, DV_AT_HOME, DV_AT_WARP, DV_AT_LANDING, DV_AT_SAFE_SPOT /* none to show: not landed yet */ };
int drownview_respawn(uintptr_t actor, float out[3]);
/* the patch's drowning stub (z64hd.h drown_check, patch 8): while an actor is set, its "is it drowning" check says
 * yes, so its interrupt picker starts its drowning (InterruptDrown) as if it were in deep water, wherever it is.
 * Set for that many game frames (drownview_frame counts them), then cleared; actor 0 clears it at once. Available
 * where the build has the stub (1.1.1). drownview_force_left: the frames it still lasts (0: off) */
bool drownview_force_available(void);
void drownview_force(uintptr_t actor, int32_t frames);
int32_t drownview_force_left(void);
/* a cucco's jump timeout while drowning: how long it waits to land after each jump out of the water before going on
 * (the game's 600 frames, 10 s; a held cucco waits it out at "jump 1 of 3"). Written into the cuccos' loaded drowning
 * module whenever one is looked up here (its drown watch, forcedrown); drownview_jump_apply writes a new value
 * at once. 60 frames a second */
#define DROWNVIEW_JUMP_FRAMES 120
#define DROWNVIEW_JUMP_GAME   600
extern int32_t drownview_jump_frames;
void drownview_jump_apply(void);
/* a cucco's respawn point (its blackboard's WarpPos) set: where it comes back after drowning until the game sets it
 * again (as it lands, or is carried, on safe ground); false if it isn't a cucco or its blackboard isn't found */
bool drownview_set_warp(uintptr_t actor, const float p[3]);

/* the drown watches (watches.h W_DROWN_STATE, W_DROWN, W_FADE_OUT, W_RESPAWN): the actor they're for (0: none;
 * forgotten when it goes), and their values: DW_STATE in words ("idle", "drowning" or a cucco's "in the water",
 * "looking for land", "jump 2 of 3"; "fading out", "hidden", "finding a safe spot", "respawned", "jumped out"), and in
 * frames DW_DROWN until it starts to fade out (a cucco: its step's), DW_FADE the fade out (its length before it, what's
 * left during it), DW_RESPAWN until it's put back; "-" when idle */
enum { DW_DROWN, DW_FADE, DW_RESPAWN, DW_STATE };
void drownview_watch(uintptr_t actor);
uintptr_t drownview_watched(void);
/* whether a watch is one of the drown watches (W_DROWN_STATE ... W_RESPAWN_Z), added and taken off together */
bool drownview_is_watch(int id);
/* the watched animal's respawn point (its pink ring's centre: where it's put back on the ground; a cucco is then
 * dropped from above it), for the respawn x/y/z watches; false if it has none to show */
bool drownview_respawn_point(float out[3]);
void drownview_text(int which, char *buf, int len);
bool drownview_address(uintptr_t *addr, int *mw_type);
bool drownview_lock_set(bool on);
bool drownview_is_locked(void);

/* each actor's own switch (debug > actors > browse, its options): its respawn point drawn; forgotten when it goes */
bool drownview_own(uintptr_t actor);
void drownview_toggle(uintptr_t actor);
bool drownview_active(void);

/* game thread, once a frame, before airwall_frame */
void drownview_frame(void);
/* log every stage a watched drowning steps through (its node, counts left against its length, its rate, the frame) */
extern bool drown_logged;
/* game thread: the respawn points' lines (from, to) and colours (AW_RESPAWN); how many */
#define DROWNVIEW_MAX_LINES 192
int drownview_lines(float ends[][2][3], uint8_t colours[], int max);

/* the watched cucco's frames until it's put back (the respawn watch's) while it's fading out or hidden, else -1 (also
 * for an actor that isn't the watched one) */
float drownview_cucco_respawn_in(uintptr_t actor);

/* debugging: the actor's drowning module, counters and respawn point to the log (remote "aidump") */
void drownview_dump(uintptr_t actor);
/* the module's nodes' state before a drown: kept when its actor is first drowned in this session and put back before
 * every later one, so a repeat drown runs like the first (game thread, before starting one) */
void drownview_fresh_state(uintptr_t actor);
/* debugging: the module's nodes and, for the one given, its words and the nodes they point at (remote "drownnodes") */
void drownview_nodes(uintptr_t actor, int want);

#endif
