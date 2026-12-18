#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>

#include "app/feature.hpp"
#include "core/alloc.hpp"
#include "core/binary.hpp"
#include "core/math.hpp"
#include "core/string.hpp"
#include "core/types.hpp"
#include "game/link.hpp"
#include "game/world.hpp"
#include "platform/fs.hpp"
#include "platform/memory.hpp"

namespace gz::game {
struct GameEnv;
}

namespace gz::features {

// Guest-memory helpers shared by the memfile capture/restore code.
// The 8-aligned pointer stored at `addr`, or 0 if unreadable/misaligned (a null result makes the
// next dereference fail on its own).
inline uptr aptr(platform::IMemory& mem, uptr addr) noexcept {
  const auto p = mem.read_ptr(addr);
  return (p && (*p & 7u) == 0) ? *p : 0;
}

// Raw byte copy of a trivially-copyable value (e.g. a std::array) from/to guest memory.
template <typename T>
bool read_pod(platform::IMemory& mem, uptr addr, T& out) noexcept {
  return mem.read_bytes(addr, bytes_of(out)).has_value();
}

template <typename T>
bool write_pod(platform::IMemory& mem, uptr addr, const T& v) noexcept {
  return mem.write_bytes(addr, bytes_of(v)).has_value();
}

// Plausible world-space coordinates (rejects NaN and absurd magnitudes).
inline bool finite_coord(f32 v) noexcept { return v == v && v > -1e9f && v < 1e9f; }

inline bool finite_coords(const std::array<f32, 3>& v) noexcept {
  return finite_coord(v[0]) && finite_coord(v[1]) && finite_coord(v[2]);
}

inline constexpr usize kMemfileSlots = 5;
inline constexpr usize kMemfilePoolSize = 4u << 20;
inline constexpr usize kMemfileNameMax = 30;
inline constexpr usize kMemfileFilesMax = 128;
inline constexpr usize kMemfileFolderLen = 128;
inline constexpr usize kGdStrLen = 64;

inline constexpr usize kMemfileActorsMax = 256;
inline constexpr usize kMemfileCuccosMax = 32;
inline constexpr usize kMemfileBbPoolMax = 128u << 10;
inline constexpr usize kHeldNameLen = 64;
inline constexpr usize kHeldBbMax = 4096;

inline constexpr usize kCameraBytes = 0x914u - 0x450u;
inline constexpr usize kCameraCompHead = 0x2F0u;
inline constexpr usize kCameraTurnBytes = 0x60u;
inline constexpr usize kCameraActionsMax = 16;
inline constexpr usize kActionBytes = 0x200u;

inline constexpr usize kSavePosSlotBytes = 0x14u;
inline constexpr usize kPlayerRestartBytes = 0x2Cu;
inline constexpr u32 kGdSaveMagic = 0x01020304u;
inline constexpr u32 kGdMaxSaveBuf = 4u << 20;
using game::kDaySeconds;

inline constexpr std::string_view kSzmDir = platform::sd_path<"memfiles">();
inline constexpr std::string_view kSzmExt = ".szm";

// SZMF v2 binary container constants (must stay byte-compatible with existing .szm files).
inline constexpr std::array<char, 4> kSzmMagic = {'S', 'Z', 'M', 'F'};
inline constexpr u16 kSzmFormat = 2u;
inline constexpr u16 kSzmFormatMin = 2u;
inline constexpr u16 kSzmHeaderMin = 164u;

constexpr u32 szm_tag(char a, char b, char c, char d) noexcept {
  return static_cast<u32>(static_cast<u8>(a)) | (static_cast<u32>(static_cast<u8>(b)) << 8) |
         (static_cast<u32>(static_cast<u8>(c)) << 16) |
         (static_cast<u32>(static_cast<u8>(d)) << 24);
}

namespace szm {
inline constexpr u32 kGameData = szm_tag('G', 'D', 'A', 'T');
inline constexpr u32 kScalars = szm_tag('S', 'S', 'C', 'L');
inline constexpr u32 kStrings = szm_tag('S', 'S', 'T', 'R');
inline constexpr u32 kState = szm_tag('S', 'T', 'A', 'T');
inline constexpr u32 kCamera = szm_tag('C', 'A', 'M', 'R');
inline constexpr u32 kActors = szm_tag('A', 'C', 'T', 'R');
inline constexpr u32 kActorBb = szm_tag('A', 'B', 'B', 'D');
inline constexpr u32 kCucco = szm_tag('C', 'U', 'C', 'O');
inline constexpr u32 kHeld = szm_tag('H', 'E', 'L', 'D');
inline constexpr u32 kExtra = szm_tag('X', 'T', 'R', 'A');

inline constexpr u32 kScalarRecordSize = 18u;
inline constexpr u32 kStringRecordSize = 4u + static_cast<u32>(kGdStrLen);
inline constexpr u32 kActorRecordMin = 66u;
inline constexpr u32 kActorRecordSize = 78u;
inline constexpr u32 kCuccoRecordMin = 56u;
inline constexpr u32 kCuccoRecordSize = 64u;
inline constexpr u32 kSlackBytes = 0x10000u;

inline constexpr u8 kStatePos = 1u << 0;
inline constexpr u8 kStateLife = 1u << 1;
inline constexpr u8 kStateMagic = 1u << 2;
inline constexpr u8 kStateTime = 1u << 3;
inline constexpr u8 kStateNayru = 1u << 4;

inline constexpr u8 kExtraVel = 1u << 0;
inline constexpr u8 kExtraFall = 1u << 1;
inline constexpr u8 kExtraSavePos = 1u << 2;
inline constexpr u8 kExtraRestart = 1u << 3;
inline constexpr u8 kExtraRng = 1u << 4;
inline constexpr u8 kExtraVoidRing = 1u << 5;

inline constexpr u8 kCamState = 1u << 0;
inline constexpr u8 kCamComponent = 1u << 1;
inline constexpr u8 kActorsTruncated = 1u << 0;
}  // namespace szm

enum class SessionKind : u8 {
  Int = 0,
  Bool = 1,
  Float = 2,
  Enum = 3,
  Str = 4,
  Uint = 5,
  Vec3 = 6,
  Count = 7,
};

inline constexpr u8 kActorFLife = 1u << 0;
inline constexpr u8 kActorFDead = 1u << 1;
inline constexpr u8 kActorFEnemy = 1u << 2;
inline constexpr u8 kActorFBb = 1u << 3;

inline constexpr u8 kCuccoFHome = 1u << 0;
inline constexpr u8 kCuccoFDrown = 1u << 1;
inline constexpr u8 kCuccoFFade = 1u << 2;
inline constexpr u8 kCuccoFWater = 1u << 3;

inline constexpr u8 kHeldFLife = 1u << 0;
inline constexpr u8 kHeldFCucco = 1u << 1;

using MemfilePool = FixedPool<kMemfilePoolSize>;
using MemfileBuf = PoolBuf<kMemfilePoolSize>;

struct SessionScalar {
  u32 hash = 0;
  u8 kind = 0;
  u8 width = 0;
  std::array<u8, 12> val{};
};

struct SessionStr {
  u32 hash = 0;
  std::array<char, kGdStrLen> val{};
};

struct MemfileActor {
  u64 instance_id = 0;
  u32 name_hash = 0;
  std::array<f32, 3> pos{};
  std::array<f32, 9> rot{};
  i32 life = 0;
  i32 max_life = 0;
  u8 state = 0;
  u8 flags = 0;
  std::array<u8, 2> pad{};
  u32 bb_off = 0;
  u32 bb_len = 0;
};

struct MemfileCucco {
  u64 instance_id = 0;
  u32 name_hash = 0;
  u8 flags = 0;
  u8 model_fade_active = 0;
  u8 model_vis_flags = 0;
  u8 pad0 = 0;
  u16 active_node = 0xFFFFu;
  u16 pad1 = 0;
  std::array<f32, 3> home_pos{};
  f32 counter_val = 0.0f;
  f32 air_val = -1.0f;
  i32 landing_water_count = 0;
  f32 model_alpha = 1.0f;
  f32 model_fade_step = 0.0f;
  u32 model_fade_flags = 0;
  u16 water_1d0 = 0;
  u8 water_190 = 0;
  u8 pad2 = 0;
  f32 water_depth = 0.0f;
};

struct MemfileHeld {
  bool valid = false;
  u64 instance_id = 0;
  u32 name_hash = 0;
  std::array<char, kHeldNameLen> pack_name{};
  std::array<f32, 3> pos{};
  std::array<f32, 9> rot{};
  i32 life = 0;
  i32 max_life = 0;
  u8 flags = 0;
  MemfileBuf actor_bb{};
  MemfileBuf ai_bb{};
  // Zeroed rather than MemfileCucco's game defaults so MemfileStore stays all-zero (.bss); it's
  // only read for a held cucco, which read_cucco_state() fills from MemfileCucco{}.
  MemfileCucco cucco{.active_node = 0, .air_val = 0.0f, .model_alpha = 0.0f};

