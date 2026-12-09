/* Settings on the SD card, through the game's own nn::fs (exported by sdk). The file is plain
 * text, one "key=value" per line, so it can be edited by hand, for example:
 *
 *   language=<code> (lang/<code>.json; en: English)   watch_label_<watch_t>=<name> (a renamed watch)
 *   cheats=<bit per cheat_t>   watches_shown=0|1   watches_header=0|1   watch_position=<gfx_corner_t>
 *   watch_list=<watch_t>:<display type>:<hidden>,...
 *   opacity=0..100             arrival_cutscenes=0|1      levitate=0|1      levitate_speed=<units/s>
 *   menu_style=0 (the game's type; gz's pixel font, 1, is no longer offered: a 1 is read as 0)
 *   flag_log=0|1, flag_log_player_status=0|1, flag_log_story=0|1 (the flag log's three files, flaglog.h)
 *   watch_log=0|1 (the watch box's log, watchlog.h), snapshots=0|1 (a memfile every 15 s, memring.h): debug > replay
 *   watch_log_mb=<MB a log file may reach before a new one starts> (watchlog.h; 5 at first)
 *   snapshot_interval_frames=<the game's frames between snapshots> (memring.h; 900, 15 s, at first)
 *   hookshot_hook_shown=0|1 (draw the hookshot's hook and aim, hsstore.h)
 *   remote_control=0|1 (run the scripts written to remote/cmd.txt, remote.h)
 *   hide_in_game_menus=0|1 (no watches, input display or log while the game's pause screen or map is open)
 *   hide_over_item_wheel=0|1 (the same while its item wheel is up)
 *   hide_world_over_item_wheel=0|1 (the world overlays fade out while the item wheel is up; on by default)
 *   explorer_take_link=0|1 (explorer: going to a dungeon room takes Link into it, which wakes it; on by default)
 *   watches_while_exploring=0|1, input_display_while_exploring=0|1 (kept on screen in the explorer, browsing actors,
 *   placing and the free camera; off by default)
 *   watches_in_free_camera=0|1 (watches > show in free camera: kept on screen in the free camera alone; off by default)
 *   markers_shown=0|1 (debug > mark coordinates > show markers: any drawn at all; on by default)
 *   marker_beams=0|1 (debug > mark coordinates > show beam; on by default; the markers are in markers.txt, markers.h)
 *   save_backups=0|1 (copy the game's save folder to the SD card after every save, savebackup.h)
 *   save_backup_location=0|1 (the save's location after the date in their folder names)
 *   save_backup_kinds=0|1|2 (autosaves, hard saves, both)
 *   save_backup_hard_numbered=0|1 (a hard save as the next numbered archive in archive_folder, not in save-backups/)
 *   input_display_position=<gfx_corner_t>   input_display_x=, input_display_y= (custom: thousandths)
 *   input_display_attach=0|1|2 (on its own, joined above the watches box, below it)
 *   archive_folder=<folder in save-archives/, e.g. Any% run/Forest> (where archive now puts them; "": the top)
 *   system_keyboard=0|1 (names typed with the Switch's own keyboard, swkbd.h, or sloperinaGZ's, osk.h)
 *   bind_<command key>=<buttons> (settings > rebind commands, binds.h): e.g. bind_menu=R + rs-down, bind_ragdoll=unbound
 *   frame_advance_button=1 (from before the binds: frame advance on R) is read once, into bind_advance and
 *   bind_run, when the file has no bind_advance
 *   settings_version=<n> (SETTINGS_VERSION when saved: what settings_load has updated the file for)
 *
 * (save_settings_file writes every key; parse_line reads them.)
 *
 * The SD card is mounted with nn::fs::MountSdCard (MountSdCardForDebug if that's refused). On a
 * console this needs SD card access in the game's permissions (main.npdm); Lichii allows it. If the
 * mount fails the menu works as before, without saving. */
#include "settings.h"

#include "cheats.h"
#include "enemyhp.h"
#include "gfx.h"
#include "sys.h"
#include "warp.h"
#include "watches.h"
#include "levitate.h"
#include "placer.h"
#include "airwall.h"
#include "savepos.h"
#include "voidmap.h"
#include "guardview.h"
#include "hitview.h"
#include "interactview.h"
#include "hsstore.h"
#include "markers.h"
#include "flaglog.h"
#include "memring.h"
#include "recordgate.h"
#include "remote.h"
#include "watchlog.h"
#include "savebackup.h"
#include "binds.h"
#include "swkbd.h"

#include "sdfs.h"
#include "lang.h"
#include "menus.h"


#define DIR SD_DIR
#define SETTINGS_FILE DIR "/settings.ini"
#define LOG_FILE DIR "/log.txt" /* everything the module logs, from this start of the game */
#define LOG_FILE_GAP GAME_FPS   /* frames between writes */
#define OLD_SETTINGS_FILE SD_OLD_DIR "/settings.ini"
#define SAVE_GAP_FRAMES (2 * GAME_FPS) /* between settings writes */
#define SETTINGS_TEXT_MAX 4096 /* the settings file's size limit, both ways */
#define LOG_CHUNK 8192         /* the most log text written at once */
/* Raised when an update changes what an existing file should mean; settings_load updates older files:
 *   1: frame advance is off by default: off once in files from before (they all saved it on)
 *   2: the free camera has a bind by default (R + rs-up): given it once in files from before that left it unbound */
#define SETTINGS_VERSION 2

