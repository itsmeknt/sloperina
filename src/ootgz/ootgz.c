/* ootgz: a gz-style practice menu for Ocarina of Time (Switch 2), loaded by the game itself.
 *
 * How it gets control (BUILDING.md has the details):
 *   1. The game's exefs gets this module as subsdk9. rtld loads it with the game's other
 *      modules, links its imports (nnMain from main; nn::hid, vsnprintf... from sdk) and
 *      calls ootgz_module_init (DT_INIT) before the game starts.
 *   2. An IPS patch on main redirects the per-frame GameData unlock (FINDINGS §3) to a stub
 *      in main's code cave. The stub loads a pointer from a slot in main's bss and jumps to
 *      it if it's set, or runs the original unlock otherwise.
 *   3. ootgz_module_init checks the patch is the matching one and stores ootgz_frame_entry
 *      in the slot. From then on the module runs on the game's thread once per frame, right
 *      where the old patch handled the menu's requests, so the game's own functions are
 *      safe to call (give items, redraw screens...).
 */
#include "age.h"
#include "cheats.h"
#include "gamedata.h"
#include "gamefont.h"
#include "gameimage.h"
#include "uishader.h"
#include "gfx.h"
#include "input.h"
#include "job.h"
#include "link.h"
#include "menu.h"
#include "menus.h"
#include "airwall.h"
#include "binds.h"
#include "lang.h"
#include "enemyhp.h"
#include "flaglog.h"
#include "recordgate.h"
#include "memring.h"
#include "replayplace.h"
#include "savebackup.h"
#include "overlayui.h"
#include "divetest.h"
#include "cuccotest.h"
#include "levitate.h"
#include "settings.h"
#include "voidmap.h"
#include "trail.h"
#include "drownview.h"
#include "guardview.h"
#include "hitview.h"
#include "interactview.h"
#include "warp.h"
#include "watches.h"
#include "nvn.h"
#include "ootgz_version.h"
#include "pouch.h"
#include "savepos.h"
#include "memfile.h"
#include "ragdoll.h"
#include "timeofday.h"
#include "title.h"
#include "tpose.h"
#include "gamepatch.h"
#include "hsstore.h"
#include "lank.h"
#include "markers.h"
#include "remake.h"
#include "actorsmenu.h"
#include "freecam.h"
#include "pausemgr.h"
#include "placer.h"
#include "remote.h"
#include "eventskip.h"
#include "position.h"
#include "lock.h"
#include "sys.h"
#include "z64hd.h"
#include "z64hd_builds.h"

uintptr_t z64hd_main;
const struct z64hd_build *z64hd_game;

/* exported by main */
extern void nnMain(void);

typedef uint64_t (*gd_unlock_t)(void *lock);

static bool started;
static uint32_t frames_run;


/* --- frame advance ---------------------------------------------------------------------------
 * With it on (settings > frame advance), a tap of its command (binds.h CMD_ADVANCE, L unless changed in
 * settings > rebind commands; menu closed) pauses the game: this hook, on the game's thread, holds it here, as a
 * debugger's breakpoint would. While held, a tap lets one frame through, and the run command (L + L3) lets it
 * run again; the menu still opens and works as usual. gz's pause icon shows at the top left. A bind of one
 * button is never seen by the game while it's on.
 * As in gz, everything else can be held or pressed meanwhile (the stick, A, Z...): the frame let
 * through reads the controller as it is, plus what was buffered while paused. A press that another button
 * cancels (a shortcut that starts with the same button, e.g. R + d-up with frame advance on R) isn't a tap,
 * so it doesn't pause the game.
 * While the game's own pause is on (its pause screen or an item menu), the button is left to the game
 * and can't start frame advance, unless "in pause screen" is ticked (frame_advance_in_pause; off by
 * default). Once paused by frame advance, stepping into the pause screen still works as before.
 * Off until it's ticked (settings_load turns it off once in files from before settings_version 1). */
bool frame_advance = false;
bool frame_advance_in_pause = false;
bool pause_display = true;
bool hide_in_game_menus = true;
bool hide_over_item_wheel = false;
bool hide_world_over_item_wheel = true;

bool world_overlays_hidden(void)
{
  if (!gd_game_paused(0, 0))
    return false;
  return gd_game_menu_screen() || hide_world_over_item_wheel; /* the pause screen or map, or the wheel if asked */
}

