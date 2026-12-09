#include "watches.h"

#include <float.h>

#include "watchlog.h"

#include "airwall.h"
#include "cct.h"
#include "gamedata.h"
#include "gfx.h"
#include "binds.h"
#include "input.h"
#include "interactview.h"
#include "lang.h"
#include "levitate.h"
#include "link.h"
#include "lock.h"
#include "safety.h"
#include "sys.h"
#include "timeofday.h"
#include "drownview.h"
#include "z64hd.h"

float atan2f(float y, float x); /* from sdk */
float sqrtf(float x);
float hypotf(float x, float y);

/* --- the watch list -------------------------------------------------------------------------- */

const char *const watch_labels[W_COUNT] = {
  "x", "y", "z", "facing", "move angle", "speed", "y speed", "camera angle", "camera pitch",
  "camera dist", "input", "stick", "lag", "timer", "frame", "map", "air wall", "jump height",
  "safety", "safety flags", "time of day", "door closes", "drown timer",
  "fade timer", "respawn in", "drown state", "respawn x", "respawn y", "respawn z", /* (the label column is 12 wide) */
};
const char *const watches_corner_names[GFX_NPLACES] = { "top-left", "top-right", "bottom-left", "bottom-right",
                                                       "top-centre", "bottom-centre", "custom" };

bool watches_shown = true;
watch_entry_t watch_list[WATCH_MAX] = {
  { .id = W_X }, { .id = W_Y }, { .id = W_Z }, { .id = W_FACING }, { .id = W_SPEED }, { .id = W_CAMERA_ANGLE },
  { .id = W_JS_HEIGHT },
};
int watch_count = 7;
uint32_t watch_version;

const char *const memory_type_names[MW_NTYPES] = { "u8", "s8", "x8", "u16", "s16", "x16", "u32", "s32",
                                                   "x32", "f32", "x64" };
const uint8_t memory_type_size[MW_NTYPES] = { 1, 1, 1, 2, 2, 2, 4, 4, 4, 4, 8 };

bool watch_actor_bound(int id)
{
  return id == W_DOOR_CLOSE || drownview_is_watch(id);
}

bool watch_has(watch_t watch)
{
  for (int i = 0; i < watch_count; i++)
    if (watch_list[i].id == (int)watch)
      return true;
  return false;
}

bool watch_add(watch_t watch)
{
  if (watch < 0 || watch >= W_COUNT || watch_has(watch) || watch_count >= WATCH_MAX)
    return false;
  watch_list[watch_count++] = (watch_entry_t){ .id = (int16_t)watch };
  watch_version++;
  return true;
}

bool watch_add_memory(uintptr_t addr, int type)
{
  for (int i = 0; i < watch_count; i++)
    if (watch_list[i].id == W_MEMORY && watch_list[i].addr == addr)
      return false;
  if (watch_count >= WATCH_MAX || type < 0 || type >= MW_NTYPES)
    return false;
  watch_list[watch_count++] = (watch_entry_t){ .id = W_MEMORY, .type = (uint8_t)type, .addr = addr };
  watch_version++;
  return true;
}

void watch_remove(int index)
{
  if (index < 0 || index >= watch_count)
    return;
  for (int i = index; i + 1 < watch_count; i++)
    watch_list[i] = watch_list[i + 1];
  watch_count--;
  watch_version++;
}

void watch_set_list(const watch_t *list, int n)
{
  watch_count = 0;
  for (int i = 0; i < n && watch_count < WATCH_MAX; i++)
    if (list[i] >= 0 && list[i] < W_COUNT && !watch_has(list[i]))
      watch_list[watch_count++] = (watch_entry_t){ .id = (int16_t)list[i] };
  /* Permanent built-in, including for old settings. Existing entries keep their order;
   * settings.c restores labels/visibility afterwards. Hide it to keep it off across boots. */
  watch_add(W_JS_HEIGHT);
  watch_version++;
}

/* --- settings -------------------------------------------------------------------------------- */

enum { INPUT_STYLE_ROW, INPUT_STYLE_CONTROLLER, INPUT_STYLE_MINIMAL }; /* input_style */

int watches_corner = GFX_BOTTOM_LEFT;
int watches_x = 30, watches_y = 600;
bool watches_moving;
bool watches_header = true;
bool input_display;
int input_corner = GFX_BOTTOM_LEFT;
int input_attach = GFX_ATTACH_OFF;
int input_x = 30, input_y = 800;
bool input_moving;
bool input_display_bg = true;
bool input_show_left = true, input_show_right = true, input_show_buttons = true;
int input_style = INPUT_STYLE_CONTROLLER;
int input_size;

/* --- input display --------------------------------------------------------------------------- */

#define STICK_MAX 32767   /* a stick's raw value at full tilt */
#define FILLER_CHAR 0x7F  /* drawn as nothing, but counts as content: the panel keeps its size */

static const char filler[2] = { FILLER_CHAR, 0 };

/* gfx_input_pad's `clicks` bits: the sticks pressed in, and the d-pad arms held */
enum {
  PAD_LSTICK = 1 << GFX_CLICK_L3,
  PAD_RSTICK = 1 << GFX_CLICK_R3,
  PAD_DUP = 1 << GFX_CLICK_DPAD_UP,
  PAD_DDOWN = 1 << GFX_CLICK_DPAD_DOWN,
  PAD_DLEFT = 1 << GFX_CLICK_DPAD_LEFT,
  PAD_DRIGHT = 1 << GFX_CLICK_DPAD_RIGHT,
};

/* the controller style's grid (columns and rows of text) */
#define PAD_READOUT_ROW 9        /* the stick readouts, under the drawing */
#define PAD_LEFT_READOUT_COL 1
#define PAD_RIGHT_READOUT_COL 11
#define PAD_LAST_COL 19

#define ROW_STICK_SLOT_W 10 /* the row style: each stick's "xxxx yyyy" and a space */

/* the controller: each button's text where it is on a Switch 2 Pro Controller seen from above
 * (nvn.c draws the body and the sticks around them) */
static const struct { uint32_t bit; int col, row; const char *name; } pad_buttons[] = {
  { BTN_ZL, 1, 0, "ZL" }, { BTN_L, 4, 0, "L" }, { BTN_R, 16, 0, "R" }, { BTN_ZR, 18, 0, "ZR" },
  { BTN_MINUS, 8, 2, "-" }, { BTN_PLUS, 12, 2, "+" },
  { BTN_X, 16, 2, "X" }, { BTN_Y, 14, 3, "Y" }, { BTN_A, 18, 3, "A" }, { BTN_B, 16, 4, "B" },
};

