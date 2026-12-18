#include "core/binary.hpp"
#include "features/views/drownview.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <span>

#include "app/lang.hpp"
#include "app/remote.hpp"
#include "app/remote_args.hpp"
#include "features/saves/memfile.hpp"
#include "features/views/watches.hpp"
#include "game/actors.hpp"
#include "game/env.hpp"
#include "game/link.hpp"
#include "platform/log.hpp"
#include "render/ui_frame.hpp"
#include "render/overlay3d.hpp"

namespace gz::features {

// An actor's action AI (the BSA action controller, [[[comps+0x188]+0x1B0]+0x80], +0x1F0 the actor)
// loads a drowning module among its definitions (count +0x168, array +0x170; a definition's file
// at +0x10, its name the file's first string). The controller's units (count +0x18, array +0x20,
// 0x18 each) go with its definitions (unit +0x10), and a unit's module nodes are made just after
// it ([node+8] the unit, the node's index in its file at +0x1C): their counters are the drowning's
// timers.

namespace {

using platform::MemPerm;

constexpr u32 kCtrlActor = 0x1F0;
constexpr u32 kCtrlUnitsN = 0x18;
constexpr u32 kCtrlUnits = 0x20;
constexpr u32 kCtrlDefsN = 0x168;
constexpr u32 kCtrlDefs = 0x170;
constexpr u32 kDefsMax = 0x15E;
constexpr u32 kUnitDef = 0x10;
constexpr u32 kUnitSize = 0x18;
constexpr u32 kNodeUnit = 8;
constexpr u32 kNodeIndex = 0x1C;
constexpr usize kNodeSpan = 0x8000;
constexpr u32 kCountNow = 0x20;      // frames gone by (frame counter) or left (generic counter)
constexpr u32 kFrameCountLen = 0x50;  // frame counter: a pointer (low bits flags) to its length
constexpr u32 kGenericLen = 0x2C;
constexpr u32 kRecheck = 60;
constexpr usize kNodesMax = 12;
constexpr usize kInfos = 8;

// Node indices in each module's file.
constexpr u16 kCuccoInWater = 35;  // 30 in the water first
constexpr u16 kCuccoLook = 125;    // up to 120 turning to the land it'll jump for
constexpr u16 kCuccoJump = 77;     // each jump (3), up to 600 till it lands
constexpr u16 kCuccoJumpAir = 119;  // 10 in the air before it checks where it landed
constexpr u16 kCuccoSink = 14;     // still in the water: it fades out (6) and after 60 it's put back
constexpr u16 kCuccoFadeIn = 18;
constexpr u16 kCuccoLand = 31;
constexpr u16 kDogSink = 3;          // 60, then it's put back at home (no fade)
constexpr u16 kHorseStruggle = 17;  // then it fades out
constexpr u16 kHorseFadeOut = 18;   // 30, then it's hidden
constexpr u16 kHorseGone = 19;      // 30 hidden, then it's put on a safe spot
constexpr u16 kHorseFadeIn = 14;
constexpr int kCuccoJumps = 3;
constexpr f32 kHorseFadeOutLen = 30.0f;
constexpr f32 kHorseGoneLen = 30.0f;
constexpr f32 kCuccoSinkLen = 60.0f;
constexpr f32 kCuccoFadeLen = 6.0f;
constexpr int kShowBack = 90;  // frames "respawned" is shown after it comes back
constexpr int kFinding = 600;  // frames "finding a safe spot" is kept up for a horse
constexpr int kHandover = 3;   // frames between one counter ending and the next starting
constexpr int kRebindFrames = 60;
constexpr usize kRateFrames = 32;
constexpr usize kShownMax = 8;

constexpr u32 kActorHome = 0x2EC;
constexpr u32 kActorHomeFlags = 0x519;
constexpr u32 kActorRot = 0x328;  // 3x4 row-major rotation matrix (forward is column z)
constexpr u32 kBbVec3Count = 0x200;
constexpr u32 kBbVec3Names = 0x208;
constexpr u32 kBbVec3Values = 0x218;

// Kokko.action.interruptdrown.module's node [77] CountFrames float in the loaded AIB file.
constexpr u32 kJumpAt = 0x900C;
constexpr u32 kJumpPrev = 0x8FF4;
constexpr u32 kJumpNext = 0x903C;
constexpr u32 kFreshFlags = 0x18;
constexpr u32 kFreshDone = 0x20;
constexpr u32 kFreshState = 0x58;
constexpr usize kFreshActors = 8;
constexpr usize kFreshNodes = 64;
constexpr usize kNodesMaxScan = 64;
constexpr u32 kMainVtableMax = 0x8000000u;

constexpr f32 kRingRadius = 0.5f;
constexpr u32 kRingSegments = 16;
constexpr f32 kBeamHeight = 2.0f;
constexpr f32 kBeamWidth = 0.04f;
constexpr u32 kRespawnRgba = 0xFFFF6BD1u;  // pink

struct Counter {
  uptr node = 0;
  u16 index = 0;
  bool frames = false;  // a frame counter (counts up), else a generic counter (counts down)
  f32 last = 0.0f;
  f32 delta = 0.0f;
  int quiet = 0;  // frames since it changed
};

struct Info {
  uptr actor = 0;
  u32 at = 0;
  DrownKind kind = kDrownNone;
  uptr ctrl = 0, unit = 0, back_unit = 0;  // a horse's counters are its return unit's
  FixedVec<Counter, kNodesMax> counters{};

  uptr counting_unit() const noexcept { return kind == kDrownHorse ? back_unit : unit; }
};

struct Shown {
  uptr actor = 0;  // 0 while it's being found again after a memfile load
  u64 id = 0;
  FixedString<64> pack{};
  int rebind = 0;
};

enum Stage : u8 { kStNone, kStDrowning, kStFading, kStGone, kStFinding, kStBack, kStOut };

struct FreshNode {
  uptr node;
  u32 flags;
  u64 done;
  u8 state;
};

struct FreshEntry {
  uptr actor;
  uptr unit;
  usize n;
  std::array<FreshNode, kFreshNodes> nodes;
};

struct State {
  std::array<Info, kInfos> infos{};
  usize next_info = 0;
  u32 now = 0;

  uptr watched = 0;
  u64 watched_id = 0;
  FixedString<64> watched_pack{};
  int watched_rebind = 0;
  int active = 0;      // the counter running now (its slot in the info), -1 for none
  int last_index = 0;  // the node index of the last one that ran, -1 for none
  int since = 0;       // frames since one ran
  int jumps = 0;
  bool locked = false;
  int lock_index = 0;
  f32 lock_value = 0.0f;
  std::array<f32, kRateFrames> rate{};
  usize n_rate = 0, rate_at = 0;

  FixedVec<Shown, kShownMax> shown{};
  bool was_loading = false;
  u32 last_frame = 0;