/* settings > menu settings > hide in game menus: the game's own menus (Plus, Minus) are open, or opening (from the frame
 * after they start to fade in). settings > menu settings > hide over item wheel: the item wheel, which pauses the same way
 * but shows no menu screen (FINDINGS §9.1). gfx_frame keeps the HUD shown while sloperinaGZ's menu is open
 * (it can be moved then). */
static bool hud_hidden(void)
{
  if (!gd_game_pausing() && !gd_game_paused(0, 0))
    return false;
  return gd_game_menu_screen() ? hide_in_game_menus : hide_over_item_wheel;
}

/* Held (not as a shortcut) for FA_HOLD_MS, the button advances a frame every FA_REPEAT_MS
 * until it's let go. The wait leaves room for a tap that's a little long. */
#define FA_HOLD_MS 400
#define FA_REPEAT_MS 66

/* The menu uses the button too (L selects; a warp closes the menu on the same press). While the menu
 * is open, on the frame it closes, until the button is let go and for FA_AFTER_MENU_MS after, the
 * button isn't frame advance's. */
#define FA_AFTER_MENU_MS 250

/* While paused, how long to sleep between polls of the controller (about one 60 Hz frame). */
#define FA_POLL_NS (16 * 1000 * 1000)

static bool fa_paused;
static bool fa_by_remote;       /* held by a script (remote.h's pause and step): also with frame advance off */
static bool fa_button_down;     /* the button went down and hasn't been let go yet */
static bool fa_not_a_tap;       /* something else was pressed while it was down */
static uint64_t fa_button_down_at;
static bool fa_repeating;       /* held long enough that it's stepping frames on its own */
static uint64_t fa_last_repeat_at;
static bool fa_menu_was_open;   /* the menu was open at the start of this frame */
static bool fa_blocked_after_menu;
static uint64_t fa_menu_closed_at;

/* What the frame advance button did this frame. */
typedef enum {
  FA_NOTHING = 0,
  FA_TAP = 1,    /* pressed and let go on its own */
  FA_RUN = 2,    /* the button + L3: run again */
  FA_REPEAT = 3, /* held while paused: another frame */
} fa_event_t;

static fa_event_t fa_read_button(void)
{
  uint32_t button = cmd_mask(CMD_ADVANCE);
  uint32_t held = input_held();
  uint64_t ticks_per_ms = sys_tick_freq() / 1000;
  uint64_t now = sys_tick();

  /* the menu's, the placer's (its L and R are its own); the free camera's only with frame advance off */
  if (menu_current || fa_menu_was_open || placer_active || (freecam_on && !frame_advance)) {
    fa_button_down = false;
    fa_blocked_after_menu = true;
    fa_menu_closed_at = now;
    return FA_NOTHING;
  }
  if (fa_blocked_after_menu) {
    if ((held & button) || now - fa_menu_closed_at < FA_AFTER_MENU_MS * ticks_per_ms)
      return FA_NOTHING;
    fa_blocked_after_menu = false;
  }

  if (cmd_pressed(CMD_RUN)) {
    fa_not_a_tap = true;
    return FA_RUN;
  }
  if (cmd_pressed(CMD_ADVANCE)) {
    fa_button_down = true;
    fa_not_a_tap = false;
    fa_button_down_at = sys_tick();
    fa_repeating = false;
  }
  if (!fa_button_down)
    return FA_NOTHING;
  if (cmd_cancelled(CMD_ADVANCE)) /* another button: a shortcut, or the run command */
    fa_not_a_tap = true;

  if (!cmd_active(CMD_ADVANCE)) {
    if (fa_not_a_tap && (held & button))
      return FA_NOTHING; /* after a shortcut: over once its buttons are let go */
    bool tap = !fa_not_a_tap && !fa_repeating; /* a hold already advanced: no extra frame */
    fa_button_down = false;
    fa_repeating = false;
    return tap ? FA_TAP : FA_NOTHING;
  }

  /* Held: after FA_HOLD_MS, a frame every FA_REPEAT_MS (only while paused, in fa_hold_game). */
  bool held_long_enough = now - fa_button_down_at >= FA_HOLD_MS * ticks_per_ms;
  bool repeat_due = !fa_repeating || now - fa_last_repeat_at >= FA_REPEAT_MS * ticks_per_ms;
  if (fa_paused && !fa_not_a_tap && held_long_enough && repeat_due) {
    fa_repeating = true;
    fa_last_repeat_at = now;
    return FA_REPEAT;
  }
  return FA_NOTHING;
}

