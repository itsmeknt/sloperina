/* The watch log (watchlog.h): a CSV row a frame while the box's values, the input or the map change.
 *
 * It is called from watches_frame, after apply_watch_locks and measure_motion, so a row carries exactly the values
 * the box showed (watches.c's own reads of Link and the game), and it records even while the box is hidden (where
 * watches_frame returns early, below the call). Frame advance draws the box again without the game's frame moving
 * on: a row is made once per frame_counter(), so holding the game doesn't fill the file.
 *
 * Anything not readable is written "-": a build whose offsets aren't known reads none of them, and a pointer may be
 * missing (the title screen, a load).
 *
 * The files: a buffer flushed about once a second, and a numbered file each time the last is full (5 MB), in a folder
 * of this session's own (sd:/sloperinaGZ/watchlog/<the clock when it started>/) so nothing an earlier session wrote is
 * ever added to, turned into, or deleted. */
#include "watchlog.h"

#include "eventskip.h"
#include "gamedata.h"
#include "input.h"
#include "lang.h"
#include "link.h"
#include "memfile.h"
#include "pouch.h"
#include "navstate.h"
#include "recordgate.h"
#include "savepos.h"
#include "sdfs.h"
#include "settings.h"
#include "sys.h"
#include "watches.h"
#include "z64hd.h"

float atan2f(float y, float x); /* from sdk */

bool watchlog_enabled;
int  watchlog_file_mb = 5; /* a file this many MB gets a new one beside it; asked for in the menu */

/* sd:/sloperinaGZ/watchlog/<the console's clock when recording started>/watch-NNN.csv: a folder of its own for every
 * session, so a later one can never land on an earlier one's rows. The rotation inside it goes on (5 MB a file) and
 * nothing is ever deleted. A name already taken (two sessions in the same second) gets "-2", "-3"... */
#define WATCHLOG_DIR     SD_DIR "/watchlog"
#define WATCHLOG_SESSION WATCHLOG_DIR "/%s"
#define WATCHLOG_PATTERN WATCHLOG_DIR "/%s/watch-%03d.csv"
#define PATH_LEN         96
#define MB               (1u << 20)
#define FILE_MAX         (file_max()) /* a full file: the next one, beside it (nothing is deleted) */
#define MAX_FILES        999
#define BUF_SIZE         32768      /* rows waiting for the SD card */
#define ROW_MAX          1792       /* the longest row: the box's 32 watches and the columns */
#define VAL_MAX          48         /* a watch's value, as the box shows it (watches.c's value[48]) */
#define WATCHES_MAX      1536       /* the box's column: "name=value" pairs, 32 of them at their longest */
#define FLUSH_FRAMES     GAME_FPS   /* frames between writes to the SD card */
#define STICK_TRIGGER    32         /* a stick this far from where it was is a new input: a resting one drifts ±2 */
#define WATCHLOG_SUMMARY_MAX 48     /* what the replay menu's box says changed (watchlog.h's changed[48]) */

/* the size a file may reach, from the setting (1 MB to 999, so a full card's error is a file's, not an overflow) */
static uint32_t file_max(void)
{
  int mb = watchlog_file_mb < 1 ? 1 : watchlog_file_mb > 999 ? 999 : watchlog_file_mb;
  return (uint32_t)mb * MB;
}

/* the columns; `autosave` is AutoSaveMgr's note of what Link was doing when it last saved (not a live state:
 * FINDINGS 9.53), and `watches` is the box itself, the only place the user's own values are */
#define CSV_HEADER                                                                                          \
  "t,ltime,frame,map,spawn,autosave,x,y,z,facing,speed,y_speed,act,wpn,gnd,lock,hand,zr,dlg,evt,scr,wheel," \
  "inp,prs,lx,ly,rx,ry,watches\n"

/* the buttons' names, as the input display has them (watches.c's button_names) */
static const struct {
  uint32_t bit;
  const char *name;
} button_names[] = {
  { BTN_A, "A" }, { BTN_B, "B" }, { BTN_X, "X" }, { BTN_Y, "Y" }, { BTN_L, "L" }, { BTN_R, "R" },
  { BTN_ZL, "ZL" }, { BTN_ZR, "ZR" }, { BTN_PLUS, "+" }, { BTN_MINUS, "-" }, { BTN_LSTICK, "L3" },
  { BTN_RSTICK, "R3" }, { BTN_DUP, "Du" }, { BTN_DDOWN, "Dd" }, { BTN_DLEFT, "Dl" }, { BTN_DRIGHT, "Dr" },
};