  i32 jump_frames = 0;  // 0: kJumpFramesDefault
  uptr jump_file = 0;
  i32 force_left = 0;
  bool logged = false;
  uptr log_actor = 0;
  int log_slot = 0;  // slot + 1, 0: none
  int log_node = 0;  // node index + 1, 0: idle/none
  std::array<FreshEntry, kFreshActors> fresh{};
};

constinit State g{};
constinit std::array<u64, kNodeSpan / 8> g_scan{};

bool mapped(const game::GameEnv& env, uptr p, usize n) noexcept {
  return env.mem->is_mapped(p, n, MemPerm::Read);
}

bool writable(const game::GameEnv& env, uptr p, usize n) noexcept {
  return env.mem->is_mapped(p, n, MemPerm::ReadWrite);
}

bool is_ctrl(const game::GameEnv& env, uptr p, uptr actor) noexcept {
  return game::aligned_ptr(p) && mapped(env, p, kCtrlDefs + 8) && env.read_ptr(p + kCtrlActor) == actor;
}

// A definition's name (its file's first string: "Kokko.action.interruptdrown.module").
std::optional<FixedString<64>> def_name(const game::GameEnv& env, uptr def) noexcept {
  const uptr file = game::aligned_ptr(def) && mapped(env, def, 0x18) ? env.read_ptr(def + 0x10) : 0;
  if (!file || !mapped(env, file, 0x80) || env.read_or<u32>(file) != 0x20424941u)  // "AIB "
    return std::nullopt;
  const u32 pool = env.read_or<u32>(file + 0x24);
  if (pool < 0x80 || pool > 0x1000000 || !mapped(env, file + pool, 64))
    return std::nullopt;
  return env.read_cstr<64>(file + pool);
}

// The drowning module this controller loaded: its kind, and its definition (and a horse's return
// one).
DrownKind drown_def(const game::GameEnv& env, uptr ctrl, uptr& def, uptr& back) noexcept {
  const u32 n = env.read_or<u32>(ctrl + kCtrlDefsN);
  if (!n || n > kDefsMax)
    return kDrownNone;
  const uptr defs = env.read_ptr(ctrl + kCtrlDefs);
  if (!game::aligned_ptr(defs) || !mapped(env, defs, n * 8u))
    return kDrownNone;
  DrownKind kind = kDrownNone;
  def = back = 0;
  for (u32 i = 0; i < n; ++i) {
    const uptr d = env.read_ptr(defs + 8u * i);
    const auto name = def_name(env, d);
    if (!name)
      continue;
    const std::string_view s = name->view();
    if (istarts_with(s, "Kokko.action.interruptdrown.module"))
      kind = kDrownCucco, def = d;
    else if (istarts_with(s, "Animal_Dog.action.InterruptDrown.module"))
      kind = kDrownDog, def = d;
    else if (istarts_with(s, "Animal_Horse.action.interruptdrown.module"))
      kind = kDrownHorse, def = d;
    else if (istarts_with(s, "HorseReturnToSafePositionWithEvent.module"))
      back = d;
  }
  if (kind == kDrownHorse && !back)
    return kDrownNone;
  return kind;
}

uptr unit_of(const game::GameEnv& env, uptr ctrl, uptr def) noexcept {
  const u32 n = def ? env.read_or<u32>(ctrl + kCtrlUnitsN) : 0;
  if (!n || n > 64)
    return 0;
  const uptr units = env.read_ptr(ctrl + kCtrlUnits);
  if (!game::aligned_ptr(units) || !mapped(env, units, n * kUnitSize))
    return 0;
  for (u32 j = 0; j < n; ++j) {
    const uptr unit = env.read_ptr(units + kUnitSize * j);
    if (game::aligned_ptr(unit) && mapped(env, unit, 0x40) && env.read_ptr(unit + kUnitDef) == def)
      return unit;
  }
  return 0;
}

bool counter_ok(const game::GameEnv& env, const Counter& c, uptr unit) noexcept {
  if (!mapped(env, c.node, 0x58) || env.read_ptr(c.node + kNodeUnit) != unit)
    return false;
  const u32 vt = c.frames ? env.build->vt_frame_counter_node : env.build->vt_generic_counter_node;
  return env.read_ptr(c.node) == env.main_base + vt;
}

// The unit's counter nodes, made just after it.
void find_counters(const game::GameEnv& env, Info& in, uptr unit) noexcept {
  if (!unit)
    return;
  const u64 frames = env.main_base + env.build->vt_frame_counter_node;
  const u64 generic = env.main_base + env.build->vt_generic_counter_node;
  usize span = kNodeSpan;
  while (span >= 0x1000 && !mapped(env, unit, span))
    span /= 2;
  if (span < 0x1000)
    return;
  auto bytes = bytes_of(g_scan.data(), span);
  if (!env.mem->read_bytes(unit, bytes))
    return;
  const usize words = span / 8;
  for (usize w = 0; w < words && !in.counters.full(); ++w) {
    if (g_scan[w] != frames && g_scan[w] != generic)
      continue;
    const uptr node = unit + w * 8;
    if (!mapped(env, node, 0x58) || env.read_ptr(node + kNodeUnit) != unit)
      continue;
    Counter& c = *in.counters.emplace_back(Counter{.last = -1.0f, .quiet = 1000});
    c.node = node;
    c.index = env.mem->read<u16>(node + kNodeIndex).value_or(0);
    c.frames = g_scan[w] == frames;
  }
}

// The action controller: where cuccos' and horses' is, else looked for under it.
uptr find_ctrl(const game::GameEnv& env, uptr actor, DrownKind& kind, uptr& def, uptr& back) noexcept {
  kind = kDrownNone;
  const uptr comps = env.read_ptr(actor + 0x270);
  if (!game::aligned_ptr(comps) || !mapped(env, comps, 0x190))
    return 0;
  const uptr bsa = env.read_ptr(comps + 0x188);
  if (!game::aligned_ptr(bsa) || !mapped(env, bsa, 0x200))
    return 0;
  const uptr holder = env.read_ptr(bsa + 0x1B0);
  const uptr ctrl = game::aligned_ptr(holder) && mapped(env, holder, 0x88) ? env.read_ptr(holder + 0x80) : 0;
  if (is_ctrl(env, ctrl, actor) && (kind = drown_def(env, ctrl, def, back)) != kDrownNone)
    return ctrl;
  std::array<uptr, 0x200 / 8> under{};
  if (!env.mem->read_bytes(bsa, bytes_of(under)))
    return 0;
  for (const uptr d : under) {
    if (!game::aligned_ptr(d) || d == actor || d == comps || !mapped(env, d, 0x100))
      continue;
    std::array<uptr, 0x100 / 8> inner{};
    if (!env.mem->read_bytes(d, bytes_of(inner)))
      continue;
    for (const uptr c : inner)
      if (is_ctrl(env, c, actor) && (kind = drown_def(env, c, def, back)) != kDrownNone)
        return c;
  }
  kind = kDrownNone;
  return 0;
}

bool write_jump_timeout(const game::GameEnv& env, uptr file) noexcept {
  if (!file || (file & 3u) || !writable(env, file + kJumpPrev, (kJumpNext - kJumpPrev) + 4u))
    return false;
  if (env.read_or<f32>(file + kJumpPrev) != 30.0f || env.read_or<f32>(file + kJumpNext) != 120.0f)
    return false;
  const i32 frames = g.jump_frames > 0 ? g.jump_frames : DrownViewFeature::kJumpFramesDefault;
  const f32 value = static_cast<f32>(frames);
  if (!env.mem->write<f32>(file + kJumpAt, value).has_value())
    return false;
  g.jump_file = file;
  return true;
}

Info* info_of(const game::GameEnv& env, uptr actor) noexcept {
  if (!actor || !env)
    return nullptr;
  Info* in = nullptr;
  for (auto& i : g.infos)
    if (i.actor == actor) {
      in = &i;
      break;
    }
  if (in && g.now - in->at < kRecheck && (in->kind == kDrownNone || is_ctrl(env, in->ctrl, actor)))
    return in;
  if (in && in->kind != kDrownNone && is_ctrl(env, in->ctrl, actor)) {
    in->at = g.now;
    return in;
  }
  if (!in) {
    in = &g.infos[g.next_info];
    g.next_info = (g.next_info + 1) % kInfos;
  }
  *in = Info{};
  in->actor = actor;
  in->at = g.now;
  uptr def = 0, back = 0;
  in->ctrl = find_ctrl(env, actor, in->kind, def, back);
  if (in->kind == kDrownCucco)
    (void)write_jump_timeout(env, env.read_ptr(def + 0x10));
  if (in->kind != kDrownNone) {
    in->unit = unit_of(env, in->ctrl, def);
    in->back_unit = unit_of(env, in->ctrl, back);
    find_counters(env, *in, in->counting_unit());
  }
  return in;
}

// A counter's frames left and its length; false if it isn't there any more.
bool counter_read(const game::GameEnv& env, const Info& in, const Counter& c, f32& left,
                  f32& length) noexcept {
  if (!counter_ok(env, c, in.counting_unit()))
    return false;
  const f32 v = env.read_or<f32>(c.node + kCountNow);
  f32 len = 0.0f;
  if (c.frames) {
    const uptr p = env.read_ptr(c.node + kFrameCountLen) & ~static_cast<uptr>(3);
    if (p >= 0x1000u)
      len = env.read_or<f32>(p);
    left = len - v;
  } else {
    len = env.read_or<f32>(c.node + kGenericLen);
    left = v;
  }
  if (left < 0)
    left = 0;
  length = len;
  return true;
}

void reset_watch_history(uptr actor) noexcept {
  g.active = -1, g.last_index = -1, g.since = 1000, g.jumps = 0, g.n_rate = 0, g.rate_at = 0;
  for (auto& i : g.infos)
    if (actor && i.actor == actor) {
      i.at = 0;
      for (Counter& c : i.counters)
        c.last = -1, c.quiet = 1000;
    }
}

f32 per_frame() noexcept {
  f32 sum = 0;
  for (const f32 r : std::span(g.rate).first(g.n_rate))
    sum += r;
  return g.n_rate >= 4 && sum > 0 ? sum / static_cast<f32>(g.n_rate) : 0;
}

uptr find_rebind_actor(u64 id, std::string_view pack) noexcept {
  if (id)
    return game::actor_find_instance(id);
  if (pack.empty())
    return 0;
  std::array<game::ActorNear, 16> near{};
  const usize n = game::actors_near(15.0f, near);
  for (const game::ActorNear& a : std::span(near).first(n)) {
    FixedString<64> p{};
    if (game::actor_pack_name(a.ptr, p) && p.view() == pack)
      return a.ptr;
  }
  return 0;
}

bool actor_gone(uptr actor, bool* running = nullptr) noexcept {
  game::ActorInfo a{};
  if (!game::actor_read(actor, a) || a.state >= 7u)
    return true;
  if (running)
    *running = game::actor_alive(a);
  return false;
}

void log_look_turn(const game::GameEnv& env, uptr actor) noexcept;

void watch_step(const game::GameEnv& env) noexcept {
  Info* in = info_of(env, g.watched);
  if (!in || in->kind == kDrownNone)
    return;
  const uptr unit = in->counting_unit();
  int locked_slot = -1;
  if (g.locked && g.lock_index >= 0) {
    for (usize i = 0; i < in->counters.size(); ++i) {
      Counter& c = in->counters[i];
      if (c.index == g.lock_index && counter_ok(env, c, unit) &&
          env.mem->write<f32>(c.node + kCountNow, g.lock_value)) {
        c.quiet = 0;
        c.last = g.lock_value;
        locked_slot = static_cast<int>(i);
        break;
      }
    }
  }
  int best = -1;
  for (usize i = 0; i < in->counters.size(); ++i) {
    Counter& c = in->counters[i];
    if (static_cast<int>(i) == locked_slot) {
      best = static_cast<int>(i);
      continue;
    }
    f32 left = 0, len = 0;
    if (!counter_read(env, *in, c, left, len))
      continue;
    const f32 v = env.read_or<f32>(c.node + kCountNow);
    const bool changed = c.last >= 0 && v != c.last;
    const f32 d = changed ? v - c.last : 0;
    c.delta = d < 0 ? -d : d;
    if (in->kind == kDrownCucco && c.index == kCuccoJump && changed && (c.quiet > 2 || v < c.last)) {
      ++g.jumps;
      if (g.logged)
        platform::log_printf("drown: %#lx jump %d of %d, %.0f counts left of its %.0f, frame %u",
                             static_cast<unsigned long>(g.watched), g.jumps, kCuccoJumps,
                             static_cast<double>(left), static_cast<double>(len),
                             static_cast<unsigned>(game::frame_counter()));
    }
    if (in->kind == kDrownCucco && c.index == kCuccoInWater && changed && c.quiet > 2)
      g.jumps = 0;
    c.quiet = changed ? 0 : c.quiet + 1;
    c.last = v;
    if (locked_slot < 0 && c.quiet <= 1 && (best < 0 || c.quiet < in->counters[best].quiet))
      best = static_cast<int>(i);
  }
  // A jump's air time runs inside the jump: the jump it is.
  if (locked_slot < 0 && best >= 0 && in->kind == kDrownCucco && in->counters[best].index == kCuccoJumpAir)
    for (usize i = 0; i < in->counters.size(); ++i)
      if (in->counters[i].index == kCuccoJump && in->counters[i].quiet <= 1)
        best = static_cast<int>(i);
  if (g.locked && g.lock_index < 0 && best >= 0) {
    g.lock_index = in->counters[best].index;
    g.lock_value = in->counters[best].last;
  }
  g.active = best;
  if (best >= 0 && locked_slot < 0 && in->counters[best].delta < 8) {
    g.rate[g.rate_at] = in->counters[best].delta;
    g.rate_at = (g.rate_at + 1) % kRateFrames;
    if (g.n_rate < kRateFrames)
      ++g.n_rate;
  }
  if (best >= 0)
    g.last_index = in->counters[best].index, g.since = 0;
  // A line to the log as it steps through the drowning: which stage it went into, how
  // much of it is left against its length, and how fast its counter runs (counts a frame).
  if (g.logged && g.watched != g.log_actor) {
    g.log_actor = g.watched;
    g.log_slot = 0;
    g.log_node = 0;
  }
  const int node = best >= 0 ? static_cast<int>(in->counters[best].index) : -1;
  const int node_code = node + 1;
  if (g.logged && node_code != g.log_node) {
    if (g.log_slot > 0) {
      const usize was_slot = static_cast<usize>(g.log_slot - 1);
      f32 was_left = 0, was_len = 0;
      if (was_slot < in->counters.size() &&
          counter_read(env, *in, in->counters[was_slot], was_left, was_len))
        platform::log_printf("drown: %#lx left node %d with %.0f of %.0f counts, frame %u",
                             static_cast<unsigned long>(g.watched), g.log_node - 1,
                             static_cast<double>(was_left), static_cast<double>(was_len),
                             static_cast<unsigned>(game::frame_counter()));
    }
    g.log_slot = best >= 0 ? static_cast<int>(best) + 1 : 0;
    g.log_node = node_code;
    f32 left = 0, len = 0;
    if (best >= 0 && counter_read(env, *in, in->counters[best], left, len)) {
      FixedString<40> state{};
      auto sink = state.sink();
      g_drownview.text(kDwState, sink);
      platform::log_printf("drown: %#lx %s: node %d, %.0f of %.0f counts left, %.2f a frame, frame %u",
                           static_cast<unsigned long>(g.watched), state.c_str(), node,
                           static_cast<double>(left), static_cast<double>(len),
                           static_cast<double>(per_frame()),
                           static_cast<unsigned>(game::frame_counter()));
      if (in->kind == kDrownCucco && node == kCuccoLook)
        log_look_turn(env, g.watched);
    } else {
      platform::log_printf("drown: %#lx idle, frame %u", static_cast<unsigned long>(g.watched),
                           static_cast<unsigned>(game::frame_counter()));
    }
  } else if (g.since < 100000) {
    ++g.since;
  }
}

// A counter's frames left by its node index (whole: its length instead), or fallback.
f32 left_of(const game::GameEnv& env, const Info& in, int index, f32 fallback, bool whole) noexcept {
  for (const Counter& c : in.counters)
    if (c.index == index) {
      f32 left = 0, len = 0;
      if (!counter_read(env, in, c, left, len))
        break;
      if (whole)
        return len > 0 ? len : fallback;
      return left;
    }
  return fallback;
}

Stage stage(const Info& in, int index, bool running, f32 sunk) noexcept {
  switch (in.kind) {
    case kDrownCucco:
      if (running && (index == kCuccoInWater || index == kCuccoLook || index == kCuccoJump ||
                      index == kCuccoJumpAir))
        return kStDrowning;
      if (running && index == kCuccoSink)
        return sunk < kCuccoFadeLen ? kStFading : kStGone;
      if ((index == kCuccoSink || index == kCuccoFadeIn || index == kCuccoLand) && g.since < kShowBack)
        return kStBack;
      if ((index == kCuccoJump || index == kCuccoJumpAir) && g.since < kShowBack)
        return kStOut;
      return kStNone;
    case kDrownDog:
      if (running && index == kDogSink)
        return kStDrowning;
      return index == kDogSink && g.since < kShowBack ? kStBack : kStNone;
    default:
      if (running && index == kHorseStruggle)
        return kStDrowning;
      if (running && index == kHorseFadeOut)
        return kStFading;
      if (running && index == kHorseGone)
        return kStGone;
      if (index == kHorseGone && g.since < kFinding)
        return kStFinding;
      if ((index == kHorseFadeIn || index == kHorseGone) && g.since < kFinding + kShowBack)
        return kStBack;
      return kStNone;
  }
}

struct Now {
  int index = -1;
  bool running = false;
  f32 scale = 1.0f;   // the game's counts to frames
  f32 counts = 0.0f;  // counts left of the running counter
  f32 sunk = 0.0f;    // a cucco's counts into its sink
  Stage st = kStNone;
};

Now now_of(const game::GameEnv& env, const Info& in) noexcept {
  Now n{};
  n.index = g.active >= 0 ? in.counters[g.active].index : g.last_index;
  n.running = g.active >= 0 || (g.last_index >= 0 && g.since <= kHandover);
  const f32 rate = per_frame();
  n.scale = rate > 0 ? 1 / rate : 1;
  n.counts = n.running ? left_of(env, in, n.index, 0, false) : 0;
  n.sunk = in.kind == kDrownCucco && n.index == kCuccoSink
               ? left_of(env, in, kCuccoSink, kCuccoSinkLen, true) - n.counts
               : 0;
  n.st = stage(in, n.index, n.running, n.sunk);
  return n;
}

bool home_of(const game::GameEnv& env, uptr actor, Vec3& out) noexcept {
  uptr at = actor + kActorHome;
  if (env.mem->read<u8>(actor + kActorHomeFlags).value_or(0) & 2) {
    const uptr comps = env.read_ptr(actor + 0x270);
    const uptr phys = game::aligned_ptr(comps) ? env.read_ptr(comps + 0x50) : 0;
    const uptr a = game::aligned_ptr(phys) && mapped(env, phys, 0x28) ? env.read_ptr(phys + 0x20) : 0;
    const uptr b = game::aligned_ptr(a) && mapped(env, a, 0x188) ? env.read_ptr(a + 0x180) : 0;
    if (game::aligned_ptr(b) && mapped(env, b + 0x10, 12))
      at = b + 0x10;
  }
  const auto p = env.mem->read<Vec3>(at);
  if (!p)
    return false;
  out = *p;
  return out.bounded(game::kPlausibleCoord);
}

// Where a Vec3f of the actor's blackboard is kept, by name ("WarpPos"), or 0.
uptr blackboard_vec3_at(const game::GameEnv& env, uptr actor, std::string_view name) noexcept {
  const uptr comps = env.read_ptr(actor + 0x270);
  const uptr first = game::aligned_ptr(comps) ? env.read_ptr(comps) : 0;
  const uptr bb = game::aligned_ptr(first) && mapped(env, first, 0x18) ? env.read_ptr(first + 0x10) : 0;
  if (!game::aligned_ptr(bb) || !mapped(env, bb, kBbVec3Values + 8))
    return 0;
  const u32 n = env.read_or<u32>(bb + kBbVec3Count);
  if (!n || n > 64)
    return 0;
  const uptr names = env.read_ptr(bb + kBbVec3Names), values = env.read_ptr(bb + kBbVec3Values);
  if (!game::aligned_ptr(names) || values < 0x1000u || !mapped(env, names, n * 8u) || !mapped(env, values, n * 12u))
    return 0;
  for (u32 i = 0; i < n; ++i) {
    const auto s = env.read_cstr<32>(env.read_ptr(names + 8u * i));
    if (s && s->view() == name)
      return values + 12u * i;
  }
  return 0;
}

bool blackboard_vec3(const game::GameEnv& env, uptr actor, std::string_view name, Vec3& out) noexcept {
  const uptr at = blackboard_vec3_at(env, actor, name);
  if (!at)
    return false;
  const auto p = env.mem->read<Vec3>(at);
  if (!p)
    return false;
  out = *p;
  return out.bounded(game::kPlausibleCoord);
}

// Logs how far a cucco must turn from its forward to WarpPos at the start of looking for land.
void log_look_turn(const game::GameEnv& env, uptr actor) noexcept {
  game::ActorInfo ar{};
  Vec3 warp{};
  if (!game::actor_read(actor, ar) || !blackboard_vec3(env, actor, "WarpPos", warp))
    return;
  const f32 fx = env.read_or<f32>(actor + kActorRot + 8u);
  const f32 fz = env.read_or<f32>(actor + kActorRot + 40u);
  const f32 dx = warp.x - ar.pos.x, dz = warp.z - ar.pos.z;
  if ((fx == 0.0f && fz == 0.0f) || (dx == 0.0f && dz == 0.0f))
    return;
  const f32 dot = fx * dx + fz * dz, cross = fz * dx - fx * dz;
  f32 turn = std::atan2(cross < 0.0f ? -cross : cross, dot) * kRadToDeg;
  if (dx * fz < fx * dz)
    turn = -turn;
  platform::log_printf("drown: %#lx looking for land: turn %.1f from %.2f %.2f %.2f to WarpPos %.2f %.2f %.2f",
                       static_cast<unsigned long>(actor), static_cast<double>(turn),
                       static_cast<double>(ar.pos.x), static_cast<double>(ar.pos.y),
                       static_cast<double>(ar.pos.z), static_cast<double>(warp.x),
                       static_cast<double>(warp.y), static_cast<double>(warp.z));
}

// A horse's last landing (QueryRidableGetLastLandingMtx): its ridable [comps+0x3A0], whose [+0x78]
// gives a matrix (3 rows of 4) at +0xC through its slot 4 (add x0, x0, #0xc; ret); NaN: none yet.
bool last_landing(const game::GameEnv& env, uptr actor, Vec3& out) noexcept {
  const uptr comps = env.read_ptr(actor + 0x270);
  const uptr rid = game::aligned_ptr(comps) && mapped(env, comps, 0x3A8) ? env.read_ptr(comps + 0x3A0) : 0;
  const uptr land = game::aligned_ptr(rid) && mapped(env, rid, 0x80) ? env.read_ptr(rid + 0x78) : 0;
  if (!game::aligned_ptr(land) || !mapped(env, land, 0x3C))
    return false;
  const uptr vt = env.read_ptr(land);
  const uptr get = vt >= 0x1000u && mapped(env, vt, 0x28) ? env.read_ptr(vt + 0x20) : 0;
  if (get < 0x1000u || env.read_or<u32>(get) != 0x91003000u || env.read_or<u32>(get + 4) != 0xD65F03C0u)
    return false;
  std::array<f32, 12> m{};
  if (!env.mem->read_bytes(land + 0xC, bytes_of(m)))
    return false;
  if (!(m[0] == m[0]))
    return false;
  out = {m[3], m[7], m[11]};
  return out.bounded(game::kPlausibleCoord);
}

void log_actor(const char* what, uptr actor, u64 id) noexcept {
  platform::log_printf("%s %#lx (id %#lx)", what, static_cast<unsigned long>(actor),
                       static_cast<unsigned long>(id));
}

// Lists drowning actors near Link: by name, or one actor by "0x" address.
usize find_named(std::string_view name, std::span<uptr> out) noexcept {
  if (name.starts_with("0x")) {  // the hex digits up to the first that isn't one
    const uptr actor = static_cast<uptr>(app::parse_hex_prefix(name));
    game::ActorInfo a{};
    if (!game::actor_read(actor, a))
      return 0;
    out[0] = actor;
    return 1;
  }
  return name.empty() ? 0 : game::actors_named(name, out);
}

void put_frames(StringSink& out, f32 v) noexcept { out.append_fixed(v, 0); }

bool parse_hex64_value(std::string_view s, u64& out) noexcept {
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    s = sv_slice(s, 2);
  if (s.empty())
    return false;
  u64 value = 0;
  usize digits = 0;
  for (const char raw : s) {
    const char c = ascii_lower(raw);
    const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (d < 0 || digits == 16)
      return false;
    value = value * 16 + static_cast<u64>(d);
    ++digits;
  }
  out = value;
  return digits > 0;
}

// A node class names itself in vtable slot 62: the getter is adrp/add/ret and its two immediates
// give the name string's address without calling the game.
bool node_name(const game::GameEnv& env, uptr vtable, char* buf, usize len) noexcept {
  if (!vtable || len < 2)
    return false;
  const uptr fn = env.read_or<uptr>(vtable + 0x1f0);
  if (fn < env.main_base || fn - env.main_base >= kMainVtableMax ||
      !env.mem->is_mapped(fn, 16, MemPerm::Read | MemPerm::Exec))
    return false;
  uptr page = 0, addr = 0;
  for (u32 i = 0; i < 4; ++i) {
    const u32 ins = env.read_or<u32>(fn + i * 4u);
    if ((ins & 0x9f000000u) == 0x90000000u) {  // adrp xD, page
      i64 imm = static_cast<i64>((ins >> 5) & 0x7ffffu) << 2 | ((ins >> 29) & 3u);
      if (imm & (static_cast<i64>(1) << 20))
        imm |= ~(static_cast<i64>(1) << 21);
      page = (fn + i * 4u) & ~static_cast<uptr>(0xfffu);
      page += static_cast<uptr>(static_cast<u64>(imm) << 12);
    } else if (page && (ins & 0xff800000u) == 0x91000000u) {  // add xD, xD, #imm12
      addr = page + ((ins >> 10) & 0xfffu);
      break;
    } else if (page && ins == 0xd65f03c0u) {  // ret: the page's own start
      addr = page;
      break;
    }
  }
  if (!addr || !mapped(env, addr, 1))
    return false;
  usize i = 0;
  for (; i < len - 1 && i < 48; ++i) {
    const auto c = env.mem->read<u8>(addr + i);
    if (!c || *c < ' ' || *c > '~')
      break;
    buf[i] = static_cast<char>(*c);
  }
  buf[i] = '\0';
  return i > 0;
}

// The unit's nodes, made just after it: words whose [node + 8] is the unit and whose vtable is in main.
usize collect_nodes(const game::GameEnv& env, uptr unit, std::span<uptr> out) noexcept {
  usize n = 0;
  usize span = kNodeSpan;
  while (span >= 0x1000 && !mapped(env, unit, span))
    span /= 2;
  if (span < 0x1000)
    return 0;
  for (uptr w = unit; span >= 0x1000 && w < unit + span && n < out.size(); w += 8) {
    if (!mapped(env, w, 0x60) || env.read_or<uptr>(w + kNodeUnit) != unit)
      continue;
    const uptr vt = env.read_or<uptr>(w);
    if (vt < env.main_base || vt > env.main_base + kMainVtableMax)
      continue;
    bool seen = false;
    for (usize j = 0; j < n && !seen; ++j)
      seen = out[j] == w;
    if (!seen)
      out[n++] = w;
  }
  return n;
}

void fresh_state_impl(const game::GameEnv& env, uptr actor) noexcept {
  DrownKind kind = kDrownNone;
  uptr def = 0, back = 0;
  const uptr ctrl = actor ? find_ctrl(env, actor, kind, def, back) : 0;
  const uptr unit = ctrl ? unit_of(env, ctrl, def) : 0;
  if (!unit)
    return;
  std::array<uptr, kFreshNodes> nodes{};
  const usize n = collect_nodes(env, unit, nodes);
  FreshEntry* keep = nullptr;
  for (FreshEntry& e : g.fresh)
    if (e.actor == actor && e.unit == unit) {
      keep = &e;
      break;
    }
  if (!keep) {
    for (FreshEntry& e : g.fresh)
      if (!e.actor) {
        keep = &e;
        break;
      }
    if (!keep)
      return;
    keep->actor = actor;
    keep->unit = unit;
    keep->n = 0;
    for (usize i = 0; i < n && keep->n < kFreshNodes; ++i) {
      const uptr node = nodes[i];
      if (!mapped(env, node, 0x60))
        continue;
      FreshNode& dst = keep->nodes[keep->n++];
      dst.node = node;
      dst.flags = env.read_or<u32>(node + kFreshFlags);
      dst.done = env.read_or<u64>(node + kFreshDone);
      dst.state = env.read_or<u8>(node + kFreshState);
    }
    platform::log_printf("drown: %#lx: its nodes' state kept as the drowns' reference (%d nodes)",
                         static_cast<unsigned long>(actor), static_cast<int>(keep->n));
    return;
  }
  usize put = 0;
  for (usize i = 0; i < keep->n; ++i) {
    const FreshNode& src = keep->nodes[i];
    if (!writable(env, src.node, 0x60))
      continue;
    (void)env.mem->write<u32>(src.node + kFreshFlags, src.flags);
    (void)env.mem->write<u64>(src.node + kFreshDone, src.done);
    (void)env.mem->write<u8>(src.node + kFreshState, src.state);
    ++put;
  }
  platform::log_printf("drown: %#lx: its nodes' state put back to the reference one (%d of %d nodes)",
                       static_cast<unsigned long>(actor), static_cast<int>(put),
                       static_cast<int>(keep->n));
}

void nodes_impl(const game::GameEnv& env, uptr actor, i32 want) noexcept {
  DrownKind kind = kDrownNone;
  uptr def = 0, back = 0;
  const uptr ctrl = find_ctrl(env, actor, kind, def, back);
  const uptr unit = ctrl ? unit_of(env, ctrl, def) : 0;
  if (!unit) {
    platform::log_printf("drownnodes: %#lx: no drowning module to read",
                         static_cast<unsigned long>(actor));
    return;
  }
  std::array<uptr, kNodesMaxScan> nodes{};
  const usize n = collect_nodes(env, unit, nodes);
  const unsigned long frames_vt =
      env.build ? static_cast<unsigned long>(env.build->vt_frame_counter_node) : 0ul;
  const unsigned long generic_vt =
      env.build ? static_cast<unsigned long>(env.build->vt_generic_counter_node) : 0ul;
  platform::log_printf(
      "drownnodes: %#lx: unit %#lx, %d nodes; counter classes +%#lx (frames) and +%#lx (generic)",
      static_cast<unsigned long>(actor), static_cast<unsigned long>(unit), static_cast<int>(n),
      frames_vt, generic_vt);
  for (usize i = 0; i < n; ++i) {
    const uptr node = nodes[i];
    const u16 index = env.read_or<u16>(node + kNodeIndex);
    std::array<char, 48> name{};
    const uptr vt = env.read_or<uptr>(node);
    const bool named = node_name(env, vt, name.data(), name.size());
    platform::log_printf(
        "drownnodes:  node %u %#lx vt +%#lx, +0x18 %#x, +0x1E %u, +0x58 %u, +0x20 %.2f, %s",
        static_cast<unsigned>(index), static_cast<unsigned long>(node),
        static_cast<unsigned long>(vt >= env.main_base ? vt - env.main_base : vt),
        static_cast<unsigned>(env.read_or<u32>(node + 0x18)),
        static_cast<unsigned>(env.read_or<u8>(node + 0x1E)),
        static_cast<unsigned>(env.read_or<u8>(node + 0x58)),
        static_cast<double>(env.read_or<f32>(node + 0x20)), named ? name.data() : "?");
  }
  for (usize i = 0; i < n; ++i) {
    const uptr node = nodes[i];
    if (env.read_or<u16>(node + kNodeIndex) != want)
      continue;
    for (u32 k = 0; k < 0x60; k += 8) {
      const uptr v = env.read_or<uptr>(node + k);
      int to = -1;
      for (usize j = 0; j < n; ++j)
        if (nodes[j] == v)
          to = static_cast<int>(env.read_or<u16>(nodes[j] + kNodeIndex));
      if (to >= 0) {
        platform::log_printf("drownnodes:  node %u +0x%02x %#018lx -> node %d",
                             static_cast<unsigned>(want), static_cast<unsigned>(k),
                             static_cast<unsigned long>(v), to);
      } else if (mapped(env, v, 0x40)) {
        const uptr vt = env.read_or<uptr>(v);
        platform::log_printf(
            "drownnodes:  node %u +0x%02x %#018lx -> %#lx vt +%#lx, %#018lx %#018lx",
            static_cast<unsigned>(want), static_cast<unsigned>(k), static_cast<unsigned long>(v),
            static_cast<unsigned long>(v),
            static_cast<unsigned long>(vt >= env.main_base ? vt - env.main_base : vt),
            static_cast<unsigned long>(env.read_or<uptr>(v + 8)),
            static_cast<unsigned long>(env.read_or<uptr>(v + 0x10)));
      } else {
        platform::log_printf("drownnodes:  node %u +0x%02x %#018lx", static_cast<unsigned>(want),
                             static_cast<unsigned>(k), static_cast<unsigned long>(v));
      }
    }
  }
}

}  // namespace

constinit DrownViewFeature g_drownview{};

DrownKind DrownViewFeature::kind(uptr actor) noexcept {
  const Info* in = info_of(game::active_env(), actor);
  return in ? in->kind : kDrownNone;
}

DrownAt DrownViewFeature::respawn(uptr actor, Vec3& out) noexcept {
  const auto& env = game::active_env();
  switch (kind(actor)) {
    case kDrownCucco:
      if (blackboard_vec3(env, actor, "WarpPos", out) && (out.x != 0 || out.y != 0 || out.z != 0))
        return kAtWarp;
      return home_of(env, actor, out) ? kAtHome : kAtNone;
    case kDrownDog:
      return home_of(env, actor, out) ? kAtHome : kAtNone;
    case kDrownHorse:
      return last_landing(env, actor, out) ? kAtLanding : kAtSafeSpot;
    default:
      return kAtNone;
  }
}

bool DrownViewFeature::set_warp(uptr actor, Vec3 p) noexcept {
  const auto& env = game::active_env();
  if (!env || kind(actor) != kDrownCucco)
    return false;
  const uptr at = blackboard_vec3_at(env, actor, "WarpPos");
  if (!at || !writable(env, at, 12))
    return false;
  return env.mem->write<Vec3>(at, p).has_value();
}

void DrownViewFeature::watch(uptr actor) noexcept {
  if (actor == g.watched && (!actor || g.watched_rebind == 0))
    return;
  g.watched = actor;
  g.watched_id = 0;
  g.watched_pack.clear();
  g.watched_rebind = 0;
  g.locked = false, g.lock_index = -1;
  reset_watch_history(actor);
  if (actor) {
    g.watched_id = game::actor_instance_id(actor).value_or(0);
    (void)game::actor_pack_name(actor, g.watched_pack);
    log_actor("drown watch:", actor, g.watched_id);
  }
}

uptr DrownViewFeature::watched() const noexcept { return g.watched; }

bool DrownViewFeature::respawn_point(Vec3& out) noexcept {
  const DrownAt at = g.watched ? respawn(g.watched, out) : kAtNone;
  return at != kAtNone && at != kAtSafeSpot;
}

bool DrownViewFeature::is_locked() const noexcept { return g.locked; }

bool DrownViewFeature::lock_set(bool on) noexcept {
  if (!on) {
    g.locked = false;
    g.lock_index = -1;
    return true;
  }
  const auto& env = game::active_env();
  const Info* in = g.watched ? info_of(env, g.watched) : nullptr;
  if (!in || in->kind == kDrownNone)
    return false;
  g.locked = true;
  g.lock_index = -1;
  if (g.active >= 0 && static_cast<usize>(g.active) < in->counters.size() &&
      counter_ok(env, in->counters[g.active], in->counting_unit())) {
    const Counter& c = in->counters[g.active];
    g.lock_index = c.index;
    g.lock_value = env.read_or<f32>(c.node + kCountNow);
  }
  return true;
}

f32 DrownViewFeature::cucco_respawn_in(uptr actor) noexcept {
  const auto& env = game::active_env();
  const Info* in = actor && actor == g.watched ? info_of(env, g.watched) : nullptr;
  if (!in || in->kind != kDrownCucco)
    return -1;
  const Now n = now_of(env, *in);
  return n.st == kStFading || n.st == kStGone ? n.counts * n.scale : -1;
}

void DrownViewFeature::text(DrownWatch which, StringSink& out) noexcept {
  const auto& env = game::active_env();
  const Info* in = g.watched ? info_of(env, g.watched) : nullptr;
  if (!in || in->kind == kDrownNone) {
    out.cat("-");
    return;
  }
  const Now n = now_of(env, *in);
  const f32 left = n.counts * n.scale;
  if (which == kDwState) {
    if (n.st == kStDrowning && in->kind == kDrownCucco && n.index == kCuccoInWater) {
      out.append(app::tr("in the water"));
    } else if (n.st == kStDrowning && in->kind == kDrownCucco && n.index == kCuccoLook) {
      out.append(app::tr("looking for land"));
    } else if (n.st == kStDrowning && in->kind == kDrownCucco) {
      const int jump = std::clamp(g.jumps, 1, kCuccoJumps);
      app::trf(out, "jump %d of %d", jump, static_cast<int>(kCuccoJumps));
    } else {
      static constexpr std::array<std::string_view, 7> kWords = {
          "idle", "drowning", "fading out", "hidden", "finding a safe spot", "respawned", "jumped out"};
      out.append(app::tr(kWords[n.st]));
    }
    return;
  }
  if (n.st == kStNone || n.st == kStOut) {
    out.cat("-");
    return;
  }
  if (n.st == kStBack) {
    out.cat("0");
    return;
  }
  const f32 out_len =
      (in->kind == kDrownCucco ? kCuccoFadeLen : left_of(env, *in, kHorseFadeOut, kHorseFadeOutLen, true)) *
      n.scale;
  const f32 gone_len = left_of(env, *in, kHorseGone, kHorseGoneLen, true) * n.scale;
  f32 fade_left = 0, back = -1;
  if (in->kind == kDrownDog) {
    back = left;
  } else if (in->kind == kDrownCucco) {
    if (n.st == kStFading || n.st == kStGone)
      back = left, fade_left = (kCuccoFadeLen - n.sunk) * n.scale;
  } else if (n.st == kStDrowning) {
    back = left + out_len + gone_len;
  } else if (n.st == kStFading) {
    back = left + gone_len, fade_left = left;
  } else if (n.st == kStGone) {
    back = left;
  }
  switch (which) {
    case kDwDrown:
      if (n.st != kStDrowning)
        out.cat("0");
      else if (in->kind == kDrownCucco && n.index != kCuccoInWater && n.index != kCuccoLook)
        out.cat("-");
      else
        put_frames(out, left);
      break;
    case kDwFade:
      if (in->kind == kDrownDog)
        out.append(app::tr("no fade"));
      else if (n.st == kStDrowning)
        put_frames(out, out_len);
      else if (n.st == kStFading)
        put_frames(out, std::max(0.0f, fade_left));
      else
        out.cat("0");
      break;
    default:
      if (n.st == kStFinding) {
        out.append(app::tr("finding a safe spot"));
      } else if (back < 0) {
        app::trf(out, "%.0f after its jumps", static_cast<double>(kCuccoSinkLen * n.scale));
      } else {
        put_frames(out, back);
      }
      break;
  }
}

bool DrownViewFeature::address(uptr& addr, bool& is_f32) noexcept {
  const auto& env = game::active_env();
  const Info* in = g.watched ? info_of(env, g.watched) : nullptr;
  if (!in || in->kind == kDrownNone)
    return false;
  const uptr unit = in->counting_unit();
  is_f32 = true;
  if (g.active >= 0 && static_cast<usize>(g.active) < in->counters.size() &&
      counter_ok(env, in->counters[g.active], unit)) {
    addr = in->counters[g.active].node + kCountNow;
    return true;
  }
  for (const Counter& c : in->counters)
    if (g.last_index >= 0 && c.index == g.last_index && counter_ok(env, c, unit)) {
      addr = c.node + kCountNow;
      return true;
    }
  for (const Counter& c : in->counters)
    if (counter_ok(env, c, unit)) {
      addr = c.node + kCountNow;
      return true;
    }
  if (unit) {
    addr = unit;
    is_f32 = false;
    return true;
  }
  return false;
}

bool DrownViewFeature::own(uptr actor) const noexcept {
  for (usize i = 0; actor && i < g.shown.size(); ++i)
    if (g.shown[i].actor == actor)
      return true;
  return false;
}

void DrownViewFeature::toggle(uptr actor) noexcept {
  for (usize i = 0; i < g.shown.size(); ++i)
    if (g.shown[i].actor == actor) {
      g.shown.remove_at(i);
      platform::log_printf("respawn point: %#lx off", static_cast<unsigned long>(actor));
      return;
    }
  Shown& e = g.shown.insert_evict_front(Shown{});
  e.actor = actor;
  e.id = game::actor_instance_id(actor).value_or(0);
  (void)game::actor_pack_name(actor, e.pack);
  Vec3 p{};
  const DrownAt at = respawn(actor, p);
  platform::log_printf("respawn point: %#lx on (%d: %.2f %.2f %.2f)", static_cast<unsigned long>(actor),
                       static_cast<int>(at), static_cast<double>(p.x), static_cast<double>(p.y),
                       static_cast<double>(p.z));
  if (at == kAtSafeSpot)
    render::post_notice("it hasn't landed anywhere yet: it comes back on the nearest safe spot");
}

bool DrownViewFeature::active() const noexcept {
  for (usize i = 0; i < g.shown.size(); ++i)
    if (g.shown[i].actor)
      return true;
  return false;
}

bool DrownViewFeature::force_available() const noexcept {
  const auto& env = game::active_env();
  return env && env.build && env.build->drown_check && env.build->drown_slot;
}

void DrownViewFeature::force(uptr actor, i32 frames) noexcept {
  if (!force_available())
    return;
  const auto& env = game::active_env();
  if (!env || !env.build || !env.build->drown_slot)
    return;
  if (!actor || frames < 1) {
    actor = 0;
    frames = 0;
  }
  const uptr slot = env.main_base + *env.build->drown_slot;
  if (!env.mem->write<u64>(slot, actor).has_value()) {
    platform::log_printf("drown: couldn't write the forced-drown slot at %#lx",
                         static_cast<unsigned long>(slot));
    return;
  }
  g.force_left = frames;
}

i32 DrownViewFeature::force_left() const noexcept { return g.force_left; }

i32 DrownViewFeature::jump_frames() const noexcept {
  return g.jump_frames > 0 ? g.jump_frames : kJumpFramesDefault;
}

void DrownViewFeature::set_jump_frames(i32 frames) noexcept {
  g.jump_frames = frames > 0 ? frames : 1;
  const auto& env = game::active_env();
  if (g.jump_file && (!env || !write_jump_timeout(env, g.jump_file)))
    g.jump_file = 0;
}

void DrownViewFeature::fresh_state(uptr actor) noexcept {
  const auto& env = game::active_env();
  if (env)
    fresh_state_impl(env, actor);
}

void DrownViewFeature::nodes(uptr actor, i32 want) noexcept {
  const auto& env = game::active_env();
  if (env)
    nodes_impl(env, actor, want);
}

void DrownViewFeature::on_init() noexcept {
  reset_watch_history(0);
  g.lock_index = -1;
}

void DrownViewFeature::on_frame(bool /*menu_open*/) noexcept {
  const auto& env = game::active_env();
  if (!env)
    return;
  ++g.now;
  if (g.force_left > 0 && --g.force_left == 0)
    force(0, 0);
  const bool loading = memfile_feature().loading();
  const bool in_load = loading || g.was_loading;
  auto& watches = watches_feature();
  const auto has_watches = [&watches]() noexcept {
    for (const BuiltinWatch w : {BuiltinWatch::DrownState, BuiltinWatch::Drown, BuiltinWatch::FadeOut,
                                 BuiltinWatch::Respawn, BuiltinWatch::RespawnX, BuiltinWatch::RespawnY,
                                 BuiltinWatch::RespawnZ})
      if (watches.builtin_enabled(w))
        return true;
    return false;
  };
  const auto remove_watches = [&watches]() noexcept {
    for (const BuiltinWatch w : {BuiltinWatch::DrownState, BuiltinWatch::Drown, BuiltinWatch::FadeOut,
                                 BuiltinWatch::Respawn, BuiltinWatch::RespawnX, BuiltinWatch::RespawnY,
                                 BuiltinWatch::RespawnZ})
      watches.set_builtin_enabled(w, false);
  };
  bool watched_running = false;
  if (g.watched) {
    if (actor_gone(g.watched, &watched_running)) {
      if (in_load && (g.watched_id || !g.watched_pack.empty())) {
        g.watched = 0;
        g.watched_rebind = kRebindFrames;
        reset_watch_history(0);
      } else {
        watch(0);
        remove_watches();
      }
    } else if (g.was_loading && !loading) {
      reset_watch_history(g.watched);
    }
  } else if (g.watched_id || !g.watched_pack.empty()) {
    if (!has_watches()) {
      g.watched_id = 0;
      g.watched_pack.clear();
      g.watched_rebind = 0;
    } else if (!loading) {
      const uptr found = find_rebind_actor(g.watched_id, g.watched_pack.view());
      if (found && kind(found) != kDrownNone) {
        g.watched = found;
        g.watched_rebind = 0;
        watched_running = true;
        reset_watch_history(found);
        log_actor("drown watch: rebound", found, g.watched_id);
      } else if (--g.watched_rebind <= 0) {
        g.watched_id = 0;
        g.watched_pack.clear();
        g.watched_rebind = 0;
        remove_watches();
      }
    }
  }
  for (usize i = 0; i < g.shown.size(); ++i) {
    Shown& s = g.shown[i];
    if (s.actor) {
      if (actor_gone(s.actor)) {
        if (in_load && (s.id || !s.pack.empty())) {
          s.actor = 0;
          s.rebind = kRebindFrames;
        } else {
          g.shown.remove_at(i--);
        }
      }
    } else if (!loading) {
      const uptr found = find_rebind_actor(s.id, s.pack.view());
      if (found && kind(found) != kDrownNone) {
        s.actor = found;
        s.rebind = 0;
        log_actor("respawn point: rebound", found, s.id);
      } else if (--s.rebind <= 0) {
        g.shown.remove_at(i--);
      }
    }
  }
  g.was_loading = loading;
  const u32 frame = game::frame_counter();
  if (g.watched && watched_running && frame != g.last_frame)
    watch_step(env);
  g.last_frame = frame;
}

void DrownViewFeature::on_overlay(render::Overlay3D& ov) noexcept {
  ov.set_source(render::OverlaySource::Respawn);
  for (const Shown& s : g.shown) {
    if (!s.actor)
      continue;
    Vec3 p{};
    const DrownAt at = respawn(s.actor, p);
    if (at == kAtNone || at == kAtSafeSpot)
      continue;
    Vec3 prev{};
    for (u32 i = 0; i <= kRingSegments; ++i) {
      const f32 ang = static_cast<f32>(i) * (2 * kPi / kRingSegments);
      const Vec3 q{p.x + std::sin(ang) * kRingRadius, p.y + 0.03f, p.z + std::cos(ang) * kRingRadius};
      if (i)
        ov.line(prev, q, kRespawnRgba);
      prev = q;
    }
    for (u32 i = 0; i < 3; ++i) {
      const f32 ang = static_cast<f32>(i) * (2 * kPi / 3);
      const Vec3 bottom{p.x + std::sin(ang) * kBeamWidth, p.y, p.z + std::cos(ang) * kBeamWidth};
      ov.line(bottom, {bottom.x, p.y + kBeamHeight, bottom.z}, kRespawnRgba);
    }
    game::ActorInfo a{};
    if (game::actor_read(s.actor, a) && (a.pos - p).len_sq() > 1.0f)
      ov.line({p.x, p.y + kBeamHeight, p.z}, a.pos, kRespawnRgba);
  }
}

void DrownViewFeature::dump(uptr actor) noexcept {
  const auto& env = game::active_env();
  const Info* in = info_of(env, actor);
  Vec3 home{}, warp{}, p{};
  (void)home_of(env, actor, home);
  const bool has_warp = blackboard_vec3(env, actor, "WarpPos", warp);
  const DrownAt at = respawn(actor, p);
  platform::log_printf(
      "aidump: %#lx: kind %d, ctrl %#lx, unit %#lx, back %#lx, %d counters; home %.2f %.2f %.2f, WarpPos %s "
      "%.2f %.2f %.2f, respawn %d at %.2f %.2f %.2f",
      static_cast<unsigned long>(actor), in ? static_cast<int>(in->kind) : -1,
      static_cast<unsigned long>(in ? in->ctrl : 0), static_cast<unsigned long>(in ? in->unit : 0),
      static_cast<unsigned long>(in ? in->back_unit : 0), in ? static_cast<int>(in->counters.size()) : 0,
      static_cast<double>(home.x), static_cast<double>(home.y), static_cast<double>(home.z),
      has_warp ? "yes" : "no", static_cast<double>(warp.x), static_cast<double>(warp.y),
      static_cast<double>(warp.z), static_cast<int>(at), static_cast<double>(p.x), static_cast<double>(p.y),
      static_cast<double>(p.z));
  if (!in || in->kind == kDrownNone)
    return;
  for (const Counter& c : in->counters) {
    f32 left = -1, len = -1;
    (void)counter_read(env, *in, c, left, len);
    platform::log_printf("aidump:  counter node %u (%s) %#lx: %.1f left of %.1f",
                         static_cast<unsigned>(c.index), c.frames ? "frame counter" : "generic counter",
                         static_cast<unsigned long>(c.node), static_cast<double>(left),
                         static_cast<double>(len));
  }
}

// "aidump <name>": what the actors of that name think, to the log.
bool DrownViewFeature::remote_aidump(std::string_view args, StringSink& out) noexcept {
  std::array<uptr, 8> found{};
  const std::string_view name = next_token(args);
  const usize n = name.empty() ? 0 : game::actors_named(name, found);
  for (const uptr actor : std::span(found).first(n))
    dump(actor);
  return app::reply_printf(out, n > 0, "aidump: %d of %.*s to the log", static_cast<int>(n),
                           app::pf_len(name), name.data());
}

// "drown <name | 0xactor> [show] [log]": the drown watches follow it, what they read now and
// where it comes back; show: its respawn point drawn too (or not: it flips); log: each stage its
// drowning steps through written to the log.
bool DrownViewFeature::remote_drown(std::string_view args, StringSink& out) noexcept {
  const std::string_view name = next_token(args);
  bool show = false, log = false;
  for (std::string_view word = next_token(args); !word.empty(); word = next_token(args)) {
    if (iequals(word, "show")) {
      show = true;
    } else if (iequals(word, "log")) {
      log = true;
    } else {
      return app::reply_printf(out, false, "drown: %.*s [show] [log]", app::pf_len(name), name.data());
    }
  }
  if (log)
    g.logged = true;
  std::array<uptr, 8> found{};
  const usize n = find_named(name, found);
  if (!n)
    return app::reply_printf(out, false, "drown: none named %.*s", app::pf_len(name), name.data());
  static constexpr std::array<std::string_view, 4> kKinds = {"doesn't drown", "cucco", "dog", "horse"};
  static constexpr std::array<std::string_view, 5> kAts = {"nowhere", "home", "WarpPos", "last landing",
                                                           "the nearest safe spot"};
  const DrownKind k = kind(found[0]);
  watch(k ? found[0] : 0);
  if (show && k)
    toggle(found[0]);
  Vec3 p{};
  const DrownAt at = respawn(found[0], p);
  const auto field = [this](DrownWatch which) noexcept {
    FixedString<40> shown;
    auto ts = shown.sink();
    text(which, ts);
    return shown;
  };
  const auto state = field(kDwState), drown = field(kDwDrown), fade = field(kDwFade),
             back = field(kDwRespawn);
  return app::reply_printf(
      out, k != 0, "drown: %.*s %#lx (%.*s): %s, drown %s, fade %s, respawn %s; back at %.*s %.2f %.2f %.2f",
      app::pf_len(name), name.data(), static_cast<unsigned long>(found[0]), app::pf_len(kKinds[k]),
      kKinds[k].data(), state.c_str(), drown.c_str(), fade.c_str(), back.c_str(),
      app::pf_len(kAts[at]), kAts[at].data(), static_cast<double>(p.x), static_cast<double>(p.y),
      static_cast<double>(p.z));
}

// "drownnodes <actor or hex> [index]": the drowning module's nodes, fields and transitions to the log.
bool DrownViewFeature::remote_drownnodes(std::string_view args, StringSink& out) noexcept {
  std::string_view rest = args;
  const std::string_view name = next_token(rest);
  std::array<uptr, 8> found{};
  usize n = 0;
  const uptr one = static_cast<uptr>(app::parse_hex_prefix(name));
  game::ActorInfo a{};
  if (one && game::actor_read(one, a)) {
    found[0] = one;
    n = 1;
  } else if (!name.empty()) {
    n = game::actors_named(name, found);
  }
  i32 want = 125;
  const std::string_view index = next_token(rest);
  if (!index.empty()) {
    const auto v = app::parse_int(index);
    if (!v || *v < 0)
      return app::reply_err(out, "drownnodes: an actor, then the node index (125 unless said)");
    want = *v;
  }
  for (const uptr actor : std::span(found).first(n))
    nodes(actor, want);
  return app::reply_printf(out, n > 0, "drownnodes: %d of %.*s, node %d, to the log",
                           static_cast<int>(n), app::pf_len(name), name.data(),
                           static_cast<int>(want));
}

// "forcedrown <0xactor> [frames]" / "forcedrown off": the patch's drowning check answers yes
// for that actor for those game frames (60 unless said), so the game starts its own drowning.
bool DrownViewFeature::remote_forcedrown(std::string_view args, StringSink& out) noexcept {
  std::string_view rest = args;
  const std::string_view word = next_token(rest);
  if (!force_available())
    return app::reply_err(out, "forcedrown: not in this patch or game version (needs patch 8, game 1.1.1)");
  if (iequals(word, "off")) {
    force(0, 0);
    return app::reply_printf(out, true, "forcedrown off");
  }
  u64 actor_bits = 0;
  i32 frames = 60;
  const std::string_view count = next_token(rest);
  bool count_ok = count.empty();
  if (!count_ok) {
    const auto parsed = app::parse_int(count);
    count_ok = parsed.has_value() && *parsed >= 1;
    if (count_ok)
      frames = *parsed;
  }
  if (!parse_hex64_value(word, actor_bits) || !actor_bits || !count_ok)
    return app::reply_err(out, "forcedrown: an actor's hex address, then frames (60 unless said); or off");
  const uptr actor = static_cast<uptr>(actor_bits);
  if (kind(actor) == kDrownNone)
    return app::reply_printf(out, false,
                             "forcedrown: %#llx doesn't drown (not a cucco, dog or horse)",
                             static_cast<unsigned long long>(actor_bits));
  force(actor, frames);
  return app::reply_printf(out, true, "forcedrown %#llx for %d frames",
                           static_cast<unsigned long long>(actor_bits), static_cast<int>(frames));
}

std::span<const app::FeatureVerb> DrownViewFeature::remote_verbs() const noexcept {
  static constexpr std::array kVerbs{
      app::feature_verb("drown", &DrownViewFeature::remote_drown),
      app::feature_verb("aidump", &DrownViewFeature::remote_aidump),
      app::feature_verb("drownnodes", &DrownViewFeature::remote_drownnodes),
      app::feature_verb("forcedrown", &DrownViewFeature::remote_forcedrown)};
  return kVerbs;
}

}  // namespace gz::features