/* Which commands apply (binds_set_enabled), before the controller is read: the menu's own while it's open, the
 * rest while it's closed; frame advance's while it's on (run also with the menu open: it's how a paused game
 * goes on); levitate's toggle while levitate is. Showing the menu always. While the actor placer or browser has the
 * controller (placer.c), or the free camera (freecam.c), none of the others: their buttons are their own until B
 * leaves them (the free camera's bind still turns it off). */
static void command_context(void)
{
  bool open = menu_current != 0, placing = (placer_active || freecam_on) && !open;
  for (int c = 0; c < CMD_COUNT; c++)
    binds_set_enabled((command_t)c, command_info[c].group == CMD_GROUP_MENU ? open : !open && !placing);
  binds_set_enabled(CMD_MENU, true);
  binds_set_enabled(CMD_ADVANCE, frame_advance && !open && !placer_active); /* (the free camera's too) */
  binds_set_enabled(CMD_RUN, frame_advance && !placing);
  binds_set_enabled(CMD_LEVITATE, levitate_enabled && !open && !placing);
  binds_set_enabled(CMD_FREECAM, !open); /* its own bind turns it off again */
}

/* settings > menu settings > watches / input display while exploring: left out while a camera tool has the
 * controller (the free camera, the explorer, browsing actors, placing), unless kept; watches > show in free camera
 * keeps the watches in the free camera alone (the placer steers the free camera too: not that) */
static void tools_hide_panels(void)
{
  bool tool = (placer_active || freecam_on) && !menu_current;
  bool freecam_alone = freecam_on && !placer_active;
  gfx_hide_watches = tool && !tools_show_watches && !(freecam_alone && freecam_show_watches);
  gfx_hide_input = tool && !tools_show_input;
}

/* Opens, closes and drives the menu. Returns true if the input was the menu's. */
static bool menu_controls(void)
{
  if (!menu_current && cmd_pressed(CMD_MENU))
    menu_open(&menu_root);
  else if (menu_current && cmd_pressed(CMD_MENU))
    menu_close(); /* the open command toggles it */
  else if (menu_current && (cmd_pressed(CMD_RETURN) || cmd_pressed(CMD_BACK)))
    menu_back();
  else if (menu_current) {
    watches_sync();
    replay_sync(); /* debug > replay > snapshots: the slots that have been taken */
    menu_input();
  } else
    return false;
  return true;
}

/* What's pressed while paused is buffered and given to the game on the frame that's let through:
 * every button pressed (not frame advance's, nor the run command's while they're all held), and each
 * stick's last direction away from the middle. */
#define FA_DEADZONE 6000
#define BUTTON_BITS 0xFFFF /* the buttons, not the stick-direction bits above them */

static uint32_t buffered_buttons;
static bool buffered_stick_moved[2];   /* left, right */
static int32_t buffered_stick_axes[4]; /* lx, ly, rx, ry */

static void fa_buffer_input(void)
{
  if (menu_current) /* what's pressed for the menu isn't for the game */
    return;
  uint32_t held = input_held();
  uint32_t for_game = held & ~cmd_mask(CMD_ADVANCE) & BUTTON_BITS;
  if (cmd_held(CMD_RUN))
    for_game &= ~cmd_mask(CMD_RUN); /* "run", not something for the game */
  buffered_buttons |= for_game;

  int32_t axes[4];
  input_sticks(&axes[0], &axes[1], &axes[2], &axes[3]);
  for (int stick = 0; stick < 2; stick++) {
    int32_t x = axes[2 * stick];
    int32_t y = axes[2 * stick + 1];
    if (x > FA_DEADZONE || x < -FA_DEADZONE || y > FA_DEADZONE || y < -FA_DEADZONE) {
      buffered_stick_moved[stick] = true;
      buffered_stick_axes[2 * stick] = x;
      buffered_stick_axes[2 * stick + 1] = y;
    }
  }
}

