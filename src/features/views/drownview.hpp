#pragma once

#include "app/feature.hpp"
#include "core/math.hpp"
#include "core/string.hpp"
#include "core/types.hpp"

namespace gz::features {

// The actors that drown in deep water and come back (cuccos, dogs, horses), the drown watches'
// values for the watched one, and the respawn points switched on per actor.
enum DrownKind : i32 { kDrownNone, kDrownCucco, kDrownDog, kDrownHorse };
// Where it comes back: kAtSafeSpot is a horse that hasn't landed anywhere yet (nothing to show).
enum DrownAt : i32 { kAtNone, kAtHome, kAtWarp, kAtLanding, kAtSafeSpot };
// The drown watches' values: frames until it fades out, the fade, until it's back, and its state.
enum DrownWatch : i32 { kDwDrown, kDwFade, kDwRespawn, kDwState };

class DrownViewFeature final : public app::Feature {
 public:
  constexpr DrownViewFeature() noexcept = default;

  static constexpr i32 kJumpFramesDefault = 120;
  static constexpr i32 kJumpFramesGame = 600;

  std::string_view name() const noexcept override { return "drownview"; }
  void on_init() noexcept override;
  void on_frame(bool menu_open) noexcept override;
  void on_overlay(render::Overlay3D& ov) noexcept override;
  std::span<const app::FeatureVerb> remote_verbs() const noexcept override;
  bool remote_aidump(std::string_view args, StringSink& out) noexcept;
  bool remote_drown(std::string_view args, StringSink& out) noexcept;
  bool remote_drownnodes(std::string_view args, StringSink& out) noexcept;
  bool remote_forcedrown(std::string_view args, StringSink& out) noexcept;

  // Which drowning module its action AI loaded (looked up again every 60 frames).
  DrownKind kind(uptr actor) noexcept;
  bool has(uptr actor) noexcept { return kind(actor) != kDrownNone; }
  // Where it comes back after drowning.
  DrownAt respawn(uptr actor, Vec3& out) noexcept;
  // Sets a cucco's WarpPos (where it comes back until the game sets it again).
  bool set_warp(uptr actor, Vec3 p) noexcept;

  // The patch's drowning stub: while an actor is set, its "is it drowning" check answers
  // yes, so its own interrupt picker starts its drowning (1.1.1 patch 8).
  bool force_available() const noexcept;
  void force(uptr actor, i32 frames) noexcept;
  i32 force_left() const noexcept;
  // A cucco's jump timeout while drowning, in game frames (60 a second).
  i32 jump_frames() const noexcept;
  void set_jump_frames(i32 frames) noexcept;
  // Keeps/restores a cucco's module node state before a repeated drown.
  void fresh_state(uptr actor) noexcept;
  // Reads the drowning module's nodes and, for the one given, its transitions.
  void nodes(uptr actor, i32 want) noexcept;

  // The actor the drown watches follow (0: none; forgotten when it goes).
  void watch(uptr actor) noexcept;
  uptr watched() const noexcept;
  // The watched actor's respawn point, for the respawn x/y/z watches.
  bool respawn_point(Vec3& out) noexcept;
  void text(DrownWatch which, StringSink& out) noexcept;
  // The running counter's value (an f32), else the drowning unit (hex64 when `is_f32` is false).
  bool address(uptr& addr, bool& is_f32) noexcept;
  bool lock_set(bool on) noexcept;
  bool is_locked() const noexcept;

  // Each actor's own switch: its respawn point drawn.
  bool own(uptr actor) const noexcept;
  void toggle(uptr actor) noexcept;
  bool active() const noexcept;

  // The watched cucco's frames until it's put back while it fades out or is hidden, else -1.
  f32 cucco_respawn_in(uptr actor) noexcept;
  // Its drowning module, counters and respawn point, to the log.
  void dump(uptr actor) noexcept;
};

extern constinit DrownViewFeature g_drownview;
inline DrownViewFeature& drownview_feature() noexcept { return g_drownview; }

}  // namespace gz::features