/* a stick's raw value as -100..100 */
static int8_t stick_percent(int32_t raw)
{
  int percent = (int)(raw * 100 / STICK_MAX);
  if (percent < -100)
    percent = -100;
  else if (percent > 100)
    percent = 100;
  return (int8_t)percent;
}

/* the sticks as -100..100 (a stick not shown: centred), and gfx_input_pad's `clicks` for what's held */
static uint8_t pad_state(uint32_t held, int8_t sticks[4])
{
  int32_t left_x, left_y, right_x, right_y;
  input_sticks(&left_x, &left_y, &right_x, &right_y);
  sticks[0] = input_show_left ? stick_percent(left_x) : 0;
  sticks[1] = input_show_left ? stick_percent(left_y) : 0;
  sticks[2] = input_show_right ? stick_percent(right_x) : 0;
  sticks[3] = input_show_right ? stick_percent(right_y) : 0;
  uint8_t clicks = 0;
  if (held & BTN_LSTICK)
    clicks |= PAD_LSTICK;
  if (held & BTN_RSTICK)
    clicks |= PAD_RSTICK;
  if (input_show_buttons) { /* the d-pad is drawn (nvn.c), its arms filled while held */
    if (held & BTN_DUP)
      clicks |= PAD_DUP;
    if (held & BTN_DDOWN)
      clicks |= PAD_DDOWN;
    if (held & BTN_DLEFT)
      clicks |= PAD_DLEFT;
    if (held & BTN_DRIGHT)
      clicks |= PAD_DRIGHT;
  }
  return clicks;
}

/* the stick readouts ("L x y", "R x y") in a row, at these columns */
static void stick_readouts(const int8_t sticks[4], int row, int left_col, int right_col)
{
  char readout[16];
  if (input_show_left) {
    snprintf(readout, sizeof(readout), "L%4d%4d", sticks[0], sticks[1]);
    gfx_input(left_col, row, GFX_LOG, readout);
  }
  if (input_show_right) {
    snprintf(readout, sizeof(readout), "R%4d%4d", sticks[2], sticks[3]);
    gfx_input(right_col, row, GFX_LOG, readout);
  }
}

static void controller_frame(void)
{
  uint32_t held = input_held();
  int8_t sticks[4];
  uint8_t clicks = pad_state(held, sticks);
  static const uint8_t devices[] = { [INPUT_PRO] = GFX_PAD_PRO, [INPUT_JOYCONS] = GFX_PAD_JOYCONS,
                                     [INPUT_HANDHELD] = GFX_PAD_HANDHELD };
  int controller = input_controller();
  gfx_input_pad(sticks, clicks, controller >= 0 && controller < 3 ? devices[controller] : GFX_PAD_PRO);
  if (input_show_buttons) {
    for (unsigned i = 0; i < sizeof(pad_buttons) / sizeof(*pad_buttons); i++) {
      gfx_style_t style = held & pad_buttons[i].bit ? GFX_NORMAL : GFX_FAINT;
      gfx_input(pad_buttons[i].col, pad_buttons[i].row, style, pad_buttons[i].name);
    }
  }
  /* fillers in opposite corners: the panel keeps its size (first: the right readout ends in the last column) */
  gfx_input(0, 0, GFX_NORMAL, filler);
  gfx_input(PAD_LAST_COL, PAD_READOUT_ROW, GFX_NORMAL, filler);
  stick_readouts(sticks, PAD_READOUT_ROW, PAD_LEFT_READOUT_COL, PAD_RIGHT_READOUT_COL); /* under it */
}

/* The minimal style: a generic Pro Controller as one short line of outlines. */
static const struct { uint32_t bit; uint8_t held; } mini_buttons[] = {
  { BTN_ZL, GFX_HELD_ZL }, { BTN_L, GFX_HELD_L }, { BTN_R, GFX_HELD_R }, { BTN_ZR, GFX_HELD_ZR },
  { BTN_MINUS, GFX_HELD_MINUS }, { BTN_PLUS, GFX_HELD_PLUS }, { BTN_A, GFX_HELD_A }, { BTN_B, GFX_HELD_B },
  { BTN_X, GFX_HELD_X }, { BTN_Y, GFX_HELD_Y },
};

static void minimal_frame(void)
{
  uint32_t held = input_held();
  int8_t sticks[4];
  uint8_t clicks = pad_state(held, sticks);
  uint16_t buttons = 0;
  if (input_show_buttons)
    for (unsigned i = 0; i < sizeof(mini_buttons) / sizeof(*mini_buttons); i++)
      if (held & mini_buttons[i].bit)
        buttons |= (uint16_t)(1u << mini_buttons[i].held);
  gfx_input_minimal(sticks, clicks, buttons);
  /* fillers first, the readouts over them (the right one's last digit is in the last column) */
  gfx_input(0, 0, GFX_NORMAL, filler);
  gfx_input(GFX_MINI_COLS - 1, GFX_MINI_READOUT_ROW, GFX_NORMAL, filler);
  stick_readouts(sticks, GFX_MINI_READOUT_ROW, GFX_MINI_LREADOUT_COL, GFX_MINI_RREADOUT_COL);
}

/* gz's input display: the sticks (-100..100) in gz's grey, then every button in a slot of its own
 * (so nothing shifts), shown while it's held */
static const struct { uint32_t bit; const char *name; } input_slots[] = {
  { BTN_A, "A" }, { BTN_B, "B" }, { BTN_X, "X" }, { BTN_Y, "Y" }, { BTN_L, "L" }, { BTN_R, "R" },
  { BTN_ZL, "ZL" }, { BTN_ZR, "ZR" }, { BTN_PLUS, "+" }, { BTN_MINUS, "-" }, { BTN_LSTICK, "L3" },
  { BTN_RSTICK, "R3" }, { BTN_DUP, "\x07" }, { BTN_DDOWN, "\x08" }, { BTN_DLEFT, "\x0C" }, { BTN_DRIGHT, "\x0B" },
};

static void input_row_frame(void)
{
  int32_t left_x, left_y, right_x, right_y;
  input_sticks(&left_x, &left_y, &right_x, &right_y);
  char stick[16];
  int col = 0;
  /* each part only if it's on; each in a slot of fixed width */
  if (input_show_left) {
    snprintf(stick, sizeof(stick), "%4d %4d", (int)(left_x * 100 / STICK_MAX), (int)(left_y * 100 / STICK_MAX));
    gfx_input(col, 0, GFX_LOG, stick);
    col += ROW_STICK_SLOT_W;
  }
  if (input_show_right) {
    snprintf(stick, sizeof(stick), "%4d %4d", (int)(right_x * 100 / STICK_MAX), (int)(right_y * 100 / STICK_MAX));
    gfx_input(col, 0, GFX_LOG, stick);
    col += ROW_STICK_SLOT_W;
  }
  if (input_show_buttons) {
    uint32_t held = input_held();
    for (unsigned i = 0; i < sizeof(input_slots) / sizeof(*input_slots); i++) {
      if (held & input_slots[i].bit)
        gfx_input(col, 0, GFX_NORMAL, input_slots[i].name);
      col += (int)strlen(input_slots[i].name) + 1;
    }
  }
  if (col) /* a filler at the end: the panel keeps one width */
    gfx_input(col - 1, 0, GFX_NORMAL, filler);
}