/* Hand the buffered input to the game for the one frame that's let through. */
static void fa_release_buffered_input(void)
{
  input_force_buttons = buffered_buttons;
  input_force_sticks[0] = buffered_stick_moved[0];
  input_force_sticks[1] = buffered_stick_moved[1];
  memcpy(input_force_stick, buffered_stick_axes, sizeof(input_force_stick));
  input_force_active = buffered_buttons || buffered_stick_moved[0] || buffered_stick_moved[1];
}

/* The camera tools while frame advance holds the game (the free camera, the explorer, browsing actors: placer.c,
 * freecam.c): they need frames drawn, which a held game doesn't make. So the game is let run with its world stopped
 * by the pause manager (pausemgr_freeze, FINDINGS 9.41): nothing moves (the actors, Link, the timers) while its
 * camera and drawing go on, and the tools work as with the game running. Left, the game is held again where it was:
 * the world's frames are the same before and after. */
static bool fa_tools_frozen;
static bool fa_tools_ending;  /* the tool was left: one more frame, so the picture held is the game's own view */
static bool fa_tools_stepped; /* the frame advance button, with the free camera: this frame plays, the world going */

static bool fa_tool_wanted(void) { return placer_active || freecam_on; }

/* fa_frame, first: true while this frame goes through stopped for a tool */
static bool fa_tools_frame(void)
{
  if (!fa_tools_frozen)
    return false;
  if (fa_tools_stepped) { /* the frame let through has played: stopped again (at once: the next is) */
    pausemgr_freeze(true);
    fa_tools_stepped = false;
  }
  /* a script's run lets frame advance go (run again's bind waits: its L3 is the free camera's, MANUAL) */
  if (fa_paused && (frame_advance || fa_by_remote) && remote_take_run()) {
    fa_paused = false;
    gfx_pause_icon = 0;
  }
  if (fa_paused && (frame_advance || fa_by_remote) && fa_tool_wanted()) {
    fa_tools_ending = false;
    /* With the free camera (not the placer, whose L and R are its own), frame advance's button works as while
     * held: a tap lets one frame play, held they play one after another. The world goes for that one frame (the
     * freeze lowered now and raised again at the next frame's hook, both at once: pausemgr.c). */
    if (frame_advance && freecam_on && !placer_active) {
      if (bind_length(binds[CMD_ADVANCE]) == 1)
        input_hide_from_game |= cmd_mask(CMD_ADVANCE);
      fa_event_t event = fa_read_button();
      if ((event == FA_TAP || event == FA_REPEAT) && pausemgr_freeze(false))
        fa_tools_stepped = true;
    }
    return true;
  }
  if (fa_paused && !fa_tools_ending) {
    fa_tools_ending = true;
    return true;
  }
  pausemgr_freeze(false);
  fa_tools_frozen = fa_tools_ending = false;
  log_printf("frame advance: the camera tool is done: held again");
  return false;
}

/* Holds the game's thread here while paused, running the menu and overlays, until a frame is let
 * through or the game is set running again. */
