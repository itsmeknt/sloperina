/* Drowning (FINDINGS 9.47): the actors that drown in deep water and come back (cuccos, dogs, horses and Epona), their
 * drown timer watch and where they come back.
 *
 * Their action AI (the BSA action controller, [[[comps+0x188]+0x1B0]+0x80], +0x1F0 the actor) loads a drowning module
 * among its definitions (count +0x168, array +0x170; a definition's file at +0x10, its name the file's first string):
 * Kokko.action.interruptdrown (cuccos), Animal_Dog.action.InterruptDrown, Animal_Horse.action.interruptdrown (which
 * runs HorseReturnToSafePositionWithEvent). The controller's units (count +0x18, array +0x20, 0x18 each) go with its
 * definitions (unit +0x10 the definition), and a unit's module nodes are made just after it ([node+8] the unit, the
 * node's index in its file at +0x1C): their counters, read here, are the drowning's timers. */
#include "drownview.h"

#include <stdio.h>
#include <string.h>

#include "airwall.h"
#include "enemyhp.h" /* actor_read */
#include "gfx.h"
#include "lang.h"
#include "link.h" /* frame_counter */
#include "memfile.h" /* memfile_loading */
#include "sys.h"
#include "watches.h"
#include "z64hd.h"

float sinf(float x), cosf(float x); /* from sdk */
float atan2f(float y, float x); /* from sdk */

#define PI 3.14159265f

/* --- an actor's drowning module, its units and counters ----------------------------------------------------- */

#define CTRL_ACTOR 0x1F0
#define CTRL_UNITS_N 0x18
#define CTRL_UNITS 0x20
#define CTRL_DEFS_N 0x168
#define CTRL_DEFS 0x170
#define DEFS_MAX 0x15E    /* the loader's cap */
#define UNIT_DEF 0x10
#define UNIT_SIZE 0x18    /* a unit's slot in the controller's array */
#define NODE_UNIT 8
#define NODE_INDEX 0x1C   /* u16: its index in its file */
#define NODE_SPAN 0x8000  /* bytes after a unit its module's nodes are looked for in */
#define FRAME_COUNT_NOW 0x20  /* SelectorGenericFrameCounter: frames gone by */
#define FRAME_COUNT_LEN 0x50  /* ... a pointer (low bits flags) to its length */
#define GENERIC_LEFT 0x20     /* ExecuteGenericCounter: frames left */
#define GENERIC_LEN 0x2C      /* ... its length */
#define RECHECK 60            /* frames an actor's lookup is kept */
#define NODES_MAX 12

typedef struct {
  uintptr_t node;
  uint16_t index;
  bool frames;  /* a SelectorGenericFrameCounter (counts up), else an ExecuteGenericCounter (counts down) */
  float last;   /* its value last frame (the watched actor's) */
  float delta;  /* how much it changed this frame */
  int quiet;    /* frames since it changed */
} counter_t;

typedef struct {
  uintptr_t actor;
  uint32_t at;          /* frame looked up */
  int kind;             /* DV_* */
  uintptr_t ctrl, unit, back_unit; /* the drowning's unit; a horse's HorseReturnToSafePositionWithEvent unit */
  counter_t counters[NODES_MAX];
  int n_counters;
} info_t;

#define INFOS 8
static info_t infos[INFOS];
static int next_info;
static uint32_t now; /* frames, counted here */

static bool is_ctrl(uintptr_t p, uintptr_t actor)
{
  return p && !(p & 7) && sys_mapped(p, CTRL_DEFS + 8, SYS_PERM_R) && sys_ptr(p + CTRL_ACTOR) == actor;
}