/* the SD card's file: its rows waiting, where they go, and how the last file went */
static char     path[PATH_LEN], file_name[24], session[24];
static char     buf[BUF_SIZE];
static size_t   len;
static uint32_t rows, written;
static bool     open, failed;
static bool     restart;   /* the file went away (deleted, or the card mounted again): start a new folder */
static int      file_number;
static int      frames_since_flush;

/* the box as it was last written: what changed is what makes a row */
static int          n_box;
static watch_entry_t box[WATCH_MAX];
static char         box_value[WATCH_MAX][VAL_MAX];
static char         map[GD_STR_LEN], spawn[GD_STR_LEN];
static uint32_t     held, pressed;
static int32_t      lx, ly, rx, ry;
static bool         have_last;
static uint32_t     last_frame;

/* the last rows, for the replay menu's box: the newest at `head - 1` */
static watchlog_line_t kept_lines[WATCHLOG_LINES];
static int             n_kept, head;

static bool append(const char *text, size_t n);
static void flush(void);

int watchlog_line_count(void) { return n_kept; }

const watchlog_line_t *watchlog_line(int i)
{
  if (i < 0 || i >= n_kept)
    return 0;
  return &kept_lines[(head - 1 - i + 2 * WATCHLOG_LINES) % WATCHLOG_LINES];
}

/* one more for the menu's box (the file has the same row at three decimals) */
static void keep_line(const char *x, const char *y, const char *z, const char *facing, const char *hs,
                      const char *vy, const char *act, const char *zr, const char *input, const replay_place_t *place)
{
  watchlog_line_t *line = &kept_lines[head];
  line->frame = frame_counter();
  line->place = *place;
  snprintf(line->x, sizeof(line->x), "%.9s", x);
  snprintf(line->y, sizeof(line->y), "%.9s", y);
  snprintf(line->z, sizeof(line->z), "%.9s", z);
  snprintf(line->facing, sizeof(line->facing), "%.9s", facing);
  snprintf(line->hs, sizeof(line->hs), "%.9s", hs);
  snprintf(line->vy, sizeof(line->vy), "%.9s", vy);
  snprintf(line->act, sizeof(line->act), "%.5s", act);
  snprintf(line->zr, sizeof(line->zr), "%.5s", zr);
  snprintf(line->input, sizeof(line->input), "%s", input[0] ? input : "-");
  head = (head + 1) % WATCHLOG_LINES;
  if (n_kept < WATCHLOG_LINES)
    n_kept++;
}

/* a number for a cell or the file, or "-" where it isn't known */
static void num_text(char *out, int len, bool known, double value, int decimals)
{
  if (known)
    snprintf(out, len, "%.*f", decimals, value);
  else
    snprintf(out, len, "%s", "-");
}

/* an id (his action, the item on ZR) for a cell */
static void id_text(char *out, int len, int32_t id)
{
  if (id < 0)
    snprintf(out, len, "%s", "-");
  else
    snprintf(out, len, "%d", id > 999 ? 999 : (int)id);
}

#define OFFSET(field) (z64hd_game ? z64hd_game->field : 0)

/* --- reading the game ------------------------------------------------------------------------ */

static bool same_text(const char *a, const char *b)
{
  size_t i = 0;
  for (; a[i] && a[i] == b[i]; i++)
    ;
  return a[i] == b[i];
}

/* adds a piece to a summary, cut short with ".." when it doesn't fit */
static void add_piece(char *out, size_t cap, const char *piece)
{
  size_t used = strlen(out), n = strlen(piece), sep = used ? 1 : 0;
  if (used + sep + n + 1 > cap) {
    if (used + 4 <= cap) {
      memcpy(out + used, sep ? " .." : "..", 3);
      out[used + 3] = 0;
    }
    return;
  }
  if (sep)
    out[used++] = ' ';
  memcpy(out + used, piece, n + 1);
}

static int32_t s32_at(uintptr_t base, uint32_t offset)
{
  uint32_t word;
  return base && offset && sys_read32(base + offset, &word) ? (int32_t)word : -1;
}

static uintptr_t ptr_at(uintptr_t base, uint32_t offset)
{
  return base && offset ? sys_ptr(base + offset) : 0;
}