/* shown: drawn even with the menu open (it, or the watches, is being moved) */
static void input_display_frame(bool menu_open, bool shown)
{
  if ((!input_display || menu_open) && !shown) /* hidden while the menu is open */
    return;
  gfx_input_place((gfx_corner_t)input_corner, input_x, input_y);
  gfx_input_attach(input_attach);
  gfx_input_background(input_display_bg);
  static const uint8_t size_percent[3] = { 50, 75, 100 }; /* input_size: small, medium, large */
  gfx_input_scale(size_percent[input_size >= 0 && input_size < 3 ? input_size : 0]);
  if (input_style == INPUT_STYLE_CONTROLLER)
    controller_frame();
  else if (input_style == INPUT_STYLE_MINIMAL)
    minimal_frame();
  else
    input_row_frame();
}

/* Link object fields (oot26-tools, game.py): facing cos/sin, velocity (units/s). */
#define LINK_FACING_COS 0x328
#define LINK_FACING_SIN 0x330
#define LINK_VELOCITY 0x388
/* JS Height: the player object is [[link + 0x270] + 0x358]; the float at +0x18E8 is FLT_MAX after a
 * load and each jump sets it to Link's drawn y at takeoff + 0.7 (measured live in v131072). The
 * jumpslash launch is said to depend on it (Link must be below it). */
#define LINK_PLAYER_PTR 0x270
#define PLAYER_PTR 0x358
/* PLAYER_JS_HEIGHT (0x18E8) is in watches.h: watchlog.c reads the player object from the same address */

/* the camera (link.h): position, then look-at, 3 floats each */
#define CAMERA_POS 0x38
#define CAMERA_AT 0x44

/* the display object (two pointers deep): Link's drawn position, 3 floats */
#define DISP_POSITION 0x29C

static const float DEGREES_PER_RADIAN = 57.29577951f;

/* --- timer and lag counter (gz: lag = 60 Hz ticks of real time minus game frames) -------- */

#define LAG_TICK_HZ 60

static bool timer_running;
static uint64_t timer_total, timer_since; /* sys_tick()s */
static uint64_t lag_start_tick;
static uint32_t lag_start_frame;
static bool lag_started;

void timer_toggle(void)
{
  uint64_t now = sys_tick();
  if (timer_running)
    timer_total += now - timer_since;
  timer_running = !timer_running;
  timer_since = now;
}

void timer_reset(void)
{
  timer_total = 0;
  timer_since = sys_tick();
}

void lag_reset(void)
{
  lag_started = false;
}

/* --- measured motion ----------------------------------------------------------------------------
 * Speed from how far Link's drawn position actually moves each frame, not the game's own velocity,
 * so it includes whatever else moves him (2x movement speed, levitate). Smoothed a little. */

#define MOTION_MAX_GAP_S 0.2   /* a longer gap between frames (a pause, loading) isn't measured */
#define MOTION_MAX_STEP_SQ 25.0 /* a step over 5 units (squared) in a frame is a warp, not movement */
#define MOTION_SMOOTHING 0.35  /* how far each frame moves the speed towards the new measurement */
#define MOTION_MIN_SPEED 0.05  /* slower than this, the move angle is meaningless */

static vec3f_t motion_last_pos;
static bool motion_known;
static uint64_t motion_last_tick;
static double motion_speed, motion_vx, motion_vz;

static void measure_motion(void)
{
  vec3f_t pos;
  uint64_t now = sys_tick();
  if (!link_drawn_pos(&pos)) {
    motion_known = false;
    return;
  }
  if (motion_known) {
    double dt = (double)(now - motion_last_tick) / (double)sys_tick_freq();
    double dx = pos.x - motion_last_pos.x;
    double dz = pos.z - motion_last_pos.z;
    if (dt > 0 && dt < MOTION_MAX_GAP_S && dx * dx + dz * dz < MOTION_MAX_STEP_SQ) {
      double vx = dx / dt;
      double vz = dz / dt;
      motion_vx += MOTION_SMOOTHING * (vx - motion_vx);
      motion_vz += MOTION_SMOOTHING * (vz - motion_vz);
      motion_speed = hypotf((float)motion_vx, (float)motion_vz);
    }
  }
  motion_last_pos = pos;
  motion_last_tick = now;
  motion_known = true;
}

/* --- values ---------------------------------------------------------------------------------- */

/* the direction of (x, y) in degrees, 0..360 */
static float direction_degrees(float y, float x)
{
  float angle = atan2f(y, x) * DEGREES_PER_RADIAN;
  return angle < 0 ? angle + 360.0f : angle;
}

static bool link_motion(float *facing_cos, float *facing_sin, float velocity[3])
{
  uintptr_t link = link_actor();
  if (!link || !sys_mapped(link + LINK_FACING_COS, LINK_VELOCITY + 12 - LINK_FACING_COS, SYS_PERM_R))
    return false;
  *facing_cos = *(float *)(link + LINK_FACING_COS);
  *facing_sin = *(float *)(link + LINK_FACING_SIN);
  for (int i = 0; i < 3; i++)
    velocity[i] = ((float *)(link + LINK_VELOCITY))[i];
  return true;
}

/* the values the speed and facing watches show, for watchlog.c */
bool watches_measured_speed(float *speed)
{
  if (!motion_known)
    return false;
  *speed = (float)motion_speed;
  return true;
}

bool watches_y_speed(float *speed)
{
  float facing_cos, facing_sin, velocity[3];
  if (!link_motion(&facing_cos, &facing_sin, velocity))
    return false;
  *speed = velocity[1];
  return true;
}

bool watches_facing_degrees(float *degrees)
{
  float facing_cos, facing_sin, velocity[3];
  if (!link_motion(&facing_cos, &facing_sin, velocity))
    return false;
  *degrees = direction_degrees(facing_sin, facing_cos);
  return true;
}

/* where the JS Height float is, or 0 (the wrench, and its reset) */
static uintptr_t js_height_addr(void)
{
  uintptr_t addr;
  return js_height_address(&addr) && !(addr & 3) && sys_mapped(addr, 4, SYS_PERM_R) ? addr : 0;
}

