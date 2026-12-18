#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>

#include "core/types.hpp"
#include "game/patch_abi.hpp"

namespace gz::game {

// Non-default-constructible, compile-time non-zero offset.
// Omitting any ReqOff field in BuildOffsets or initializing it to 0 is a hard compile error.
struct ReqOff {
  u32 value;
  consteval ReqOff(u32 v) noexcept : value(v) {
    if (v == 0)
      __builtin_trap();
  }
  constexpr operator u32() const noexcept { return value; }
};

// Optional / version-specific offset (std::nullopt when absent in a build).
using OptOff = std::optional<u32>;

struct LinkPath {
  u32 global = 0;
  u32 member = 0;
};

struct LockStore {
  u32 off = 0;
  u32 original = 0;
  u32 bit = 0;
};

// X and Y share one stp instruction; patched to single-register stores when one axis is held.
struct LockPair {
  u32 off = 0;
  u32 original = 0;  // stp d0, d1, [x23, #0x10]
  u32 x_held = 0;    // str d1, [x23, #0x18] (Y only)
  u32 y_held = 0;    // str d0, [x23, #0x10] (X only)
};

// Relocatable main offsets for one supported game build (program 0400486024DEC000).
// Every ReqOff field is compile-time enforced to be present and non-zero.
struct BuildOffsets {
  std::string_view version;
  std::string_view build_id;
  u32 revision;

  ReqOff nnmain;
  ReqOff mod0;
  ReqOff cave_start;
  ReqOff cave_end;
  ReqOff hook_slot;
  ReqOff lock_slot;
  const LockPair* pair;
  std::span<const LockStore> stores;

  ReqOff frame_site;
  ReqOff gd_unlock;
  ReqOff gd_mgr_ptr;
  ReqOff gd_setint;
  ReqOff vt_bool_type;
  ReqOff vt_float_type;
  ReqOff vt_enum_type;

  ReqOff pouch_mgr_ptr;
  ReqOff pouch_add;
  OptOff pouch_notify;
  OptOff pouch_notify_ptr;
  ReqOff pouch_remove;
  ReqOff equip_all_fn;
  ReqOff vt_equip;
  ReqOff vt_equip_owner;

  ReqOff ui_mgr_ptr;
  ReqOff vt_dpad;
  ReqOff vt_hud;
  ReqOff vt_map_screen;

  ReqOff event_mgr_ptr;
  ReqOff event_req_ctor;
  ReqOff event_req_submit;
  ReqOff event_req_sub_dtor;
  ReqOff event_req_sub_vt;

  ReqOff vt_linkobj;
  ReqOff vt_param;
  ReqOff disp_ptr;
  ReqOff camera_ptr;
  ReqOff frame_counter;
  ReqOff actor_mgr_ptr;
  ReqOff vt_life;

  ReqOff vt_cct_property;
  ReqOff vt_cct_body;
  ReqOff vt_rigid_body;
  ReqOff cct_force_no_hit;
  ReqOff cct_set_position;
  ReqOff cct_set_velocity;
  ReqOff phive_mgr_ptr;

  ReqOff scene_mgr_ptr;
  ReqOff vt_autosave;
  ReqOff safety_search;
  ReqOff event_state_ptr;
  ReqOff guard_param;
  ReqOff guard_alert_mode;
  ReqOff guard_in_dark;
  ReqOff guard_on_duty;
  ReqOff guard_los_range;
  ReqOff guard_los_below;
  ReqOff guard_los_above;
  ReqOff guard_los_angle;
  ReqOff bone_find;
  ReqOff vt_safety_mgr;
  OptOff hs_hit_vt;
  ReqOff abyss_check;
  OptOff drown_check;  // 1.1.1 only: the "is it drowning" check for the forced-drown stub
  OptOff drown_slot;   // 1.1.1 only: main bss slot holding the forced-drown actor
  ReqOff trail_site;
  ReqOff trail_slot;
  ReqOff vt_frame_counter_node;    // SelectorGenericFrameCounter AI node
  ReqOff vt_generic_counter_node;  // ExecuteGenericCounter AI node

  ReqOff phive_raycast;
  ReqOff vt_raycast_hit;
  ReqOff vt_raycast_filter;
  ReqOff voxel_formats;  // ground-map record format table (FINDINGS 9.8)

  ReqOff caption_mgr_ptr;
  ReqOff caption_empty;
  ReqOff caption_request;
  ReqOff caption_empty_entry;
  ReqOff vt_load_list;
  ReqOff load_list_hide_rows;
  ReqOff vt_save_load_confirm;

  ReqOff challenge_mgr_ptr;
  ReqOff challenge_set_step;
  ReqOff gd_request_save;
  ReqOff gd_request_load;

  ReqOff wm_ptr;
  ReqOff wm_set_time;
  ReqOff wm_on_save;
  ReqOff wm_on_load;

  ReqOff navi_scene_ptr;
  ReqOff navi_get;
  ReqOff navi_on_load;

  ReqOff player_camera_snap;
  ReqOff player_nayru_reset;

  ReqOff vt_warp_mgr;
  ReqOff warp_mgr_place;
  ReqOff challenge_select_saved;

  ReqOff actor_force_set_pos;
  ReqOff preactor_update_flags;

  ReqOff global_random_ptr;
  ReqOff vt_timer_mgr;
  ReqOff vt_minigame_mgr;

  ReqOff gd_set_string16;
  ReqOff death_request;
  ReqOff actor_delete;
  ReqOff actor_create_mgr_ptr;
  ReqOff actor_create;
  ReqOff actor_handle_take;
  ReqOff actor_handle_cancel;
  ReqOff actor_handle_release;
  ReqOff owned_horse_mgr_get;
  ReqOff owned_horse_register;

  ReqOff door_close_node_vtable;
  ReqOff pause_mgr_ptr;

  ReqOff actor_link_set;
  ReqOff lifter_force_lift;
  ReqOff player_lift_anim;
  ReqOff bsa_set_action_verb;
  ReqOff aal_system_ptr;

  OptOff gd_getint;             // GameData GetInt(mgr, &out, hash); unset: read directly (host tests)
  ReqOff vt_int_field;          // the Int type's objects vtable (GameData ready)
  ReqOff equip_slot_fn;         // equips one item slot (the ocarina's)
  ReqOff ragdoll_controller;    // (link object): Link's ragdoll controller, null if none
  ReqOff player_camera_holder;  // [[main+this]+0x38]: the player camera's actor handle
  ReqOff player_camera_arrive;  // (camera component): a map arrival's camera rebuild + snap
  ReqOff lifter_drop;           // LifterComponent drop
  ReqOff ai_controller_update;  // AIController::update(ctrl, dt0, dt1)

  std::array<LinkPath, 5> link_paths;
};

// Compile-time structural validator (ReqOff already enforces every required offset is non-zero).
consteval bool validate_build(const BuildOffsets& b) noexcept {
  if (b.version.empty() || b.build_id.empty() || b.revision == 0 || !b.pair || b.stores.empty())
    return false;
  // optional only so that host tests can leave it out: every build has it
  if (!b.gd_getint)
    return false;
  for (const auto& lp : b.link_paths) {
    if (lp.global == 0 || lp.member == 0)
      return false;
  }
  return true;
}

}  // namespace gz::game