static void fa_hold_game(void)
{
  uint32_t presents_at_start = gfx_presents;
  uint32_t held_at_start = nvn_held_presents;
  uint64_t paused_at = sys_tick();
  bool logged = false;
  bool shown = false; /* our own presents are getting the menu and overlays onto the screen */
  /* the frame let through has been played: its buffered input is done with */
  input_force_active = false;
  buffered_buttons = 0;
  buffered_stick_moved[0] = false;
  buffered_stick_moved[1] = false;
  /* The game presents nothing while it's held here (0 presents, measured), so we present the last frame
   * let through ourselves (nvn_present_held), with the menu and overlays drawn afresh on it each time. If
   * that can't be done (no memory for the picture), the last frame let through stays on screen as it was,
   * with the pause icon (set before it was presented). */
  gfx_pause_icon = pause_display ? 1 : 0;
  if (remote_take_step()) /* a script's step of several frames: the next goes straight through */
    return;
  for (;;) {
    sys_sleep_ns(FA_POLL_NS);
    sys_frame();
    command_context();
    input_update();
    /* a script's lines (remote.h) run while the game is held too: its step lets a frame through, with its own
     * input; its run, or remote control turned off while it holds the game, lets the game go on */
    remote_frame(true);
    if (remote_take_run() || (fa_by_remote && !frame_advance && !remote_enabled)) {
      fa_paused = false;
      gfx_pause_icon = 0;
      break;
    }
    if (remote_take_step())
      break;
    /* The run command always runs again, even with the menu open (it may share a button with it), checked
     * before the menu gets it. Without our presents a menu opened here can't be seen: it's closed. */
    if (cmd_pressed(CMD_RUN)) {
      if (menu_current && !shown)
        menu_close();
      fa_button_down = false;
      fa_repeating = false;
      fa_blocked_after_menu = true; /* letting go of the button isn't a tap */
      fa_menu_closed_at = sys_tick();
      fa_paused = false;
      gfx_pause_icon = 0;
      gfx_notice("frame advance: running");
      break;
    }
    menu_controls();
    actorsmenu_frame();
    /* a camera tool (from the menu, or the free camera's bind): the game goes on with its world stopped */
    if (!menu_current && cmd_pressed(CMD_FREECAM))
      freecam_set(true);
    if (fa_tool_wanted() && pausemgr_freeze(true)) {
      fa_tools_frozen = true;
      fa_tools_ending = false;
      log_printf("frame advance: a camera tool: the world stopped, the game drawing it");
      break;
    }
    /* return to title screen: chosen in the menu, by its bind or by a script, the game is let go to leave play */
    if (cmd_pressed(CMD_TITLE)) {
      const char *problem = title_start();
      if (problem)
        gfx_notice(problem);
    }
    if (title_going()) {
      if (menu_current && !shown)
        menu_close();
      fa_paused = false;
      gfx_pause_icon = 0;
      break;
    }
    fa_event_t event = fa_read_button();
    if (event == FA_RUN) {
      fa_paused = false;
      gfx_pause_icon = 0;
      gfx_notice("frame advance: running");
      break;
    }
    if (event == FA_TAP || event == FA_REPEAT) { /* one frame, with what was pressed meanwhile */
      fa_release_buffered_input();
      break;
    }
    fa_buffer_input();
    if (menu_current) {
      watches_sync();
      menu_draw();
    }
    watches_frame(menu_current != 0);
    gfx_hud_hidden = hud_hidden();
  tools_hide_panels();
    gfx_frame();
    if (nvn_present_held())
      shown = true;
    settings_frame(menu_current != 0);
    markers_frame();
    settings_log_frame();
    /* is the picture still presented, by the game or by us? */
    if (!logged && sys_tick() - paused_at > sys_tick_freq()) {
      logged = true;
      log_printf("frame advance: %u presents by the game, %u of ours in the first second paused",
                 (unsigned)(gfx_presents - presents_at_start), (unsigned)(nvn_held_presents - held_at_start));
    }
  }
}

static void fa_frame(void)
{
  if (fa_tools_frame()) {
    remote_paused_by_tool();
    return;
  }
  if (remote_take_pause() && !fa_paused) { /* a script's pause: as a tap of the button, below */
    fa_paused = true;
    fa_by_remote = true;
    gfx_pause_icon = pause_display ? 1 : 0;
    nvn_freeze(true);
    return;
  }
  if (!fa_paused)
    fa_by_remote = false;
  if (!frame_advance && !fa_by_remote) {
    fa_paused = false;
    fa_button_down = false;
    gfx_pause_icon = 0;
    input_force_active = false;
    nvn_freeze(false);
    return;
  }
  if (!fa_paused && !frame_advance_in_pause && gd_game_paused(0, 0)) {
    /* The game's pause screen has the button (as when the menu is open): it isn't frame advance's
     * until the pause screen has closed and the button has been let go. */
    fa_button_down = false;
    fa_blocked_after_menu = true;
    fa_menu_closed_at = sys_tick();
    return;
  }
  if (frame_advance && bind_length(binds[CMD_ADVANCE]) == 1) /* a combo's buttons stay the game's */
    input_hide_from_game |= cmd_mask(CMD_ADVANCE);
  if (!fa_paused)
    input_force_active = false;
  if (!fa_paused && frame_advance && fa_read_button() == FA_TAP && !title_going()) {
    fa_paused = true;
    char advance[48], run[48], notice[128];
    bind_name(binds[CMD_ADVANCE], advance, sizeof(advance));
    bind_name(binds[CMD_RUN], run, sizeof(run));
    snprintf(notice, sizeof(notice), TF("frame advance: %s a frame, %s to run"), advance, run);
    gfx_notice(notice);
    /* The game shows nothing new while it's held, so this frame is let through first, with the pause
     * icon on it: the screen shows the game is paused (and hasn't crashed). Held from the next one. */
    gfx_pause_icon = pause_display ? 1 : 0;
    nvn_freeze(true); /* this frame's picture is kept as it's presented: drawn on while held */
    return;
  }
  if (fa_paused) {
    fa_hold_game();
    if (!fa_paused)
      nvn_freeze(false); /* running again: the picture's memory goes back */
  }
}