bool js_height_reset(void)
{
  uintptr_t a = js_height_addr();
  if (!a || !sys_mapped(a, sizeof(float), SYS_PERM_R | SYS_PERM_W))
    return false;
  *(volatile float *)a = FLT_MAX;
  return true;
}

/* The render camera's own eye and look-at (watches.h). The atlas's camera overlay reads them too, which is why the
 * name says they are the camera *watch*'s points, not this file's own. */
bool watches_camera_look(float pos[3], float at[3])
{
  uintptr_t cam = camera();
  if (!cam || !sys_mapped(cam + CAMERA_POS, CAMERA_AT + 12 - CAMERA_POS, SYS_PERM_R))
    return false;
  for (int i = 0; i < 3; i++) {
    pos[i] = ((float *)(cam + CAMERA_POS))[i];
    at[i] = ((float *)(cam + CAMERA_AT))[i];
  }
  return true;
}

bool watches_camera(float *angle_deg, float *pitch_deg, float *distance)
{
  float pos[3], at[3];
  vec3f_t link;
  if (!watches_camera_look(pos, at) || !link_drawn_pos(&link))
    return false;
  *angle_deg = direction_degrees(at[0] - pos[0], at[2] - pos[2]);
  float rise = at[1] - pos[1], run = hypotf(at[0] - pos[0], at[2] - pos[2]);
  *pitch_deg = atan2f(rise, run) * DEGREES_PER_RADIAN;
  float dx = pos[0] - link.x, dy = pos[1] - link.y, dz = pos[2] - link.z;
  *distance = sqrtf(dx * dx + dy * dy + dz * dz);
  return true;
}

/* Resolve both 64-bit pointers afresh, including after scene changes. sys_ptr checks alignment and
 * readable mappings before dereferencing; the offset additions are guarded too, so a corrupt pointer
 * cannot wrap to another mapping. */
bool js_height_address(uintptr_t *addr)
{
  uintptr_t p = link_actor();
  if (!p || p > UINTPTR_MAX - LINK_PLAYER_PTR)
    return false;
  p = sys_ptr(p + LINK_PLAYER_PTR);
  if (!p || p > UINTPTR_MAX - PLAYER_PTR)
    return false;
  p = sys_ptr(p + PLAYER_PTR);
  if (!p || p > UINTPTR_MAX - PLAYER_JS_HEIGHT)
    return false;
  *addr = p + PLAYER_JS_HEIGHT;
  return true;
}

static bool js_height(float *out)
{
  uintptr_t addr;
  uint32_t bits;
  if (!js_height_address(&addr) || !sys_read32(addr, &bits))
    return false;
  memcpy(out, &bits, sizeof(*out));
  return true;
}

static const struct { uint32_t bit; const char *name; } button_names[] = {
  { BTN_A, "A" }, { BTN_B, "B" }, { BTN_X, "X" }, { BTN_Y, "Y" }, { BTN_L, "L" }, { BTN_R, "R" },
  { BTN_ZL, "ZL" }, { BTN_ZR, "ZR" }, { BTN_PLUS, "+" }, { BTN_MINUS, "-" }, { BTN_LSTICK, "L3" },
  { BTN_RSTICK, "R3" }, { BTN_DUP, "Du" }, { BTN_DDOWN, "Dd" }, { BTN_DLEFT, "Dl" }, { BTN_DRIGHT, "Dr" },
};

/* --- display types (gz's watch types, per watch: what suits its value) ---------------------- */

typedef enum { DK_TEXT, DK_FLOAT, DK_ANGLE, DK_COUNT, DK_TIMER, DK_STICK, DK_F32, DK_FLAGS, DK_CLOCK } dkind_t;

static const dkind_t kind_of[W_COUNT] = {
  [W_X] = DK_FLOAT, [W_Y] = DK_FLOAT, [W_Z] = DK_FLOAT, [W_FACING] = DK_ANGLE, [W_MOVE_ANGLE] = DK_ANGLE,
  [W_SPEED] = DK_FLOAT, [W_Y_SPEED] = DK_FLOAT, [W_CAMERA_ANGLE] = DK_ANGLE, [W_CAMERA_PITCH] = DK_ANGLE,
  [W_CAMERA_DIST] = DK_FLOAT, [W_INPUT] = DK_TEXT, [W_STICK] = DK_STICK, [W_LAG] = DK_COUNT,
  [W_TIMER] = DK_TIMER, [W_FRAME] = DK_COUNT, [W_MAP] = DK_TEXT, [W_AIRWALL] = DK_TEXT,
  [W_JS_HEIGHT] = DK_F32, [W_SAFETY] = DK_TEXT, [W_SAFETY_FLAGS] = DK_FLAGS, [W_TIME_OF_DAY] = DK_CLOCK,
  [W_DOOR_CLOSE] = DK_TEXT, [W_DROWN] = DK_TEXT, [W_FADE_OUT] = DK_TEXT,
  [W_RESPAWN] = DK_TEXT, [W_DROWN_STATE] = DK_TEXT, [W_RESPAWN_X] = DK_FLOAT, [W_RESPAWN_Y] = DK_FLOAT,
  [W_RESPAWN_Z] = DK_FLOAT,
};

/* Each kind's types, in the order of its names below. A float: decimal (f32), whole number (s32) or the
 * float's bits (x32). An angle: degrees, the game's 16-bit angle (0x4000 = 90 degrees) as N64 OoT shows
 * it, the same signed, or radians. Flags: the bits, or a word for each one set. */
enum { FLOAT_AS_F32, FLOAT_AS_S32, FLOAT_AS_X32, N_FLOAT_TYPES };
enum { ANGLE_AS_DEG, ANGLE_AS_HEX, ANGLE_AS_S16, ANGLE_AS_RAD, N_ANGLE_TYPES };
enum { COUNT_AS_DEC, COUNT_AS_HEX, N_COUNT_TYPES };
enum { TIMER_AS_MIN_SEC, TIMER_AS_SEC, N_TIMER_TYPES };
enum { STICK_AS_PERCENT, STICK_AS_RAW, N_STICK_TYPES };
enum { FLAGS_AS_HEX, FLAGS_AS_WORDS, N_FLAGS_TYPES };
/* the time of day: 24-hour as a gossip stone tells it (21:05), 12-hour (9:05 PM), or the clock's seconds */
enum { CLOCK_AS_24H, CLOCK_AS_12H, CLOCK_AS_SEC, N_CLOCK_TYPES };

