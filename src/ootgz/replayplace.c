/* Put Link back where a watch log row had him: his position and facing, his height, the speed he had, the item on ZR,
 * the camera, and the ground probe.
 *
 * The move is **not** a second copy of remote control's `place`: it is `place.h`'s, the same code the verb runs and the
 * clients (tools/macro.py, well_replay.py) drive — one place is position_set() + position_load(), and the client's own
 * loop around it (macro.py's _check_place: up to PLACE_TRIES places, each read back on the place's own frame and
 * compared to PLACE_RESOLUTION, with a nudge between two places that came back on the same spot) is `place_until_*`,
 * also from place.h. A row therefore cannot drift from what the clients proved against the game.
 *
 * What a place cannot do, this file does once he is there: his height in the air (position_load stands him on the
 * ground), his speed, the item buttons, the camera (steered through freecam.c, and handed back to the game's own camera
 * the way a memfile load does), and the ground probe (cleared so the game rescans where he is now). Everything is
 * logged with the numbers it read, so a placement that doesn't take says where it stopped. */
#include "replayplace.h"

#include "cct.h" /* cct_teleport, cct_velocity, cct_on_ground: his height in the air, and his fall */
#include "data.h"    /* the items' button names, to put an item button back by its hash */
#include "freecam.h" /* freecam_steer: the camera steer the actor placer uses */
#include "gamedata.h"
#include "gfx.h"
#include "input.h" /* input_pressed: a button ends the camera hold once the menu is out of the way */
#include "lang.h"
#include "levitate.h"
#include "link.h"
#include "memfile.h"
#include "place.h" /* the place and the client's loop, shared with remote control's `place` */
#include "menu.h" /* menu_current: the camera is held while the menu is open, and after it closes */
#include "position.h"
#include "pouch.h"
#include "sys.h"     /* log_printf: what each place did, to read back in log.txt */
#include "watches.h" /* watches_camera_look: what the camera object holds, read back while it is held */

/* the client's own numbers (PLACE_TRIES, PLACE_NUDGE, PLACE_RESOLUTION…) are place.h's, with the place itself */
#define CAMERA_SETTLE_MAX 30
#define CAMERA_NEAR       0.05f
/* frames after the menu closes during which the pad is ignored, so the button that closed the menu can't end the
 * row's camera at once; after them, a button or a stick gives the camera (and the game's input) back */
#define CAMERA_GRACE      10
/* frames between reading the camera object back, to prove what the game drew with (once a second) */
#define CAMERA_READ_EVERY 60
/* a stick this far from the centre counts as pushed: the one that ends the camera hold (freecam.c's DEADZONE) */
#define STICK_PUSHED      4000
/* how far above where he landed the row's spot has to be to count as "he was in the air" (metres) */
#define AIR_EPS           0.05f
/* frames of his fall logged after he is put back in the air, to see it happen */
#define AIR_LOG_FRAMES    40

static struct {
  replay_place_t want;
  bool           active;      /* a row is being put back */
  place_until_t  place;       /* the client's loop: places of the row's spot until he is on it */
  int            frames;      /* frames since it started, for the log */
  bool           camera_held;   /* the camera is being steered to the row's look (freecam.h) */
  int            camera_grace;  /* frames after the menu closed during which the pad is ignored */
  int            camera_frames; /* frames it has been held, for the log */
  int            camera_end_wait; /* frames until the steer ends, once the pad has been touched */
  int            air_frames;    /* frames of his fall still to log (he was put back in the air) */
  double         cam_eye[3], cam_at[3];
} p;

/* the sdk's maths, the only ones the module imports (lib/imports.txt): the others would fail the link */
float sinf(float x), cosf(float x), atan2f(float y, float x), hypotf(float x, float y);

static double radians(double degrees) { return degrees * (3.14159265358979 / 180.0); }

static bool same_text(const char *a, const char *b)
{
  size_t i = 0;
  for (; a[i] && a[i] == b[i]; i++)
    ;
  return a[i] == b[i];
}

/* the item buttons: the game's own GameData fields (pouch_button), put back from the hashes the row kept, so the item
 * on ZR is the one he had then. The hashes are murmur3 of the choice names (data.h's button names). */
