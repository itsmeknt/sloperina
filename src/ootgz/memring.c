/* The snapshot ring (memring.h): a memfile every 15 seconds of play, the last four kept. They are their own thing,
 * files in their own folder: taking one uses no memfile slot, and loading one loads its own file (memfile_load_file)
 * rather than a slot. "save to slot" is the one way a snapshot moves into the user's five.
 *
 * The capture is memfile.c's (its own GameData serialization, session fields, actors and camera), taken straight to
 * a .szm file instead of a slot. A tick the game won't allow is skipped, not forced: memfile_capture_ready asks
 * memfile.c first, so the reason doesn't go on the screen every frame (memfile_capture_to would notice it).
 *
 * The files are named by a counter that only goes up, ring-0000.szm, ring-0001.szm...: the highest is the newest,
 * the one MEMRING_KEEP back is deleted as the next is taken, and a fresh counter spreads the writes over new
 * clusters instead of rewriting the same four places.
 *
 * Nothing is taken while recordgate.h says the world isn't live, and the 15 s is played time: the menu, a pause, an
 * inventory, a dialogue or a cutscene freezes the interval and the slots' countdowns with it (they carry on where
 * they stopped), and a capture already under way still finishes. */
#include "memring.h"

#include "gamedata.h" /* the map, for the menu's slot list */
#include "lang.h"
#include "link.h"     /* frame_counter */
#include "memfile.h"
#include "recordgate.h"
#include "sdfs.h"
#include "settings.h"
#include "sys.h"

float atan2f(float y, float x); /* from sdk */

bool memring_enabled;
int  memring_interval_f = 15 * 60; /* played frames between snapshots (900 is 15 s); asked for in the menu */

#define MEMRING_DIR      SD_DIR "/memfile-ring"
#define MEMRING_PATTERN  MEMRING_DIR "/ring-%04d.szm"
#define PATH_LEN         64
#define KEEP             MEMRING_KEEP            /* how many are kept, and the interval between them */
#define INTERVAL_F       interval()               /* played frames between them, from the setting */
#define NAME_PREFIX      "ring-"
#define NAME_EXT         ".szm" /* not menu text */

static int      next;          /* the number the next snapshot gets */
static bool     begun;         /* the ring was cleared and its clock started for this switch */
static uint32_t last_frame;    /* recordgate_live_frames() when the last one was taken */
static uint32_t taken;
static int      cleared;       /* how many were deleted when it started */
static char     newest[24];    /* the newest file's name, for the menu */
static bool     failed;
static char     blocked[48];   /* why memfile.c last refused a capture ("" when it didn't) */
static uint32_t version;       /* goes up whenever the slots change: the replay menu rebuilds from it */

/* what each of the last four is, for the menu; the file number is what says which slot of the ring it is */
typedef struct {
  bool     used;
  int      number;
  uint32_t live_frames; /* recordgate_live_frames() when it was taken (game frames, not wall time) */
  uint32_t frame;
  float    x, y, z, facing_deg; /* where Link was then, and which way he faced */
  bool     have_pos, have_facing;
  char     clock[9]; /* the console's time, "15:47:02" */
  char     map[64];
} shot_t;
static shot_t shots[KEEP];

/* the interval, from the setting: 1 frame to an hour of game (216,000 frames), so the countdowns and the window stay
 * sane. It is the game's own frames: a dynamic-FPS emulator presents them faster but they are still its time. */
#define INTERVAL_MAX (3600 * GAME_FPS)
static int interval(void)
{
  return memring_interval_f < 1 ? 1 : memring_interval_f > INTERVAL_MAX ? INTERVAL_MAX : memring_interval_f;
}

static bool same_text(const char *a, const char *b)
{
  size_t i = 0;
  for (; a[i] && a[i] == b[i]; i++)
    ;
  return a[i] == b[i];
}

/* a listed name is one of ours: ring-NNNN.szm, 4 digits */
static bool is_ring_file(const char *name)
{
  const size_t prefix = sizeof(NAME_PREFIX) - 1;
  if (strlen(name) != prefix + 4 + sizeof(NAME_EXT) - 1)
    return false;
  for (size_t i = 0; i < prefix; i++)
    if (name[i] != NAME_PREFIX[i])
      return false;
  for (size_t i = prefix; i < prefix + 4; i++)
    if (name[i] < '0' || name[i] > '9')
      return false;
  return same_text(name + prefix + 4, NAME_EXT);
}