static const char *const names_float[N_FLOAT_TYPES] = { "f32", "s32", "x32" };
static const char *const names_angle[N_ANGLE_TYPES] = { "deg", "hex", "s16", "rad" };
static const char *const names_count[N_COUNT_TYPES] = { "dec", "hex" };
static const char *const names_timer[N_TIMER_TYPES] = { "m:s", "sec" };
static const char *const names_stick[N_STICK_TYPES] = { "%", "raw" };
static const char *const names_flags[N_FLAGS_TYPES] = { "hex", "flags" };
static const char *const names_clock[N_CLOCK_TYPES] = { "24h", "12h", "sec" };

#define ANGLE_UNITS_PER_TURN 65536.0f /* the game's binary angles */

uint8_t watch_types[W_COUNT];

const char *const *watch_type_names(watch_t watch, int *n)
{
  switch (watch >= 0 && watch < W_COUNT ? kind_of[watch] : DK_TEXT) {
    case DK_F32: *n = 1; return names_float; /* f32 only; FLT_MAX must not be cast to s32 */
    case DK_FLOAT: *n = N_FLOAT_TYPES; return names_float;
    case DK_ANGLE: *n = N_ANGLE_TYPES; return names_angle;
    case DK_COUNT: *n = N_COUNT_TYPES; return names_count;
    case DK_TIMER: *n = N_TIMER_TYPES; return names_timer;
    case DK_STICK: *n = N_STICK_TYPES; return names_stick;
    case DK_FLAGS: *n = N_FLAGS_TYPES; return names_flags;
    case DK_CLOCK: *n = N_CLOCK_TYPES; return names_clock;
    default: *n = 0; return 0;
  }
}

void watch_set_type(watch_t watch, int type)
{
  int n_types;
  watch_type_names(watch, &n_types);
  if (watch >= 0 && watch < W_COUNT && n_types > 0) {
    watch_types[watch] = (uint8_t)(type < 0 ? 0 : type % n_types);
    watch_version++;
  }
}

/* the watch's display type, or 0 (the first) if it has none or the setting is out of range */
static int type_of(watch_t watch)
{
  int n_types;
  watch_type_names(watch, &n_types);
  return n_types && watch_types[watch] < n_types ? watch_types[watch] : 0;
}

static void float_text(float value, int type, char *buf, int len)
{
  if (type == FLOAT_AS_S32) {
    snprintf(buf, len, "%d", (int)(value < 0 ? value - 0.5f : value + 0.5f)); /* rounded */
  } else if (type == FLOAT_AS_X32) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    snprintf(buf, len, "0x%08x", (unsigned)bits);
  } else {
    snprintf(buf, len, "%.2f", (double)value);
  }
}

static void angle_text(float degrees, int type, char *buf, int len)
{
  int binary = (int)(degrees / 360.0f * ANGLE_UNITS_PER_TURN + (degrees < 0 ? -0.5f : 0.5f)); /* rounded */
  switch (type) {
    case ANGLE_AS_HEX: snprintf(buf, len, "0x%04x", (unsigned)(binary & 0xFFFF)); break;
    case ANGLE_AS_S16: snprintf(buf, len, "%d", (int)(int16_t)(binary & 0xFFFF)); break;
    case ANGLE_AS_RAD: snprintf(buf, len, "%.3f", (double)(degrees / DEGREES_PER_RADIAN)); break;
    default: snprintf(buf, len, "%.1f", (double)degrees); break;
  }
}

static void count_text(int64_t count, int type, char *buf, int len)
{
  if (type == COUNT_AS_HEX)
    snprintf(buf, len, "0x%x", (unsigned)(uint32_t)count);
  else
    snprintf(buf, len, "%lld", (long long)count);
}

/* the buttons held, by name ("." for none) */
static void input_text(char *buf, int len)
{
  int used = 0;
  buf[0] = 0;
  for (unsigned i = 0; i < sizeof(button_names) / sizeof(*button_names); i++)
    if (input_held() & button_names[i].bit)
      used += snprintf(buf + used, used < len ? len - used : 0, "%s%s", used ? " " : "", button_names[i].name);
  if (!used)
    snprintf(buf, len, ".");
}

static void stick_text(int type, char *buf, int len)
{
  int32_t left_x, left_y, right_x, right_y;
  input_sticks(&left_x, &left_y, &right_x, &right_y);
  if (type == STICK_AS_RAW)
    snprintf(buf, len, "%+6d %+6d", (int)left_x, (int)left_y);
  else
    snprintf(buf, len, "%+4d %+4d", (int)(left_x * 100 / STICK_MAX), (int)(left_y * 100 / STICK_MAX));
}

static void timer_text(int type, char *buf, int len)
{
  uint64_t ticks = timer_total + (timer_running ? sys_tick() - timer_since : 0);
  uint64_t ms = ticks * 1000 / sys_tick_freq();
  if (type == TIMER_AS_SEC)
    snprintf(buf, len, "%u.%03u%s", (unsigned)(ms / 1000), (unsigned)(ms % 1000), timer_running ? "" : " (stopped)");
  else
    snprintf(buf, len, "%u:%02u.%03u%s", (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60),
             (unsigned)(ms % 1000), timer_running ? "" : " (stopped)");
}

/* lag: 60 Hz ticks of real time since the counter started, minus the game's frames */
static void lag_text(int type, char *buf, int len)
{
  uint64_t ticks = sys_tick() - lag_start_tick;
  int64_t real_frames = (int64_t)(ticks * LAG_TICK_HZ / sys_tick_freq());
  int64_t game_frames = (int64_t)(frame_counter() - lag_start_frame);
  count_text(real_frames - game_frames, type, buf, len);
}