static const char *button_choice(uint32_t hash)
{
  if (!hash)
    return 0;
  for (int i = 0; i < data_n_items; i++)
    if (data_items[i].button && murmur3(data_items[i].button) == hash)
      return data_items[i].button;
  for (int i = 0; i < data_n_gear; i++)
    if (data_gear[i].button && murmur3(data_gear[i].button) == hash)
      return data_gear[i].button;
  for (int i = 0; i < data_n_masks; i++)
    if (data_masks[i].button && murmur3(data_masks[i].button) == hash)
      return data_masks[i].button;
  for (int i = 0; i < data_n_amiibo_masks; i++)
    if (data_amiibo_masks[i].button && murmur3(data_amiibo_masks[i].button) == hash)
      return data_amiibo_masks[i].button;
  return 0;
}

static void apply_buttons(void)
{
  if (!(p.want.known & RP_BUTTONS))
    return;
  for (int slot = 0; slot < 4; slot++) { /* pouch.c's four item-button slots */
    uint32_t want = p.want.buttons[slot], now = 0;
    if (!want || !pouch_button(slot, 0, &now) || now == want)
      continue;
    const char *name = button_choice(want);
    if (name) {
      if (!pouch_button(slot, name, 0))
        log_printf("replay: item button %d couldn't be set to %s", slot, name);
    } else if (want) {
      log_printf("replay: item button %d's choice 0x%08x isn't one this module knows", slot, (unsigned)want);
    }
  }
}

/* the speed he had, in the direction he faced (a row keeps the speed, not the velocity's direction) */
static void apply_velocity(void)
{
  uintptr_t link = link_actor();
  if (!link)
    return;
  vec3f_t v = { 0, 0, 0 };
  bool any = false;
  if (p.want.known & RP_SPEED) {
    double a = radians((double)p.want.facing_deg);
    v.x = p.want.speed * sinf((float)a);
    v.z = p.want.speed * cosf((float)a);
    any = true;
  }
  if (p.want.known & RP_VY) {
    v.y = p.want.vy;
    any = true;
  }
  if (any) {
    cct_set_velocity(link, &v);
    log_printf("replay: speed %.2f %.2f %.2f", (double)v.x, (double)v.y, (double)v.z);
  }
}

/* Start steering the camera to the row's own eye and look-at, and keep it there each frame while the menu is open
 * (the menu holds the game's input anyway); closing the menu gives the camera back.
 *
 * Steered through freecam.c — the actor placer's path (placer.c) — and not written: the camera's eye and look-at are
 * set by the game's camera logic and then rewritten by freecam.c inside the camera's matrix virtual call, which runs
 * after the game's own logic and after this module's frame hook, so a write from the hook is gone in the same frame
 * (FINDINGS 9.54: measured, the write ran its 90 frames and the picture never moved).
 *
 * Both points come from the row (`watches_camera_look`: the render camera's `+0x38`/`+0x44` floats, FINDINGS 5.11),
 * not from the camera watch's angle, pitch and distance: those three can't rebuild them, as the distance is eye to
 * Link's *feet* while the angle and pitch are eye to *look-at*, and the look-at is above his feet — a pose rebuilt
 * from them sat a metre low, on the floor (FINDINGS 9.54). */
static bool camera_pose(double eye[3], double at[3])
{
  if (!(p.want.known & RP_CAMERA))
    return false;
  for (int i = 0; i < 3; i++) {
    eye[i] = (double)p.want.cam_eye[i];
    at[i] = (double)p.want.cam_at[i];
  }
  return true;
}

/* A view's direction in degrees, from its eye and a point it looks through (0 = +z, up positive) */
static void view_degrees(const double eye[3], const double at[3], double *yaw_deg, double *pitch_deg)
{
  const double rad = 180.0 / 3.14159265358979;
  double dx = at[0] - eye[0], dy = at[1] - eye[1], dz = at[2] - eye[2];
  *yaw_deg = (double)atan2f((float)dx, (float)dz) * rad;
  *pitch_deg = (double)atan2f((float)dy, hypotf((float)dx, (float)dz)) * rad;
}