  void clear() noexcept {
    actor_bb.reset();
    ai_bb.reset();
    valid = false;
    instance_id = 0;
    name_hash = 0;
    pack_name.fill('\0');
    pos.fill(0.0f);
    rot.fill(0.0f);
    life = 0;
    max_life = 0;
    flags = 0;
    cucco = MemfileCucco{};
  }
};

struct MemfileSlot {
  bool occupied = false;
  MemfileBuf save_buf{};
  MemfileBuf s_scalars{};
  u32 s_scalar_count = 0;
  MemfileBuf s_strs{};
  u32 s_str_count = 0;
  MemfileBuf actors{};
  u32 actor_count = 0;
  MemfileBuf actor_bb{};
  MemfileBuf cuccos{};
  u32 cucco_count = 0;
  MemfileHeld held{};
  bool have_actors = false;
  bool actors_truncated = false;

  FixedString<kGdStrLen> map{};
  FixedString<kGdStrLen> start{};
  f64 x = 0.0, y = 0.0, z = 0.0, fx = 0.0, fz = 0.0;
  bool have_pos = false;
  bool have_life = false;
  bool have_magic = false;
  bool have_time = false;
  bool have_nayru = false;
  i32 life = 0;
  i32 magic = 0;
  f32 nayru_left = 0.0f;
  f32 nayru_total = 0.0f;