void watch_text(watch_t watch, char *buf, int len)
{
  vec3f_t pos;
  float facing_cos, facing_sin, velocity[3], cam_pos[3], cam_at[3];
  int type = type_of(watch);
  snprintf(buf, len, "-"); /* unless there's a value */
  switch (watch) {
    case W_X: case W_Y: case W_Z:
      if (link_drawn_pos(&pos))
        float_text(watch == W_X ? pos.x : watch == W_Y ? pos.y : pos.z, type, buf, len);
      break;
    case W_FACING:
      if (link_motion(&facing_cos, &facing_sin, velocity))
        angle_text(direction_degrees(facing_sin, facing_cos), type, buf, len);
      break;
    case W_MOVE_ANGLE:
      if (motion_known && motion_speed > MOTION_MIN_SPEED)
        angle_text(direction_degrees((float)motion_vx, (float)motion_vz), type, buf, len);
      break;
    case W_SPEED:
      if (motion_known)
        float_text((float)motion_speed, type, buf, len);
      break;
    case W_Y_SPEED:
      if (link_motion(&facing_cos, &facing_sin, velocity))
        float_text(velocity[1], type, buf, len);
      break;
    case W_CAMERA_ANGLE:
      if (watches_camera_look(cam_pos, cam_at))
        angle_text(direction_degrees(cam_at[0] - cam_pos[0], cam_at[2] - cam_pos[2]), type, buf, len);
      break;
    case W_CAMERA_PITCH:
      if (watches_camera_look(cam_pos, cam_at)) {
        float rise = cam_at[1] - cam_pos[1];
        float run = hypotf(cam_at[0] - cam_pos[0], cam_at[2] - cam_pos[2]);
        angle_text(atan2f(rise, run) * DEGREES_PER_RADIAN, type, buf, len);
      }
      break;
    case W_CAMERA_DIST:
      if (watches_camera_look(cam_pos, cam_at) && link_drawn_pos(&pos)) {
        float dx = cam_pos[0] - pos.x;
        float dy = cam_pos[1] - pos.y;
        float dz = cam_pos[2] - pos.z;
        float_text(sqrtf(dx * dx + dy * dy + dz * dz), type, buf, len);
      }
      break;
    case W_INPUT:
      input_text(buf, len);
      break;
    case W_STICK:
      stick_text(type, buf, len);
      break;
    case W_LAG:
      if (lag_started)
        lag_text(type, buf, len);
      break;
    case W_TIMER:
      timer_text(type, buf, len);
      break;
    case W_FRAME:
      count_text(frame_counter(), type, buf, len);
      break;
    case W_MAP: {
      const char *map = gd_get_str(GD_STR_MAP);
      if (map)
        snprintf(buf, len, "%s", map);
      break;
    }
    case W_AIRWALL:
      airwall_link_text(buf, len);
      break;
    case W_DOOR_CLOSE:
      interactview_door_text(buf, len);
      break;
    case W_DROWN:
      drownview_text(DW_DROWN, buf, len);
      break;
    case W_FADE_OUT:
      drownview_text(DW_FADE, buf, len);
      break;
    case W_RESPAWN:
      drownview_text(DW_RESPAWN, buf, len);
      break;
    case W_DROWN_STATE:
      drownview_text(DW_STATE, buf, len);
      break;
    case W_RESPAWN_X: case W_RESPAWN_Y: case W_RESPAWN_Z: {
      float at[3];
      if (!drownview_respawn_point(at))
        break;
      if (type == FLOAT_AS_F32) /* one more place than Link's x/y/z */
        snprintf(buf, len, "%.3f", (double)at[watch - W_RESPAWN_X]);
      else
        float_text(at[watch - W_RESPAWN_X], type, buf, len);
      break;
    }
    case W_JS_HEIGHT: {
      float height;
      if (js_height(&height)) {
        if (height == FLT_MAX)
          snprintf(buf, len, "%s", T("Max"));
        else
          snprintf(buf, len, "%.9g", (double)height);
      } else
        snprintf(buf, len, "N/A");
      break;
    }
    case W_SAFETY: case W_SAFETY_FLAGS: {
      uint16_t flags;
      uint32_t name_hash;
      if (!safety_state(&flags, &name_hash)) {
        snprintf(buf, len, "N/A");
      } else if (watch == W_SAFETY) { /* the setting applied: its name, or its hash if it's not a known one */
        const char *name = safety_setting_name(name_hash);
        if (name)
          snprintf(buf, len, "%s", name);
        else
          snprintf(buf, len, "0x%08x", (unsigned)name_hash);
      } else if (type == FLAGS_AS_WORDS) {
        safety_flags_text(flags, buf, len);
      } else {
        snprintf(buf, len, "0x%04x", (unsigned)flags);
      }
      break;
    }
    case W_TIME_OF_DAY: {
      uint32_t t;
      if (!tod_get(&t))
        snprintf(buf, len, "N/A");
      else if (type == CLOCK_AS_SEC)
        snprintf(buf, len, "%u", (unsigned)t);
      else if (type == CLOCK_AS_12H)
        snprintf(buf, len, "%u:%02u %s", (unsigned)((t / 3600 + 11) % 12 + 1), (unsigned)(t / 60 % 60),
                 t < 12 * 3600 ? "AM" : "PM");
      else
        snprintf(buf, len, "%02u:%02u", (unsigned)(t / 3600), (unsigned)(t / 60 % 60));
      break;
    }
    default:
      break;
  }
}

/* --- entries (predefined or memory) --------------------------------------------------------------- */

void watch_entry_label(const watch_entry_t *entry, char *buf, int len)
{
  if (entry->label[0])
    snprintf(buf, len, "%s", entry->label);
  else if (entry->id == W_MEMORY)
    snprintf(buf, len, "%010lx", (unsigned long)entry->addr);
  else
    snprintf(buf, len, "%s", T(watch_labels[entry->id]));
}

/* Keep status decorations out of the editable/saved name. Fit the existing 12-cell column: the padlock a space
 * after the label, or right after one of 11 ("jump height"), cut to fit */
void watch_entry_display_label(const watch_entry_t *e, char *buf, int len)
{
  char label[24];
  watch_entry_label(e, label, sizeof(label));
  int n = (int)strlen(label);
  if (n > GFX_WATCH_LABEL_W - 1)
    n = GFX_WATCH_LABEL_W - 1;
  if (watch_entry_is_locked(e))
    snprintf(buf, len, "%.*s%s%c", n, label, n < GFX_WATCH_LABEL_W - 1 ? " " : "", GFX_ICON_LOCK);
  else
    snprintf(buf, len, "%s", label);
}

/* gz's watch: the value at the address, as its type; "-" if it isn't readable */
static void memory_text(const watch_entry_t *entry, char *buf, int len)
{
  int type = entry->type < MW_NTYPES ? entry->type : MW_X8;
  int size = memory_type_size[type];
  if (!sys_mapped(entry->addr, (size_t)size, SYS_PERM_R)) {
    snprintf(buf, len, "-");
    return;
  }
  uint64_t value = 0;
  memcpy(&value, (const void *)entry->addr, (size_t)size); /* little-endian */
  switch (type) {
    case MW_U8: case MW_U16: case MW_U32: snprintf(buf, len, "%llu", (unsigned long long)value); break;
    case MW_S8: snprintf(buf, len, "%d", (int)(int8_t)value); break;
    case MW_S16: snprintf(buf, len, "%d", (int)(int16_t)value); break;
    case MW_S32: snprintf(buf, len, "%d", (int)(int32_t)value); break;
    case MW_X8: snprintf(buf, len, "0x%02x", (unsigned)value); break;
    case MW_X16: snprintf(buf, len, "0x%04x", (unsigned)value); break;
    case MW_X32: snprintf(buf, len, "0x%08x", (unsigned)value); break;
    case MW_F32: {
      float f;
      uint32_t bits = (uint32_t)value;
      memcpy(&f, &bits, 4);
      snprintf(buf, len, "%g", (double)f);
      break;
    }
    default: snprintf(buf, len, "0x%010llx", (unsigned long long)value); break;
  }
}