/* a button going down, or a stick pushed past its centre: the player wants the controls back */
static bool pad_touched(void)
{
  int32_t lx, ly, rx, ry;
  if (input_pressed())
    return true;
  input_sticks(&lx, &ly, &rx, &ry);
  return lx > STICK_PUSHED || lx < -STICK_PUSHED || ly > STICK_PUSHED || ly < -STICK_PUSHED ||
         rx > STICK_PUSHED || rx < -STICK_PUSHED || ry > STICK_PUSHED || ry < -STICK_PUSHED;
}

/* The game's camera takes the row's view, so that ending the steer doesn't put back the camera from *before* the row.
 * This is a memfile load's own recipe for an in-place move (memfile.c): write the player camera's view and orbit
 * (memfile_camera_put, which calls the game's snap — player_camera_snap, FINDINGS 9.18), and on the first frame also
 * do what a map's arrival does to the chase target (player_camera_arrive: rebuild it from the actor it follows and ask
 * for a snap), since Link was moved. Written again every frame until the game's *own* camera state holds the row's
 * view — read from the player camera state (+0x450), not from the render camera, which the steer writes every frame.
 * True once it holds it. */
static bool camera_hand_step(void)
{
  if (p.want.known & RP_CAMERA_STATE)
    memfile_camera_put(p.want.camera);
  /* The number that matters is not the player camera's state (we have just written that, so it always agrees) but the
   * view freecam keeps as the game's: it is what freecam_steer_end puts back, so until it is the row's the end of the
   * steer is a jump. */
  double eye[3], at[3];
  if (!freecam_kept_view(eye, at))
    return false;
  for (int i = 0; i < 3; i++) {
    double de = eye[i] - p.cam_eye[i], da = at[i] - p.cam_at[i];
    if (de > CAMERA_NEAR || de < -CAMERA_NEAR || da > CAMERA_NEAR || da < -CAMERA_NEAR)
      return false;
  }
  return true;
}

/* What the camera object holds after the game's last draw: our pose, if the steer reached the picture. The row's is
 * printed beside it, so one log line says whether the game drew with the row's camera or with its own. */
static void camera_read_back(void)
{
  float eye[3], at[3];
  if (!watches_camera_look(eye, at)) {
    log_printf("replay: camera held %d frames, and the camera can't be read now (menu=%d)", p.camera_frames,
               menu_current ? 1 : 0);
    return;
  }
  log_printf("replay: camera held %d frames, object reads eye %.2f %.2f %.2f looking at %.2f %.2f %.2f; the row's "
             /* not menu text */ "eye %.2f %.2f %.2f looking at %.2f %.2f %.2f (menu=%d steered=%d)", p.camera_frames,
             (double)eye[0],
             (double)eye[1], (double)eye[2], (double)at[0], (double)at[1], (double)at[2], p.cam_eye[0], p.cam_eye[1],
             p.cam_eye[2], p.cam_at[0], p.cam_at[1], p.cam_at[2], menu_current ? 1 : 0, freecam_steering() ? 1 : 0);
}

static void camera_begin(void)
{
  /* the camera as the free camera finds it: its eye, and a point a metre along its own view (freecam.h's contract),
   * which is enough to say how far the row's view is from the one on screen now */
  double eye_now[3], at_now[3], yaw_now, pitch_now, yaw_row, pitch_row;
  if (!camera_pose(p.cam_eye, p.cam_at))
    return;
  if (!freecam_steer_begin(eye_now, at_now)) {
    log_printf("replay: the camera can't be steered now (freecam.h said why)");
    return;
  }
  view_degrees(eye_now, at_now, &yaw_now, &pitch_now);
  view_degrees(p.cam_eye, p.cam_at, &yaw_row, &pitch_row);
  p.camera_held = true;
  p.camera_grace = CAMERA_GRACE;
  p.camera_frames = 0;
  p.camera_end_wait = 0;
  freecam_steer(p.cam_eye, p.cam_at);
  log_printf("replay: camera steered from eye %.2f %.2f %.2f yaw %.1f pitch %.1f to the row's eye %.2f %.2f %.2f yaw "
             /* not menu text */ "%.1f pitch %.1f, %.2f m apart, looking at %.2f %.2f %.2f; Link at %.2f %.2f %.2f",
             eye_now[0], eye_now[1],
             eye_now[2], yaw_now, pitch_now, p.cam_eye[0], p.cam_eye[1], p.cam_eye[2], yaw_row, pitch_row,
             hypotf((float)(p.cam_eye[0] - eye_now[0]), (float)(p.cam_eye[2] - eye_now[2])), p.cam_at[0], p.cam_at[1],
             p.cam_at[2], (double)p.want.x, (double)p.want.y, (double)p.want.z);
}