/* a definition's name (its file's first string: "Kokko.action.interruptdrown.module"), or 0 */
static const char *def_name(uintptr_t def)
{
  uintptr_t file = def && !(def & 7) && sys_mapped(def, 0x18, SYS_PERM_R) ? sys_ptr(def + 0x10) : 0;
  if (!file || !sys_mapped(file, 0x80, SYS_PERM_R) || memcmp((const void *)file, "AIB ", 4))
    return 0;
  uint32_t pool = *(const uint32_t *)(file + 0x24);
  if (pool < 0x80 || pool > 0x1000000 || !sys_mapped(file + pool, 64, SYS_PERM_R))
    return 0;
  return (const char *)(file + pool);
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* s starts with w (any case) */
static bool starts(const char *s, const char *w)
{
  for (; *w; s++, w++)
    if (lower(*s) != lower(*w))
      return false;
  return true;
}

/* the drowning module this controller loaded: its kind, and its definition (and a horse's return one) */
static int drown_def(uintptr_t ctrl, uintptr_t *def, uintptr_t *back)
{
  uint32_t n = 0;
  if (!sys_read32(ctrl + CTRL_DEFS_N, &n) || !n || n > DEFS_MAX)
    return DV_NONE;
  uintptr_t defs = sys_ptr(ctrl + CTRL_DEFS);
  if (!defs || (defs & 7) || !sys_mapped(defs, n * 8, SYS_PERM_R))
    return DV_NONE;
  int kind = DV_NONE;
  *def = *back = 0;
  for (uint32_t i = 0; i < n; i++) {
    uintptr_t d = sys_ptr(defs + 8 * i);
    const char *name = def_name(d);
    if (!name)
      continue;
    if (starts(name, "Kokko.action.interruptdrown.module"))
      kind = DV_CUCCO, *def = d;
    else if (starts(name, "Animal_Dog.action.InterruptDrown.module"))
      kind = DV_DOG, *def = d;
    else if (starts(name, "Animal_Horse.action.interruptdrown.module"))
      kind = DV_HORSE, *def = d;
    else if (starts(name, "HorseReturnToSafePositionWithEvent.module"))
      *back = d;
  }
  if (kind == DV_HORSE && !*back)
    return DV_NONE;
  return kind;
}

/* the controller's unit for a definition */
static uintptr_t unit_of(uintptr_t ctrl, uintptr_t def)
{
  uint32_t n = 0;
  if (!def || !sys_read32(ctrl + CTRL_UNITS_N, &n) || n > 64)
    return 0;
  uintptr_t units = sys_ptr(ctrl + CTRL_UNITS);
  if (!units || (units & 7) || !sys_mapped(units, n * UNIT_SIZE, SYS_PERM_R))
    return 0;
  for (uint32_t j = 0; j < n; j++) {
    uintptr_t unit = sys_ptr(units + UNIT_SIZE * j);
    if (unit && !(unit & 7) && sys_mapped(unit, 0x40, SYS_PERM_R) && sys_ptr(unit + UNIT_DEF) == def)
      return unit;
  }
  return 0;
}

static bool counter_ok(const counter_t *c, uintptr_t unit)
{
  if (!z64hd_game || !sys_mapped(c->node, 0x58, SYS_PERM_R) || sys_ptr(c->node + NODE_UNIT) != unit)
    return false;
  uint32_t vt = c->frames ? z64hd_game->frame_counter_node_vtable : z64hd_game->generic_counter_node_vtable;
  return vt && sys_ptr(c->node) == z64hd_main + vt;
}

/* the unit's counter nodes, made just after it */
static void find_counters(info_t *in, uintptr_t unit)
{
  if (!unit || !z64hd_game || !z64hd_game->frame_counter_node_vtable)
    return;
  const uint64_t frames = z64hd_main + z64hd_game->frame_counter_node_vtable,
                 generic = z64hd_main + z64hd_game->generic_counter_node_vtable;
  size_t span = NODE_SPAN;
  while (span >= 0x1000 && !sys_mapped(unit, span, SYS_PERM_R))
    span /= 2;
  if (span < 0x1000)
    return;
  for (const uint64_t *w = (const uint64_t *)unit; (uintptr_t)w < unit + span && in->n_counters < NODES_MAX; w++) {
    if (*w != frames && (*w != generic || !z64hd_game->generic_counter_node_vtable))
      continue;
    uintptr_t node = (uintptr_t)w;
    if (!sys_mapped(node, 0x58, SYS_PERM_R) || sys_ptr(node + NODE_UNIT) != unit)
      continue;
    counter_t *c = &in->counters[in->n_counters++];
    c->node = node;
    c->index = *(const uint16_t *)(node + NODE_INDEX);
    c->frames = *w == frames;
    c->last = -1;
    c->quiet = 1000;
  }
}

/* the action controller: where cuccos' and horses' is ([[[comps+0x188]+0x1B0]+0x80]), else looked for under it */
static uintptr_t find_ctrl(uintptr_t actor, int *kind, uintptr_t *def, uintptr_t *back)
{
  *kind = DV_NONE;
  uintptr_t comps = sys_ptr(actor + 0x270);
  if (!comps || (comps & 7) || !sys_mapped(comps, 0x190, SYS_PERM_R))
    return 0;
  uintptr_t bsa = sys_ptr(comps + 0x188);
  if (!bsa || (bsa & 7) || !sys_mapped(bsa, 0x200, SYS_PERM_R))
    return 0;
  uintptr_t holder = sys_ptr(bsa + 0x1B0);
  uintptr_t ctrl = holder && !(holder & 7) && sys_mapped(holder, 0x88, SYS_PERM_R) ? sys_ptr(holder + 0x80) : 0;
  if (is_ctrl(ctrl, actor) && (*kind = drown_def(ctrl, def, back)) != DV_NONE)
    return ctrl;
  for (int j = 0; j < 0x200; j += 8) {
    uintptr_t d = sys_ptr(bsa + j);
    if (!d || (d & 7) || d == actor || d == comps || !sys_mapped(d, 0x100, SYS_PERM_R))
      continue;
    for (int i = 0; i < 0x100; i += 8) {
      uintptr_t c = sys_ptr(d + i);
      if (is_ctrl(c, actor) && (*kind = drown_def(c, def, back)) != DV_NONE)
        return c;
    }
  }
  *kind = DV_NONE;
  return 0;
}

/* the cucco's jump timeout (drownview_jump_frames): node [77] of Kokko.action.interruptdrown.module, the frame counter
 * after each of its 3 jumps out of the water that waits for it to land, "CountFrames" (600: 10 s). A cucco held in
 * Link's hands never lands, so its drowning waits that long at "jump 1 of 3" before it fades out. The game reads it
 * from the loaded file each time (checked in game), shared by every cucco. Its float is at JUMP_AT in the file;
 * the counters before and after it ([35] 30, [125] 120) make sure it's that file. */
#define JUMP_AT    0x900C
#define JUMP_PREV  0x8FF4
#define JUMP_NEXT  0x903C
int32_t drownview_jump_frames = DROWNVIEW_JUMP_FRAMES;
static uintptr_t jump_file; /* the cucco's module file it was last written to */

static bool jump_write(uintptr_t file)
{
  if (!file || (file & 3) || !sys_mapped(file + JUMP_PREV, JUMP_NEXT - JUMP_PREV + 4, SYS_PERM_R | SYS_PERM_W))
    return false;
  if (*(const float *)(file + JUMP_PREV) != 30.0f || *(const float *)(file + JUMP_NEXT) != 120.0f)
    return false;
  float v = (float)drownview_jump_frames;
  if (*(volatile float *)(file + JUMP_AT) != v)
    *(volatile float *)(file + JUMP_AT) = v;
  jump_file = file;
  return true;
}

void drownview_jump_apply(void)
{
  if (jump_file && !jump_write(jump_file))
    jump_file = 0; /* gone (a map change): written again when a cucco is next looked up */
}

static info_t *info_of(uintptr_t actor)
{
  if (!actor)
    return 0;
  info_t *in = 0;
  for (int i = 0; i < INFOS && !in; i++)
    if (infos[i].actor == actor)
      in = &infos[i];
  if (in && now - in->at < RECHECK && (in->kind == DV_NONE || is_ctrl(in->ctrl, actor)))
    return in;
  if (in && in->kind != DV_NONE && is_ctrl(in->ctrl, actor)) { /* still good: kept (its counters' history too) */
    in->at = now;
    return in;
  }
  if (!in) {
    in = &infos[next_info];
    next_info = (next_info + 1) % INFOS;
  }
  memset(in, 0, sizeof(*in));
  in->actor = actor;
  in->at = now;
  uintptr_t def = 0, back = 0;
  in->ctrl = find_ctrl(actor, &in->kind, &def, &back);
  if (in->kind == DV_CUCCO)
    jump_write(sys_ptr(def + 0x10)); /* its jump timeout */
  if (in->kind != DV_NONE) {
    in->unit = unit_of(in->ctrl, def);
    in->back_unit = unit_of(in->ctrl, back);
    find_counters(in, in->kind == DV_HORSE ? in->back_unit : in->unit);
  }
  return in;
}

int drownview_kind(uintptr_t actor)
{
  info_t *in = info_of(actor);
  return in ? in->kind : DV_NONE;
}

/* a counter's frames left and its length; false if it isn't there any more */
static bool counter_read(const info_t *in, const counter_t *c, float *left, float *length)
{
  uintptr_t unit = in->kind == DV_HORSE ? in->back_unit : in->unit;
  if (!counter_ok(c, unit))
    return false;
  float v, len = 0;
  memcpy(&v, (const void *)(c->node + (c->frames ? FRAME_COUNT_NOW : GENERIC_LEFT)), 4);
  if (c->frames) {
    uintptr_t p = sys_ptr(c->node + FRAME_COUNT_LEN) & ~(uintptr_t)3;
    if (p && sys_mapped(p, 4, SYS_PERM_R))
      memcpy(&len, (const void *)p, 4);
    *left = len - v;
  } else {
    memcpy(&len, (const void *)(c->node + GENERIC_LEN), 4);
    *left = v;
  }
  if (*left < 0)
    *left = 0;
  *length = len;
  return true;
}

/* --- the watches: the actor chosen in the actor browser ------------------------------------------------------- */

/* the cucco's module's counters (Kokko.action.interruptdrown: node indices), the dog's, the horse's return's */
enum {
  CUCCO_IN_WATER = 35,  /* 30 in the water first */
  CUCCO_LOOK = 125,     /* up to 120 turning to the land it'll jump for */
  CUCCO_JUMP = 77,      /* each jump (DrownJumpCountMax: 3), up to 600 till it lands */
  CUCCO_JUMP_AIR = 119, /* 10 in the air before it checks where it landed */
  CUCCO_SINK = 14,      /* still in the water after them: it fades out (FadeFrame 6) and after 60 it's put back */
  CUCCO_FADE_IN = 18,   /* 10 fading in */
  CUCCO_LAND = 31,      /* 60 on landing */
  DOG_SINK = 3,         /* 60, then it's put back at home (no fade) */
  HORSE_STRUGGLE = 17,  /* WaitFrameBeforeFadeOut: AnimFrameForFadeOut 340 - FadeOutFrame 30; then it fades out */
  HORSE_FADE_OUT = 18,  /* FadeOutFrame 30, from the fade's start; then it's hidden */
  HORSE_GONE = 19,      /* 30 hidden, then it's put on a safe spot */
  HORSE_FADE_IN = 14,   /* FadeInFrame 30 */
};
#define CUCCO_JUMPS 3
#define HORSE_FADE_OUT_LEN 30 /* (counts, while the counters haven't run) */
#define HORSE_GONE_LEN 30
#define CUCCO_SINK_LEN 60
#define CUCCO_FADE_LEN 6 /* its fade out (FadeFrame 6): the first 6 of the sink's count. The model's fade
                          * (OneShotStartModelAlphaFadeOut) goes in the same counts: a horse's 1/30 a count, hidden
                          * when its count of 30 (HORSE_FADE_OUT) ends, 14 frames on */
#define SHOW_BACK 90      /* frames "back" is shown after it comes back */
#define FINDING 600       /* frames "finding a safe spot" is kept up for a horse */
#define HANDOVER 3        /* frames between one counter ending and the next starting, still counted as the first */

#define REBIND_FRAMES 60  /* frames after a memfile load to rebind a watched actor by Banc InstanceId */

static uintptr_t watched;
static uint64_t watched_id;     /* Banc PreActor InstanceId, to rebind across memfile loads */
static char watched_pack[64];   /* fallback for dynamically spawned held actors (id == 0) */
static int watched_rebind;      /* frames left to rebind after memfile load completes */
static int active = -1;     /* the counter running now (its index in the info), -1 none */
static int last_index = -1; /* the node index of the last one that ran */
static int since = 1000;    /* frames since one ran */
static int jumps;           /* the cucco's jumps this time in the water */
static bool drown_locked;
static int drown_lock_index = -1; /* counter node index frozen, or -1 until one starts */
static float drown_lock_value;    /* value held at node + 0x20 */
/* The counters count the game's own time (two a frame for a horse; a cucco's AI runs every other frame), so what they
 * say is turned into frames by how much the running one has gone on each frame lately */
#define RATE_FRAMES 32
static float rate_of[RATE_FRAMES];
static int n_rate, rate_at;

static void reset_watch_history(uintptr_t actor)
{
  active = -1, last_index = -1, since = 1000, jumps = 0, n_rate = 0, rate_at = 0;
  for (int i = 0; actor && i < INFOS; i++)
    if (infos[i].actor == actor) {
      infos[i].at = 0; /* force re-validation of controller/nodes after load */
      for (int c = 0; c < infos[i].n_counters; c++)
        infos[i].counters[c].last = -1, infos[i].counters[c].quiet = 1000;
    }
}

static bool has_drown_watches(void)
{
  return watch_has(W_DROWN_STATE) || watch_has(W_DROWN) || watch_has(W_FADE_OUT) || watch_has(W_RESPAWN) ||
         watch_has(W_RESPAWN_X) || watch_has(W_RESPAWN_Y) || watch_has(W_RESPAWN_Z);
}

static void remove_drown_watches(void)
{
  for (int i = 0; i < watch_count; i++)
    if (drownview_is_watch(watch_list[i].id))
      watch_remove(i--);
}

bool drownview_is_watch(int id)
{
  return id == W_DROWN_STATE || id == W_DROWN || id == W_FADE_OUT || id == W_RESPAWN || id == W_RESPAWN_X ||
         id == W_RESPAWN_Y || id == W_RESPAWN_Z;
}

bool drownview_respawn_point(float out[3])
{
  int at = watched ? drownview_respawn(watched, out) : DV_AT_NONE;
  return at != DV_AT_NONE && at != DV_AT_SAFE_SPOT;
}

static bool str_eq(const char *a, const char *b)
{
  while (*a && *a == *b)
    a++, b++;
  return *a == *b;
}

static uintptr_t find_rebind_actor(uint64_t id, const char *pack)
{
  if (id)
    return actor_find_instance(id);
  if (!pack || !pack[0])
    return 0;
  actor_near_t near_list[16];
  int n = actors_near(15.0f, near_list, 16);
  for (int i = 0; i < n; i++) {
    const char *p = actor_pack_name(near_list[i].actor);
    if (p && str_eq(p, pack))
      return near_list[i].actor;
  }
  return 0;
}

static float per_frame(void)
{
  float sum = 0;
  for (int i = 0; i < n_rate; i++)
    sum += rate_of[i];
  return n_rate >= 4 && sum > 0 ? sum / (float)n_rate : 0;
}

void drownview_watch(uintptr_t actor)
{
  if (actor == watched && (!actor || watched_rebind == 0))
    return;
  watched = actor;
  watched_id = 0;
  watched_pack[0] = 0;
  watched_rebind = 0;
  drown_locked = false, drown_lock_index = -1;
  reset_watch_history(actor);
  if (actor) {
    actor_instance_id(actor, &watched_id);
    const char *pack = actor_pack_name(actor);
    if (pack && pack[0])
      snprintf(watched_pack, sizeof(watched_pack), "%s", pack);
    log_printf("drown watch: %#lx (id %#lx)", (unsigned long)actor, (unsigned long)watched_id);
  }
}

uintptr_t drownview_watched(void) { return watched; }

bool drownview_is_locked(void) { return drown_locked; }

bool drownview_lock_set(bool on)
{
  if (!on) {
    drown_locked = false;
    drown_lock_index = -1;
    return true;
  }
  info_t *in = watched ? info_of(watched) : 0;
  if (!in || in->kind == DV_NONE)
    return false;
  uintptr_t unit = in->kind == DV_HORSE ? in->back_unit : in->unit;
  drown_locked = true;
  drown_lock_index = -1;
  if (active >= 0 && active < in->n_counters && counter_ok(&in->counters[active], unit)) {
    const counter_t *c = &in->counters[active];
    drown_lock_index = c->index;
    memcpy(&drown_lock_value, (const void *)(c->node + FRAME_COUNT_NOW), 4);
  }
  return true;
}

bool drown_logged; /* remote's forcedrown: log each stage the drowning steps through */

static void log_look_turn(uintptr_t actor); /* (below, with the blackboard reader it needs) */

static void watch_step(void)
{
  info_t *in = info_of(watched);
  if (!in || in->kind == DV_NONE)
    return;
  uintptr_t unit = in->kind == DV_HORSE ? in->back_unit : in->unit;
  int locked_slot = -1;
  if (drown_locked && drown_lock_index >= 0) {
    for (int i = 0; i < in->n_counters; i++) {
      counter_t *c = &in->counters[i];
      if (c->index == drown_lock_index && counter_ok(c, unit) &&
          sys_mapped(c->node + FRAME_COUNT_NOW, 4, SYS_PERM_R | SYS_PERM_W)) {
        memcpy((void *)(c->node + FRAME_COUNT_NOW), &drown_lock_value, 4);
        c->quiet = 0;
        c->last = drown_lock_value;
        locked_slot = i;
        break;
      }
    }
  }
  int best = -1;
  for (int i = 0; i < in->n_counters; i++) {
    counter_t *c = &in->counters[i];
    if (i == locked_slot) {
      best = i;
      continue;
    }
    float left, len, v;
    if (!counter_read(in, c, &left, &len))
      continue;
    memcpy(&v, (const void *)(c->node + (c->frames ? FRAME_COUNT_NOW : GENERIC_LEFT)), 4);
    bool changed = c->last >= 0 && v != c->last;
    float d = changed ? v - c->last : 0;
    c->delta = d < 0 ? -d : d;
    if (in->kind == DV_CUCCO && c->index == CUCCO_JUMP && changed && (c->quiet > 2 || v < c->last)) {
      jumps++; /* a new jump: started again, or after a pause */
      if (drown_logged) /* (a jump reuses node 77, so this is the only way to see jumps 2 and 3) */
        log_printf("drown: %#lx jump %d of %d, %.0f counts left of its %.0f, frame %u", /* not menu text */
                   (unsigned long)watched, jumps, CUCCO_JUMPS, (double)left, (double)len,
                   (unsigned)frame_counter());
    }
    if (in->kind == DV_CUCCO && c->index == CUCCO_IN_WATER && changed && c->quiet > 2)
      jumps = 0; /* in the water again */
    c->quiet = changed ? 0 : c->quiet + 1;
    c->last = v;
    if (locked_slot < 0 && c->quiet <= 1 && (best < 0 || c->quiet < in->counters[best].quiet))
      best = i;
  }
  /* a jump's air time runs inside the jump: the jump it is */
  if (locked_slot < 0 && best >= 0 && in->kind == DV_CUCCO && in->counters[best].index == CUCCO_JUMP_AIR)
    for (int i = 0; i < in->n_counters; i++)
      if (in->counters[i].index == CUCCO_JUMP && in->counters[i].quiet <= 1)
        best = i;
  if (drown_locked && drown_lock_index < 0 && best >= 0) {
    drown_lock_index = in->counters[best].index;
    drown_lock_value = in->counters[best].last;
  }
  active = best;
  if (best >= 0 && locked_slot < 0 && in->counters[best].delta < 8) { /* (not a counter starting again) */
    rate_of[rate_at] = in->counters[best].delta;
    rate_at = (rate_at + 1) % RATE_FRAMES;
    if (n_rate < RATE_FRAMES)
      n_rate++;
  }
  if (best >= 0)
    last_index = in->counters[best].index, since = 0;
  /* A line to the log as it steps through the drowning: which stage it went into, how much of it is left against
   * its length, and how fast its counter runs (counts a frame). A drown that cycles too quickly is told apart here:
   * a stage that starts part-way through (its length's leftover) or a counter running faster than the game's frame.
   * A stage is its node index, not its slot in the counters array: the game reuses slots for other nodes. */
  static int logged_slot = -1;
  static int logged_node = -1;
  static uintptr_t logged_actor;
  if (drown_logged && watched != logged_actor) { /* (a new animal: its first stage logs even if the node is the same) */
    logged_actor = watched;
    logged_slot = logged_node = -1;
  }
  int node = best >= 0 ? in->counters[best].index : -1;
  if (drown_logged && node != logged_node) {
    /* How much of the stage it just came out of was left: 0 means it ran its time out, more means the game ended it
     * early (look for land ends when the turn it does is done, not when its 120 runs out). */
    if (logged_slot >= 0) {
      float was_left = 0, was_len = 0;
      if (counter_read(in, &in->counters[logged_slot], &was_left, &was_len))
        log_printf("drown: %#lx left node %d with %.0f of %.0f counts, frame %u", /* not menu text */
                   (unsigned long)watched, logged_node, (double)was_left, (double)was_len,
                   (unsigned)frame_counter());
    }
    logged_slot = best;
    logged_node = node;
    char state[40];
    float left = 0, len = 0;
    if (best >= 0 && counter_read(in, &in->counters[best], &left, &len)) {
      drownview_text(DW_STATE, state, sizeof(state));
      log_printf("drown: %#lx %s: node %d, %.0f of %.0f counts left, %.2f a frame, frame %u", /* not menu text */
                 (unsigned long)watched, state, in->counters[best].index, (double)left, (double)len,
                 (double)per_frame(), (unsigned)frame_counter());
      if (in->kind == DV_CUCCO && in->counters[best].index == CUCCO_LOOK)
        log_look_turn(watched);
    } else {
      log_printf("drown: %#lx idle, frame %u", (unsigned long)watched, (unsigned)frame_counter()); /* not menu text */
    }
  }
  else if (since < 100000)
    since++;
}

/* a counter's frames left by its node index (whole: its length instead), or fallback (one not found, not run) */
static float left_of(const info_t *in, int index, float fallback, bool whole)
{
  for (int i = 0; i < in->n_counters; i++)
    if (in->counters[i].index == index) {
      float left, len;
      if (!counter_read(in, &in->counters[i], &left, &len))
        break;
      if (whole)
        return len > 0 ? len : fallback;
      return left;
    }
  return fallback;
}

/* where it is: drowning before the fade, fading out, faded (hidden until it's put back), back, out on its own */
enum { ST_NONE, ST_DROWNING, ST_FADING, ST_GONE, ST_FINDING, ST_BACK, ST_OUT };

static int stage(const info_t *in, int index, bool running, float sunk)
{
  switch (in->kind) {
    case DV_CUCCO:
      if (running && (index == CUCCO_IN_WATER || index == CUCCO_LOOK || index == CUCCO_JUMP || index == CUCCO_JUMP_AIR))
        return ST_DROWNING;
      if (running && index == CUCCO_SINK)
        return sunk < CUCCO_FADE_LEN ? ST_FADING : ST_GONE;
      if ((index == CUCCO_SINK || index == CUCCO_FADE_IN || index == CUCCO_LAND) && since < SHOW_BACK)
        return ST_BACK;
      if ((index == CUCCO_JUMP || index == CUCCO_JUMP_AIR) && since < SHOW_BACK)
        return ST_OUT;
      return ST_NONE;
    case DV_DOG:
      if (running && index == DOG_SINK)
        return ST_DROWNING;
      return index == DOG_SINK && since < SHOW_BACK ? ST_BACK : ST_NONE;
    default: /* a horse: struggling, its fade out (HORSE_FADE_OUT's count), hidden (HORSE_GONE's) */
      if (running && index == HORSE_STRUGGLE)
        return ST_DROWNING;
      if (running && index == HORSE_FADE_OUT)
        return ST_FADING;
      if (running && index == HORSE_GONE)
        return ST_GONE;
      if (index == HORSE_GONE && since < FINDING) /* its count done: the safe spot being found */
        return ST_FINDING;
      if ((index == HORSE_FADE_IN || index == HORSE_GONE) && since < FINDING + SHOW_BACK)
        return ST_BACK;
      return ST_NONE;
  }
}

/* A node class names itself in the vtable's last slots (`SelectorGenericLoopChildSwitcher` and the like): slot 62
 * returns the name's string. Read it without calling the game: the getter is `adrp x0, page; add x0, x0, #off; ret`,
 * so its two immediates give the string's address outright. False when the code isn't that shape. */
static bool node_name(uintptr_t vtable, char *buf, int len)
{
  uintptr_t fn = sys_ptr(vtable + 0x1f0);
  if (fn < z64hd_main || !sys_mapped(fn, 16, SYS_PERM_X | SYS_PERM_R))
    return false;
  const uint32_t *code = (const uint32_t *)fn;
  uintptr_t page = 0, addr = 0;
  for (int i = 0; i < 4; i++) {
    uint32_t ins = code[i];
    if ((ins & 0x9f000000u) == 0x90000000u) { /* adrp xD, page */
      int64_t imm = ((int64_t)(ins >> 5 & 0x7ffff) << 2) | (ins >> 29 & 3);
      if (imm & (1 << 20))
        imm |= ~((int64_t)1 << 21);
      page = ((uintptr_t)code + i * 4) & ~(uintptr_t)0xfff;
      page += (uintptr_t)(imm << 12);
    } else if (page && (ins & 0xff800000u) == 0x91000000u) { /* add xD, xD, #imm12 */
      addr = page + (ins >> 10 & 0xfff);
      break;
    } else if (page && ins == 0xd65f03c0u) { /* ret (nothing added: the page's own start) */
      addr = page;
      break;
    }
  }
  if (!addr || !sys_mapped(addr, 1, SYS_PERM_R))
    return false;
  const char *str = (const char *)addr;
  int i = 0;
  for (; i < len - 1 && i < 48; i++) {
    char c = str[i];
    if (c < ' ' || c > '~')
      break;
    buf[i] = c;
  }
  buf[i] = 0;
  return i > 0;
}

/* The module's nodes, made just after its unit: a word whose [node + NODE_UNIT] is the unit and whose first word is a
 * class vtable in main. */
static int collect_nodes(uintptr_t unit, uintptr_t *out, int max)
{
  int n = 0;
  size_t span = NODE_SPAN;
  while (span >= 0x1000 && !sys_mapped(unit, span, SYS_PERM_R))
    span /= 2;
  for (uintptr_t w = unit; span >= 0x1000 && w < unit + span && n < max; w += 8) {
    if (!sys_mapped(w, 0x60, SYS_PERM_R) || sys_ptr(w + NODE_UNIT) != unit)
      continue;
    uintptr_t vt = sys_ptr(w);
    if (vt < z64hd_main || vt > z64hd_main + 0x8000000)
      continue;
    bool seen = false;
    for (int j = 0; j < n && !seen; j++)
      seen = out[j] == w;
    if (!seen)
      out[n++] = w;
  }
  return n;
}

/* The state a drown leaves behind: a module's nodes keep their flags (+0x18), the two words a child leaves at +0x20
 * once it has run, and its state byte (+0x58). A second drown on the same cucco then walks through its stages at once
 * (look for land in 2 frames instead of its 120). The first drown of an actor in this session is the reference: that
 * state is kept here and put back before each later one, so every drown runs the way the first (and the console's)
 * does. */
#define FRESH_ACTORS 8
#define FRESH_NODES 64
typedef struct {
  uintptr_t actor, unit;
  int n;
  struct {
    uintptr_t node;
    uint32_t flags;  /* +0x18 */
    uint64_t done;   /* +0x20 */
    uint8_t state;   /* +0x58 */
  } nodes[FRESH_NODES];
} fresh_t;
static fresh_t fresh[FRESH_ACTORS];

void drownview_fresh_state(uintptr_t actor)
{
  int kind = DV_NONE;
  uintptr_t def = 0, back = 0;
  uintptr_t ctrl = actor ? find_ctrl(actor, &kind, &def, &back) : 0;
  uintptr_t unit = ctrl ? unit_of(ctrl, def) : 0;
  if (!unit)
    return;
  uintptr_t nodes[FRESH_NODES];
  int n = collect_nodes(unit, nodes, FRESH_NODES);
  fresh_t *keep = 0;
  for (int i = 0; i < FRESH_ACTORS && !keep; i++)
    if (fresh[i].actor == actor && fresh[i].unit == unit)
      keep = &fresh[i];
  if (!keep) { /* (the first drown of this actor: record what its nodes look like now) */
    for (int i = 0; i < FRESH_ACTORS && !keep; i++)
      if (!fresh[i].actor)
        keep = &fresh[i];
    if (!keep)
      return;
    keep->actor = actor, keep->unit = unit, keep->n = 0;
    for (int i = 0; i < n && keep->n < FRESH_NODES; i++) {
      uintptr_t node = nodes[i];
      if (!sys_mapped(node, 0x60, SYS_PERM_R))
        continue;
      int k = keep->n++;
      keep->nodes[k].node = node;
      keep->nodes[k].flags = *(const uint32_t *)(node + 0x18);
      keep->nodes[k].done = *(const uint64_t *)(node + 0x20);
      keep->nodes[k].state = *(const uint8_t *)(node + 0x58);
    }
    log_printf("drown: %#lx: its nodes' state kept as the drowns' reference (%d nodes)", /* not menu text */
               (unsigned long)actor, keep->n);
    return;
  }
  int put = 0;
  for (int i = 0; i < keep->n; i++) { /* (put the reference state back) */
    uintptr_t node = keep->nodes[i].node;
    if (!sys_mapped(node, 0x60, SYS_PERM_R | SYS_PERM_W))
      continue;
    *(uint32_t *)(node + 0x18) = keep->nodes[i].flags;
    *(uint64_t *)(node + 0x20) = keep->nodes[i].done;
    *(uint8_t *)(node + 0x58) = keep->nodes[i].state;
    put++;
  }
  log_printf("drown: %#lx: its nodes' state put back to the reference one (%d of %d nodes)", /* not menu text */
             (unsigned long)actor, put, keep->n);
}

/* the module's nodes, which ones and what they hold: node index, vtable (as an offset from main) and fields, then,
 * for the one asked for, every word of it and which of its words point at another node (its transitions). A node is a
 * word whose [node + NODE_UNIT] is the unit. Read-only: for finding what a stage of the drowning checks. */
void drownview_nodes(uintptr_t actor, int want)
{
  int kind = DV_NONE;
  uintptr_t def = 0, back = 0;
  uintptr_t ctrl = find_ctrl(actor, &kind, &def, &back);
  uintptr_t unit = ctrl ? unit_of(ctrl, def) : 0;
  if (!unit) {
    log_printf("drownnodes: %#lx: no drowning module to read", (unsigned long)actor); /* not menu text */
    return;
  }
  uintptr_t nodes[64];
  int n = collect_nodes(unit, nodes, 64);
  log_printf("drownnodes: %#lx: unit %#lx, %d nodes; counter classes +%#lx (frames) and +%#lx (generic)", /* not */
             (unsigned long)actor, (unsigned long)unit, n,
             z64hd_game ? (unsigned long)z64hd_game->frame_counter_node_vtable : 0ul,
             z64hd_game ? (unsigned long)z64hd_game->generic_counter_node_vtable : 0ul);
  for (int i = 0; i < n; i++) {
    const uintptr_t node = nodes[i];
    const uint16_t index = *(const uint16_t *)(node + NODE_INDEX);
    char name[48] = "";
    bool named = node_name(sys_ptr(node), name, sizeof(name));
    log_printf("drownnodes:  node %u %#lx vt +%#lx, +0x18 %#x, +0x1E %u, +0x58 %u, +0x20 %.2f, %s", /* not menu text */
               (unsigned)index, (unsigned long)node, (unsigned long)(sys_ptr(node) - z64hd_main),
               (unsigned)*(const uint32_t *)(node + 0x18), (unsigned)*(const uint8_t *)(node + 0x1E),
               (unsigned)*(const uint8_t *)(node + 0x58), (double)*(const float *)(node + 0x20),
               named ? name : "?");
  }
  for (int i = 0; i < n; i++) {
    const uintptr_t node = nodes[i];
    if (*(const uint16_t *)(node + NODE_INDEX) != want)
      continue;
    for (int k = 0; k < 0x60; k += 8) {
      uintptr_t v = sys_ptr(node + k);
      int to = -1;
      for (int j = 0; j < n; j++)
        if (nodes[j] == v)
          to = (int)*(const uint16_t *)(nodes[j] + NODE_INDEX);
      if (to >= 0)
        log_printf("drownnodes:  node %u +0x%02x %#018lx -> node %d", (unsigned)want, (unsigned)k, /* not menu text */
                   (unsigned long)v, to);
      else if (sys_mapped(v, 0x40, SYS_PERM_R)) { /* (an object it points at: its class, so the code that decides it) */
        uintptr_t vt = sys_ptr(v);
        log_printf("drownnodes:  node %u +0x%02x %#018lx -> %#lx vt +%#lx, %#018lx %#018lx", (unsigned)want, /* not */
                   (unsigned)k, (unsigned long)v, (unsigned long)v,
                   vt >= z64hd_main ? (unsigned long)(vt - z64hd_main) : (unsigned long)vt,
                   (unsigned long)sys_ptr(v + 8), (unsigned long)sys_ptr(v + 0x10));
      } else
        log_printf("drownnodes:  node %u +0x%02x %#018lx", (unsigned)want, (unsigned)k, (unsigned long)v); /* not */
    }
  }
}

/* the watched cucco's frames until it's put back, as the respawn watch counts them, while it's fading out or hidden
 * (the teleport comes when it's put back); -1 otherwise, or for another actor (trail.c's) */
float drownview_cucco_respawn_in(uintptr_t actor)
{
  info_t *in = actor && actor == watched ? info_of(watched) : 0;
  if (!in || in->kind != DV_CUCCO)
    return -1;
  int index = active >= 0 ? in->counters[active].index : last_index;
  bool running = active >= 0 || (last_index >= 0 && since <= HANDOVER);
  float rate = per_frame(), scale = rate > 0 ? 1 / rate : 1;
  float counts = running ? left_of(in, index, 0, false) : 0;
  float sunk = index == CUCCO_SINK ? left_of(in, CUCCO_SINK, CUCCO_SINK_LEN, true) - counts : 0;
  int st = stage(in, index, running, sunk);
  return st == ST_FADING || st == ST_GONE ? counts * scale : -1;
}

void drownview_text(int which, char *buf, int len)
{
  info_t *in = watched ? info_of(watched) : 0;
  if (!in || in->kind == DV_NONE) {
    snprintf(buf, len, "-");
    return;
  }
  int index = active >= 0 ? in->counters[active].index : last_index;
  /* (the next counter starts a frame or two after one ends: the one that ended still counts meanwhile) */
  bool running = active >= 0 || (last_index >= 0 && since <= HANDOVER);
  float rate = per_frame(), scale = rate > 0 ? 1 / rate : 1; /* the game's counts to frames */
  float counts = running ? left_of(in, index, 0, false) : 0, left = counts * scale;
  float sunk = in->kind == DV_CUCCO && index == CUCCO_SINK ? left_of(in, CUCCO_SINK, CUCCO_SINK_LEN, true) - counts : 0;
  int st = stage(in, index, running, sunk);
  if (which == DW_STATE) {
    if (st == ST_DROWNING && in->kind == DV_CUCCO && index == CUCCO_IN_WATER)
      snprintf(buf, len, "%s", T("in the water"));
    else if (st == ST_DROWNING && in->kind == DV_CUCCO && index == CUCCO_LOOK)
      snprintf(buf, len, "%s", T("looking for land"));
    else if (st == ST_DROWNING && in->kind == DV_CUCCO)
      snprintf(buf, len, TF("jump %d of %d"), jumps < 1 ? 1 : jumps > CUCCO_JUMPS ? CUCCO_JUMPS : jumps, CUCCO_JUMPS);
    else {
      static const char *const words[] = { [ST_NONE] = "idle", [ST_DROWNING] = "drowning", [ST_FADING] = "fading out",
                                           [ST_GONE] = "hidden", [ST_FINDING] = "finding a safe spot",
                                           [ST_BACK] = "respawned", [ST_OUT] = "jumped out" };
      snprintf(buf, len, "%s", T(words[st]));
    }
    return;
  }
  if (st == ST_NONE || st == ST_OUT) {
    snprintf(buf, len, "-");
    return;
  }
  if (st == ST_BACK) {
    snprintf(buf, len, "0");
    return;
  }
  float out_len =
      (in->kind == DV_CUCCO ? CUCCO_FADE_LEN : left_of(in, HORSE_FADE_OUT, HORSE_FADE_OUT_LEN, true)) * scale;
  float gone_len = left_of(in, HORSE_GONE, HORSE_GONE_LEN, true) * scale;
  float fade_left = 0, back = -1; /* frames left of the fade out; until it's put back (-1 not known yet) */
  if (in->kind == DV_DOG)
    back = left;
  else if (in->kind == DV_CUCCO) {
    if (st == ST_FADING || st == ST_GONE)
      back = left, fade_left = (CUCCO_FADE_LEN - sunk) * scale;
  } else if (st == ST_DROWNING)
    back = left + out_len + gone_len;
  else if (st == ST_FADING)
    back = left + gone_len, fade_left = left;
  else if (st == ST_GONE)
    back = left;
  switch (which) {
    case DW_DROWN: /* until it starts to fade out (a cucco: what's left of its step; its jumps can't be known) */
      if (st != ST_DROWNING)
        snprintf(buf, len, "0");
      else if (in->kind == DV_CUCCO && index != CUCCO_IN_WATER && index != CUCCO_LOOK)
        snprintf(buf, len, "-");
      else
        snprintf(buf, len, "%.0f", (double)left);
      break;
    case DW_FADE: /* the fade out: its length before it, what's left of it during it */
      if (in->kind == DV_DOG)
        snprintf(buf, len, "%s", T("no fade"));
      else if (st == ST_DROWNING)
        snprintf(buf, len, "%.0f", (double)out_len);
      else if (st == ST_FADING)
        snprintf(buf, len, "%.0f", (double)(fade_left > 0 ? fade_left : 0));
      else
        snprintf(buf, len, "0");
      break;
    default: /* until it's put back */
      if (st == ST_FINDING)
        snprintf(buf, len, "%s", T("finding a safe spot"));
      else if (back < 0)
        snprintf(buf, len, TF("%.0f after its jumps"), (double)(CUCCO_SINK_LEN * scale));
      else
        snprintf(buf, len, "%.0f", (double)back);
      break;
  }
}

bool drownview_address(uintptr_t *addr, int *mw_type)
{
  info_t *in = watched ? info_of(watched) : 0;
  if (!in || in->kind == DV_NONE)
    return false;
  uintptr_t unit = in->kind == DV_HORSE ? in->back_unit : in->unit;
  if (active >= 0 && active < in->n_counters && counter_ok(&in->counters[active], unit)) {
    *addr = in->counters[active].node + FRAME_COUNT_NOW;
    *mw_type = MW_F32;
    return true;
  }
  for (int i = 0; i < in->n_counters; i++) {
    if (last_index >= 0 && in->counters[i].index == last_index && counter_ok(&in->counters[i], unit)) {
      *addr = in->counters[i].node + FRAME_COUNT_NOW;
      *mw_type = MW_F32;
      return true;
    }
  }
  for (int i = 0; i < in->n_counters; i++) {
    if (counter_ok(&in->counters[i], unit)) {
      *addr = in->counters[i].node + FRAME_COUNT_NOW;
      *mw_type = MW_F32;
      return true;
    }
  }
  if (unit) {
    *addr = unit;
    *mw_type = MW_X64;
    return true;
  }
  return false;
}

/* --- where it comes back --------------------------------------------------------------------------------------- */

#define ACTOR_HOME 0x2EC        /* its home position (QueryActorGetHomePosition), unless +0x519 bit 1 says ... */
#define ACTOR_HOME_FLAGS 0x519  /* ... it's [[[comps+0x50]+0x20]+0x180]+0x10 */
#define BB_VEC3_COUNT 0x200     /* the actor blackboard's Vec3f names: count, names (char *), values (12 bytes) */
#define BB_VEC3_NAMES 0x208
#define BB_VEC3_VALUES 0x218

static bool finite3(const float p[3])
{
  for (int i = 0; i < 3; i++)
    if (!(p[i] == p[i]) || p[i] > 1e6f || p[i] < -1e6f)
      return false;
  return true;
}

static bool home_of(uintptr_t actor, float out[3])
{
  uintptr_t at = actor + ACTOR_HOME;
  if (*(const uint8_t *)(actor + ACTOR_HOME_FLAGS) & 2) {
    uintptr_t comps = sys_ptr(actor + 0x270);
    uintptr_t phys = comps && !(comps & 7) ? sys_ptr(comps + 0x50) : 0;
    uintptr_t a = phys && !(phys & 7) && sys_mapped(phys, 0x28, SYS_PERM_R) ? sys_ptr(phys + 0x20) : 0;
    uintptr_t b = a && !(a & 7) && sys_mapped(a, 0x188, SYS_PERM_R) ? sys_ptr(a + 0x180) : 0;
    if (b && !(b & 7) && sys_mapped(b + 0x10, 12, SYS_PERM_R))
      at = b + 0x10;
  }
  memcpy(out, (const void *)at, 12);
  return finite3(out);
}

/* where a Vec3f of the actor's blackboard is kept, by name ("WarpPos"), or 0 */
static uintptr_t blackboard_vec3_at(uintptr_t actor, const char *name)
{
  uintptr_t comps = sys_ptr(actor + 0x270);
  uintptr_t first = comps && !(comps & 7) ? sys_ptr(comps) : 0;
  uintptr_t bb = first && !(first & 7) && sys_mapped(first, 0x18, SYS_PERM_R) ? sys_ptr(first + 0x10) : 0;
  uint32_t n = 0;
  if (!bb || (bb & 7) || !sys_mapped(bb, BB_VEC3_VALUES + 8, SYS_PERM_R) || !sys_read32(bb + BB_VEC3_COUNT, &n) ||
      !n || n > 64)
    return 0;
  uintptr_t names = sys_ptr(bb + BB_VEC3_NAMES), values = sys_ptr(bb + BB_VEC3_VALUES);
  if (!names || (names & 7) || !values || !sys_mapped(names, n * 8, SYS_PERM_R) ||
      !sys_mapped(values, n * 12, SYS_PERM_R))
    return 0;
  size_t len = strlen(name) + 1;
  for (uint32_t i = 0; i < n; i++) {
    uintptr_t s = sys_ptr(names + 8 * i);
    if (s && sys_mapped(s, len, SYS_PERM_R) && !memcmp((const void *)s, name, len))
      return values + 12 * i;
  }
  return 0;
}

/* a Vec3f of the actor's blackboard by name ("WarpPos") */
static bool blackboard_vec3(uintptr_t actor, const char *name, float out[3])
{
  uintptr_t at = blackboard_vec3_at(actor, name);
  if (!at)
    return false;
  memcpy(out, (const void *)at, 12);
  return finite3(out);
}

/* How far a cucco must turn at the start of a drown's looking for land: the actor's forward against WarpPos minus its
 * own position, y ignored (the engine's ExecuteASSetDirectionAngleToTarget, FUN_026209d0: atan2 of the cross and the
 * dot, negated when delta.x * f.z < f.x * delta.z). Logged with that stage so the turn's speed shows in the frames. */
static void log_look_turn(uintptr_t actor)
{
  actor_read_t ar;
  float warp[3];
  if (!actor_read(actor, &ar) || !blackboard_vec3(actor, "WarpPos", warp))
    return;
  const volatile float *m = (const volatile float *)(actor + 0x328); /* its 3 by 4 rotation matrix */
  float fx = m[2], fz = m[10];                                      /* its forward: the matrix's z column */
  float dx = warp[0] - ar.pos[0], dz = warp[2] - ar.pos[2];
  if ((fx == 0 && fz == 0) || (dx == 0 && dz == 0))
    return;
  /* (atan2 of the cross and the dot is the same with both vectors normalized, which is all the game's are used for) */
  float dot = fx * dx + fz * dz, cross = fz * dx - fx * dz;
  float turn = atan2f(cross < 0 ? -cross : cross, dot) * 57.29578f;
  if (dx * fz < fx * dz)
    turn = -turn;
  log_printf("drown: %#lx looking for land: turn %.1f from %.2f %.2f %.2f to WarpPos %.2f %.2f %.2f", /* not */
             (unsigned long)actor, (double)turn, (double)ar.pos[0], (double)ar.pos[1], (double)ar.pos[2],
             (double)warp[0], (double)warp[1], (double)warp[2]);
}


bool drownview_set_warp(uintptr_t actor, const float p[3])
{
  if (drownview_kind(actor) != DV_CUCCO)
    return false;
  uintptr_t at = blackboard_vec3_at(actor, "WarpPos");
  if (!at || !sys_mapped(at, 12, SYS_PERM_R | SYS_PERM_W))
    return false;
  memcpy((void *)at, p, 12);
  return true;
}

/* a horse's last landing (QueryRidableGetLastLandingMtx): its ridable [comps+0x3A0], whose [+0x78] gives a matrix
 * (3 rows of 4) at +0xC through its slot 4 (add x0, x0, #0xc; ret: checked); NaN there: none yet */
static bool last_landing(uintptr_t actor, float out[3])
{
  uintptr_t comps = sys_ptr(actor + 0x270);
  uintptr_t rid = comps && !(comps & 7) && sys_mapped(comps, 0x3A8, SYS_PERM_R) ? sys_ptr(comps + 0x3A0) : 0;
  uintptr_t land = rid && !(rid & 7) && sys_mapped(rid, 0x80, SYS_PERM_R) ? sys_ptr(rid + 0x78) : 0;
  if (!land || (land & 7) || !sys_mapped(land, 0x3C, SYS_PERM_R))
    return false;
  uintptr_t vt = sys_ptr(land), get = vt && sys_mapped(vt, 0x28, SYS_PERM_R) ? sys_ptr(vt + 0x20) : 0;
  if (!get || !sys_mapped(get, 8, SYS_PERM_R) || *(const uint32_t *)get != 0x91003000u ||
      *(const uint32_t *)(get + 4) != 0xD65F03C0u)
    return false;
  const float *m = (const float *)(land + 0xC);
  if (!(m[0] == m[0]))
    return false;
  out[0] = m[3], out[1] = m[7], out[2] = m[11];
  return finite3(out);
}

int drownview_respawn(uintptr_t actor, float out[3])
{
  switch (drownview_kind(actor)) {
    case DV_CUCCO: /* its WarpPos, where it last landed safely (put on the navmesh near it), else home */
      if (blackboard_vec3(actor, "WarpPos", out) && (out[0] != 0 || out[1] != 0 || out[2] != 0))
        return DV_AT_WARP;
      return home_of(actor, out) ? DV_AT_HOME : DV_AT_NONE;
    case DV_DOG:
      return home_of(actor, out) ? DV_AT_HOME : DV_AT_NONE;
    case DV_HORSE:
      return last_landing(actor, out) ? DV_AT_LANDING : DV_AT_SAFE_SPOT;
    default:
      return DV_AT_NONE;
  }
}

/* each actor's own switch: its respawn point drawn */
#define SHOWN_MAX 8
typedef struct {
  uintptr_t actor;
  uint64_t id;
  char pack[64];
  int rebind;
} shown_entry_t;
static shown_entry_t shown[SHOWN_MAX];
static int n_shown;

bool drownview_own(uintptr_t actor)
{
  for (int i = 0; actor && i < n_shown; i++)
    if (shown[i].actor == actor)
      return true;
  return false;
}

void drownview_toggle(uintptr_t actor)
{
  for (int i = 0; i < n_shown; i++)
    if (shown[i].actor == actor) {
      shown[i] = shown[--n_shown];
      log_printf("respawn point: %#lx off", (unsigned long)actor);
      return;
    }
  if (n_shown == SHOWN_MAX)
    memmove(&shown[0], &shown[1], sizeof(shown[0]) * --n_shown);
  shown_entry_t *e = &shown[n_shown++];
  *e = (shown_entry_t){ .actor = actor };
  actor_instance_id(actor, &e->id);
  const char *pack = actor_pack_name(actor);
  if (pack && pack[0])
    snprintf(e->pack, sizeof(e->pack), "%s", pack);
  float p[3] = { 0, 0, 0 };
  int at = drownview_respawn(actor, p);
  log_printf("respawn point: %#lx on (%d: %.2f %.2f %.2f)", (unsigned long)actor, at, (double)p[0], (double)p[1],
             (double)p[2]);
  if (at == DV_AT_SAFE_SPOT)
    gfx_notice(T("it hasn't landed anywhere yet: it comes back on the nearest safe spot"));
}

bool drownview_active(void)
{
  for (int i = 0; i < n_shown; i++)
    if (shown[i].actor)
      return true;
  return false;
}

bool drownview_force_available(void)
{
  return z64hd_game && z64hd_game->drown_check && z64hd_game->drown_slot;
}

static int32_t force_left; /* frames the forced drowning still lasts */

void drownview_force(uintptr_t actor, int32_t frames)
{
  if (!drownview_force_available())
    return;
  if (!actor || frames < 1)
    actor = 0, frames = 0;
  *(volatile uint64_t *)MAIN(z64hd_game->drown_slot) = actor;
  force_left = frames;
}

int32_t drownview_force_left(void) { return force_left; }

void drownview_frame(void)
{
  now++;
  if (force_left > 0 && --force_left == 0)
    drownview_force(0, 0); /* its frames are over */
  static bool was_loading;
  bool loading = memfile_loading();
  bool in_load = loading || was_loading;
  actor_read_t a;
  bool watched_running = false;
  if (watched) {
    if (!actor_read(watched, &a) || a.state >= 7u) {
      if (in_load && (watched_id || watched_pack[0])) {
        watched = 0;
        watched_rebind = REBIND_FRAMES;
        reset_watch_history(0);
      } else {
        drownview_watch(0);
        remove_drown_watches();
      }
    } else {
      watched_running = a.running;
      if (was_loading && !loading)
        reset_watch_history(watched);
    }
  } else if (watched_id || watched_pack[0]) {
    if (!has_drown_watches()) {
      watched_id = 0;
      watched_pack[0] = 0;
      watched_rebind = 0;
    } else if (!loading) {
      uintptr_t found = find_rebind_actor(watched_id, watched_pack);
      if (found && drownview_kind(found) != DV_NONE) {
        watched = found;
        watched_rebind = 0;
        watched_running = true;
        reset_watch_history(found);
        log_printf("drown watch: rebound %#lx (id %#lx)", (unsigned long)found, (unsigned long)watched_id);
      } else if (--watched_rebind <= 0) {
        watched_id = 0;
        watched_pack[0] = 0;
        watched_rebind = 0;
        remove_drown_watches();
      }
    }
  }
  for (int i = 0; i < n_shown; i++) {
    if (shown[i].actor) {
      if (!actor_read(shown[i].actor, &a) || a.state >= 7u) {
        if (in_load && (shown[i].id || shown[i].pack[0])) {
          shown[i].actor = 0;
          shown[i].rebind = REBIND_FRAMES;
        } else {
          shown[i--] = shown[--n_shown];
        }
      }
    } else if (!loading) {
      uintptr_t found = find_rebind_actor(shown[i].id, shown[i].pack);
      if (found && drownview_kind(found) != DV_NONE) {
        shown[i].actor = found;
        shown[i].rebind = 0;
        log_printf("respawn point: rebound %#lx (id %#lx)", (unsigned long)found, (unsigned long)shown[i].id);
      } else if (--shown[i].rebind <= 0) {
        shown[i--] = shown[--n_shown];
      }
    }
  }
  was_loading = loading;
  static uint32_t last_frame;
  uint32_t frame = z64hd_game ? frame_counter() : 0;
  if (watched && watched_running && frame != last_frame) /* only frames the game ran (frame advance holds it, the pause screen...) */
    watch_step();
  last_frame = frame;
}

/* the respawn points: a ring on the ground with a beam, and a line to the actor while it's away from it */
#define RING_RADIUS 0.5f
#define RING_SEGMENTS 16
#define BEAM_HEIGHT 2.0f
#define BEAM_WIDTH 0.04f

static int n_out, max_out;
static float (*out_ends)[2][3];
static uint8_t *out_colours;

static void line(const float a[3], const float b[3])
{
  if (n_out >= max_out)
    return;
  memcpy(out_ends[n_out][0], a, sizeof(float) * 3);
  memcpy(out_ends[n_out][1], b, sizeof(float) * 3);
  out_colours[n_out++] = AW_RESPAWN;
}

int drownview_lines(float ends[][2][3], uint8_t colours[], int max)
{
  out_ends = ends, out_colours = colours, n_out = 0, max_out = max;
  for (int s = 0; s < n_shown; s++) {
    if (!shown[s].actor)
      continue;
    float p[3];
    int at = drownview_respawn(shown[s].actor, p);
    if (at == DV_AT_NONE || at == DV_AT_SAFE_SPOT)
      continue;
    float prev[3], q[3];
    for (int i = 0; i <= RING_SEGMENTS; i++) {
      float ang = (float)i * (2 * PI / RING_SEGMENTS);
      q[0] = p[0] + sinf(ang) * RING_RADIUS, q[1] = p[1] + 0.03f, q[2] = p[2] + cosf(ang) * RING_RADIUS;
      if (i)
        line(prev, q);
      memcpy(prev, q, sizeof(prev));
    }
    for (int i = 0; i < 3; i++) {
      float ang = (float)i * (2 * PI / 3);
      float bottom[3] = { p[0] + sinf(ang) * BEAM_WIDTH, p[1], p[2] + cosf(ang) * BEAM_WIDTH };
      float top[3] = { bottom[0], p[1] + BEAM_HEIGHT, bottom[2] };
      line(bottom, top);
    }
    actor_read_t a;
    if (actor_read(shown[s].actor, &a)) {
      float dx = a.pos[0] - p[0], dy = a.pos[1] - p[1], dz = a.pos[2] - p[2];
      if (dx * dx + dy * dy + dz * dz > 1.0f) {
        float top[3] = { p[0], p[1] + BEAM_HEIGHT, p[2] };
        line(top, a.pos);
      }
    }
  }
  return n_out;
}

/* --- debugging: an actor's drowning module, counters and respawn point, to the log (remote "aidump") ------------ */

void drownview_dump(uintptr_t actor)
{
  info_t *in = info_of(actor);
  float home[3] = { 0, 0, 0 }, warp[3] = { 0, 0, 0 }, p[3] = { 0, 0, 0 };
  home_of(actor, home);
  bool has_warp = blackboard_vec3(actor, "WarpPos", warp);
  int at = drownview_respawn(actor, p);
  uintptr_t comps = sys_ptr(actor + 0x270), as = comps ? sys_ptr(comps + 0x40) : 0;
  log_printf("aidump: %#lx: the AS component %#lx of class +%#lx (its slot 0x80 turns the actor)", /* not menu text */
             (unsigned long)actor, (unsigned long)as,
             (unsigned long)(as && sys_ptr(as) >= z64hd_main ? sys_ptr(as) - z64hd_main : 0));
  log_printf("aidump: %#lx: kind %d, ctrl %#lx, unit %#lx, back %#lx, %d counters; home %.2f %.2f %.2f, WarpPos %s "
             "%.2f %.2f %.2f, respawn %d at %.2f %.2f %.2f", /* not menu text */
             (unsigned long)actor, in ? in->kind : -1, (unsigned long)(in ? in->ctrl : 0),
             (unsigned long)(in ? in->unit : 0), (unsigned long)(in ? in->back_unit : 0), in ? in->n_counters : 0,
             (double)home[0], (double)home[1], (double)home[2], has_warp ? "yes" : "no", (double)warp[0],
             (double)warp[1], (double)warp[2], at, (double)p[0], (double)p[1], (double)p[2]);
  if (!in || in->kind == DV_NONE)
    return;
  for (int i = 0; i < in->n_counters; i++) {
    float left = -1, len = -1;
    counter_read(in, &in->counters[i], &left, &len);
    const char *what = in->counters[i].frames ? "frame counter" : "generic counter"; /* not menu text */
    log_printf("aidump:  counter node %u (%s) %#lx: %.1f left of %.1f", (unsigned)in->counters[i].index, what,
               (unsigned long)in->counters[i].node, (double)left, (double)len);
  }
}