/* --- frame hook -------------------------------------------------------------------------- */

static void first_frame(void)
{
  menus_build();
  binds_reset(); /* the defaults, then the file's */
  settings_load();
  gamefont_load(); /* the game's type for the panels (nativeui.c); gz's pixel font if it can't */
  uishader_load(); /* the game's UI shader, to draw them on the GPU (gpuui.c) */
  log_printf("running on game %s (patch v%d, main %#lx)", z64hd_game->version,
             OOTGZ_PATCH_VERSION, (unsigned long)z64hd_main);
  menus_splash();
}

static void frame(void)
{
  if (!started) {
    started = true;
    first_frame();
  }
  frames_run++;
  sys_frame();
  flaglog_frame(false); /* what the game changed since the last frame, before this module changes anything */
  command_context();
  input_update();
  remote_frame(false); /* a script's lines (remote.h), as if pressed or chosen now */

  fa_menu_was_open = menu_current != 0; /* an L that closes the menu isn't frame advance's */
  menu_controls();
  actorsmenu_frame(); /* debug > actors reads the actors again when it's entered */
  if (menu_current) {
    watches_sync();
    menu_draw();
  }
  bool overlays_on_gpu = overlayui_on_gpu(); /* lines and bars for the GPU, else rectangles */
  placer_frame(menu_current != 0); /* the actor placer: before its beam is drawn */
  voidmap_frame();
  guardview_frame(); /* the guards' sight: before airwall_frame draws it */
  interactview_frame(); /* where Link can talk to or act on actors: the same */
  hitview_frame();      /* the hitboxes: the same */
  drownview_frame();    /* drowning animals' watch and respawn points: the same */
  trail_frame();        /* the cucco teleport trail: the same */
  airwall_frame(overlays_on_gpu);
  enemyhp_frame(overlays_on_gpu);
  menus_research_frame();
  recordgate_frame(menu_current != 0, fa_paused); /* is the world live? (the watch log's and the snapshots' gate) */
  watches_frame(menu_current != 0);
  bool controls_taken = menu_current != 0 || placer_active || freecam_on; /* the menu's, the placer's, the camera's */
  levitate_frame(controls_taken);
  savepos_frame();
  hsstore_frame();
  ragdoll_frame(controls_taken);
  tpose_frame();
  position_frame(controls_taken);
  freecam_frame(menu_current != 0);
  divetest_frame(controls_taken);
  cuccotest_frame(controls_taken);
  lock_frame();
  warp_frame();
  title_frame();
  eventskip_frame();
  tod_frame();
  age_frame();
  remake_frame();    /* beta: Link made again through the other age (remake.h) */
  gamepatch_frame(); /* beta: the search for copies of switched game files (gamepatch.h) */
  memfile_binds_frame(controls_taken);
  memfile_frame(); /* a memfile save/load: after the warp, Link moved the following frames */
  memring_frame(); /* the snapshot ring: a memfile every 15 s of play (memring.h) */
  replay_place_frame(); /* "put Link back where this row had him": its retries (replayplace.h) */
  gfx_hud_hidden = hud_hidden();
  tools_hide_panels();
  gfx_frame();

  cheats_frame();
  pouch_frame();
  job_frame();
  gameimage_frame(); /* the game's pictures (its controllers, its menus' parts), a little each frame */
  settings_frame(menu_current != 0);
  markers_frame(); /* after settings_frame: the SD card is mounted by settings_load */
  settings_log_frame();
  flaglog_frame(true); /* what this frame's menu and cheats changed */
  savebackup_frame();
  fa_frame(); /* last: the frame's work is done before the game is held */
}

/* Called by the IPS stub instead of the GameData unlock (x0 = the lock), on the game's thread.
 * Unlock first, exactly as the site did, then do our work. */