/* Link's main and weapon action ids, whether he's on the ground (bit 0), what he locks on to (0 none, 1..3 a
 * target), what he holds and what's on ZR: the same reads as remote.c's link_state (z64hd.h's offsets), kept here
 * so remote.c's own state reading is left as it is. -1 where a value can't be read. */
static void link_extras(int32_t *action, int32_t *weapon, int32_t *ground, int32_t *lock, int32_t *hand, int32_t *zr)
{
  *action = *weapon = *ground = *lock = *hand = *zr = -1;
  uintptr_t js;
  if (!js_height_address(&js) || js < PLAYER_JS_HEIGHT)
    return;
  uintptr_t player = js - PLAYER_JS_HEIGHT;
  *zr = s32_at(player, OFFSET(player_zr_item));
  *hand = s32_at(player, OFFSET(player_held_kind));
  *lock = s32_at(player, OFFSET(player_lock_state));
  *ground = s32_at(player, OFFSET(player_on_ground));
  if (*ground != -1)
    *ground &= 1;
  uintptr_t actions = ptr_at(ptr_at(ptr_at(player, OFFSET(player_actions_1)), OFFSET(player_actions_2)),
                             OFFSET(player_actions_3));
  *action = s32_at(ptr_at(actions, OFFSET(action_main_slot)), OFFSET(action_id));
  *weapon = s32_at(ptr_at(actions, OFFSET(action_weapon_slot)), OFFSET(action_id));
}

/* The eight directions a stick can be in, by the cardinal letters: 0 is up, then clockwise (0 = +y in the sticks'
 * own axes, which is up). A diagonal is the two it lies between, as "UR". A stick inside STICK_DEAD is -1 (centred:
 * nothing to show). */
#define STICK_DEAD 4000 /* freecam.c's DEADZONE: below it a stick is at rest (a resting one drifts a few units) */
static const char stick_dirs[8][3] = { "U", "UR", "R", "DR", "D", "DL", "L", "LU" }; /* a letter a way, two at most */

static int stick_direction(int32_t x, int32_t y)
{
  if (x > -STICK_DEAD && x < STICK_DEAD && y > -STICK_DEAD && y < STICK_DEAD)
    return -1;
  double degrees = atan2f((float)x, (float)y) * (180.0 / 3.14159265358979); /* 0 = up */
  if (degrees < 0)
    degrees += 360.0;
  return ((int)((degrees + 22.5) / 45.0)) % 8;
}

/* The table's input cell: the buttons that went down or up, then each stick off centre, by its letter and its
 * directions ("+A L.UR R.D"). Three shapes, the widest first, and the first that fits the cell is used: dotted with
 * blanks ("L.UR R.DL"), undotted with blanks ("LUR RDL"), undotted joined ("LURRDL"). A direction is never cut in
 * half — that is what made "R.DL" show as "R.", i.e. as if only the left stick had moved — so a longer press list
 * gives up a stick whole instead. The file keeps both sticks' raw values either way. */
static void input_cell(char *out, size_t size, const char *buttons, int left_dir, int right_dir)
{
  static const bool dotted[] = { true, false, false }, spaced[] = { true, true, false };
  const char *dirs[2] = { left_dir >= 0 ? stick_dirs[left_dir] : 0, right_dir >= 0 ? stick_dirs[right_dir] : 0 };
  static const bool sticks[] = { true, true }, left_only[] = { true, false }, none[] = { false, false };
  const bool *sets[] = { sticks, left_only, none };
  for (size_t set = 0; set < sizeof(sets) / sizeof(*sets); set++) {
    for (size_t shape = 0; shape < sizeof(dotted); shape++) {
      char cell[24];
      int n = snprintf(cell, sizeof(cell), "%s", buttons);
      for (int stick = 0; stick < 2; stick++)
        if (sets[set][stick] && dirs[stick])
          n += snprintf(cell + n, sizeof(cell) - (size_t)n, "%s%c%s%s", n ? (spaced[shape] ? " " : "") : "",
                        stick == 0 ? 'L' : 'R', dotted[shape] ? "." : "", dirs[stick]);
      if (n > 0 && (size_t)n + 1 <= size) {
        memcpy(out, cell, (size_t)n + 1); /* it fits: checked above (snprintf here warns that it may not) */
        return;
      }
    }
  }
  snprintf(out, size, "%.*s", (int)size - 1, buttons); /* a press list too long for the cell: cut, as it was */
}

