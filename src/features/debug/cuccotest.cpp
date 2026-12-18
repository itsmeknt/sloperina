#include "features/debug/cuccotest.hpp"

#include <algorithm>
#include <array>
#include <span>

#include "app/binds.hpp"
#include "app/ui/builder.hpp"
#include "app/ui/menu.hpp"
#include "features/debug/freecam.hpp"
#include "features/debug/placer.hpp"
#include "features/link/levitate.hpp"
#include "features/link/position.hpp"
#include "features/views/drownview.hpp"
#include "game/actors.hpp"
#include "game/link.hpp"
#include "platform/input.hpp"
#include "platform/libc_imports.hpp"
#include "platform/log.hpp"
#include "render/ui_frame.hpp"

namespace gz::features {

namespace {

constexpr Vec3 kLedge{-25.320f, 100.107f, 46.580f};  // on the well's ledge, the water in front
constexpr f32 kLedgeFacing = 185.5f;
constexpr f32 kStep = 0.3f;  // metres Link is moved at a time with the cucco
constexpr i32 kStepFrames = 3;
constexpr f32 kRise = 2.0f;      // height above both ends on the way, clear of the ground
constexpr f32 kGrabY = 99.72f;   // A again once the set down cucco falls below this
constexpr f32 kMissedY = 99.30f;  // ... or it's too late
constexpr i32 kPressFrames = 2;
constexpr i32 kTries = 3;

f32 link_facing_deg() noexcept {
  const auto f = game::link_facing();
  if (!f)
    return -1.0f;
  const f32 d = atan2f(static_cast<f32>(f->fx), static_cast<f32>(f->fz)) * kRadToDeg;
  return d < 0.0f ? d + 360.0f : d;
}

// The state is a drowning one: in the water, looking for land, jumping...
bool drowning(std::string_view s) noexcept {
  return !s.empty() && s != "idle" && s != "-" && s != "respawned" && s != "jumped out";
}

}  // namespace

void CuccoTestFeature::move_link(Vec3 p) noexcept {
  auto& pos = position_feature();
  if (!slot_kept_) {
    kept_slot_ = pos.copy_slot();
    slot_kept_ = true;
  }
  pos.set_saved(p.x, p.y, p.z, kLedgeFacing);
  (void)pos.load_now();
}

constinit CuccoTestFeature g_cuccotest{};

bool CuccoTestFeature::cucco_at(Vec3& out) const noexcept {
  game::ActorInfo a{};
  if (cucco_ == 0 || !game::actor_read(cucco_, a) || a.pos.y != a.pos.y)
    return false;
  out = a.pos;
  return true;
}

// The cucco straight above Link, where he carries it.
bool CuccoTestFeature::held() const noexcept {
  const auto l = game::link_drawn_pos();
  Vec3 c{};
  if (!l || !cucco_at(c))
    return false;
  const f32 dy = c.y - l->y;
  return dist_sq_xz(c, *l) < 0.09f && dy > 0.7f && dy < 1.1f;
}

bool CuccoTestFeature::find_held() noexcept {
  std::array<game::ActorNear, 24> near{};
  const usize n = game::actors_near(3.0f, near);
  for (const game::ActorNear& a : std::span(near).first(n)) {
    if (a.name.view() != "Animal_Cucco")
      continue;
    cucco_ = a.ptr;
    if (held())
      return true;
  }
  cucco_ = 0;
  return false;
}

// Its drowning state in words ("idle", "in the water", "looking for land", "jump 2 of 3"...).
void CuccoTestFeature::drown_state(FixedString<48>& out) noexcept {
  auto& dv = drownview_feature();
  if (dv.watched() != cucco_)
    dv.watch(cucco_);
  out.clear();
  auto sink = out.sink();
  dv.text(kDwState, sink);
}

void CuccoTestFeature::press_a() noexcept { press_left_ = kPressFrames; }

void CuccoTestFeature::go(const State& s) noexcept {
  state_ = s;
  frames_ = 0;
}

void CuccoTestFeature::stop(std::string_view why) noexcept {
  press_left_ = 0;
  state_ = Off{};
  if (slot_kept_) {
    position_feature().restore_slot(kept_slot_);
    slot_kept_ = false;
  }
  platform::log_printf("cucco test: %.*s", static_cast<int>(why.size()), why.data());
  render::post_noticef("cucco test: %s", FixedString<96>(why).c_str());
}

void CuccoTestFeature::toggle() noexcept {
  if (running()) {
    stop("stopped");
    return;
  }
  if (!find_held()) {
    render::post_notice("cucco test: pick up a cucco first (at the edge, facing the water)");
    return;
  }
  tries_ = 0;
  const auto l = game::link_drawn_pos();
  if (!l) {
    render::post_notice("cucco test: Link not found");
    return;
  }
  if (!move) {
    go(Start{});
    render::post_notice("cucco test: close the menu (choose it again to stop)");
    return;
  }
  // To the ledge: up, across, down (or straight there when he's already close).
  const f32 top = std::max(kLedge.y, l->y) + kRise;
  Move m{.cur = *l};
  if (dist_sq_xz(kLedge, *l) > 0.25f) {
    m.way[0] = {l->x, top, l->z};
    m.way[1] = {kLedge.x, top, kLedge.z};
    m.n = 2;
  }
  m.way[m.n++] = kLedge;
  go(m);
  render::post_notice("cucco test: close the menu (choose it again to stop)");
}

void CuccoTestFeature::on_frame_end() noexcept {
  auto& arb = platform::npad_input().arbitrator();
  if (press_left_ > 0) {
    --press_left_;
    arb.test_buttons = app::btn::A;
    pressing_ = true;
  } else if (pressing_) {
    arb.test_buttons = 0;
    pressing_ = false;
  }
}

void CuccoTestFeature::frame(Move& m) noexcept {
  m.lost = held() ? 0 : m.lost + 1;
  if (m.lost > 45) {
    stop("the cucco left his hands on the way to the ledge");
    return;
  }
  if ((frames_ - 1) % kStepFrames != 0)
    return;
  const Vec3 to = m.way[m.at];
  const Vec3 d = to - m.cur;
  const f32 len = d.length();
  if (len <= kStep) {
    m.cur = to;
    ++m.at;
  } else {
    m.cur += d * (kStep / len);
  }
  move_link(m.cur);
  if (m.at >= m.n)
    go(Settle{});
}

// Put on the ledge until he stays within 1 cm, facing the water, holding it.
void CuccoTestFeature::frame(Settle& s, Vec3 link) noexcept {
  if (frames_ % kStepFrames != 0)
    return;
  f32 turn = link_facing_deg() - kLedgeFacing;
  turn = turn > 180.0f ? turn - 360.0f : turn < -180.0f ? turn + 360.0f : turn;
  if (dist_sq_xz(link, kLedge) < 0.0001f && turn < 0.5f && turn > -0.5f && held()) {
    tries_ = 0;
    go(Start{});
    return;
  }
  if (++s.attempts > 20) {
    stop(held() ? "Link wouldn't stay on the ledge" : "the cucco left his hands on the ledge");
    return;
  }
  move_link(kLedge);
}

void CuccoTestFeature::frame(SetDown& s) noexcept {
  if (!held() && frames_ > 3) {
    go(Fall{});
  } else if (frames_ > 40) {
    if (++s.presses > 2) {
      stop("Link won't set the cucco down");
      return;
    }
    press_a();
    frames_ = 0;
  }
}

void CuccoTestFeature::frame(Grab& g) noexcept {
  FixedString<48> s;
  drown_state(s);
  g.drowning = held() && drowning(s.view()) ? g.drowning + 1 : 0;
  FixedString<128> why;
  if (g.drowning >= 4) {
    why.cat("stored (", s.view(), " in his hands; A at y ", Fixed{g.grab_y, 2}, ")");
    stop(why.view());
    return;
  }
  if (frames_ <= 90)
    return;
  if (!held()) {
    why.cat("not caught (A at y ", Fixed{g.grab_y, 2}, "; the cucco: ", s.view(), ")");
    stop(why.view());
    return;
  }
  if (++tries_ >= kTries) {
    why.cat("caught but not drowning, ", tries_, " times (A at y ", Fixed{g.grab_y, 2}, ")");
    stop(why.view());
    return;
  }
  why.cat("cucco test: caught but not drowning (A at y ", Fixed{g.grab_y, 2}, "; ", s.view());
  why.cat("): again");
  platform::log_printf("%s", why.c_str());
  go(Start{});
}

void CuccoTestFeature::on_frame(bool menu_open) noexcept {
  // It waits while the menu, the placer or the free camera has the controls.
  const bool controls_taken =
      menu_open || placer_feature().mode != PlacerMode::Off || freecam_feature().enabled;
  if (!running() || controls_taken)
    return;
  if (drownview_feature().kind(cucco_) != kDrownCucco) {
    stop("the cucco is gone");
    return;
  }
  const auto lp = game::link_drawn_pos();
  if (levitate_feature().record_status() != LinkRecordStatus::Ready || !lp)
    return;
  ++frames_;
  std::visit(Overloaded{
                 [](Off&) noexcept {},
                 [this](Move& m) noexcept { frame(m); },
                 [this, &lp](Settle& s) noexcept { frame(s, *lp); },
                 [this](Start&) noexcept {
                   press_a();
                   go(SetDown{});
                 },
                 [this](SetDown& s) noexcept { frame(s); },
                 [this](Fall&) noexcept {  // A again as it falls past kGrabY
                   Vec3 c{};
                   if (!cucco_at(c))
                     return;
                   if (c.y < kMissedY || frames_ > 120) {
                     FixedString<48> s;
                     drown_state(s);
                     FixedString<128> why("missed (the cucco at y ");
                     why.cat(Fixed{c.y, 2}, " after ", frames_, " frames: ", s.view(), ")");
                     stop(why.view());
                   } else if (c.y < kGrabY) {
                     press_a();
                     go(Grab{.grab_y = c.y});
                   }
                 },
                 [this](Grab& g) noexcept { frame(g); },
             },
             state_);
}

void CuccoTestFeature::on_menu(app::MenuBuilder& root) noexcept {
  root.submenu("debug", [this](app::MenuBuilder& d) {
    d.submenu("tests", [this](app::MenuBuilder& t) {
      t.heading("cucco tests")
          .action("Try to Drown",
                  [this]() noexcept {
                    toggle();
                    if (running())
                      app::menu_system().set_open(false);
                  })
          .hint("Link holding a cucco: (to the well's ledge first, if ticked below) sets it down and "
                "catches it as it falls in, so it drowns in his hands (L again: stop)")
          .log_label("cucco test: Try to Drown")
          .check(
              "move Link to the ledge", [this]() noexcept { return move; },
              [this](bool on) noexcept { move = on; })
          .hint("on: the test takes him to Kakariko's well's ledge, facing the water, first; off: "
                "it starts where he stands (put him at the edge facing the water)")
          .log_label("cucco test, move Link to the ledge:")
          .number(
              "jump timeout",
              []() noexcept { return drownview_feature().jump_frames(); },
              [](i32 v) noexcept { drownview_feature().set_jump_frames(v); }, 1,
              []() noexcept { return 9999; },
              []() noexcept { drownview_feature().set_jump_frames(DrownViewFeature::kJumpFramesGame); })
          .hint("how long a drowning cucco waits to land after each jump (60 a second): a held one "
                "waits it out at jump 1 of 3 before it fades out. 120 here; L: the game's 600")
          .end_group();
    });
  });
}

}  // namespace gz::features