void watch_entry_text(const watch_entry_t *entry, char *buf, int len)
{
  if (entry->id == W_MEMORY)
    memory_text(entry, buf, len);
  else
    watch_text((watch_t)entry->id, buf, len);
}

const char *const *watch_entry_types(const watch_entry_t *entry, int *n, int *current)
{
  if (entry->id == W_MEMORY) {
    *n = MW_NTYPES;
    *current = entry->type;
    return memory_type_names;
  }
  const char *const *names = watch_type_names((watch_t)entry->id, n);
  *current = *n ? watch_types[entry->id] % *n : 0;
  return names;
}

void watch_entry_set_type(int index, int type)
{
  if (index < 0 || index >= watch_count)
    return;
  watch_entry_t *entry = &watch_list[index];
  if (entry->id == W_MEMORY) {
    entry->type = (uint8_t)((type % MW_NTYPES + MW_NTYPES) % MW_NTYPES); /* wraps both ways */
    if (entry->locked) {
      int size = memory_type_size[entry->type];
      if (sys_mapped(entry->addr, (size_t)size, SYS_PERM_R | SYS_PERM_W)) {
        uint64_t val = 0;
        memcpy(&val, (const void *)entry->addr, (size_t)size);
        entry->locked_size = (uint8_t)size;
        entry->locked_value = val;
      } else {
        entry->locked = false;
        entry->locked_size = 0;
      }
    }
    watch_version++;
  } else {
    watch_set_type((watch_t)entry->id, type);
  }
}

bool watch_entry_has_address(const watch_entry_t *entry)
{
  switch (entry->id) {
    case W_MEMORY: case W_X: case W_Y: case W_Z: case W_FACING: case W_MOVE_ANGLE: case W_SPEED:
    case W_Y_SPEED: case W_CAMERA_ANGLE: case W_CAMERA_PITCH: case W_CAMERA_DIST: case W_FRAME:
    case W_MAP: case W_JS_HEIGHT: case W_SAFETY: case W_SAFETY_FLAGS: case W_TIME_OF_DAY:
    case W_DOOR_CLOSE: case W_DROWN: case W_FADE_OUT: case W_RESPAWN: case W_DROWN_STATE:
      return true;
    default:
      return false;
  }
}

bool watch_entry_can_lock(const watch_entry_t *entry)
{
  switch (entry->id) {
    case W_MEMORY: case W_X: case W_Y: case W_Z: case W_FACING: case W_Y_SPEED: case W_FRAME:
    case W_JS_HEIGHT: case W_SAFETY: case W_SAFETY_FLAGS: case W_TIME_OF_DAY: case W_DOOR_CLOSE:
    case W_DROWN: case W_FADE_OUT: case W_RESPAWN: case W_DROWN_STATE:
      return true;
    default:
      return false;
  }
}

static bool is_drown_watch(int id)
{
  return id == W_DROWN || id == W_FADE_OUT || id == W_RESPAWN || id == W_DROWN_STATE;
}

bool watch_entry_is_locked(const watch_entry_t *entry)
{
  if (entry->id == W_X || entry->id == W_Y || entry->id == W_Z)
    return lock_is_set((lock_axis_t)(LOCK_X + (entry->id - W_X)));
  if (is_drown_watch(entry->id))
    return drownview_is_locked();
  return entry->locked;
}

bool watch_entry_address(const watch_entry_t *entry, uintptr_t *addr, int *mw_type)
{
  uintptr_t found = 0;
  uintptr_t base;
  int type = MW_F32;
  switch (entry->id) {
    case W_MEMORY:
      found = entry->addr;
      type = entry->type;
      break;
    case W_X: case W_Y: case W_Z: /* the drawn position (link_drawn_pos) */
      base = sys_ptr(MAIN(z64hd_game->disp_ptr));
      base = base ? sys_ptr(base) : 0;
      found = base ? base + DISP_POSITION + (uintptr_t)(entry->id - W_X) * 4 : 0;
      break;
    case W_FACING: /* cos, then sin */
      base = link_actor();
      found = base ? base + LINK_FACING_COS : 0;
      break;
    case W_MOVE_ANGLE: case W_SPEED: /* velocity (vx, vy, vz) */
      base = link_actor();
      found = base ? base + LINK_VELOCITY : 0;
      break;
    case W_Y_SPEED:
      base = link_actor();
      found = base ? base + LINK_VELOCITY + 4 : 0;
      break;
    case W_CAMERA_ANGLE: case W_CAMERA_PITCH: case W_CAMERA_DIST: /* position, then look-at */
      base = camera();
      found = base ? base + CAMERA_POS : 0;
      break;
    case W_FRAME:
      found = MAIN(z64hd_game->frame_counter);
      type = MW_U32;
      break;
    case W_MAP:
      found = (uintptr_t)gd_get_str(GD_STR_MAP);
      type = MW_X8;
      break;
    case W_JS_HEIGHT:
      found = js_height_addr();
      break;
    case W_SAFETY: case W_SAFETY_FLAGS: { /* the setting's name hash (u32), the flags (u16) */
      uintptr_t flags_addr, hash_addr;
      if (safety_addresses(&flags_addr, &hash_addr))
        found = entry->id == W_SAFETY ? hash_addr : flags_addr;
      type = entry->id == W_SAFETY ? MW_X32 : MW_X16;
      break;
    }
    case W_TIME_OF_DAY:
      tod_address(&found);
      type = MW_X32;
      break;
    case W_DOOR_CLOSE:
      interactview_door_address(&found);
      break;
    case W_DROWN: case W_FADE_OUT: case W_RESPAWN: case W_DROWN_STATE:
      drownview_address(&found, &type);
      break;
    default:
      return false;
  }
  *addr = found;
  *mw_type = type;
  return found != 0;
}