/* the buttons held, as the input display names them ("A B Z"), or "" for none */
static void buttons_text(uint32_t mask, char *buf, int len)
{
  size_t used = 0;
  buf[0] = 0;
  for (unsigned i = 0; i < sizeof(button_names) / sizeof(*button_names); i++)
    if (mask & button_names[i].bit)
      used += (size_t)snprintf(buf + used, used < (size_t)len ? (size_t)len - used : 0, "%s%s", used ? " " : "",
                               button_names[i].name);
}

/* --- the box --------------------------------------------------------------------------------- */

/* the watch's name as the CSV says it: the user's, its own English one (the menu's may be translated), or a
 * memory watch's address */
static void watch_name(const watch_entry_t *entry, char *buf, int len)
{
  if (entry->label[0])
    snprintf(buf, len, "%s", entry->label);
  else if (entry->id == W_MEMORY)
    snprintf(buf, len, "%lx", (unsigned long)entry->addr);
  else if (entry->id >= 0 && entry->id < W_COUNT)
    snprintf(buf, len, "%s", watch_labels[entry->id]);
  else
    snprintf(buf, len, "-");
}

/* s into out, with the two characters a CSV field can't hold replaced: the box's column is one quoted field */
static void csv_value(char *out, int len, const char *s)
{
  int i = 0;
  for (; s[i] && i < len - 1; i++)
    out[i] = s[i] == ',' || s[i] == '"' ? ';' : s[i];
  out[i] = 0;
}

/* the box's column: "x=-27.180 y=100.110 z=45.460 ...", or "" for an empty box */
static void box_column(char *out, int len)
{
  size_t used = 0;
  out[0] = 0;
  for (int i = 0; i < watch_count && i < WATCH_MAX; i++) {
    char label[24], value[VAL_MAX];
    watch_name(&watch_list[i], label, sizeof(label));
    csv_value(value, sizeof(value), box_value[i]);
    used += (size_t)snprintf(out + used, used < (size_t)len ? (size_t)len - used : 0, "%s%s=%s", used ? " " : "",
                             label, value);
  }
}

/* "#box 1=x 2=y 3=z": which watch each of the box's values is, written each time the box changes (the values after
 * it are in the same order as this line) */
static void box_line(void)
{
  char line[ROW_MAX];
  size_t used = (size_t)snprintf(line, sizeof(line), "#box"); /* not menu text */
  for (int i = 0; i < watch_count && i < WATCH_MAX; i++) {
    char label[24], value[VAL_MAX];
    watch_name(&watch_list[i], label, sizeof(label));
    csv_value(value, sizeof(value), box_value[i]);
    used += (size_t)snprintf(line + used, sizeof(line) - used, " %s=%s", label, value);
  }
  if (used >= sizeof(line) - 1)
    return; /* can't happen: 32 watches are far shorter than a row */
  line[used++] = '\n';
  append(line, used);
}

/* --- the file -------------------------------------------------------------------------------- */

/* a folder that's there (ours or not) */
static bool dir_exists(const char *p)
{
  fs_dir_t dir;
  if (!sdfs_directory_init() || fs_open_dir(&dir, p, FS_OPEN_DIR_ALL) != 0)
    return false;
  fs_close_dir(dir);
  return true;
}

/* This session's folder: the console's clock, or "session" where it isn't up yet, then -2, -3... if that name is
 * taken. A fresh folder always starts at watch-001.csv, so start() has no files of another session to find. */
static void make_session(void)
{
  char stamp[24], dir[PATH_LEN];
  if (!sys_clock_stamp(stamp, sizeof(stamp)))
    snprintf(stamp, sizeof(stamp), "%s", "session");
  for (int n = 1; n <= 20; n++) {
    if (n == 1)
      snprintf(session, sizeof(session), "%s", stamp);
    else
      snprintf(session, sizeof(session), "%.16s-%d", stamp, n);
    snprintf(dir, sizeof(dir), WATCHLOG_SESSION, session);
    if (dir_exists(dir))
      continue; /* taken: the next name */
    fs_create_dir(dir);
    if (dir_exists(dir))
      return; /* made it */
  }
  session[0] = 0; /* couldn't: open_number() fails, and the status says so */
}

static bool file_exists(const char *p)
{
  fs_file_t file;
  if (fs_open(&file, p, FS_READ) != 0)
    return false;
  fs_close(file);
  return true;
}

