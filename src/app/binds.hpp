#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>

#include "core/string.hpp"
#include "core/types.hpp"
#include "platform/buttons.hpp"

namespace gz::app {

// Re-export Layer 1 button vocabulary and packed chord helpers under gz::app.
namespace btn = platform::btn;
namespace btn_idx = platform::btn_idx;
using platform::bind_append;
using platform::bind_button;
using platform::bind_length;
using platform::bind_to_mask;
using platform::button_name;
using platform::kBindEnd;
using platform::kBindMax;
using platform::kBindNone;
using platform::mask_to_bind;
using platform::pack_bind;

enum class CommandGroup : u8 {
  Menu = 0,
  FrameAdvance,
  Link,
  Scene,
  Memfiles,
  Watches,
  Debug,
  Count,
};

inline constexpr usize kCommandGroupCount = std::to_underlying(CommandGroup::Count);

inline constexpr std::array<std::string_view, kCommandGroupCount> kCommandGroupNames = {{
    "menu",
    "frame advance",
    "link",
    "scene",
    "memfiles",
    "watches and timer",
    "debug",
}};

enum class Command : u8 {
  MenuOpen = 0,
  MenuReturn,
  MenuBack,
  MenuUp,
  MenuDown,
  MenuLeft,
  MenuRight,
  MenuSelect,
  FrameAdvance,
  FrameRun,
  SavePos,
  LoadPos,
  Ragdoll,
  Levitate,
  Rise,
  Sink,
  Hover,
  ReloadMap,
  EndCutscene,
  MemfileSave,
  MemfileLoad,
  MemfileNext,
  MemfilePrev,
  Watches,
  Timer,
  ResetTimer,
  ResetLag,
  ResetJs,
  Title,
  Freecam,
  AdvancedLogs,
  Count,
};

inline constexpr usize kCommandCount = std::to_underlying(Command::Count);

struct CommandMeta {
  Command id;
  std::string_view key;
  std::string_view label;
  CommandGroup group;
  bool required;
  bool any_order;
  u32 default_bind;

