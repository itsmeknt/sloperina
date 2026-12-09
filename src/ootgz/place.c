/* Putting Link on a spot: one implementation of the game's own path (place.h), shared by remote control's `place` verb
 * and by the watch log's "put Link back", so the two can't drift from what the clients proved against the game. */
#include "place.h"

#include <stdio.h>

#include "levitate.h" /* link_record_status */
#include "position.h" /* position_set, position_load, position_busy */
#include "sys.h"      /* log_printf */
#include "watches.h"  /* watches_facing_degrees: the facing the clients compare */

/* the spot into position.c's record, as one place of the verb */
static void place_write(const place_job_t *p)
{
  position_set(p->x, p->y, p->z, p->facing);
  position_load();
}

void place_begin(place_job_t *p, double x, double y, double z, double facing)
{
  p->active = true;
  p->ok = false;
  p->x = x, p->y = y, p->z = z, p->facing = facing;
  p->frames = 0;
  place_write(p);
}

bool place_step(place_job_t *p)
{
  if (!p->active)
    return true;
  p->frames++;
  vec3f_t now = { 0 };
  if (link_drawn_pos(&now)) {
    float dx = now.x - (float)p->x, dz = now.z - (float)p->z;
    if ((double)(dx * dx + dz * dz) <= PLACE_NEAR_ENOUGH * PLACE_NEAR_ENOUGH && !position_busy()) {
      p->active = false;
      p->ok = true;
      return true;
    }
  }
  if (p->frames >= PLACE_MAX) {
    p->active = false; /* the caller reports it: the verb in its out.txt, the row in place_until_text */
    return true;
  }
  if (p->frames % PLACE_RETRY == 0 && link_record_status() == REC_READY)
    place_write(p); /* load position's first use after a map load may only find his record */
  return false;
}

bool place_spot(vec3f_t *pos, float *facing)
{
  return link_drawn_pos(pos) && watches_facing_degrees(facing);
}

bool place_close(double asked, double got)
{
  double tol = PLACE_RESOLUTION, rel = (asked < 0 ? -asked : asked) * PLACE_RELATIVE, d = asked - got;
  if (rel > tol)
    tol = rel;
  return (d < 0 ? -d : d) <= tol;
}

bool place_placed(const double want[4], const vec3f_t *got, float facing)
{
  return place_close(want[0], (double)got->x) && place_close(want[1], (double)got->y) &&
         place_close(want[2], (double)got->z) && place_close(want[3], (double)facing);
}

static bool same_spot(const vec3f_t *a, const vec3f_t *b)
{
  return a->x == b->x && a->y == b->y && a->z == b->z;
}

/* one more place, of the spot asked for or of the nudged one */
static void place_again(place_until_t *u, bool nudged)
{
  double off = nudged ? PLACE_NUDGE : 0.0;
  u->places++;
  u->nudging = nudged;
  place_begin(&u->place, u->want[0] + off, u->want[1] + off, u->want[2] + off, u->want[3] + off);
  log_printf("place %d%s: position_set %.4f %.4f %.4f facing %.2f, then load position", u->places,
             nudged ? " (nudged: a metre and a degree off every number)" : "", u->place.x, u->place.y, u->place.z,
             u->place.facing);
}

void place_until_begin(place_until_t *u, double x, double y, double z, double facing)
{
  u->want[0] = x, u->want[1] = y, u->want[2] = z, u->want[3] = facing;
  u->places = 0;
  u->active = true;
  u->ok = false;
  u->nudging = false;
  u->have_last = false;
  place_again(u, false);
}

void place_until_text(const place_until_t *u, char *out, int len)
{
  vec3f_t got = u->last;
  float facing = u->last_facing;
  if (!u->have_last && !place_spot(&got, &facing))
    got = (vec3f_t){ 0, 0, 0 };
  snprintf(out, len, "asked %.5f %.5f %.5f facing %.2f, he is %.5f %.5f %.5f facing %.2f (%d place%s)", u->want[0],
           u->want[1], u->want[2], u->want[3], (double)got.x, (double)got.y, (double)got.z, (double)facing, u->places,
           u->places == 1 ? "" : "s");
}

bool place_until_step(place_until_t *u)
{
  if (!u->active)
    return true;
  if (!place_step(&u->place))
    return false; /* the place is still under way */
  if (u->nudging) {
    /* The nudge's own reading is thrown away (macro.py drops it too): its job was to move him somewhere else, so the
     * spot asked for is a real move for the game again. */
    u->nudging = false;
    log_printf("place %d: the nudge took him to %.2f %.2f %.2f; the spot again", u->places, u->place.x, u->place.y,
               u->place.z);
    if (u->places >= PLACE_TRIES) {
      u->active = false;
      return true;
    }
    place_again(u, false);
    return false;
  }
  /* The place's own frame: the client reads the spot here, in the same script as the place, before the game's physics
   * has had a frame to drop him — which is what macro.py's "the place and a status go in one script" is for. */
  vec3f_t got = { 0 };
  float facing = 0;
  bool read = place_spot(&got, &facing);
  bool stuck = read && u->have_last && same_spot(&u->last, &got);
  if (read) {
    u->last = got, u->last_facing = facing, u->have_last = true;
    log_printf("place %d read back %.5f %.5f %.5f facing %.2f (asked %.5f %.5f %.5f facing %.2f)", u->places,
               (double)got.x, (double)got.y, (double)got.z, (double)facing, u->want[0], u->want[1], u->want[2],
               u->want[3]);
  }
  if (read && place_placed(u->want, &got, facing)) {
    u->active = false;
    u->ok = true;
    return true;
  }
  if (u->places >= PLACE_TRIES) {
    u->active = false;
    log_printf("place: the spot didn't take after %d places", u->places);
    return true;
  }
  place_again(u, stuck);
  return false;
}
