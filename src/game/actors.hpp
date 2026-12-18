#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

#include "core/containers.hpp"
#include "core/fn_ref.hpp"
#include "core/math.hpp"
#include "core/string.hpp"
#include "core/types.hpp"

namespace gz::platform {
class IMemory;
}

namespace gz::game {

// ActorInfo::state values: an actor between kActorStateRunning and kActorStateRunningLast is
// spawned and updating.
inline constexpr u32 kActorStateRunning = 4;
inline constexpr u32 kActorStateRunningLast = 5;

// How reading an actor's life went.
enum class LifeRead : u8 { Ok, NoComponents, NoLifeComponent, Unreadable, NoValues };

struct ActorInfo {
  uptr ptr = 0;
  u32 id = 0;
  u32 state = 0;
  Vec3 pos{};
  FixedString<64> name{};
  i32 hp = 0;
  i32 max_hp = 0;
  bool has_life = false;
  bool invincible = false;
  bool killable = false;
  LifeRead life_read = LifeRead::Ok;  // why has_life is false
};

struct ActorNear {
  uptr ptr = 0;
  Vec3 pos{};
  f32 distance = 0.0f;
  FixedString<64> name{};
  i32 hp = 0;
  i32 max_hp = 0;
  bool has_life = false;
};

enum class ActorKillResult : u8 {
  Unknown = 0,
  Gone,
  NotAllowed,
  Death,
  DeathRefused,
  Deleted,
  DeleteRefused,
};

enum class SpawnPollResult : u8 {
  Waiting = 0,
  Made,
  Failed,
};

// Calls `fn` with each readable actor in ActorMgr's red-black tree as it's walked (no list copied
// onto the stack); `fn` returns false to stop early. Returns how many actors `fn` saw.
usize for_each_actor(FnRef<bool(const ActorInfo&)> fn) noexcept;
// The same for a `fn` that never stops early.
template <typename Fn>
  requires std::is_void_v<std::invoke_result_t<Fn&, const ActorInfo&>>
usize for_each_actor(Fn&& fn) noexcept {
  return for_each_actor(FnRef<bool(const ActorInfo&)>([&fn](const ActorInfo& a) noexcept {
    fn(a);
    return true;
  }));
}

// Actor tree walk filling only ptr/name/state/pos, without the Life/invincibility reads of
// read_actor_info() (for recorders that run every frame).
usize for_each_actor_base(FnRef<bool(const ActorInfo&)> fn) noexcept;
template <typename Fn>
  requires std::is_void_v<std::invoke_result_t<Fn&, const ActorInfo&>>
usize for_each_actor_base(Fn&& fn) noexcept {
  return for_each_actor_base(FnRef<bool(const ActorInfo&)>([&fn](const ActorInfo& a) noexcept {
    fn(a);
    return true;
  }));
}

// Finds actors in any state whose name matches `name` (exact), in the game's tree order.
usize actors_named(std::string_view name, std::span<uptr> out) noexcept;

// Finds running actors other than Link within `radius` of Link or an explicit world point, nearest
// first.
usize actors_near(f32 radius, std::span<ActorNear> out) noexcept;
usize actors_near_point(Vec3 center, f32 radius, std::span<ActorNear> out) noexcept;

// Reads a single actor if it is still live in ActorMgr's tree.
bool actor_read(uptr actor, ActorInfo& out) noexcept;
// Read on the actor itself (it isn't looked for in the tree): invincible now, and whether it can be
// fought (a Death component, life with a max, not invincible from the start).
void actor_combat(uptr actor, bool& invincible, bool& killable) noexcept;

// Whether an actor read by actor_read() is spawned and updating.
constexpr bool actor_alive(const ActorInfo& a) noexcept {
  return a.state >= kActorStateRunning && a.state <= kActorStateRunningLast;
}

// Up to N entries keyed by their `actor` member, oldest first. Adding to a full set drops the
// oldest entry.
template <typename Entry, usize N>
class PerActorSet {
 public:
  Entry* find(uptr actor) noexcept {
    return actor ? entries_.find([actor](const Entry& e) { return e.actor == actor; }) : nullptr;
  }
  const Entry* find(uptr actor) const noexcept {
    return actor ? entries_.find([actor](const Entry& e) { return e.actor == actor; }) : nullptr;
  }
  // The entry for fresh.actor, adding fresh when there is none.
  Entry& find_or_add(const Entry& fresh) noexcept {
    Entry* e = find(fresh.actor);
    return e ? *e : entries_.insert_evict_front(fresh);
  }
  void remove(uptr actor) noexcept {
    entries_.erase_if([actor](const Entry& e) { return e.actor == actor; });
  }
  // Drops the entries whose actor is gone or no longer running.
  void drop_gone() noexcept {
    entries_.erase_if([](const Entry& e) {
      ActorInfo a{};
      return !actor_read(e.actor, a) || !actor_alive(a);
    });
  }

  bool empty() const noexcept { return entries_.empty(); }
  usize size() const noexcept { return entries_.size(); }
  Entry* begin() noexcept { return entries_.begin(); }
  Entry* end() noexcept { return entries_.end(); }
  const Entry* begin() const noexcept { return entries_.begin(); }
  const Entry* end() const noexcept { return entries_.end(); }

 private:
  FixedVec<Entry, N> entries_{};
};

// Reads an actor's pack name (Gyaml name at +0x260).
bool actor_pack_name(uptr actor, FixedString<64>& out) noexcept;

// Reads a placed actor's Banc PreActor InstanceId ([actor+0x3D8]+0x88).
std::optional<u64> actor_instance_id(uptr actor) noexcept;

// Bone `bone`'s world matrix (3 rows of 4) on `actor`'s model, as QueryModelGetBoneMatrix34f
// gets it; nullopt when it has no bone by that name.
std::optional<std::array<f32, 12>> actor_bone_matrix(uptr actor, const char* bone) noexcept;

// Finds a running actor by its Banc PreActor InstanceId.
uptr actor_find_instance(u64 instance_id) noexcept;

// Reads a string property from a placed actor's Banc Dynamic BYML dictionary.
bool actor_layout_string(uptr actor, std::string_view key, FixedString<64>& out) noexcept;

// Combat & lifecycle operations.
ActorKillResult actor_kill(uptr actor) noexcept;
ActorKillResult actor_despawn(uptr actor) noexcept;
bool actor_remove(uptr actor) noexcept;
// Whether `actor` is in the actor tree and in the running state band.
bool actor_running(uptr actor) noexcept;

// Spawning (fire-and-forget or tracked async handle).
bool actor_spawn_handle(std::string_view name, Vec3 pos, f32 yaw_degrees, uptr& handle,
                        u32* result = nullptr) noexcept;
SpawnPollResult actor_spawn_poll(uptr& handle, uptr& actor_out) noexcept;
void actor_spawn_cancel(uptr& handle) noexcept;

// Horse helpers (for debug > actors quick spawn Epona).
bool actor_own_horse(uptr horse) noexcept;
bool actor_calm_horse(uptr horse) noexcept;

}  // namespace gz::game