  bool have_vel = false;
  bool have_fall = false;
  bool have_savepos = false;
  bool have_restart = false;
  bool have_rng = false;
  bool have_void_ring = false;
  Vec3 vel{};
  std::array<f32, 6> fall{};
  std::array<u8, kSavePosSlotBytes> savepos_a{};
  std::array<u8, kSavePosSlotBytes> savepos_b{};
  std::array<u8, kPlayerRestartBytes> player_restart{};
  std::array<u32, 4> rng{};
  u8 void_ring_hit = 0;
  std::array<f32, 3> void_ring_point{};
  std::array<f32, 3> void_ring_origin{};
  std::array<i32, 3> void_ring_cell{};
  i32 void_ring_face = 0;
  u32 void_ring_phase = 0;

  u32 time_sec = 0;
  std::optional<bool> is_child{};  // nullopt: unknown (all-zero, so slots stay in .bss)

  bool have_camera = false;
  bool have_component = false;
  std::array<u8, kCameraBytes> camera{};
  std::array<u8, kCameraCompHead> comp_head{};
  std::array<u8, kCameraTurnBytes> comp_turn{};
  i32 camera_actions = 0;
  std::array<u32, kCameraActionsMax> action_vtable{};
  std::array<u16, kCameraActionsMax> action_node_idx{};
  std::array<std::array<u8, kActionBytes>, kCameraActionsMax> action{};
  std::array<f32, 6> view{};