static void flush(void)
{
  if (!len || !open)
    return;
  fs_file_t file;
  if (fs_open(&file, path, FS_WRITE | FS_ALLOW_APPEND) != 0) {
    /* gone, or the card is unwritable: whatever is buffered is lost, and the next frame starts a folder of its own
     * (the file may simply have been deleted while the game ran) */
    log_printf("watch log: %s can't be opened any more; starting a folder of its own", path);
    open = false;
    restart = true;
    len = 0;
    return;
  }
  int64_t size = (int64_t)written;
  if (fs_size(&size, file) != 0 || size < 0)
    size = (int64_t)written;
  fs_write_option_t flush_now = { FS_WRITE_FLUSH };
  if (fs_write(file, size, buf, len, &flush_now) != 0) {
    log_printf("watch log: write failed (%s, %zu bytes); starting a folder of its own", path, len);
    open = false;
    restart = true;
  } else {
    written = (uint32_t)(size + (int64_t)len);
  }
  fs_close(file);
  len = 0;
}

/* the numbered file n: made with its header if it isn't there, then added to */
static bool open_number(int n)
{
  fs_create_dir(WATCHLOG_DIR); /* fails harmlessly if it exists */
  if (!session[0])
    return false;
  snprintf(path, sizeof(path), WATCHLOG_PATTERN, session, n);
  snprintf(file_name, sizeof(file_name), "watch-%03d.csv", n);
  bool made = false;
  if (!file_exists(path)) {
    if (fs_create_file(path, 0) != 0) {
      log_printf("watch log: couldn't make %s", path);
      failed = true;
      open = false;
      return false;
    }
    made = true;
  }
  fs_file_t file;
  int64_t size = 0;
  if (fs_open(&file, path, FS_READ) == 0) {
    fs_size(&size, file);
    fs_close(file);
  }
  written = size > 0 ? (uint32_t)size : 0;
  rows = 0;
  len = 0;
  file_number = n;
  open = true;
  failed = false;
  if (made)
    append(CSV_HEADER, strlen(CSV_HEADER));
  return true;
}

/* the next numbered file in this session's folder: nothing is deleted, so every row is still there */
static bool next_file(void)
{
  flush();
  open = false;
  if (file_number + 1 > MAX_FILES)
    return false; /* 999 files of 5 MB in one session: it stops rather than writing over the first */
  return open_number(file_number + 1);
}

static bool append(const char *text, size_t n)
{
  if (!open || failed)
    return false;
  if (len + n > sizeof(buf))
    flush();
  if (!open || len + n > sizeof(buf))
    return false;
  memcpy(buf + len, text, n);
  len += n;
  return true;
}

/* this session's folder, then its first file: nothing of another session's is looked at, added to or deleted */
static void start(void)
{
  fs_create_dir(WATCHLOG_DIR);
  make_session();
  file_number = 0;
  if (!open_number(1)) {
    log_printf("watch log: couldn't start a file in %s", WATCHLOG_DIR);
    return;
  }
  log_printf("watch log: %s: a new file every %u MB, and no file is deleted", path, (unsigned)(FILE_MAX >> 20));
}

static void stop(const char *why)
{
  if (open) {
    flush();
    if (!failed)
      log_printf("watch log: stopped (%s): %s, %u rows, %u bytes", why, path, (unsigned)rows, (unsigned)written);
  }
  open = false;
  failed = false;
  restart = false;
  len = 0;
}

/* --- a row ------------------------------------------------------------------------------------ */