/* The row's spot can have been in the air — he was falling, jumping, or gliding on a cucco. position_load puts him
 * on the ground (that's what the game's own load does with a standing Link), so his height is put back afterwards
 * with the controller's own position setter, cct_teleport (OneShotPhysicsCctChangePosition, main+0x2900120: FINDINGS
 * 8's collision bypass; memfile.c uses it for a memfile load's Link, and he can be anywhere in one of those). Then the
 * game's own physics does the rest — he falls, slowly if he holds a cucco, which glides — instead of being stood on
 * the floor. */
static void height_restore(void)
{
  vec3f_t now = { 0 };
  if (!(p.want.known & RP_POS))
    return;
  if (!link_drawn_pos(&now))
    return;
  double off = (double)p.want.y - (double)now.y;
  if (off < AIR_EPS && off > -AIR_EPS) /* on the row's height already: left to the game */
    return;
  vec3f_t to = { p.want.x, p.want.y, p.want.z };
  if (!cct_teleport(&to, 0)) {
    log_printf("replay: the row's height is %.2f off, but the controller couldn't be moved (cct.h said no)",
               off);
    return;
  }
  p.air_frames = AIR_LOG_FRAMES;
  log_printf("replay: height put back at y %.4f (the row's; he was at %.4f, %.4f %s), so the game takes him from there",
             (double)to.y, (double)now.y, off < 0 ? -off : off, off > 0 ? "up in the air" : "below it");
}

static void arrive(void)
{
  p.active = false;
  height_restore(); /* before the velocity: cct_teleport clears it, then the row's speed goes in */
  apply_velocity();
  apply_buttons();
  memfile_void_probe_clear(); /* the ground probe: the game rescans where he is now */
  if (p.want.known & RP_CAMERA_STATE)
    memfile_camera_put(p.want.camera); /* its view and orbit, so the game's camera resumes on the recorded one */
  camera_begin();
  vec3f_t now = { 0 };
  float facing_now = 0;
  bool have = place_spot(&now, &facing_now);
  log_printf("replay: he is on the row's spot (%s), %d frame%s", have ? "as the client reads it" : "unreadable",
             p.frames, p.frames == 1 ? "" : "s");
}

/* the client's failure, in its own words: it says what he is on against what was asked */
static void give_up(void)
{
  p.active = false;
  char why[256];
  place_until_text(&p.place, why, sizeof(why));
  log_printf("replay: the place didn't take: %s", why);
  gfx_notice(T("couldn't put Link there (see the log)"));
}

replay_place_result_t replay_place_start(const replay_place_t *want)
{
  if (!want || !(want->known & RP_POS))
    return RP_NO_LINK;
  if (p.active || position_busy() || memfile_busy())
    return RP_BUSY;
  if (!link_actor() || link_record_status() != REC_READY)
    return RP_NO_LINK;
  const char *now = gd_get_str(GD_STR_MAP);
  if (want->map[0] && now && !same_text(now, want->map))
    return RP_OTHER_MAP;
  p.want = *want;
  p.active = true;
  p.frames = 0;
  if (p.camera_held) { /* another row's look is still being held: give it back, he is about to be put elsewhere */
    freecam_steer_end();
    p.camera_held = false;
  }
  /* the client's loop, on the row's spot: the same code remote control's `place` runs, and the same repeats macro.py
   * makes around it. A row with no facing in it keeps his */
  double facing = (double)p.want.facing_deg;
  if (!(p.want.known & RP_FACING)) {
    float now_facing = 0;
    if (watches_facing_degrees(&now_facing))
      facing = (double)now_facing; /* a row with no facing in it keeps his */
  }
  place_until_begin(&p.place, (double)p.want.x, (double)p.want.y, (double)p.want.z, facing);
  return RP_OK;
}