  void clear() noexcept {
    save_buf.reset();
    s_scalars.reset();
    s_scalar_count = 0;
    s_strs.reset();
    s_str_count = 0;
    actors.reset();
    actor_count = 0;
    actor_bb.reset();
    cuccos.reset();
    cucco_count = 0;
    held.clear();
    occupied = false;
    have_actors = false;
    actors_truncated = false;
    map.clear();
    start.clear();
    x = y = z = fx = fz = 0.0;
    have_pos = have_life = have_magic = have_time = have_nayru = false;
    life = 0;
    magic = 0;
    nayru_left = nayru_total = 0.0f;
    have_vel = have_fall = have_savepos = have_restart = have_rng = have_void_ring = false;
    vel = {};
    fall.fill(0.0f);
    savepos_a.fill(0);
    savepos_b.fill(0);
    player_restart.fill(0);
    rng.fill(0);
    void_ring_hit = 0;
    void_ring_point.fill(0.0f);
    void_ring_origin.fill(0.0f);
    void_ring_cell.fill(0);
    void_ring_face = 0;
    void_ring_phase = 0;
    time_sec = 0;
    is_child.reset();
    have_camera = have_component = false;
    camera_actions = 0;
    view.fill(0.0f);
  }
};

// The .szm wire form of MemfileSlot::is_child: 1 child, 0 adult, -1 unknown.
constexpr i32 szm_child(const MemfileSlot& s) noexcept {
  return s.is_child.has_value() ? (*s.is_child ? 1 : 0) : -1;
}

enum class SzmError : u8 {
  NotAMemfile = 0,
  NeedsNewerSloperina,
  OldTestBuild,
  WrongGameVersion,
  Damaged,
  UnreadableGameData,
  OutOfMemory,
  BufferTooSmall,
};

std::string_view szm_error_message(SzmError err) noexcept;
u32 szm_crc32(std::span<const u8> data) noexcept;

// Encodes `slot` into the SZMF v2 binary wire format.
[[nodiscard]] Result<usize, SzmError> encode_szm(const MemfileSlot& slot, std::string_view name,
                                   std::string_view game_version,
                                   std::string_view sloperina_version,
                                   std::span<u8> out) noexcept;

// Allocates a PoolBuf and encodes `slot` into SZMF v2 binary format.
[[nodiscard]] Result<MemfileBuf, SzmError> encode_szm_alloc(const MemfileSlot& slot, std::string_view name,
                                              std::string_view game_version,
                                              std::string_view sloperina_version,
                                              MemfilePool& pool) noexcept;

// Decodes an SZMF v2 binary buffer into `out_slot` (clears `out_slot` on failure).
[[nodiscard]] Result<void, SzmError> decode_szm(std::span<const u8> in, MemfileSlot& out_slot,
                                  std::string_view expected_game_version,
                                  MemfilePool& pool) noexcept;

// Host-test overrides for the game state and game functions the save and load phases use
// (nullptr: read the game / call the game's function).
struct MemfileCoreHooks {
  uptr (*link_actor)() noexcept = nullptr;
  std::optional<Vec3> (*link_pos)() noexcept = nullptr;
  std::optional<game::LinkFacing> (*link_facing)() noexcept = nullptr;
  bool (*in_cutscene)() noexcept = nullptr;
  bool (*eventskip_start)() noexcept = nullptr;
  u8 (*warp_state)() noexcept = nullptr;  // 0 none, 1 starting, 2 armed, 3 done, 4 abandoned
  bool (*warp_silent)(std::string_view map, std::string_view start, bool have_pos) noexcept = nullptr;
  bool (*request_save)(uptr mgr, void* buf) noexcept = nullptr;
  bool (*request_load)(uptr mgr, const void* buf) noexcept = nullptr;
  bool (*teleport)(Vec3 to, const f32* rotation) noexcept = nullptr;
};
void memfile_set_core_hooks(const MemfileCoreHooks* hooks) noexcept;

// The actor an actor handle points at (generation-checked), or 0.
uptr memfile_handle_actor(platform::IMemory& mem, uptr handle) noexcept;

// Actor, Blackboard, Cucco & Held-Actor engine (implemented in memfile_actors.cpp).
bool capture_bb_blob(uptr bb, std::span<u8> dst, u32& len_out) noexcept;
bool restore_bb_blob(uptr bb, std::span<const u8> src) noexcept;
// Scene actors and their Cuccos into `slot`; false only when out of memory.
bool capture_actors(MemfileSlot& slot, MemfilePool& pool) noexcept;
// What Link holds into `slot.held`; false only when out of memory.
bool capture_held_actor(MemfileSlot& slot, MemfilePool& pool) noexcept;
// One of the post-load actor frames: `first` on the first, `last` on the last.
void restore_actors_pass(const MemfileSlot& slot, usize slot_idx, bool first, bool last) noexcept;
// Whether the held actor can be put back (it was saved and the game's functions are known).
bool held_restore_possible(const MemfileSlot& slot) noexcept;
// Starts the held-actor phase afresh (cancels a pending spawn).
void begin_held_restore() noexcept;
// One frame of the held-actor phase (`phase_frames` counts from 1); true when it is over. It
// calls memfile_restore_link_extra() itself where the load needs it.
bool step_held_restore(const MemfileSlot& slot, usize slot_idx, i32 phase_frames) noexcept;
// Drops what Link holds; deletes the held actors earlier loads spawned.
void drop_link_held_actor() noexcept;
void delete_spawned_held_actors() noexcept;
// Starts a cucco's own drowning where it is, moving nothing: its water contact is armed and,
// with `tick`, the interrupt sequence enters InterruptDrown now; without it the game's own update
// enters next frame. Returns 0 when the game took it; `via`: 1 interrupt arm, 2 action verb.
i32 memfile_cucco_drown(uptr actor, i32* via, bool tick) noexcept;

// The jobs that follow a load (Cucco drowns, watches, held blackboard re-applies).
void clear_post_load_jobs() noexcept;
void step_post_load_jobs() noexcept;

// Link's placement on load, shared with the held-actor phase (memfile.cpp).
bool memfile_link_at(const MemfileSlot& st, i32 frames) noexcept;
bool memfile_move_link(const MemfileSlot& st) noexcept;
void memfile_restore_link_extra(const MemfileSlot& st) noexcept;

// The player camera (implemented in memfile_camera.cpp).
// Saves the camera state, its component, its AI action nodes and the drawn view into `st`.
void memfile_camera_take(MemfileSlot& st) noexcept;
// Writes the saved orbit and view back (false when the camera isn't found).
bool memfile_camera_put(const MemfileSlot& st) noexcept;
void memfile_camera_put_component(const MemfileSlot& st) noexcept;
// Writes the saved AI action nodes back; `find` looks for the live nodes afresh.
void memfile_camera_put_actions(const MemfileSlot& st, bool find) noexcept;
// The drawn camera's eye and look-at.
bool memfile_camera_view(std::array<f32, 6>& out) noexcept;
// After an in-place load, rebuilds the camera's target as a map's arrival does.
bool memfile_camera_arrive() noexcept;
// The largest axis between the drawn look-at and `a`, and how far it moved since `last_at`.
bool memfile_camera_at_gap(const f32* a, std::array<f32, 3>& last_at, f32& gap, f32& moved) noexcept;
// Degrees between the drawn view direction and the saved one.
bool memfile_camera_angle_off(const MemfileSlot& st, f32& deg) noexcept;
// Whether the drawn view is the player camera's.
bool memfile_camera_drawn() noexcept;
// Logs, once, why the player camera can't be found; and looks it up (logging that).
void memfile_camera_log_why(bool on) noexcept;
void memfile_camera_probe() noexcept;

// MemfileFeature's large buffers, kept in a separate all-zero global so they stay in .bss (the
// feature has a vptr, which puts its whole object in .data).
struct MemfileStore {
  std::array<MemfileSlot, kMemfileSlots> slots{};
  MemfileSlot staging{};
  std::array<FixedString<kMemfileNameMax + 1>, kMemfileFilesMax> file_names{};
};

class MemfileFeature final : public app::Feature {
 public:
  constexpr MemfileFeature() noexcept = default;

