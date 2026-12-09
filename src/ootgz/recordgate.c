#include "recordgate.h"

#include "eventskip.h"
#include "gamedata.h"
#include "link.h"
#include "navstate.h"
#include "savepos.h"
#include "settings.h"
#include "sys.h"
#include "title.h"
#include "warp.h"
#include "z64hd.h"

#define F_IS_LOADING_BANC 0xEF2B60C2u /* Sequence_IsLoadingBanc (as memfile.c and title.c) */
#define F_IS_GAME_OVER    0x2FD0BC6Cu /* IsGameOverTrig (as memfile.c) */

static bool live;
static recordgate_reason_t reason = RG_NO_SD; /* the first frame says why, even before anything is known */
static bool said;                             /* a reason was logged */
static uint32_t live_frames;
static uint64_t live_ticks, last_tick;
static bool last_menu, last_fa;               /* what the last frame passed in, for the report */
static recordgate_reason_t last_play_reason = RG_MENU; /* ... and the last one with the menu closed */

/* Everything the gate looks at, read once a frame (and again when a report is asked for). Every value is kept, not
 * just the one that decides: a report that says why is what a build costs, so it says what every test read. */
typedef struct {
  bool        sd, menu, fa, title, loading, warp, game_menu, paused, pausing, game_over;
  bool        gd_ready, link, dialog_known, dialog_open, event, event_name;
  const char *screen;  /* the game's menu screen ("None" in play), or "-" */
  const char *dialog;  /* the message window's state */
  char        state[24]; /* AutoSaveMgr's name for what Link is doing */
} tests_t;

static bool same_text(const char *a, const char *b)
{
  size_t i = 0;
  for (; a[i] && a[i] == b[i]; i++)
    ;
  return a[i] == b[i];
}

static void read_tests(tests_t *t)
{
  *t = (tests_t){ 0 };
  t->menu = last_menu;
  t->fa = last_fa;
  t->sd = settings_sd();
  t->gd_ready = gd_ready();
  t->link = link_actor() != 0;
  t->title = title_going() || !t->link;
  gd_get_bool(F_IS_LOADING_BANC, &t->loading);
  gd_get_bool(F_IS_GAME_OVER, &t->game_over);
  t->warp = warp_pending();
  const char *screen = t->gd_ready ? gd_menu_screen_name() : 0;
  t->screen = screen ? screen : "-";
  /* the screen's own name, not gd_game_menu_screen() (which says yes when the field can't be read at all): a
   * recorder that can't tell what screen is up should record, and the log line shows the "-" that says so */
  t->game_menu = screen && !same_text(screen, "None");
  t->paused = gd_game_paused(0, 0);
  t->pausing = gd_game_pausing();
  dialog_t dialog;
  t->dialog_known = dialog_read(&dialog);
  t->dialog_open = t->dialog_known && dialog_open(&dialog);
  t->dialog = t->dialog_known ? dialog_state_name(dialog.state) : "unknown";
  /* the event manager's own test (eventskip.c), which "end cutscene" uses: right in play, right during events */
  t->event = eventskip_known() && eventskip_running();
  /* AutoSaveMgr's name for what Link was doing is a HINT, not a test: it is written when it autosaves, so after a
   * loading zone it says that moment's state ("EvtWait") for as long as you play (seen 9 Dec 2026: a whole session
   * with Link walking about, stuck on EvtWait). It is in the report, and it doesn't close the gate. */
  t->state[0] = 0;
  savepos_link_state(t->state, sizeof(t->state));
  t->event_name = t->state[0] == 'E' && t->state[1] == 'v' && t->state[2] == 't';
}

static recordgate_reason_t decide(const tests_t *t)
{
  if (!t->sd)
    return RG_NO_SD;
  if (t->menu)
    return RG_MENU;
  if (t->fa)
    return RG_FRAME_ADVANCE;
  if (t->title)
    return RG_TITLE;
  if (t->loading || t->warp)
    return RG_LOADING;
  if (t->game_menu)
    return RG_GAME_MENU;
  if (t->pausing || t->paused)
    return RG_PAUSED;
  if (t->dialog_open)
    return RG_DIALOG;
  if (t->event)
    return RG_CUTSCENE;
  return RG_LIVE;
}


const char *recordgate_reason_name(recordgate_reason_t why)
{
  switch (why) {
    case RG_LIVE: return "live";
    case RG_NO_SD: return "no SD card";
    case RG_MENU: return "the sloperina menu is open";
    case RG_FRAME_ADVANCE: return "frame advance holds the game";
    case RG_TITLE: return "not in a map yet";
    case RG_LOADING: return "a map load or warp";
    case RG_GAME_MENU: return "the game's menu screens";
    case RG_PAUSED: return "the game is paused";
    case RG_DIALOG: return "a message window is open";
    case RG_CUTSCENE: return "an event or cutscene";
  }
  return "?";
}

void recordgate_frame(bool menu_open, bool frame_advance_paused)
{
  last_menu = menu_open;
  last_fa = frame_advance_paused;
  tests_t t;
  read_tests(&t);
  recordgate_reason_t why = decide(&t);
  bool was_live = live;
  live = why == RG_LIVE;
  uint64_t now = sys_tick();
  if (live && was_live && now > last_tick)
    live_ticks += now - last_tick;
  last_tick = now;
  if (was_live != live || !said) {
    said = true;
    char report[200];
    recordgate_report(report, sizeof(report));
    log_printf("recording: %s (%s) %s", live ? "on" : "paused", recordgate_reason_name(why), report);
  }
  reason = why;
  if (!menu_open)
    last_play_reason = why;
  if (live)
    live_frames++;
}

/* "live=0 why=the game's menu screens menu=0 fa=0 sd=1 gd=1 link=1 load=0 warp=0 scr=ItemMenu paused=0 pre=0
 * dlg=closed evt=0 state=Move" — where the reading is now, with the menu and frame advance as the last frame saw
 * them (those are the frame hook's, not the game's). */
void recordgate_report(char *buf, int len)
{
  tests_t t;
  read_tests(&t);
  snprintf(buf, len, "gate=%s why=%s menu=%d fa=%d sd=%d gd=%d link=%d load=%d warp=%d scr=%s gamescreen=%d "
                     "paused=%d pre=%d dlg=%s event=%d evtname=%d state=%s",
           live ? "on" : "paused", recordgate_reason_name(decide(&t)), (int)t.menu, (int)t.fa, (int)t.sd,
           (int)t.gd_ready, (int)t.link, (int)t.loading, (int)t.warp, t.screen, (int)t.game_menu, (int)t.paused,
           (int)t.pausing, t.dialog, (int)t.event, (int)t.event_name, t.state[0] ? t.state : "-");
}

bool recordgate_open(void) { return live; }
recordgate_reason_t recordgate_last_reason(void) { return last_play_reason; }
recordgate_reason_t recordgate_reason(void) { return reason; }
uint32_t recordgate_live_frames(void) { return live_frames; }
uint64_t recordgate_live_ticks(void) { return live_ticks; }