/* everything from before this switch: an old snapshot doesn't belong in "the last minute" */
static int delete_old(void)
{
  char dir_path[PATH_LEN];
  snprintf(dir_path, sizeof(dir_path), "%s", MEMRING_DIR);
  fs_dir_t dir;
  if (!sdfs_directory_init() || fs_open_dir(&dir, dir_path, FS_OPEN_DIR_ALL) != 0)
    return 0;
  static fs_dir_entry_t entry;
  int64_t got = 0;
  int deleted = 0;
  while (fs_read_dir(&got, &entry, dir, 1) == 0 && got == 1) {
    entry.name[sizeof(entry.name) - 1] = 0;
    if (entry.type != FS_ENTRY_FILE || !is_ring_file(entry.name))
      continue;
    char path[PATH_LEN];
    snprintf(path, sizeof(path), MEMRING_DIR "/%.13s", entry.name); /* a ring file's name is 13 characters */
    if (fs_delete_file(path) == 0)
      deleted++;
    else
      log_printf("snapshots: couldn't delete %s", path);
  }
  fs_close_dir(dir);
  return deleted;
}

static void delete_number(int n)
{
  char path[PATH_LEN];
  snprintf(path, sizeof(path), MEMRING_PATTERN, n);
  if (fs_delete_file(path) != 0)
    log_printf("snapshots: couldn't delete %s", path);
}

static void begin(void)
{
  begun = true;
  failed = false;
  blocked[0] = 0;
  next = 0;
  taken = 0;
  newest[0] = 0;
  last_frame = recordgate_live_frames();
  for (int i = 0; i < KEEP; i++)
    shots[i] = (shot_t){ 0 };
  version++;
  if (!settings_sd()) {
    failed = true;
    return;
  }
  fs_create_dir(SD_DIR);
  fs_create_dir(MEMRING_DIR);
  cleared = delete_old();
  log_printf("snapshots: %d from before deleted, a memfile every %d frames of play (%d s), %d kept (%s)", cleared,
             INTERVAL_F, INTERVAL_F / GAME_FPS, KEEP, MEMRING_DIR);
}

void memring_frame(void)
{
  static bool was_on;
  if (!memring_enabled) {
    if (begun)
      log_printf("snapshots: stopped (%u taken)", (unsigned)taken);
    begun = false;
    failed = false;
    was_on = false;
    return;
  }
  /* the ring is cleared and its clock started as soon as the switch is on, so the menu has its four slots to show;
   * a snapshot is only taken while the world is live */
  if (!begun)
    begin();
  if (!was_on) {
    was_on = true;
    char report[200];
    recordgate_report(report, sizeof(report));
    log_printf("snapshots: turned on: %s, %d frames of play apart", report, INTERVAL_F);
  }
  if (!recordgate_open())
    return; /* the 15 s doesn't run while the world doesn't */
  if (failed)
    return;
  /* the interval is the game's own time, in its frames: 15 s is 900 frames whatever rate the emulator presents them at
   * (a dynamic-FPS game runs faster in wall clock, and its own timers, counted in frames, don't change) */
  if (recordgate_live_frames() - last_frame < (uint32_t)INTERVAL_F)
    return;
  if (!memfile_capture_ready()) {
    /* a load, a pause, a cutscene, the game's own save: the next frame tries again and the interval stays due. Which
     * one it is goes to the log when it changes, so a ring that never fills says why (memfile.c's own rules: the ones
     * "save memfile" obeys). */
    const char *why = memfile_capture_blocked();
    const char *now = why ? why : "";
    if (!same_text(blocked, now)) {
      snprintf(blocked, sizeof(blocked), "%s", now);
      if (now[0])
        log_printf("snapshots: waiting (%s)", now);
    }
    return;
  }
  char path[PATH_LEN];
  snprintf(path, sizeof(path), MEMRING_PATTERN, next);
  if (!memfile_capture_to(path)) {
    log_printf("snapshots: couldn't take %s", path);
    failed = true;
    return;
  }
  last_frame = recordgate_live_frames();
  /* what it is, for the menu: the file is the truth, this only says when it was taken and where */
  shot_t *shot = &shots[next % KEEP];
  shot->used = true;
  shot->number = next;
  shot->live_frames = last_frame;
  shot->frame = frame_counter();
  if (!sys_clock_time(shot->clock, sizeof(shot->clock)))
    snprintf(shot->clock, sizeof(shot->clock), "%s", "--:--:--");
  const char *map = gd_ready() ? gd_get_str(GD_STR_MAP) : 0;
  snprintf(shot->map, sizeof(shot->map), "%s", map ? map : "");
  /* where he was, for the menu's row: the snapshot's own capture reads the same position a few lines later */
  vec3f_t pos;
  shot->have_pos = link_drawn_pos(&pos);
  if (shot->have_pos)
    shot->x = pos.x, shot->y = pos.y, shot->z = pos.z;
  double fx = 0, fz = 0;
  shot->have_facing = link_facing(&fx, &fz);
  if (shot->have_facing) {
    shot->facing_deg = atan2f((float)fx, (float)fz) * 57.29578f;
    if (shot->facing_deg < 0)
      shot->facing_deg += 360.0f;
  }
  version++;

  if (next >= KEEP)
    delete_number(next - KEEP);
  next++;
  taken++;
  snprintf(newest, sizeof(newest), "%s%04d%s", NAME_PREFIX, next - 1, NAME_EXT);
}