/* the ranges a loaded value must be in to be used (otherwise the current setting stays) */
#define WATCH_TYPE_MAX     15   /* a watch's display type; out of range: 0 */
#define WATCH_POS_MAX      1000 /* watch_x, watch_y (and the input display's): thousandths of the picture */
#define INPUT_SIZE_COUNT   3    /* small, medium, large */
#define MENU_SCALE_MAX     3
#define OPACITY_MAX        100  /* percent, kept in steps of 10 */
#define LEVITATE_SPEED_MAX 50   /* units per second */

/* input_display_parts bits */
#define INPUT_PART_LEFT    1
#define INPUT_PART_RIGHT   2
#define INPUT_PART_BUTTONS 4

#define WATCH_LABEL_KEY "watch_label_" /* + <watch_t>=<name> */
#define BIND_KEY "bind_"               /* + <command key>=<buttons> */

/* Everything kept in the file. Compared byte by byte to tell when to save, so it's always
 * zeroed (padding too) before being filled. */
typedef struct {
  uint32_t cheats; /* bit per cheat_t */
  int32_t n_watches;
  uint8_t watches[W_COUNT]; /* the watch list, in order */
  uint8_t watch_types[W_COUNT];
  uint8_t watch_hidden[W_COUNT];
  char watch_labels[W_COUNT][WATCH_LABEL_MAX + 1]; /* by watch_t; "" = its own name */
  char lang[8];
  int32_t settings_version;
  int32_t frame_advance;
  int32_t frame_advance_in_pause;
  int32_t pause_display;
  int32_t frame_advance_button; /* only read: from before the binds (frame advance's button, 1 = R) */
  int32_t menu_scale;
  int32_t input_display;
  int32_t input_display_bg;
  int32_t input_parts; /* INPUT_PART_* */
  int32_t input_style;
  int32_t input_size;
  int32_t input_position; /* input_corner (gfx_corner_t) */
  int32_t input_attach;   /* GFX_ATTACH_* */
  int32_t system_keyboard; /* swkbd_enabled */
  int32_t input_x, input_y;
  int32_t watches_shown;
  int32_t watches_header;
  int32_t watch_position;
  int32_t watch_x;
  int32_t watch_y;
  int32_t opacity;
  int32_t arrival_cutscenes;
  int32_t levitate;
  int32_t levitate_speed;
  int32_t levitate_move;
  int32_t levitate_walls;
  int32_t airwalls_shown;
  int32_t airwalls_push;
  int32_t airwalls_block;
  int32_t airwalls_all;
  int32_t airwalls_xray;
  int32_t savepos_shown;
  int32_t savepos_load;
  int32_t voidmap_shown;
  int32_t voidmap_ground;
  int32_t voidmap_deadly;
  int32_t voidmap_ring;
  int32_t voidmap_shift;
  int32_t voidmap_xray;
  int32_t voidmap_areas;
  int32_t voidmap_bounds;
  int32_t enemy_hp;
  int32_t enemy_hp_xray;
  int32_t menu_style;
  int32_t hide_in_game_menus;
  int32_t hide_over_item_wheel;
  int32_t hide_world_over_item_wheel;
  int32_t explorer_take_link;
  int32_t tools_watches, tools_input;
  int32_t freecam_watches;
  int32_t marker_beams;
  int32_t markers_shown;
  int32_t save_backups;
  int32_t save_backup_location;
  int32_t save_backup_kinds;
  int32_t save_backup_numbered;
  int32_t flag_log;
  int32_t flag_log_status;
  int32_t flag_log_story;
  int32_t watch_log;
  int32_t watch_log_mb;
  int32_t snapshots;
  int32_t snapshot_interval;  /* frames */
  int32_t hook_shown;
  int32_t guard_vision;
  int32_t guard_paths;
  int32_t interact_ranges;
  int32_t interact_parts; /* bits: interactview_parts */
  int32_t hitboxes;
  int32_t hitbox_styles; /* two bits a part: hitview_style (the first four; collectables below) */
  int32_t hitbox_collectables;
  int32_t hitboxes_link_only;
  int32_t hitboxes_xray;
  int32_t hitboxes_guard;
  int32_t remote_control;
  uint32_t binds[CMD_COUNT]; /* binds.h */
  char archive_folder[SAVE_FOLDER_LEN]; /* where archive now puts them (savebackup.h) */
} snapshot_t;

static bool mounted;
static snapshot_t last_saved; /* what the file holds */
static int frames_since_save;