  // The key without its "bind_" (what the remote control's fire takes).
  constexpr std::string_view bare_key() const noexcept {
    return key.starts_with("bind_") ? sv_slice(key, 5) : key;
  }
};

inline constexpr std::array<CommandMeta, kCommandCount> kCommandMeta = {{
    {Command::MenuOpen, "bind_menu", "show/hide menu", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::R, btn_idx::RsDown)},
    {Command::MenuReturn, "bind_return", "return from menu", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::R, btn_idx::DLeft)},
    {Command::MenuBack, "bind_back", "back", CommandGroup::Menu, false, false,
     pack_bind(btn_idx::B)},
    {Command::MenuUp, "bind_menu_up", "menu up", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::DUp)},
    {Command::MenuDown, "bind_menu_down", "menu down", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::DDown)},
    {Command::MenuLeft, "bind_menu_left", "menu left", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::DLeft)},
    {Command::MenuRight, "bind_menu_right", "menu right", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::DRight)},
    {Command::MenuSelect, "bind_select", "menu select", CommandGroup::Menu, true, false,
     pack_bind(btn_idx::L)},
    {Command::FrameAdvance, "bind_advance", "frame advance", CommandGroup::FrameAdvance, false,
     false, pack_bind(btn_idx::L)},
    {Command::FrameRun, "bind_run", "run again", CommandGroup::FrameAdvance, false, true,
     pack_bind(btn_idx::L, btn_idx::L3)},
    {Command::SavePos, "bind_savepos", "save position", CommandGroup::Link, false, false,
     pack_bind(btn_idx::R, btn_idx::DUp)},
    {Command::LoadPos, "bind_loadpos", "load position", CommandGroup::Link, false, false,
     pack_bind(btn_idx::R, btn_idx::DDown)},
    {Command::Ragdoll, "bind_ragdoll", "ragdoll", CommandGroup::Link, false, false,
     pack_bind(btn_idx::R3)},
    {Command::Levitate, "bind_levitate", "levitate on/off", CommandGroup::Link, false, false,
     pack_bind(btn_idx::L3)},
    {Command::Rise, "bind_rise", "levitate up", CommandGroup::Link, false, false,
     pack_bind(btn_idx::X)},
    {Command::Sink, "bind_sink", "levitate down", CommandGroup::Link, false, false,
     pack_bind(btn_idx::B)},
    {Command::Hover, "bind_hover", "levitate hold height", CommandGroup::Link, false, false,
     pack_bind(btn_idx::R3)},
    {Command::ReloadMap, "bind_reload_map", "reload map", CommandGroup::Scene, false, false,
     kBindNone},
    {Command::EndCutscene, "bind_end_cutscene", "end cutscene", CommandGroup::Scene, false, false,
     kBindNone},
    {Command::MemfileSave, "bind_memfile_save", "save memfile", CommandGroup::Memfiles, false,
     false, kBindNone},
    {Command::MemfileLoad, "bind_memfile_load", "load memfile", CommandGroup::Memfiles, false,
     false, kBindNone},
    {Command::MemfileNext, "bind_memfile_next", "next memfile slot", CommandGroup::Memfiles, false,
     false, kBindNone},
    {Command::MemfilePrev, "bind_memfile_prev", "previous memfile slot", CommandGroup::Memfiles,
     false, false, kBindNone},
    {Command::Watches, "bind_watches", "show/hide watches", CommandGroup::Watches, false, false,
     pack_bind(btn_idx::R, btn_idx::DRight)},
    {Command::Timer, "bind_timer", "start/stop timer", CommandGroup::Watches, false, false,
     pack_bind(btn_idx::R, btn_idx::A, btn_idx::DLeft)},
    {Command::ResetTimer, "bind_reset_timer", "reset timer", CommandGroup::Watches, false, false,
     pack_bind(btn_idx::R, btn_idx::B, btn_idx::DLeft)},
    {Command::ResetLag, "bind_reset_lag", "reset lag counter", CommandGroup::Watches, false, false,
     pack_bind(btn_idx::R, btn_idx::B, btn_idx::DRight)},
    {Command::ResetJs, "bind_reset_jump", "reset jump height", CommandGroup::Watches, false, false,
     pack_bind(btn_idx::R, btn_idx::A, btn_idx::DRight)},
    {Command::Title, "bind_title", "return to title screen", CommandGroup::Debug, false, false,
     kBindNone},
    {Command::Freecam, "bind_freecam", "free camera on/off", CommandGroup::Debug, false, false,
     pack_bind(btn_idx::R, btn_idx::RsUp)},
    // The fourth R + d-pad: in play d-left is free (return's is only the menu's, enabled while it's open).
    {Command::AdvancedLogs, "bind_advanced_logs", "advanced logs recording on/off",
     CommandGroup::Debug, false, false, pack_bind(btn_idx::R, btn_idx::DLeft)},
}};

// Every row's id must match its index: lookups index kCommandMeta by Command directly.
consteval bool command_meta_is_indexed() {
  for (usize i = 0; i < kCommandCount; ++i) {
    if (kCommandMeta[i].id != static_cast<Command>(i))
      return false;
  }
  return true;
}
static_assert(command_meta_is_indexed(), "kCommandMeta rows must be in Command order");

// A bind's buttons as the menu shows them ("R + d-up"); none: "unbound", translated unless for
// settings.ini.
FixedString<64> format_bind(u32 bind, bool translated = true) noexcept;
std::optional<u32> parse_bind(std::string_view text) noexcept;

class BindManager {
 public:
  constexpr BindManager() noexcept { reset_defaults(); }

  constexpr void reset_defaults() noexcept {
    for (usize i = 0; i < kCommandCount; ++i)
      cmds_[i] = CmdState{.bind = kCommandMeta[i].default_bind};
    prev_held_ = 0;
    held_now_ = 0;
    binds_enabled_ = true;
    recording_ = -1;
    record_state_ = RecordState::Idle;
    record_frames_ = 0;
    record_bind_ = kBindNone;
    record_chooser_ = 0;
  }

  void update(u32 held_buttons) noexcept;
  void update(u32 held_buttons, u32 pressed_buttons, u32 released_buttons) noexcept;

  void set_enabled(Command cmd, bool enabled) noexcept { at(cmd).disabled = !enabled; }

  u32 bind(Command cmd) const noexcept { return at(cmd).bind; }
  void set_bind(Command cmd, u32 b) noexcept { at(cmd).bind = b; }