  std::string_view name() const noexcept override { return "memfiles"; }
  void on_frame(bool menu_open) noexcept override;
  void on_menu(app::MenuBuilder& root) noexcept override;
  std::span<const app::FeatureVerb> remote_verbs() const noexcept override;
  bool remote_memfile(std::string_view args, StringSink& out) noexcept;

  usize active_slot() const noexcept { return active_slot_; }
  void set_active_slot(usize idx) noexcept { active_slot_ = idx % kMemfileSlots; }
  bool busy() const noexcept { return phase_ != Phase::Idle && !(phase_ == Phase::Camera && camera_guard_); }
  bool loading() const noexcept {
    return phase_ >= Phase::CancelEvent && !(phase_ == Phase::Camera && camera_guard_);
  }
  std::string_view status_text() const noexcept { return status_.view(); }
  // The load or save phase (host tests).
  u8 phase_index() const noexcept { return static_cast<u8>(phase_); }

  bool save_slot(usize idx) noexcept;
  bool load_slot(usize idx) noexcept;
  void clear_slot(usize idx) noexcept;
  void format_slot_text(usize idx, StringSink& out) const noexcept;

  bool export_slot(usize idx, platform::IFileSystem& fs, std::string_view path,
                   std::string_view name = {}) noexcept;
  bool import_slot(usize idx, platform::IFileSystem& fs, std::string_view path) noexcept;