static void row(const char *input)
{
  char text[ROW_MAX];
  char t[24], facing_text[24], speed_text[24], y_speed_text[24], state[24], dialog[24], event[EVENTSKIP_NAME_MAX];
  char screen[24], wheel[12];
  char map_text[GD_STR_LEN], spawn_text[GD_STR_LEN], inp[96], prs[96], watches[WATCHES_MAX + 8];
  int32_t action, weapon, ground, lock, hand, zr;

  uint64_t freq = sys_tick_freq();
  uint64_t centis = freq ? recordgate_live_ticks() * 100 / freq : 0;
  snprintf(t, sizeof(t), "%u.%02u", (unsigned)(centis / 100), (unsigned)(centis % 100));

  csv_value(map_text, sizeof(map_text), map[0] ? map : "-");
  csv_value(spawn_text, sizeof(spawn_text), spawn[0] ? spawn : "-");

  vec3f_t pos;
  char px[16], py[16], pz[16];
  bool have_pos = link_drawn_pos(&pos);
  if (have_pos) {
    snprintf(px, sizeof(px), "%.3f", (double)pos.x);
    snprintf(py, sizeof(py), "%.3f", (double)pos.y);
    snprintf(pz, sizeof(pz), "%.3f", (double)pos.z);
  } else {
    snprintf(px, sizeof(px), "-");
    snprintf(py, sizeof(py), "-");
    snprintf(pz, sizeof(pz), "-");
  }

  float facing_v = 0, speed_v = 0, y_speed_v = 0;
  bool have_facing = watches_facing_degrees(&facing_v), have_speed = watches_measured_speed(&speed_v);
  bool have_y_speed = watches_y_speed(&y_speed_v);
  num_text(facing_text, sizeof(facing_text), have_facing, (double)facing_v, 1);
  num_text(speed_text, sizeof(speed_text), have_speed, (double)speed_v, 3);
  num_text(y_speed_text, sizeof(y_speed_text), have_y_speed, (double)y_speed_v, 3);

  state[0] = 0;
  savepos_link_state(state, sizeof(state)); /* AutoSaveMgr's note, not a live state (FINDINGS 9.53) */
  if (!state[0])
    snprintf(state, sizeof(state), "%s", "-");

  link_extras(&action, &weapon, &ground, &lock, &hand, &zr);

  dialog_t d;
  dialog_read(&d);
  if (d.state == DLG_CHOICE)
    snprintf(dialog, sizeof(dialog), "choice:%d", d.cursor);
  else if (d.state == DLG_OTHER)
    snprintf(dialog, sizeof(dialog), "other:%d", d.raw);
  else
    snprintf(dialog, sizeof(dialog), "%s", dialog_state_name(d.state));

  if (!eventskip_flow_name(event))
    snprintf(event, sizeof(event), "%s", eventskip_running() ? "?" : "-");

  const char *menu_screen = gd_ready() ? gd_menu_screen_name() : 0;
  snprintf(screen, sizeof(screen), "%s", menu_screen ? menu_screen : "-");
  static const char *const wheel_names[] = { "closed", "opening", "open" };
  int wheel_phase_now = wheel_phase();
  snprintf(wheel, sizeof(wheel), "%s",
           wheel_phase_now >= 0 && wheel_phase_now <= 2 ? wheel_names[wheel_phase_now] : "-");

  buttons_text(held, inp, sizeof(inp));
  buttons_text(pressed, prs, sizeof(prs));
  if (!inp[0])
    snprintf(inp, sizeof(inp), "%s", "-");
  if (!prs[0])
    snprintf(prs, sizeof(prs), "%s", "-");

  box_column(watches, sizeof(watches));

  int n = snprintf(text, sizeof(text), "%s,%u,%u,%s,%s,%s,%s,%s,%s,%s,%s,%s,", t,
                   (unsigned)recordgate_live_frames(), (unsigned)frame_counter(), map_text, spawn_text, state, px, py,
                   pz, facing_text, speed_text, y_speed_text);
  if (n > 0 && (size_t)n < sizeof(text))
    n += snprintf(text + n, sizeof(text) - (size_t)n, "%d,%d,%d,%d,%d,%d,%s,%s,%s,%s,%s,%s,%d,%d,%d,%d,\"", (int)action,
                  (int)weapon, (int)ground, (int)lock, (int)hand, (int)zr, dialog, event, screen, wheel, inp, prs,
                  (int)lx, (int)ly, (int)rx, (int)ry);
  if (n > 0 && (size_t)n < sizeof(text))
    n += snprintf(text + n, sizeof(text) - (size_t)n, "%s\"\n", watches);
  if (n <= 0 || (size_t)n >= sizeof(text))
    return;
  /* what "put Link back where this row had him" needs (replayplace.h), from the same reads */
  replay_place_t place = { 0 };
  if (have_pos) {
    place.x = pos.x, place.y = pos.y, place.z = pos.z;
    place.known |= RP_POS;
    snprintf(place.map, sizeof(place.map), "%.23s", map); /* map names are short; the map is the guard */
  }
  if (have_facing) {
    place.facing_deg = (float)facing_v;
    place.known |= RP_FACING;
  }
  if (have_speed) {
    place.speed = (float)speed_v;
    place.known |= RP_SPEED;
  }
  if (have_y_speed) {
    place.vy = (float)y_speed_v;
    place.known |= RP_VY;
  }
  {
    /* the camera's own eye and look-at, both points as they are this frame, so putting them back is exact: the
     * camera watch's angle, pitch and distance can't be in one another's place — its distance is eye to Link's feet
     * while its angle and pitch are eye to look-at, and the look-at is above his feet (FINDINGS 9.54) */
    if (watches_camera_look(place.cam_eye, place.cam_at))
      place.known |= RP_CAMERA;
    if (memfile_camera_take(place.camera))
      place.known |= RP_CAMERA_STATE; /* and the player camera's own view and orbit, so it resumes where it was */
  }
  {
    /* the item buttons, so the item on ZR comes back with the row (pouch_button reads them with no choice). A slot
     * that can't be read stays 0, which replayplace.c leaves alone rather than clearing the button */
    for (int slot = 0; slot < 4; slot++)
      if (pouch_button(slot, 0, &place.buttons[slot]))
        place.known |= RP_BUTTONS;
  }

  /* the box's cells: two decimals (a line holds only so much), and whole ids */
  char cx[10], cy[10], cz[10], c_facing[10], c_hs[10], c_vy[10], c_act[6], c_zr[6];
  num_text(cx, sizeof(cx), have_pos, have_pos ? (double)pos.x : 0, 2);
  num_text(cy, sizeof(cy), have_pos, have_pos ? (double)pos.y : 0, 2);
  num_text(cz, sizeof(cz), have_pos, have_pos ? (double)pos.z : 0, 2);
  num_text(c_facing, sizeof(c_facing), have_facing, (double)facing_v, 0); /* whole degrees in the box */
  num_text(c_hs, sizeof(c_hs), have_speed, (double)speed_v, 2);
  num_text(c_vy, sizeof(c_vy), have_y_speed, (double)y_speed_v, 2);
  id_text(c_act, sizeof(c_act), action);
  id_text(c_zr, sizeof(c_zr), zr);
  keep_line(cx, cy, cz, c_facing, c_hs, c_vy, c_act, c_zr, input, &place);
  if (append(text, (size_t)n))
    rows++;
}