__attribute__((used)) uint64_t ootgz_frame_entry(void *lock)
{
  uint64_t result = MAIN_FN(gd_unlock_t, z64hd_game->gd_unlock)(lock);
  frame();
  return result;
}

/* --- module init (DT_INIT) --------------------------------------------------------------- */

#define A64_B_OPCODE     0x14000000u /* B <label> */
#define A64_B_IMM26_MASK 0x3FFFFFF   /* word offset, 26 bits */

/* The AArch64 "b" instruction at `from` that jumps to `to`. */
static uint32_t encode_branch(uintptr_t from, uintptr_t to)
{
  return A64_B_OPCODE | (uint32_t)(((intptr_t)(to - from) >> 2) & A64_B_IMM26_MASK);
}

/* nnMain is resolved by rtld. Check the matching main header before reading any game offsets. */
static const struct z64hd_build *detect_build(uintptr_t nnmain)
{
  for (size_t i = 0; i < sizeof(z64hd_builds) / sizeof(*z64hd_builds); i++) {
    const struct z64hd_build *build = &z64hd_builds[i];
    uintptr_t base = nnmain - build->nnmain;
    uint32_t mod0, magic;
    if (sys_read32(base + 4, &mod0) && mod0 == build->mod0 &&
        sys_read32(base + mod0, &magic) && magic == 0x30444F4D) /* MOD0 */
      return build;
  }
  return 0;
}

/* Runs inside rtld's DT_INIT: no SDK calls, just checked reads and the slot. */
static const char *patch_problem(void)
{
  const uint8_t *cave = (const uint8_t *)MAIN(z64hd_game->cave_start);
  if (!sys_mapped((uintptr_t)cave, 16, SYS_PERM_R))
    return "patch marker is not mapped";
  const char *marker = OOTGZ_MARKER;
  for (int i = 0; i < 8; i++)
    if (cave[i] != (uint8_t)marker[i])
      return "no ootgz patch in main: install the .ips next to subsdk9";
  if (*(const uint32_t *)(cave + 8) != OOTGZ_PATCH_VERSION ||
      *(const uint32_t *)(cave + 12) != z64hd_game->revision)
    return "patch version or game revision mismatch: install the matching .ips";
  uintptr_t site_addr = MAIN(z64hd_game->frame_site);
  uintptr_t stub = MAIN(z64hd_game->cave_start + OOTGZ_STUB_OFF);
  uint32_t site;
  if (!sys_read32(site_addr, &site) || site != encode_branch(site_addr, stub))
    return "frame site not patched (another mod on the same site, e.g. ootmenu?)";
  uintptr_t slot = MAIN(z64hd_game->hook_slot);
  if (!sys_mapped(slot, sizeof(uintptr_t), SYS_PERM_R | SYS_PERM_W) ||
      *(volatile uintptr_t *)slot != 0)
    return "hook slot in main's bss is unavailable";
  return 0;
}

__attribute__((used)) void ootgz_module_init(void)
{
  z64hd_game = detect_build((uintptr_t)&nnMain);
  if (!z64hd_game) {
    log_raw("unsupported Ocarina of Time build");
    return;
  }
  z64hd_main = (uintptr_t)&nnMain - z64hd_game->nnmain;
  const char *problem = patch_problem();
  if (problem) {
    log_raw(problem);
    return;
  }
  *(volatile uintptr_t *)MAIN(z64hd_game->hook_slot) = (uintptr_t)ootgz_frame_entry;
  log_raw(z64hd_game->version);
  log_raw("frame hook installed");
  trail_init();

  /* main's imports: NVN for drawing, nn::hid to hide input while the menu is open */
  const char *error = nvn_hook_game(z64hd_main);
  log_raw(error ? "NVN hook failed" : "NVN hook installed");
  if (error)
    log_raw(error);
  lank_init(); /* beta: game file patches are registered before the file hooks go in */
  error = gamepatch_hook_game(z64hd_main);
  if (error)
    log_raw(error);
  error = input_hook_game(z64hd_main);
  log_raw(error ? "input hook failed" : "input hook installed");
  if (error)
    log_raw(error);
  /* nn::fs::CommitSaveData, for settings > back up saves */
  error = savebackup_hook_game(z64hd_main);
  log_raw(error ? "save hook failed" : "save hook installed");
  if (error)
    log_raw(error);
}