  // SD folder browser (under ootgz:/sloperinaGZ/memfiles).
  i32 list_files(platform::IFileSystem& fs) noexcept;
  i32 file_count() const noexcept { return file_count_; }
  i32 folder_count() const noexcept { return folder_count_; }
  std::string_view file_name(i32 i) const noexcept;
  std::string_view browsing() const noexcept { return browsing_.view(); }
  bool browse_into(i32 i, platform::IFileSystem& fs) noexcept;
  void browse_up(platform::IFileSystem& fs) noexcept;
  void browse_top(platform::IFileSystem& fs) noexcept;
  bool make_folder(std::string_view name, platform::IFileSystem& fs) noexcept;
  bool delete_folder(platform::IFileSystem& fs) noexcept;
  bool export_named(usize idx, std::string_view name, platform::IFileSystem& fs) noexcept;
  bool import_listed(i32 i, usize idx, platform::IFileSystem& fs) noexcept;
  bool delete_listed(i32 i, platform::IFileSystem& fs) noexcept;

  const MemfileSlot& slot(usize idx) const noexcept { return store().slots[idx % kMemfileSlots]; }
  MemfileSlot& slot_mut(usize idx) noexcept { return store().slots[idx % kMemfileSlots]; }
  MemfilePool& pool() noexcept;

  bool fast_reload() const noexcept { return fast_reload_; }
  void set_fast_reload(bool v) noexcept { fast_reload_ = v; }

 private:
  enum class Phase : u8 {
    Idle,
    SavingReq,
    SavingWait,
    CancelEvent,
    FastWaitGd,
    FastMovePre,
    FastWaitReset,
    WaitLoading,
    FullWaitGd,
    WaitArrival,
    WaitSettle,
    Moving,
    Actors,
    Held,
    Camera,
  };

  void handle_binds() noexcept;
  void set_phase(Phase p) noexcept;
  void end_camera_guard() noexcept;
  void retire_inflight_buf() noexcept;
  void save_fail(std::string_view notice) noexcept;
  void finish_save(uptr desc0) noexcept;
  void step_saving(uptr mgr, uptr desc0) noexcept;
  void fail(std::string_view notice) noexcept;
  bool can_fast_reload(const MemfileSlot& st) const noexcept;
  bool start_load_now(usize idx, uptr mgr) noexcept;
  void trigger_reset_gimmick() noexcept;
  void step_fast_load(const MemfileSlot& st, uptr desc0) noexcept;
  void step_full_load(const MemfileSlot& st, uptr mgr, uptr desc0, bool loading) noexcept;
  void step_post_move(const MemfileSlot& st) noexcept;
  void finish_load() noexcept;
  void begin_camera_or_finish(const MemfileSlot& st) noexcept;
  void begin_held_or_camera(const MemfileSlot& st) noexcept;
  void begin_actors_or_camera(const MemfileSlot& st) noexcept;
  void begin_move_or_camera(const MemfileSlot& st) noexcept;
  void set_statusf(const char* fmt, usize idx) noexcept;
  void build_sd_path(FixedString<256>& out, std::string_view name, std::string_view ext) const noexcept;
  void rebuild_browser_page() noexcept;
  void add_browser_actions(app::MenuBuilder& b, bool top) noexcept;
  void add_browser_entries(app::MenuBuilder& b, bool top, std::string_view folder) noexcept;
  void add_file_row(app::MenuBuilder& b, i32 i) noexcept;
  void rebuild_delete_page() noexcept;
  static MemfileStore& store() noexcept;

  MemfileBuf inflight_save_buf_{};  // never freed while the game's save worker holds it
  Phase phase_ = Phase::Idle;
  usize load_slot_ = 0;  // the slot being saved or loaded
  uptr old_actor_ = 0;
  bool saw_unload_ = false;
  bool overrides_armed_ = false;
  bool saw_reset_req_ = false;
  bool fast_load_ = false;
  i32 phase_frames_ = 0;
  i32 quiet_frames_ = 0;
  i32 camera_frames_ = 0;
  i32 reset_unpaused_frames_ = 0;
  i32 camera_guard_ = 0;
  i32 camera_reapplies_ = 0;
  std::array<f32, 3> camera_last_at_{};

  usize active_slot_ = 0;
  bool fast_reload_ = true;
  FixedString<96> status_{};

  // SD folder browser state
  FixedString<kMemfileFolderLen> browsing_{};
  i32 file_count_ = 0;
  i32 folder_count_ = 0;
  u16 browser_page_id_ = 0xFFFFu;
  u16 delete_page_id_ = 0xFFFFu;
  u16 slot_page_id_ = 0xFFFFu;
  i32 armed_import_ = -1;
  i32 armed_delete_ = -1;
};

extern constinit MemfileFeature g_memfile;
inline MemfileFeature& memfile_feature() noexcept { return g_memfile; }

}  // namespace gz::features