static bool same_text(const char *a, const char *b)
{
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

/* --- snapshots --------------------------------------------------------------------------------- */

/* The settings as they are now. */
static snapshot_t take_snapshot(void)
{
  snapshot_t s;
  memset(&s, 0, sizeof(s)); /* padding too: snapshots are compared byte by byte */
  for (int c = 0; c < CHEAT_COUNT; c++)
    s.cheats |= (uint32_t)cheats[c] << c;
  for (int i = 0; i < watch_count && s.n_watches < W_COUNT; i++) {
    if (watch_list[i].id >= W_COUNT || watch_actor_bound(watch_list[i].id)) /* memory watches aren't kept, nor */
      continue;                                                              /* an actor's (gone by the next start) */
    s.watches[s.n_watches++] = (uint8_t)watch_list[i].id;
    memcpy(s.watch_labels[watch_list[i].id], watch_list[i].label, sizeof(s.watch_labels[0]));
    s.watch_hidden[watch_list[i].id] = watch_list[i].hidden;
  }
  memcpy(s.watch_types, watch_types, sizeof(s.watch_types));
  s.watches_shown = watches_shown;
  s.watches_header = watches_header;
  s.watch_position = watches_corner;
  s.watch_x = watches_x;
  s.watch_y = watches_y;
  s.opacity = gfx_opacity;
  s.menu_scale = gfx_menu_scale;
  s.settings_version = SETTINGS_VERSION;
  s.frame_advance = frame_advance;
  s.frame_advance_in_pause = frame_advance_in_pause;
  s.pause_display = pause_display;
  s.remote_control = remote_enabled;
  memcpy(s.binds, binds, sizeof(s.binds));
  snprintf(s.archive_folder, sizeof(s.archive_folder), "%s", savebackup_archive_folder());
  snprintf(s.lang, sizeof(s.lang), "%s", lang_code());
  s.input_display = input_display;
  s.input_display_bg = input_display_bg;
  s.input_style = input_style;
  s.input_size = input_size;
  s.input_position = input_corner;
  s.input_attach = input_attach;
  s.system_keyboard = swkbd_enabled;
  s.input_x = input_x;
  s.input_y = input_y;
  s.input_parts = input_show_left | input_show_right << 1 | input_show_buttons << 2;
  s.arrival_cutscenes = warp_arrival_cutscenes;
  s.levitate = levitate_enabled;
  s.levitate_speed = levitate_speed;
  s.levitate_move = levitate_move_speed;
  s.levitate_walls = levitate_through_walls;
  s.airwalls_shown = airwalls_shown;
  s.airwalls_push = airwalls_push;
  s.airwalls_block = airwalls_block;
  s.airwalls_all = airwalls_all;
  s.airwalls_xray = airwalls_xray;
  s.savepos_shown = savepos_shown;
  s.savepos_load = savepos_load;
  s.voidmap_shown = voidmap_shown;
  s.voidmap_ground = voidmap_ground;
  s.voidmap_deadly = voidmap_deadly;
  s.voidmap_ring = voidmap_ring;
  s.voidmap_shift = voidmap_shift;
  s.voidmap_xray = voidmap_xray;
  s.voidmap_areas = voidmap_areas;
  s.voidmap_bounds = voidmap_bounds;
  s.enemy_hp = enemy_hp_shown;
  s.enemy_hp_xray = enemy_hp_xray;
  s.menu_style = gfx_style;
  s.hide_in_game_menus = hide_in_game_menus;
  s.hide_over_item_wheel = hide_over_item_wheel;
  s.hide_world_over_item_wheel = hide_world_over_item_wheel;
  s.explorer_take_link = placer_take_link;
  s.tools_watches = tools_show_watches;
  s.freecam_watches = freecam_show_watches;
  s.marker_beams = markers_beam;
  s.markers_shown = markers_shown;
  s.tools_input = tools_show_input;
  s.save_backups = save_backup_enabled;
  s.save_backup_location = save_backup_location;
  s.save_backup_kinds = save_backup_kinds;
  s.save_backup_numbered = save_backup_hard_numbered;
  s.flag_log = flaglog_enabled;
  s.flag_log_status = flaglog_status_enabled;
  s.flag_log_story = flaglog_story_enabled;
  s.watch_log = watchlog_enabled;
  s.watch_log_mb = watchlog_file_mb;
  s.snapshots = memring_enabled;
  s.snapshot_interval = memring_interval_f;
  s.hook_shown = hsstore_shown;
  s.guard_vision = guardview_shown;
  s.guard_paths = guardview_paths;
  s.interact_ranges = interactview_shown;
  s.interact_parts = 0;
  for (int part = 0; part < IV_PARTS; part++)
    s.interact_parts |= interactview_parts[part] << part;
  s.hitboxes = hitview_shown;
  s.hitbox_styles = 0;
  for (int part = 0; part < HV_PICKUP; part++)
    s.hitbox_styles |= (hitview_style[part] & 3) << (2 * part);
  s.hitbox_collectables = hitview_style[HV_PICKUP];
  s.hitboxes_link_only = hitview_link_only;
  s.hitboxes_xray = hitview_xray;
  s.hitboxes_guard = hitview_guard;
  return s;
}

/* Make the settings what `s` says, skipping values out of range. */
static void apply_snapshot(const snapshot_t *s)
{
  for (int c = 0; c < CHEAT_COUNT; c++)
    cheats[c] = s->cheats >> c & 1;

  watch_t list[W_COUNT];
  int n_watches = s->n_watches;
  if (n_watches < 0)
    n_watches = 0;
  else if (n_watches > W_COUNT)
    n_watches = W_COUNT;
  int n_list = 0;
  for (int i = 0; i < n_watches; i++)
    if (!watch_actor_bound(s->watches[i])) /* (kept by files from before they weren't) */
      list[n_list++] = (watch_t)s->watches[i];
  watch_set_list(list, n_list);
  for (int i = 0; i < watch_count; i++) {
    if (watch_list[i].id >= W_COUNT)
      continue;
    watch_set_label(i, s->watch_labels[watch_list[i].id]);
    watch_set_hidden(i, s->watch_hidden[watch_list[i].id] != 0);
  }
  for (int w = 0; w < W_COUNT; w++)
    watch_set_type((watch_t)w, s->watch_types[w]);
  watches_shown = s->watches_shown != 0;
  watches_header = s->watches_header != 0;
  if (s->watch_position >= 0 && s->watch_position < GFX_NPLACES)
    watches_corner = s->watch_position;
  if (s->watch_x >= 0 && s->watch_x <= WATCH_POS_MAX && s->watch_y >= 0 && s->watch_y <= WATCH_POS_MAX) {
    watches_x = s->watch_x;
    watches_y = s->watch_y;
  }

  if (!same_text(s->lang, lang_code()))
    lang_select_code(s->lang);
  frame_advance = s->frame_advance != 0;
  frame_advance_in_pause = s->frame_advance_in_pause != 0;
  pause_display = s->pause_display != 0;
  remote_enabled = s->remote_control != 0;
  savebackup_set_archive_folder(s->archive_folder);
  for (int c = 0; c < CMD_COUNT; c++) /* a needed one left unbound (by hand): its default */
    binds[c] = command_info[c].required && !bind_length(s->binds[c]) ? bind_default((command_t)c) : s->binds[c];

  input_display = s->input_display != 0;
  input_display_bg = s->input_display_bg != 0;
  input_style = s->input_style >= 0 && s->input_style <= 2 ? s->input_style : 0; /* row, controller, minimal */
  if (s->input_size >= 0 && s->input_size < INPUT_SIZE_COUNT)
    input_size = s->input_size;
  if (s->input_position >= 0 && s->input_position < GFX_NPLACES)
    input_corner = s->input_position;
  if (s->input_attach >= GFX_ATTACH_OFF && s->input_attach <= GFX_ATTACH_BELOW)
    input_attach = s->input_attach;
  swkbd_enabled = s->system_keyboard != 0;
  if (s->input_x >= 0 && s->input_x <= WATCH_POS_MAX && s->input_y >= 0 && s->input_y <= WATCH_POS_MAX) {
    input_x = s->input_x;
    input_y = s->input_y;
  }
  input_show_left = s->input_parts & INPUT_PART_LEFT;
  input_show_right = s->input_parts >> 1 & 1;
  input_show_buttons = s->input_parts >> 2 & 1;

  if (s->menu_scale >= 0 && s->menu_scale <= MENU_SCALE_MAX)
    gfx_menu_scale = s->menu_scale;
  if (s->opacity >= 0 && s->opacity <= OPACITY_MAX)
    gfx_opacity = s->opacity / 10 * 10;
  if (s->menu_style >= 0 && s->menu_style < GFX_STYLES)
    gfx_style = s->menu_style;
  hide_in_game_menus = s->hide_in_game_menus != 0;
  hide_over_item_wheel = s->hide_over_item_wheel != 0;
  hide_world_over_item_wheel = s->hide_world_over_item_wheel != 0;
  placer_take_link = s->explorer_take_link != 0;
  tools_show_watches = s->tools_watches != 0;
  freecam_show_watches = s->freecam_watches != 0;
  markers_beam = s->marker_beams != 0;
  markers_shown = s->markers_shown != 0;
  tools_show_input = s->tools_input != 0;
  save_backup_enabled = s->save_backups != 0;
  save_backup_location = s->save_backup_location != 0;
  if (s->save_backup_kinds >= SAVE_BACKUP_AUTO && s->save_backup_kinds <= SAVE_BACKUP_BOTH)
    save_backup_kinds = s->save_backup_kinds;
  save_backup_hard_numbered = s->save_backup_numbered != 0;
  warp_arrival_cutscenes = s->arrival_cutscenes != 0;
  levitate_enabled = s->levitate != 0;
  if (s->levitate_speed >= 0 && s->levitate_speed <= LEVITATE_SPEED_MAX)
    levitate_speed = s->levitate_speed;
  if (s->levitate_move > 0 && s->levitate_move <= LEVITATE_SPEED_MAX)
    levitate_move_speed = s->levitate_move;
  levitate_through_walls = s->levitate_walls != 0;
  airwalls_shown = s->airwalls_shown != 0;
  airwalls_push = s->airwalls_push != 0;
  airwalls_block = s->airwalls_block != 0;
  airwalls_all = s->airwalls_all != 0;
  airwalls_xray = s->airwalls_xray != 0;
  savepos_shown = s->savepos_shown != 0;
  savepos_load = s->savepos_load != 0;
  voidmap_shown = s->voidmap_shown != 0;
  voidmap_ground = s->voidmap_ground != 0;
  voidmap_deadly = s->voidmap_deadly != 0;
  voidmap_ring = s->voidmap_ring != 0;
  voidmap_shift = s->voidmap_shift != 0;
  voidmap_xray = s->voidmap_xray != 0;
  voidmap_areas = s->voidmap_areas != 0;
  voidmap_bounds = s->voidmap_bounds != 0;
  enemy_hp_shown = s->enemy_hp != 0;
  enemy_hp_xray = s->enemy_hp_xray != 0;
  flaglog_enabled = s->flag_log != 0;
  flaglog_status_enabled = s->flag_log_status != 0;
  flaglog_story_enabled = s->flag_log_story != 0;
  watchlog_enabled = s->watch_log != 0;
  if (s->watch_log_mb >= 1 && s->watch_log_mb <= 999)
    watchlog_file_mb = s->watch_log_mb;
  memring_enabled = s->snapshots != 0;
  if (s->snapshot_interval >= 1 && s->snapshot_interval <= 3600 * GAME_FPS)
    memring_interval_f = s->snapshot_interval;
  hsstore_shown = s->hook_shown != 0;
  guardview_shown = s->guard_vision != 0;
  guardview_paths = s->guard_paths != 0;
  interactview_shown = s->interact_ranges != 0;
  for (int part = 0; part < IV_PARTS; part++)
    interactview_parts[part] = s->interact_parts >> part & 1;
  hitview_shown = s->hitboxes != 0;
  hitview_style[HV_PICKUP] = s->hitbox_collectables >= 0 && s->hitbox_collectables < HV_STYLES ?
                             s->hitbox_collectables : HV_FILL;
  for (int part = 0; part < HV_PICKUP; part++) {
    int style = s->hitbox_styles >> (2 * part) & 3;
    hitview_style[part] = style < HV_STYLES ? style : HV_FILL;
  }
  hitview_link_only = s->hitboxes_link_only != 0;
  hitview_xray = s->hitboxes_xray != 0;
  hitview_guard = s->hitboxes_guard != 0;
}

/* --- reading the file ------------------------------------------------------------------------- */

/* A decimal integer, with an optional '-'; stops at the first non-digit. */
static int64_t parse_int(const char *p)
{
  int64_t value = 0;
  bool negative = *p == '-';
  if (negative)
    p++;
  for (; *p >= '0' && *p <= '9'; p++)
    if (value < INT64_MAX / 100) /* a longer number stops growing */
      value = value * 10 + (*p - '0');
  return negative ? -value : value;
}

static const char *skip_digits(const char *p)
{
  while (*p >= '0' && *p <= '9')
    p++;
  return p;
}

static bool starts_with(const char *line, const char *prefix)
{
  while (*prefix && *line == *prefix) {
    line++;
    prefix++;
  }
  return !*prefix;
}

/* True if the line is "<key>=...", with *value pointing after the '='. */
static bool key_is(const char *line, const char *key, const char **value)
{
  while (*key && *line == *key) {
    line++;
    key++;
  }
  if (*key || *line != '=')
    return false;
  *value = line + 1;
  return true;
}

/* The keys whose value is a plain integer, and the snapshot field each one sets. */
#define INT_KEY(key, field) { key, offsetof(snapshot_t, field) }
static const struct { const char *key; size_t field_offset; } int_keys[] = {
  INT_KEY("settings_version", settings_version),
  INT_KEY("watches_shown", watches_shown),
  INT_KEY("watches_header", watches_header),
  INT_KEY("watch_position", watch_position),
  INT_KEY("watch_x", watch_x),
  INT_KEY("watch_y", watch_y),
  INT_KEY("opacity", opacity),
  INT_KEY("menu_size", menu_scale),
  INT_KEY("frame_advance", frame_advance),
  INT_KEY("frame_advance_in_pause", frame_advance_in_pause),
  INT_KEY("pause_display", pause_display),
  INT_KEY("frame_advance_button", frame_advance_button),
  INT_KEY("input_display", input_display),
  INT_KEY("input_display_background", input_display_bg),
  INT_KEY("input_display_style", input_style),
  INT_KEY("input_display_size", input_size),
  INT_KEY("input_display_position", input_position),
  INT_KEY("input_display_attach", input_attach),
  INT_KEY("system_keyboard", system_keyboard),
  INT_KEY("input_display_x", input_x),
  INT_KEY("input_display_y", input_y),
  INT_KEY("input_display_parts", input_parts),
  INT_KEY("arrival_cutscenes", arrival_cutscenes),
  INT_KEY("levitate", levitate),
  INT_KEY("levitate_speed", levitate_speed),
  INT_KEY("levitate_move_speed", levitate_move),
  INT_KEY("levitate_through_walls", levitate_walls),
  INT_KEY("airwalls_shown", airwalls_shown),
  INT_KEY("airwalls_push", airwalls_push),
  INT_KEY("airwalls_block", airwalls_block),
  INT_KEY("airwalls_all", airwalls_all),
  INT_KEY("airwalls_xray", airwalls_xray),
  INT_KEY("savepos_shown", savepos_shown),
  INT_KEY("savepos_load", savepos_load),
  INT_KEY("voids_shown", voidmap_shown),
  INT_KEY("voids_ground", voidmap_ground),
  INT_KEY("voids_deadly", voidmap_deadly),
  INT_KEY("voids_ring", voidmap_ring),
  INT_KEY("voids_shift", voidmap_shift),
  INT_KEY("voids_xray", voidmap_xray),
  INT_KEY("voids_areas", voidmap_areas),
  INT_KEY("voids_bounds", voidmap_bounds),
  INT_KEY("enemy_health", enemy_hp),
  INT_KEY("enemy_health_xray", enemy_hp_xray),
  INT_KEY("menu_style", menu_style),
  INT_KEY("hide_in_game_menus", hide_in_game_menus),
  INT_KEY("hide_over_item_wheel", hide_over_item_wheel),
  INT_KEY("hide_world_over_item_wheel", hide_world_over_item_wheel),
  INT_KEY("explorer_take_link", explorer_take_link),
  INT_KEY("watches_while_exploring", tools_watches),
  INT_KEY("input_display_while_exploring", tools_input),
  INT_KEY("watches_in_free_camera", freecam_watches),
  INT_KEY("marker_beams", marker_beams),
  INT_KEY("markers_shown", markers_shown),
  INT_KEY("save_backups", save_backups),
  INT_KEY("save_backup_location", save_backup_location),
  INT_KEY("save_backup_kinds", save_backup_kinds),
  INT_KEY("save_backup_hard_numbered", save_backup_numbered),
  INT_KEY("flag_log", flag_log),
  INT_KEY("flag_log_player_status", flag_log_status),
  INT_KEY("flag_log_story", flag_log_story),
  INT_KEY("watch_log", watch_log),
  INT_KEY("watch_log_mb", watch_log_mb),
  INT_KEY("snapshots", snapshots),
  INT_KEY("snapshot_interval_frames", snapshot_interval),
  INT_KEY("hookshot_hook_shown", hook_shown),
  INT_KEY("guard_vision", guard_vision),
  INT_KEY("guard_patrol_paths", guard_paths),
  INT_KEY("interaction_ranges", interact_ranges),
  INT_KEY("interaction_range_parts", interact_parts),
  INT_KEY("hitboxes", hitboxes),
  INT_KEY("hitbox_styles", hitbox_styles),
  INT_KEY("hitbox_collectables", hitbox_collectables),
  INT_KEY("hitboxes_link_only", hitboxes_link_only),
  INT_KEY("hitboxes_through_walls", hitboxes_xray),
  INT_KEY("hitboxes_shield_guard", hitboxes_guard),
  INT_KEY("remote_control", remote_control),
};
#define N_INT_KEYS (sizeof(int_keys) / sizeof(*int_keys))

/* "watches=<bits>": the old format, before watch_list: a bit per watch_t, in watch_t order. */
static void parse_watch_bits(const char *value, snapshot_t *s)
{
  uint32_t bits = (uint32_t)parse_int(value);
  s->n_watches = 0;
  for (int w = 0; w < W_COUNT; w++)
    if (bits >> w & 1)
      s->watches[s->n_watches++] = (uint8_t)w;
}

/* "watch_list=<watch_t>[:<display type>[:<hidden>]],..." */
static void parse_watch_list(const char *value, snapshot_t *s)
{
  const char *p = value;
  s->n_watches = 0;
  while (*p >= '0' && *p <= '9' && s->n_watches < W_COUNT) {
    int64_t watch = parse_int(p);
    p = skip_digits(p);
    int64_t type = 0;
    int64_t hidden = 0;
    if (*p == ':') { /* its display type */
      type = parse_int(++p);
      p = skip_digits(p);
    }
    if (*p == ':') { /* 1: hidden */
      hidden = parse_int(++p);
      p = skip_digits(p);
    }
    if (watch < W_COUNT) {
      s->watches[s->n_watches++] = (uint8_t)watch;
      s->watch_types[watch] = (uint8_t)(type < 0 || type > WATCH_TYPE_MAX ? 0 : type);
      s->watch_hidden[watch] = hidden != 0;
    }
    if (*p == ',')
      p++;
  }
}

/* "watch_label_<watch_t>=<name>"; `p` is just after the prefix */
static void parse_watch_label(const char *p, snapshot_t *s)
{
  int64_t watch = parse_int(p);
  p = skip_digits(p);
  if (*p == '=' && watch >= 0 && watch < W_COUNT)
    snprintf(s->watch_labels[watch], sizeof(s->watch_labels[watch]), "%s", p + 1);
}

static bool advance_bind_read; /* the file has bind_advance (else frame_advance_button may say R) */

/* "bind_<key>=<buttons>"; `p` is just after the prefix. A bind that isn't one is ignored (the default stays). */
static void parse_bind(const char *p, snapshot_t *s)
{
  for (int c = 0; c < CMD_COUNT; c++) {
    const char *value;
    uint32_t bind;
    if (key_is(p, command_keys[c], &value) && bind_parse(value, &bind)) {
      s->binds[c] = bind;
      advance_bind_read |= c == CMD_ADVANCE;
      return;
    }
  }
}

/* One line of the file into `s`; unknown keys are ignored. *have_list is set once a watch_list
 * line is seen, after which the old "watches" key is ignored. */
static void parse_line(const char *line, snapshot_t *s, bool *have_list)
{
  const char *value;
  if (key_is(line, "cheats", &value)) {
    s->cheats = (uint32_t)parse_int(value);
  } else if (key_is(line, "watches", &value)) {
    if (!*have_list)
      parse_watch_bits(value, s);
  } else if (key_is(line, "watch_list", &value)) {
    *have_list = true;
    parse_watch_list(value, s);
  } else if (key_is(line, "language", &value)) {
    snprintf(s->lang, sizeof(s->lang), "%s", value);
  } else if (key_is(line, "archive_folder", &value)) {
    snprintf(s->archive_folder, sizeof(s->archive_folder), "%s", value);
  } else if (starts_with(line, WATCH_LABEL_KEY)) {
    parse_watch_label(line + sizeof(WATCH_LABEL_KEY) - 1, s);
  } else if (starts_with(line, BIND_KEY)) {
    parse_bind(line + sizeof(BIND_KEY) - 1, s);
  } else {
    for (size_t k = 0; k < N_INT_KEYS; k++) {
      if (key_is(line, int_keys[k].key, &value)) {
        *(int32_t *)((char *)s + int_keys[k].field_offset) = (int32_t)parse_int(value);
        break;
      }
    }
  }
}

/* Reads the settings file (or the one in the old folder) into buf, null-terminated. Returns the
 * bytes read; *from is the file read (0 if none), *old whether it was the old folder's. */
static size_t read_settings_text(char *buf, size_t buf_size, const char **from, bool *old)
{
  fs_file_t file;
  size_t got = 0;
  *from = 0;
  *old = false;
  if (fs_open(&file, SETTINGS_FILE, FS_READ) == 0) {
    *from = SETTINGS_FILE;
  } else if (fs_open(&file, OLD_SETTINGS_FILE, FS_READ) == 0) {
    *from = OLD_SETTINGS_FILE;
    *old = true;
  }
  if (*from) {
    int64_t size = 0;
    fs_size(&size, file);
    if (size < 0)
      size = 0;
    if (size > (int64_t)buf_size - 1)
      size = buf_size - 1;
    fs_read(&got, file, 0, buf, (size_t)size);
    fs_close(file);
  }
  buf[got] = 0;
  return got;
}

bool settings_sd(void)
{
  return mounted;
}

void settings_load(void)
{
  if (!sdfs_mount()) {
    log_printf("settings: no SD card access; settings won't be kept");
    gfx_notice("sloperinaGZ: no SD card access, settings won't be kept");
    return;
  }
  mounted = true;
  fs_create_dir(DIR);
  fs_delete_file(LOG_FILE); /* a fresh one each time the game starts */
  fs_create_file(LOG_FILE, 0);
  lang_init(); /* the language files on the SD card, for the language setting */

  snapshot_t s = take_snapshot(); /* defaults for anything the file lacks */
  s.menu_style = -1;               /* ... except the style: chosen below */
  s.settings_version = 0;          /* ... and the version: a file without one is from before 1 */
  bool have_list = false;
  static char text[SETTINGS_TEXT_MAX];
  const char *from;
  bool old; /* saved before the rename: saved again in the new folder */
  size_t got = read_settings_text(text, sizeof(text), &from, &old);

  /* line by line, cutting each line off in place */
  for (char *line = text; *line;) {
    char *end = line;
    while (*end && *end != '\n' && *end != '\r')
      end++;
    char line_break = *end;
    *end = 0;
    parse_line(line, &s, &have_list);
    line = line_break ? end + 1 : end;
  }
  /* the game's style, always: settings no longer offers gz's, so a file that chose it (or predates the
   * game's) gets the game's; the file says 0 from the next time the settings are saved */
  s.menu_style = GFX_STYLE_GAME;
  /* a file from before frame advance was off by default: off, once (saved below with the version) */
  bool updated = got && s.settings_version < SETTINGS_VERSION;
  if (got && s.settings_version < 1)
    s.frame_advance = 0;
  if (got && s.settings_version < 2 && s.binds[CMD_FREECAM] == BIND_NONE)
    s.binds[CMD_FREECAM] = bind_default(CMD_FREECAM);
  /* frame advance on R, from before the binds: its binds, R and R + L3 (saved in the new form below) */
  bool fa_on_r = !advance_bind_read && s.frame_advance_button == 1;
  if (fa_on_r) {
    bind_parse("R", &s.binds[CMD_ADVANCE]);  /* not menu text */
    bind_parse("R + L3", &s.binds[CMD_RUN]); /* not menu text */
  }

  apply_snapshot(&s);
  last_saved = take_snapshot();
  if (got)
    log_printf("settings: loaded %s", from);
  else
    log_printf("settings: none yet (" SETTINGS_FILE ")");
  if (updated)
    log_printf("settings: updated from version %d to %d", (int)s.settings_version, SETTINGS_VERSION);
  if (fa_on_r)
    log_printf("settings: frame advance on R (frame_advance_button=1): bind_advance=R, bind_run=R + L3");
  if (old || updated || fa_on_r)
    last_saved.cheats ^= 1; /* differs from now: written (to the new folder) at the next chance */
}

/* --- writing the file ------------------------------------------------------------------------- */

/* "<watch_t>:<display type>:<hidden>,..." for watch_list= */
static void format_watch_list(const snapshot_t *s, char *out, size_t out_size)
{
  for (int i = 0, len = 0; i < s->n_watches && i < W_COUNT; i++) {
    int watch = s->watches[i];
    len += snprintf(out + len, out_size - len, "%s%d:%d:%d", i ? "," : "", watch,
                    s->watch_types[watch % W_COUNT], s->watch_hidden[watch % W_COUNT]);
  }
}

static void save_settings_file(const snapshot_t *s)
{
  char list[W_COUNT * 9 + 1] = ""; /* up to 9 characters per watch ("nn:nn:n,") */
  format_watch_list(s, list, sizeof(list));
  static char buf[SETTINGS_TEXT_MAX];
  int n = snprintf(buf, sizeof(buf),
                   "settings_version=%d\ncheats=%u\nwatch_list=%s\nwatches_shown=%d\nwatches_header=%d\nwatch_position=%d\nwatch_x=%d\nwatch_y=%d\nopacity=%d\n"
                   "arrival_cutscenes=%d\nlevitate=%d\nlevitate_speed=%d\nlevitate_move_speed=%d\n"
                   "levitate_through_walls=%d\nairwalls_shown=%d\nairwalls_push=%d\nairwalls_block=%d\nairwalls_all=%d\n"
                   "savepos_shown=%d\nsavepos_load=%d\nenemy_health=%d\n",
                   (int)s->settings_version, (unsigned)s->cheats, list, (int)s->watches_shown, (int)s->watches_header,
                   (int)s->watch_position,
                   (int)s->watch_x, (int)s->watch_y,
                   (int)s->opacity, (int)s->arrival_cutscenes, (int)s->levitate, (int)s->levitate_speed,
                   (int)s->levitate_move, (int)s->levitate_walls, (int)s->airwalls_shown, (int)s->airwalls_push,
                   (int)s->airwalls_block, (int)s->airwalls_all,
                   (int)s->savepos_shown, (int)s->savepos_load,
                   (int)s->enemy_hp);
  if (n < (int)sizeof(buf))
    n += snprintf(buf + n, sizeof(buf) - n,
                  "language=%s\nframe_advance=%d\nframe_advance_in_pause=%d\npause_display=%d\n"
                  "menu_size=%d\n"
                  "input_display=%d\ninput_display_background=%d\ninput_display_parts=%d\n"
                  "input_display_style=%d\ninput_display_size=%d\ninput_display_position=%d\n"
                  "input_display_x=%d\ninput_display_y=%d\nmenu_style=%d\nhide_in_game_menus=%d\nhide_over_item_wheel=%d\nsave_backups=%d\nsave_backup_location=%d\nsave_backup_kinds=%d\nflag_log=%d\n"
                  "flag_log_player_status=%d\nflag_log_story=%d\nwatch_log=%d\nwatch_log_mb=%d\nsnapshots=%d\n"
                  "snapshot_interval_frames=%d\nhookshot_hook_shown=%d\n",
                  s->lang, (int)s->frame_advance, (int)s->frame_advance_in_pause, (int)s->pause_display,
                  (int)s->menu_scale, (int)s->input_display, (int)s->input_display_bg, (int)s->input_parts,
                  (int)s->input_style, (int)s->input_size, (int)s->input_position, (int)s->input_x,
                  (int)s->input_y, (int)s->menu_style, (int)s->hide_in_game_menus, (int)s->hide_over_item_wheel,
                  (int)s->save_backups, (int)s->save_backup_location,
                  (int)s->save_backup_kinds, (int)s->flag_log,
                  (int)s->flag_log_status, (int)s->flag_log_story, (int)s->watch_log, (int)s->watch_log_mb,
                  (int)s->snapshots, (int)s->snapshot_interval, (int)s->hook_shown);
  if (n < (int)sizeof(buf))
    n += snprintf(buf + n, sizeof(buf) - n,
                  "voids_shown=%d\nvoids_ground=%d\nvoids_deadly=%d\nvoids_ring=%d\nvoids_shift=%d\n"
                  "voids_xray=%d\nvoids_areas=%d\nvoids_bounds=%d\ninput_display_attach=%d\narchive_folder=%s\n"
                  "system_keyboard=%d\n",
                  (int)s->voidmap_shown, (int)s->voidmap_ground, (int)s->voidmap_deadly, (int)s->voidmap_ring,
                  (int)s->voidmap_shift, (int)s->voidmap_xray, (int)s->voidmap_areas, (int)s->voidmap_bounds,
                  (int)s->input_attach, s->archive_folder, (int)s->system_keyboard);
  if (n < (int)sizeof(buf))
    n += snprintf(buf + n, sizeof(buf) - n,
                  "save_backup_hard_numbered=%d\nremote_control=%d\nhide_world_over_item_wheel=%d\nexplorer_take_link=%d\n"
                  "watches_while_exploring=%d\ninput_display_while_exploring=%d\nwatches_in_free_camera=%d\n"
                  "marker_beams=%d\nmarkers_shown=%d\n",
                  (int)s->save_backup_numbered, (int)s->remote_control, (int)s->hide_world_over_item_wheel,
                  (int)s->explorer_take_link, (int)s->tools_watches, (int)s->tools_input, (int)s->freecam_watches,
                  (int)s->marker_beams, (int)s->markers_shown);
  for (int c = 0; c < CMD_COUNT && n < (int)sizeof(buf); c++) {
    char name[48];
    bind_name(s->binds[c], name, sizeof(name));
    if (!bind_length(s->binds[c]))
      snprintf(name, sizeof(name), "unbound"); /* in English whatever the language: read back by bind_parse */
    n += snprintf(buf + n, sizeof(buf) - n, BIND_KEY "%s=%s\n", command_keys[c], name);
  }
  for (int w = 0; w < W_COUNT && n < (int)sizeof(buf); w++)
    if (s->watch_labels[w][0])
      n += snprintf(buf + n, sizeof(buf) - n, WATCH_LABEL_KEY "%d=%s\n", w, s->watch_labels[w]);
  if (n > (int)sizeof(buf) - 1)
    n = (int)sizeof(buf) - 1;

  fs_create_dir(DIR); /* fails harmlessly if it exists */
  fs_delete_file(SETTINGS_FILE);
  fs_file_t file;
  fs_write_option_t flush = { FS_WRITE_FLUSH };
  if (fs_create_file(SETTINGS_FILE, n) != 0 || fs_open(&file, SETTINGS_FILE, FS_WRITE) != 0) {
    log_printf("settings: couldn't write " SETTINGS_FILE);
    return;
  }
  nn_result_t result = fs_write(file, 0, buf, (size_t)n, &flush);
  fs_close(file);
  log_printf(result == 0 ? "settings: saved" : "settings: write failed");
}

/* (memcmp isn't one of the functions we import) */
static bool same_bytes(const void *a, const void *b, size_t n)
{
  const uint8_t *x = a, *y = b;
  for (size_t i = 0; i < n; i++)
    if (x[i] != y[i])
      return false;
  return true;
}

/* --- per frame ---------------------------------------------------------------------------------- */

/* appends what's been logged to the log file, about once a second (the game's thread) */
void settings_log_frame(void)
{
  static int frames_since_write;
  static char chunk[LOG_CHUNK];
  if (!mounted || ++frames_since_write < LOG_FILE_GAP)
    return;
  frames_since_write = 0;
  size_t len = log_take_pending(chunk, sizeof(chunk));
  if (!len)
    return;
  fs_file_t file;
  if (fs_open(&file, LOG_FILE, FS_WRITE | FS_ALLOW_APPEND) != 0) {
    fs_create_file(LOG_FILE, 0);
    if (fs_open(&file, LOG_FILE, FS_WRITE | FS_ALLOW_APPEND) != 0)
      return;
  }
  int64_t size = 0;
  fs_size(&size, file);
  fs_write_option_t flush = { FS_WRITE_FLUSH };
  fs_write(file, size, chunk, len, &flush);
  fs_close(file);
}

void settings_frame(bool menu_open)
{
  if (!mounted)
    return;
  frames_since_save++;
  /* a changed bind is saved without waiting for the menu to close: it may be quit with the menu open */
  if ((menu_open && !binds_changed) || frames_since_save < SAVE_GAP_FRAMES)
    return;
  binds_changed = false;
  snapshot_t now = take_snapshot();
  if (!same_bytes(&now, &last_saved, sizeof(now))) {
    save_settings_file(&now);
    last_saved = now;
    frames_since_save = 0;
  }
}