static uint64_t f32_bits(float f)
{
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

static float bits_f32(uint64_t b)
{
  uint32_t u = (uint32_t)b;
  float f;
  memcpy(&f, &u, 4);
  return f;
}

bool watch_toggle_lock(int index)
{
  if (index < 0 || index >= watch_count)
    return false;
  watch_entry_t *entry = &watch_list[index];
  if (!watch_entry_can_lock(entry))
    return false;
  if (entry->id == W_X || entry->id == W_Y || entry->id == W_Z) {
    if (!lock_available())
      return false;
    lock_axis_t axis = (lock_axis_t)(LOCK_X + (entry->id - W_X));
    lock_set(axis, !lock_is_set(axis));
    return true;
  }
  if (is_drown_watch(entry->id))
    return drownview_lock_set(!drownview_is_locked());
  if (entry->locked) {
    entry->locked = false;
    entry->locked_size = 0;
    return true;
  }
  if (entry->id == W_TIME_OF_DAY) {
    uint32_t t;
    if (!tod_get(&t))
      return false;
    entry->locked_size = 0;
    entry->locked_value = t;
    entry->locked = true;
    return true;
  }
  if (entry->id == W_FACING) {
    double fx, fz;
    if (!link_facing(&fx, &fz))
      return false;
    entry->locked_size = 0;
    entry->locked_value = f32_bits(atan2f((float)fx, (float)fz));
    entry->locked = true;
    return true;
  }
  if (entry->id == W_Y_SPEED) {
    uintptr_t link = link_actor();
    vec3f_t v;
    if (!link || !cct_velocity(link, &v))
      return false;
    entry->locked_size = 0;
    entry->locked_value = f32_bits(v.y);
    entry->locked = true;
    return true;
  }
  uintptr_t addr;
  int mw_type;
  if (!watch_entry_address(entry, &addr, &mw_type))
    return false;
  int size = mw_type >= 0 && mw_type < MW_NTYPES ? memory_type_size[mw_type] : 0;
  if (!size || !sys_mapped(addr, (size_t)size, SYS_PERM_R | SYS_PERM_W))
    return false;
  uint64_t val = 0;
  memcpy(&val, (const void *)addr, (size_t)size);
  entry->locked_size = (uint8_t)size;
  entry->locked_value = val;
  entry->locked = true;
  return true;
}

void watch_move(int index, int dir)
{
  int other = index + dir;
  if (index < 0 || index >= watch_count || other < 0 || other >= watch_count)
    return;
  watch_entry_t swap = watch_list[index];
  watch_list[index] = watch_list[other];
  watch_list[other] = swap;
  watch_version++;
}

void watch_set_hidden(int index, bool hidden)
{
  if (index < 0 || index >= watch_count)
    return;
  watch_list[index].hidden = hidden;
  watch_version++;
}

void watch_set_label(int index, const char *label)
{
  if (index < 0 || index >= watch_count)
    return;
  snprintf(watch_list[index].label, sizeof(watch_list[index].label), "%s", label ? label : "");
  watch_version++;
}

/* --- frame --------------------------------------------------------------------------------------- */

/* gz's commands, while the menu is closed (binds.h: a bind inside another's, R + d-right in R + A + d-right,
 * gives way to it) */
static void command_input(void)
{
  if (cmd_pressed(CMD_TIMER)) {
    timer_toggle();
    gfx_notice("timer started/stopped");
  } else if (cmd_pressed(CMD_RESET_TIMER)) {
    timer_reset();
    gfx_notice("timer reset");
  } else if (cmd_pressed(CMD_RESET_LAG)) {
    lag_reset();
    gfx_notice("lag counter reset");
  } else if (cmd_pressed(CMD_RESET_JS)) {
    gfx_notice(js_height_reset() ? "jump height reset" : "jump height: Link not found");
  } else if (cmd_pressed(CMD_WATCHES)) {
    watches_shown = !watches_shown;
    gfx_notice(watches_shown ? "watches shown" : "watches hidden");
  }
}

static void apply_watch_locks(void)
{
  for (int i = 0; i < watch_count; i++) {
    const watch_entry_t *e = &watch_list[i];
    if (!e->locked)
      continue;
    if (e->id == W_TIME_OF_DAY) {
      uint32_t now;
      if (tod_get(&now) && now != (uint32_t)e->locked_value)
        tod_set((uint32_t)e->locked_value);
      continue;
    }
    if (e->id == W_FACING) {
      double fx, fz;
      if (link_facing(&fx, &fz)) {
        double turn = (double)bits_f32(e->locked_value) - (double)atan2f((float)fx, (float)fz);
        const double pi = 3.14159265358979;
        if (turn > pi)
          turn -= 2 * pi;
        else if (turn < -pi)
          turn += 2 * pi;
        if (turn > 1e-4 || turn < -1e-4)
          link_record_turn(turn);
      }
      continue;
    }
    if (e->id == W_Y_SPEED) {
      uintptr_t link = link_actor();
      if (link)
        cct_set_vertical_velocity(link, bits_f32(e->locked_value));
      continue;
    }
    if (!e->locked_size || e->locked_size > sizeof(e->locked_value))
      continue;
    uintptr_t addr;
    int mw_type;
    if (watch_entry_address(e, &addr, &mw_type) &&
        sys_mapped(addr, (size_t)e->locked_size, SYS_PERM_R | SYS_PERM_W))
      memcpy((void *)addr, &e->locked_value, (size_t)e->locked_size);
  }
}

void watches_frame(bool menu_open)
{
  /* Apply per-watch locks independent of watch visibility. */
  apply_watch_locks();
  /* set each frame by the menu's move: what's moved is shown, and so is the other if it's on, to place one
   * by the other */
  bool moving_watches = watches_moving, moving_input = input_moving, placing = moving_watches || moving_input;
  watches_moving = input_moving = false;
  input_display_frame(menu_open, moving_input || (placing && input_display));
  measure_motion();
  if (!lag_started) {
    lag_start_tick = sys_tick();
    lag_start_frame = frame_counter();
    lag_started = true;
  }
  if (!menu_open)
    command_input();
  watchlog_frame(); /* the watch log: what the box shows now, and what changed (watchlog.h) */
  bool shown = moving_watches || (placing && watches_shown);
  if ((menu_open && !shown) || (!watches_shown && !shown))
    return;
  if (watches_corner == GFX_CUSTOM)
    gfx_hud_at(watches_x, watches_y);
  char line[64], value[48];
  int row = 0;
  for (int i = 0; i < watch_count; i++) {
    char label[24];
    if (watch_list[i].hidden)
      continue;
    if (row == 0 && watches_header) /* over the first watch shown: none, no header */
      gfx_hud_caption((gfx_corner_t)watches_corner, row++, T("watches"));
    watch_entry_display_label(&watch_list[i], label, sizeof(label));
    watch_entry_text(&watch_list[i], value, sizeof(value));
    snprintf(line, sizeof(line), "%-*.*s %.40s", GFX_WATCH_LABEL_W, GFX_WATCH_LABEL_W, label, value);
    gfx_hud((gfx_corner_t)watches_corner, row++, GFX_NORMAL, line);
  }
}