/* --- the frame ------------------------------------------------------------------------------- */

void watchlog_frame(void)
{
  static bool was_on;
  if (!watchlog_enabled) {
    if (open || failed)
      stop("turned off");
    was_on = false;
    have_last = false;
    return;
  }
  /* the file is opened as soon as the switch is on, so the menu can say what it writes; rows only while the world is
   * live (a row is the box, and the box doesn't change while the menu or a dialogue is up) */
  if (restart && !open) {
    restart = false;
    session[0] = 0;
    start(); /* a fresh folder: an earlier one's files are never touched, deleted or written over */
  }
  if (!open && !failed)
    start();
  if (!open)
    return;
  if (!was_on) {
    was_on = true;
    char report[200];
    recordgate_report(report, sizeof(report));
    log_printf("watch log: turned on: %s, file %s", report, path);
  }
  if (!recordgate_open())
    return;

  /* the box now, and whether the list itself changed (a watch added, removed or retyped) */
  char now_value[WATCH_MAX][VAL_MAX];
  bool box_same = watch_count == n_box;
  for (int i = 0; i < watch_count && i < WATCH_MAX; i++) {
    watch_entry_text(&watch_list[i], now_value[i], sizeof(now_value[i]));
    if (box_same && (box[i].id != watch_list[i].id || box[i].type != watch_list[i].type ||
                     box[i].addr != watch_list[i].addr))
      box_same = false;
  }
  if (watch_count > WATCH_MAX)
    box_same = false;
  /* frame advance draws the box again without the game's frame moving on: one row a frame */
  uint32_t frame = frame_counter();
  if (have_last && frame == last_frame && box_same)
    return;
  last_frame = frame;
  have_last = true;

  const char *map_now = gd_get_str(GD_STR_MAP), *spawn_now = gd_get_str(GD_STR_SPAWN);
  uint32_t held_now = input_held(), pressed_now = input_pressed();
  int32_t nlx, nly, nrx, nry;
  input_sticks(&nlx, &nly, &nrx, &nry);
  int left_dir = stick_direction(nlx, nly), right_dir = stick_direction(nrx, nry);
  bool left_moved = left_dir != stick_direction(lx, ly);   /* the stick is in another of its 8 directions */
  bool right_moved = right_dir != stick_direction(rx, ry);

  bool changed = !box_same;
  for (int i = 0; i < watch_count && i < WATCH_MAX && !changed; i++)
    if (!same_text(now_value[i], box_value[i]))
      changed = true;
  if (!changed && (held_now != held || pressed_now || left_moved || right_moved ||
                   nlx - lx >= STICK_TRIGGER || lx - nlx >= STICK_TRIGGER ||
                   nly - ly >= STICK_TRIGGER || ly - nly >= STICK_TRIGGER ||
                   nrx - rx >= STICK_TRIGGER || rx - nrx >= STICK_TRIGGER ||
                   nry - ry >= STICK_TRIGGER || ry - nry >= STICK_TRIGGER))
    changed = true;
  bool map_changed = map_now && !same_text(map_now, map);
  if (!changed && map_changed)
    changed = true;

  /* what the replay menu's box says changed: the box itself, the values that moved, the map, the input */
  char summary[WATCHLOG_SUMMARY_MAX] = "", input_summary[WATCHLOG_INPUT_COLS + 1] = "";
  if (!box_same) {
    add_piece(summary, sizeof(summary), "box");
  } else {
    for (int i = 0; i < watch_count && i < WATCH_MAX; i++) {
      if (same_text(now_value[i], box_value[i]))
        continue;
      char label[24], piece[VAL_MAX + 32];
      watch_name(&watch_list[i], label, sizeof(label));
      snprintf(piece, sizeof(piece), "%.20s=%.40s", label, now_value[i]); /* a summary, cut short */
      add_piece(summary, sizeof(summary), piece);
    }
  }
  if (map_changed) {
    char piece[GD_STR_LEN + 8];
    snprintf(piece, sizeof(piece), "map=%s", map_now);
    add_piece(summary, sizeof(summary), piece);
  }
  uint32_t let_go = held & ~held_now;
  char names[48];
  char buttons[WATCHLOG_INPUT_COLS + 1] = "";
  input_summary[0] = 0;
  if (pressed_now) {
    buttons_text(pressed_now, names, sizeof(names));
    snprintf(buttons, sizeof(buttons), "+%.*s", WATCHLOG_INPUT_COLS - 1, names);
  } else if (let_go) {
    buttons_text(let_go, names, sizeof(names));
    snprintf(buttons, sizeof(buttons), "-%.*s", WATCHLOG_INPUT_COLS - 1, names);
  }
  input_cell(input_summary, sizeof(input_summary), buttons, left_dir, right_dir);
  if (!summary[0] && !input_summary[0])
    add_piece(summary, sizeof(summary), "sticks");

  /* keep the box as it is now: the next row says what changed since */
  n_box = watch_count;
  for (int i = 0; i < watch_count && i < WATCH_MAX; i++) {
    box[i] = watch_list[i];
    memcpy(box_value[i], now_value[i], sizeof(box_value[i]));
  }
  snprintf(map, sizeof(map), "%s", map_now ? map_now : "");
  snprintf(spawn, sizeof(spawn), "%s", spawn_now ? spawn_now : "");
  held = held_now;
  pressed = pressed_now;
  lx = nlx, ly = nly, rx = nrx, ry = nry;

  if (!box_same)
    box_line();
  if (changed || !box_same)
    row(input_summary);

  if (++frames_since_flush >= FLUSH_FRAMES) {
    frames_since_flush = 0;
    flush();
  }
  if (open && written >= FILE_MAX)
    next_file();
}