  u32 mask(Command cmd) const noexcept { return bind_to_mask(bind(cmd)); }
  void set_mask(Command cmd, u32 m) noexcept { set_bind(cmd, mask_to_bind(m)); }

  bool triggered(Command cmd) const noexcept { return at(cmd).pressed_now; }
  bool repeated(Command cmd) const noexcept { return at(cmd).repeat_now; }
  // Ended this frame by something other than letting go: another button pressed while it was going
  // down, a bind holding it, or its buttons still down when it stopped (frame advance's taps).
  bool cancelled(Command cmd) const noexcept { return at(cmd).cancelled_now; }
  bool active(Command cmd) const noexcept { return at(cmd).active_frames > 0 || at(cmd).fired > 0; }
  bool held(Command cmd, u32 cur_held) const noexcept {
    if (at(cmd).fired > 0)
      return true;
    const u32 m = mask(cmd);
    return binds_enabled_ && !at(cmd).disabled && m != 0 && (cur_held & m) == m;
  }

  // The command as if its buttons were pressed now (for remote "fire"): pressed this frame, and
  // active and held for `hold_frames` frames more.
  void fire(Command cmd, u32 hold_frames = 0) noexcept {
    if (std::to_underlying(cmd) >= kCommandCount)
      return;
    CmdState& c = at(cmd);
    c.pressed_now = true;
    c.repeat_now = true;
    c.fired = static_cast<u16>(1 + std::min(hold_frames, kFireMax));
  }
  void cancel(Command cmd) noexcept {
    if (std::to_underlying(cmd) >= kCommandCount)
      return;
    CmdState& c = at(cmd);
    c.pressed_now = false;
    c.repeat_now = false;
    c.cancelled_now = false;
    c.active_frames = 0;
    c.fired = 0;
  }

  // Menu text as shown: "{key}" (a command's key without "bind_", e.g. "{savepos}"; "{bind_savepos}"
  // too) is the command's buttons, and the menu's own buttons in a hint ("L", "B", "d-up/down",
  // "R + d-left"...) are the commands now bound in their place, once those are rebound.
  void expand(std::string_view text, StringSink& out) const noexcept;

  // Interactive bind recorder for `settings > rebind commands`.
  void start_record(Command cmd) noexcept;
  bool is_recording() const noexcept { return recording_ >= 0; }
  bool is_recording(Command cmd) const noexcept { return recording_ == static_cast<int>(cmd); }
  bool record_frame(u32 held_buttons, u32 pressed_buttons) noexcept;
  // Stops a recording with the bind as it was, saying nothing.
  void cancel_record() noexcept;
  FixedString<64> record_text() const noexcept;
  std::string_view record_hint() const noexcept;

 private:
  static constexpr u32 kFireMax = 0xFFFEu;

  struct CmdState {
    u32 bind = kBindNone;
    i32 active_frames = 0;
    u16 fired = 0;  // frames a fired command still reads as held: this one and those asked for
    u8 component_state = 0;  // bit j set: chord component j is currently held in order
    bool disabled = false;
    bool pressed_now = false;
    bool repeat_now = false;
    bool cancelled_now = false;
  };

  enum class RecordState : u8 {
    Idle,          // not recording
    WaitRelease,   // waiting for the chooser buttons to be let go (or held to unbind)
    WaitPress,     // waiting for the first new button
    Capturing,     // accumulating pressed buttons until everything is released
    Confirm,       // MenuSelect keeps the captured bind, MenuBack/Return cancels
  };

  constexpr CmdState& at(Command cmd) noexcept { return cmds_[std::to_underlying(cmd)]; }
  constexpr const CmdState& at(Command cmd) const noexcept {
    return cmds_[std::to_underlying(cmd)];
  }

  bool raw_press(Command cmd, u32 held_buttons, u32 pressed_buttons) const noexcept;
  bool finish_record(std::string_view how) noexcept;

  std::array<CmdState, kCommandCount> cmds_{};
  u32 prev_held_ = 0;
  u32 held_now_ = 0;
  bool binds_enabled_ = true;

  int recording_ = -1;
  RecordState record_state_ = RecordState::Idle;
  int record_frames_ = 0;
  u32 record_bind_ = kBindNone;
  u32 record_chooser_ = 0;
};

BindManager& binds() noexcept;

}  // namespace gz::app