void memring_report(char *buf, int len)
{
  snprintf(buf, len, "enabled=%d begun=%d failed=%d next=%d taken=%u interval=%df keep=%d deleted=%d blocked=\"%s\"",
           (int)memring_enabled, (int)begun, (int)failed, next, (unsigned)taken, INTERVAL_F, KEEP, cleared,
           blocked[0] ? blocked : "");
}

uint32_t memring_version(void) { return version; }

bool memring_slot(int i, memring_slot_t *out)
{
  if (!out || i < 0 || i >= KEEP)
    return false;
  *out = (memring_slot_t){ 0 };
  int number = next - 1 - i; /* the newest first */
  if (number < 0)
    return false;
  const shot_t *shot = &shots[number % KEEP];
  if (!shot->used || shot->number != number)
    return false;
  uint64_t span = (uint64_t)INTERVAL_F * KEEP; /* in game frames */
  uint64_t now = recordgate_live_frames();
  uint64_t had = now > shot->live_frames ? now - shot->live_frames : 0;
  out->number = number;
  out->frame = shot->frame;
  snprintf(out->clock, sizeof(out->clock), "%s", shot->clock);
  out->left_f = had >= span ? 0 : (unsigned)(span - had);
  out->ago_f = (unsigned)had; /* played frames since it was taken */
  out->x = shot->x, out->y = shot->y, out->z = shot->z, out->facing_deg = shot->facing_deg;
  out->have_pos = shot->have_pos, out->have_facing = shot->have_facing;
  snprintf(out->map, sizeof(out->map), "%s", shot->map);
  snprintf(out->path, sizeof(out->path), MEMRING_PATTERN, number);
  return true;
}

void memring_status(char *buf, int len)
{
  if (!memring_enabled) {
    snprintf(buf, len, "%s", T("snapshots: off"));
    return;
  }
  if (!settings_sd()) {
    snprintf(buf, len, "%s", T("snapshots: no SD card"));
    return;
  }
  if (failed) {
    snprintf(buf, len, "%s", T("snapshots: failed (see the log)"));
    return;
  }
  if (!begun) {
    snprintf(buf, len, "%s", T("snapshots: not started (see the log)"));
    return;
  }
  if (!taken) {
    /* none yet: what stopped it, from the last frame with the menu closed */
    snprintf(buf, len, TF("snapshots: none yet (%s)"), recordgate_reason_name(recordgate_last_reason()));
    return;
  }
  unsigned since = recordgate_live_frames() - last_frame;
  snprintf(buf, len, TF("snapshots: %u taken, %s, %u of %u f, %u kept"), (unsigned)taken,
           newest[0] ? newest : "-", since, (unsigned)INTERVAL_F, KEEP);
}