void watchlog_report(char *buf, int len)
{
  snprintf(buf, len, "enabled=%d open=%d failed=%d rows=%u bytes=%u lines=%d file=%s", (int)watchlog_enabled, (int)open,
           (int)failed, (unsigned)rows, (unsigned)written, n_kept, path);
}

void watchlog_status(char *buf, int len)
{
  if (!watchlog_enabled) {
    snprintf(buf, len, "%s", T("watch log: off"));
    return;
  }
  if (!settings_sd()) {
    snprintf(buf, len, "%s", T("watch log: no SD card"));
    return;
  }
  if (failed) {
    if (session[0] && file_name[0])
      snprintf(buf, len, TF("watch log: %s/%s failed"), session, file_name);
    else
      snprintf(buf, len, "%s", T("watch log: failed (see the log)"));
    return;
  }
  if (!open) {
    snprintf(buf, len, "%s", T("watch log: not started (see the log)"));
    return;
  }
  if (!rows) {
    /* nothing yet: what stopped it, from the last frame with this menu closed */
    snprintf(buf, len, TF("full data: %s, no rows yet (%s)"), session[0] ? session : "-",
             recordgate_reason_name(recordgate_last_reason()));
    return;
  }
  snprintf(buf, len, TF("full data: %s/%s, %u rows"), session, file_name, (unsigned)rows);
}