void replay_place_frame(void)
{
  if (p.camera_held && !freecam_steering()) { /* its own bind turned the free camera off: the picture is Link's */
    p.camera_held = false;
    log_printf("replay: the camera stopped being steered (the free camera was turned off)");
  }
  if (p.camera_held) {
    /* The menu keeps it (it holds the game's input anyway), and so does a closed menu: the row's picture stays until
     * the player touches the pad — a button, or a stick pushed — which gives the camera, and the game's input, back.
     * The few frames of grace are for the button that closed the menu. */
    bool release = false;
    if (p.camera_end_wait > 0) {
      bool near = camera_hand_step(); /* the row's view into the game's camera, every frame */
      int frames = CAMERA_SETTLE_MAX - p.camera_end_wait + 1;
      if (--p.camera_end_wait == 0 || near) {
        double kept_eye[3], kept_at[3];
        bool have = freecam_kept_view(kept_eye, kept_at);
        log_printf("replay: the game's camera takes the row's view after %d frames (%s): it reads eye %.2f %.2f %.2f "
                   /* not menu text */ "looking at %.2f %.2f %.2f, the row's %.2f %.2f %.2f / %.2f %.2f %.2f", frames,
                   near ? "it has it" : "it hadn't settled", have ? kept_eye[0] : 0.0, have ? kept_eye[1] : 0.0,
                   have ? kept_eye[2] : 0.0, have ? kept_at[0] : 0.0, have ? kept_at[1] : 0.0, have ? kept_at[2] : 0.0,
                   p.cam_eye[0], p.cam_eye[1], p.cam_eye[2], p.cam_at[0], p.cam_at[1], p.cam_at[2]);
        release = true;
      }
    } else if (menu_current) {
      p.camera_grace = CAMERA_GRACE;
    } else if (p.camera_grace > 0) {
      p.camera_grace--;
    } else if (pad_touched()) {
      /* the game's chase target, rebuilt for where Link is now (a memfile's fast load), and the pad handed back at
       * once: the press that asked for the pads' return shouldn't wait for the camera to settle, and the game can move
       * him while the steer still holds the picture */
      memfile_camera_arrive();
      input_freecam_game = false;
      p.camera_end_wait = CAMERA_SETTLE_MAX;
    }
    if (!release) {
      freecam_steer(p.cam_eye, p.cam_at);
      if (++p.camera_frames % CAMERA_READ_EVERY == 0)
        camera_read_back();
    } else {
      freecam_steer_end(); /* the game's camera again, from the row's view (camera_hand_over) */
      p.camera_held = false;
      log_printf("replay: the camera is the game's again (the row's view held %d frames, the pad ended it)",
                 p.camera_frames);
    }
  }
  if (p.air_frames > 0) { /* logging his fall: y, his vertical speed, and whether the controller has him on ground */
    p.air_frames--;
    vec3f_t now = { 0 }, v = { 0 };
    bool ground = false;
    bool have = link_drawn_pos(&now);
    cct_velocity(link_actor(), &v);
    cct_on_ground(link_actor(), &ground);
    log_printf("replay: air %d: y %.3f (the row's %.3f) vy %.2f on ground %d", AIR_LOG_FRAMES - p.air_frames,
               have ? (double)now.y : 0.0, (double)p.want.y, (double)v.y, ground ? 1 : 0);
  }
  if (!p.active)
    return;
  const char *now_map = gd_get_str(GD_STR_MAP);
  if (now_map && p.want.map[0] && !same_text(now_map, p.want.map)) {
    log_printf("replay: another map now (%s, the row's was %s)", now_map, p.want.map);
    p.active = false;
    return;
  }
  p.frames++;
  if (place_until_step(&p.place)) {
    if (p.place.ok)
      arrive();
    else
      give_up();
    return;
  }
  return;
}

bool replay_place_busy(void) { return p.active; }
