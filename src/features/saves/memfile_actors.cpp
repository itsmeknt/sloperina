#include "features/saves/memfile_actors.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <string_view>

#include "core/math.hpp"
#include "core/string.hpp"
#include "features/saves/memfile.hpp"
#include "game/actors.hpp"
#include "game/env.hpp"
#include "game/gamedata.hpp"
#include "game/link.hpp"
#include "game/offsets.hpp"
#include "platform/log.hpp"

namespace gz::features {

namespace {

using platform::MemPerm;

// Blackboard primitive array layout inside [AIControllerBase + 0x1F8] & Actor BB [[comps+0]+0x10].
// Each table's names count/ptr sit at count_off - 0x10 and count_off - 0x08.
struct BbTableDesc {
  u16 count_off;
  u16 ptr_off;
  u16 elem_size;
  bool is_float;
};

constexpr usize kBbTablesN = 5;
constexpr u32 kBbTableMax = 256u;
constexpr usize kBbStructLen = 0x5A0u;

constexpr std::array<BbTableDesc, kBbTablesN> kBbTables = {{
    {0x0A8u, 0x0B0u, 4u, false},   // S32
    {0x120u, 0x128u, 4u, true},    // F32
    {0x198u, 0x1A0u, 1u, false},   // Bool
    {0x210u, 0x218u, 12u, true},   // Vec3f
    {0x558u, 0x560u, 4u, false},   // U32
}};

// Actor manager tree & actor fields (same in 1.0.0 and 1.1.1).
constexpr u32 kAmgrTreeRoot = 0x38u;
constexpr u32 kAnodeLeft = 0x00u;
constexpr u32 kAnodeRight = 0x08u;
constexpr u32 kAentryNode = 0x08u;
constexpr u32 kAentryActor = 0x28u;
constexpr u32 kAentryNext = 0x38u;
constexpr u32 kAentrySize = 0x40u;
constexpr u32 kActorName = 0x20u;
constexpr u32 kActorState = 0x2Cu;
constexpr u32 kActorComponents = game::off::kActorComponents;
constexpr u32 kActorPos = game::off::kActorPos;
constexpr u32 kActorRot = game::off::kActorRot;
constexpr u32 kActorForcePos = 0x358u;
constexpr u32 kActorPreActor = 0x3D8u;
constexpr u32 kActorFlags = 0x4A8u;
constexpr u32 kActorHomePos = game::off::kActorHomePos;
constexpr u32 kActorHomeFlags = 0x519u;
constexpr u32 kPreActorInstanceId = 0x88u;
constexpr u32 kCompVis = 0x10u;
constexpr u32 kCompAi = 0x48u;
constexpr u32 kCompPhysics = 0x50u;
constexpr u32 kCompBsa = 0x188u;
constexpr u32 kCompModel = 0x260u;
constexpr u32 kCompLife = 0x2B8u;
constexpr u32 kCompLiftable = 0x2C0u;
constexpr u32 kCompLifter = 0x2C8u;
constexpr u32 kCompPlayer = game::off::kCompPlayer;
constexpr u32 kLifeCur = 0x1C10u;
constexpr u32 kLifeMax = 0x1C18u;
constexpr u32 kParamVal = 0x08u;
constexpr u32 kLifterTargetLink = 0x1B0u;  // inner ActorLink in the lifter+0x1A8 holder
constexpr u32 kLifterState = 0x2B0u;
constexpr u32 kPlayerLiftFlags = 0xE40u;
constexpr u32 kBsaCurVerb = 0x54u;
constexpr u32 kBsaActionHolder = 0x1B0u;
constexpr u32 kBsaActionSlots = 0x1C0u;
constexpr u32 kBsaSlotFlags = 0x7Cu;
constexpr u32 kBsaInterruptSlot = 0x3CD0u;  // [[[bsa+0x3CD0]]+0x18] = InterruptSeq AIController
constexpr u32 kActionVerbLift = 0x2Bu;
constexpr u32 kActionVerbDrown = 0x9Du;
constexpr u16 kBsaVerbForceDirect = 0x501u;  // skip the OriginalActionVerbArg filter | restart | cancel
constexpr u32 kModelAlpha = 0x80u;
constexpr u32 kModelAlphaPrev = 0x84u;
constexpr u32 kModelFadeStep = 0x11Cu;
constexpr u32 kModelDirtyFlags = 0x120u;
constexpr u32 kModelFadeFlags = 0x128u;
constexpr u32 kModelFadeActive = 0x134u;
constexpr u32 kVisFadeFlags = 0xB0u;
constexpr i32 kTreeMaxDepth = 64;
constexpr i32 kTreeMaxVisits = 4096;
constexpr uptr kMainVtableMax = 0x6000000u;

constexpr i32 kHeldFindFrames = 45;
constexpr i32 kHeldSettleFrames = 2;
constexpr i32 kHeldSpawnTimeout = 120;
constexpr i32 kHeldReapplyBb = 4;
constexpr i32 kHeldWatchFrames = 120;
constexpr i32 kHeldSpawnedMax = 8;
constexpr i32 kCuccoWatchMax = 4;
constexpr i32 kCuccoWatchFrames = 240;
constexpr i32 kDrownRestoreTimeout = 60;
constexpr i32 kDrownJobsMax = 8;
constexpr f32 kActorDeadRadius = 30.0f;
constexpr u32 kSeenIdsMax = 1024u;

// Kokko.action.interruptdrown.module SelectorGenericFrameCounter node indices (FINDINGS 9.47).
constexpr u16 kCuccoNodeInWater = 35;
constexpr u16 kCuccoNodeLook = 125;
constexpr u16 kCuccoNodeJump = 77;
constexpr u16 kCuccoNodeJumpAir = 119;
constexpr u16 kCuccoNodeSink = 14;
constexpr u16 kCuccoNodeFadeIn = 18;
constexpr u16 kCuccoNodeLand = 31;

constinit const MemfileActorHooks* g_hooks = nullptr;

// --- guest memory -------------------------------------------------------------------------------

platform::IMemory& mem() noexcept { return *game::active_env().mem; }
uptr main_base() noexcept { return game::active_env().main_base; }
const game::BuildOffsets& build() noexcept { return *game::active_env().build; }

bool mapped(uptr a, usize n, bool write = false) noexcept {
  return a >= 0x1000u && mem().is_mapped(a, n, write ? MemPerm::ReadWrite : MemPerm::Read);
}
// The pointer at `a` (8-aligned and readable), else 0.
uptr ptr(uptr a) noexcept {
  if ((a & 7u) || !mapped(a, 8))
    return 0;
  return mem().read_ptr(a).value_or(0);
}
bool rd32(uptr a, u32& out) noexcept {
  if ((a & 3u) || !mapped(a, 4))
    return false;
  auto v = mem().read<u32>(a);
  if (!v)
    return false;
  out = *v;
  return true;
}
template <typename T>
T rd(uptr a) noexcept {
  return mem().read<T>(a).value_or(T{});
}
template <typename T>
void wr(uptr a, const T& v) noexcept {
  (void)mem().write<T>(a, v);
}
bool aligned_ok(uptr p) noexcept { return p && !(p & 7u); }

bool bytes_equal_guest(uptr a, const void* b, usize n) noexcept {
  std::array<u8, 96> buf{};
  if (n > buf.size() || !mem().read_bytes(a, {buf.data(), n}))
    return false;
  return std::memcmp(buf.data(), b, n) == 0;
}

// The NUL-ended name at `a` (up to 64 characters).
FixedString<65> guest_cstr(uptr a) noexcept {
  return game::read_guest_cstr<65>(mem(), a).value_or(FixedString<65>{});
}

// --- game state & calls (hookable for host tests) ------------------------------------------------

uptr link_actor_now() noexcept { return (g_hooks && g_hooks->link_actor) ? g_hooks->link_actor() : game::link_actor(); }

bool map_loading() noexcept {
  if (g_hooks && g_hooks->map_loading)
    return g_hooks->map_loading();
  auto gd = game::active_gamedata();
  return gd ? gd->get_bool(game::field::kIsLoadingBanc.hash).value_or(false) : false;
}

bool game_paused() noexcept {
  if (g_hooks && g_hooks->game_paused)
    return g_hooks->game_paused();
  auto gd = game::active_gamedata();
  return gd ? gd->game_paused() : false;
}

void call_request_delete(uptr actor) noexcept {
  if (g_hooks && g_hooks->request_delete)
    g_hooks->request_delete(actor, 0);
  else
    game::call_game<void(uptr, u32)>(main_base(), build().actor_delete, actor, 0u);
}

bool call_force_set_pos(uptr phys, const f32* pos, const f32* rot) noexcept {
  if (g_hooks && g_hooks->force_set_pos)
    return g_hooks->force_set_pos(phys, pos, rot, true);
  return game::call_game<bool(uptr, const f32*, const f32*, bool)>(main_base(), build().actor_force_set_pos,
                                                                   phys, pos, rot, true);
}

int call_bsa_set_verb(uptr bsa, const void* req) noexcept {
  if (g_hooks && g_hooks->bsa_set_verb)
    return g_hooks->bsa_set_verb(bsa, req, true);
  return game::call_game<int(uptr, const void*, bool)>(main_base(), build().bsa_set_action_verb, bsa, req, true);
}

bool spawn_handle(std::string_view name, Vec3 pos, f32 yaw, uptr& handle) noexcept {
  if (g_hooks && g_hooks->spawn)
    return g_hooks->spawn(name, pos, yaw, handle);
  return game::actor_spawn_handle(name, pos, yaw, handle);
}

game::SpawnPollResult spawn_poll(uptr& handle, uptr& out) noexcept {
  if (g_hooks && g_hooks->spawn_poll)
    return g_hooks->spawn_poll(handle, out);
  return game::actor_spawn_poll(handle, out);
}

void spawn_cancel(uptr& handle) noexcept {
  if (g_hooks && g_hooks->spawn_cancel)
    g_hooks->spawn_cancel(handle);
  else
    game::actor_spawn_cancel(handle);
  handle = 0;
}

// --- blackboards --------------------------------------------------------------------------------

uptr actor_ai_blackboard(uptr actor) noexcept {
  if (!mapped(actor + kActorComponents, 8))
    return 0;
  const uptr comps = ptr(actor + kActorComponents);
  if (!aligned_ok(comps) || !mapped(comps + kCompAi, 8))
    return 0;
  const uptr ai_comp = ptr(comps + kCompAi);
  if (!aligned_ok(ai_comp) || !mapped(ai_comp + 0x28u, 8))
    return 0;
  const uptr ctrl_set = ptr(ai_comp + 0x28u);
  u32 set_cnt = 0;
  if (!aligned_ok(ctrl_set) || !rd32(ctrl_set, set_cnt) || !set_cnt || set_cnt > 32u)
    return 0;
  const uptr set_arr = ptr(ctrl_set + 0x08u);
  if (!aligned_ok(set_arr) || !mapped(set_arr, static_cast<usize>(set_cnt) * 8u))
    return 0;
  for (u32 i = 0; i < set_cnt; ++i) {
    const uptr entry = ptr(set_arr + static_cast<usize>(i) * 8u);
    const uptr ctrl = aligned_ok(entry) ? ptr(entry + 0x18u) : 0;
    if (!aligned_ok(ctrl) || !mapped(ctrl, 0x200u) || ptr(ctrl + 0x1F0u) != actor)
      continue;
    const uptr bb = ptr(ctrl + 0x1F8u);
    if (aligned_ok(bb) && mapped(bb, kBbStructLen, true))
      return bb;
  }
  return 0;
}

// Actor Blackboard [[comps + 0x00] + 0x10]: used by BSA-only actors such as Cuccos.
uptr actor_own_blackboard(uptr actor) noexcept {
  if (!mapped(actor + kActorComponents, 8))
    return 0;
  const uptr comps = ptr(actor + kActorComponents);
  if (!aligned_ok(comps) || !mapped(comps, 8))
    return 0;
  const uptr bb_comp = ptr(comps);
  if (!aligned_ok(bb_comp) || !mapped(bb_comp, 0x18u))
    return 0;
  const uptr bb = ptr(bb_comp + 0x10u);
  return aligned_ok(bb) && mapped(bb, kBbStructLen, true) ? bb : 0;
}

uptr actor_blackboard(uptr actor) noexcept {
  const uptr bb = actor_ai_blackboard(actor);
  return bb ? bb : actor_own_blackboard(actor);
}

bool bb_find_named(uptr bb, usize table_idx, const char* name, uptr& val_addr, bool write) noexcept {
  if (!bb || table_idx >= kBbTablesN || !name || !name[0])
    return false;
  const u16 cnt_off = kBbTables[table_idx].count_off;
  const u16 ptr_off = kBbTables[table_idx].ptr_off;
  const u16 esz = kBbTables[table_idx].elem_size;
  u32 n_names = 0, n_vals = 0;
  if (!rd32(bb + cnt_off - 0x10u, n_names) || !rd32(bb + cnt_off, n_vals) || !n_names ||
      n_names > kBbTableMax || n_vals < n_names)
    return false;
  const uptr names = ptr(bb + cnt_off - 0x08u);
  const uptr vals = ptr(bb + ptr_off);
  if (!aligned_ok(names) || !vals || !mapped(names, static_cast<usize>(n_names) * 8u) ||
      !mapped(vals, static_cast<usize>(n_names) * esz, write))
    return false;
  const usize len = std::strlen(name) + 1u;
  for (u32 i = 0; i < n_names; ++i) {
    const uptr s = ptr(names + static_cast<usize>(i) * 8u);
    if (s && mapped(s, len) && bytes_equal_guest(s, name, len)) {
      val_addr = vals + static_cast<usize>(i) * esz;
      return true;
    }
  }
  return false;
}

bool bb_read_s32(uptr bb, const char* name, i32& out) noexcept {
  uptr p = 0;
  if (!bb_find_named(bb, 0, name, p, false))
    return false;
  out = rd<i32>(p);
  return true;
}

bool bb_write_s32(uptr bb, const char* name, i32 val) noexcept {
  uptr p = 0;
  if (!bb_find_named(bb, 0, name, p, true))
    return false;
  wr<i32>(p, val);
  return true;
}

bool bb_read_bool(uptr bb, const char* name, u8& out) noexcept {
  uptr p = 0;
  if (!bb_find_named(bb, 2, name, p, false))
    return false;
  out = rd<u8>(p) ? 1u : 0u;
  return true;
}

bool bb_write_bool(uptr bb, const char* name, u8 val) noexcept {
  uptr p = 0;
  if (!bb_find_named(bb, 2, name, p, true))
    return false;
  wr<u8>(p, val ? 1u : 0u);
  return true;
}

// --- actor helpers ------------------------------------------------------------------------------

bool starts_with(std::string_view s, std::string_view prefix) noexcept { return s.starts_with(prefix); }

bool finite_vec3(const std::array<f32, 3>& v) noexcept {
  return std::ranges::all_of(v, [](f32 x) { return x > -100000.0f && x < 100000.0f; });
}

bool finite_mat33(const std::array<f32, 9>& m) noexcept {
  return std::ranges::all_of(m, [](f32 x) { return x > -10.0f && x < 10.0f; });
}

u32 fnv1a_str(std::string_view s) noexcept {
  u32 h = 2166136261u;
  for (usize i = 0; i < 64 && i < s.size() && s[i]; ++i)
    h = (h ^ static_cast<u8>(s[i])) * 16777619u;
  return h;
}

bool actor_preactor_id(uptr actor, u64& id_out) noexcept {
  if (!mapped(actor + kActorPreActor, 8))
    return false;
  const uptr pre = ptr(actor + kActorPreActor);
  if (!aligned_ok(pre) || !mapped(pre + kPreActorInstanceId, 8))
    return false;
  const u64 id = rd<u64>(pre + kPreActorInstanceId);
  if (!id || id == ~u64{0} || id == 0xFFFFFFFFull)
    return false;
  id_out = id;
  return true;
}

// The actor's name ([actor+0x20], readable for 16 bytes), or false.
bool actor_name(uptr actor, FixedString<65>& out) noexcept {
  const uptr name_p = ptr(actor + kActorName);
  if (!name_p || !mapped(name_p, 16))
    return false;
  out = guest_cstr(name_p);
  return true;
}

u32 actor_state(uptr actor) noexcept { return rd<u32>(actor + kActorState); }

// Addresses of the life component's current and maximum values (both param objects carry a vtable
// of main's).
bool actor_life_ptrs(uptr actor, uptr& cur_out, uptr& max_out, bool write) noexcept {
  if (!mapped(actor + kActorComponents, 8))
    return false;
  const uptr comps = ptr(actor + kActorComponents);
  if (!aligned_ok(comps) || !mapped(comps + kCompLife, 8))
    return false;
  const uptr life = ptr(comps + kCompLife);
  if (!aligned_ok(life) || !mapped(life, kLifeMax + 8u))
    return false;
  const uptr cur = ptr(life + kLifeCur);
  const uptr top = ptr(life + kLifeMax);
  if (!aligned_ok(cur) || !aligned_ok(top) || !mapped(cur, kParamVal + 4u, write) || !mapped(top, kParamVal + 4u))
    return false;
  const uptr vt_cur = ptr(cur), vt_top = ptr(top);
  const uptr mb = main_base();
  if (vt_cur < mb || vt_cur - mb >= kMainVtableMax || vt_top < mb || vt_top - mb >= kMainVtableMax)
    return false;
  cur_out = cur + kParamVal;
  max_out = top + kParamVal;
  return true;
}

uptr actor_comp(uptr actor, u32 off) noexcept {
  if (!actor || !mapped(actor + kActorComponents, 8))
    return 0;
  const uptr comps = ptr(actor + kActorComponents);
  if (!aligned_ok(comps) || !mapped(comps + off, 8))
    return 0;
  const uptr c = ptr(comps + off);
  return aligned_ok(c) ? c : 0;
}

uptr actor_physics_comp(uptr actor) noexcept {
  const uptr phys = actor_comp(actor, kCompPhysics);
  return phys && mapped(phys, 0x40u) ? phys : 0;
}

bool is_cucco_name(std::string_view name) noexcept {
  return starts_with(name, "Animal_Cucco") || starts_with(name, "Animal_SuperCucco");
}

uptr actor_home_pos_addr(uptr actor, bool write) noexcept {
  if (!mapped(actor + kActorHomePos, 12, write) || !mapped(actor + kActorHomeFlags, 1))
    return 0;
  uptr at = actor + kActorHomePos;
  if (rd<u8>(actor + kActorHomeFlags) & 2u) {
    const uptr phys = actor_physics_comp(actor);
    const uptr a = phys && mapped(phys + 0x20u, 8) ? ptr(phys + 0x20u) : 0;
    const uptr b = aligned_ok(a) && mapped(a + 0x180u, 8) ? ptr(a + 0x180u) : 0;
    if (aligned_ok(b) && mapped(b + 0x10u, 12, write))
      at = b + 0x10u;
  }
  return at;
}

bool read_home_pos(uptr actor, std::array<f32, 3>& out) noexcept {
  const uptr at = actor_home_pos_addr(actor, false);
  if (!at || !read_pod(mem(), at, out))
    return false;
  return finite_vec3(out);
}

bool write_home_pos(uptr actor, const std::array<f32, 3>& in) noexcept {
  if (!finite_vec3(in))
    return false;
  const uptr at = actor_home_pos_addr(actor, true);
  return at && write_pod(mem(), at, in);
}

uptr actor_bsa_comp(uptr actor) noexcept {
  const uptr bsa = actor_comp(actor, kCompBsa);
  return bsa && mapped(bsa, 0x200u) ? bsa : 0;
}

// Sends a 0x60-byte BSAComponent::setActionVerb request (FINDINGS 9.22). 0 on success (3 = slot busy).
int bsa_request_verb(uptr bsa, u32 verb, u32 slot, u16 flags) noexcept {
  if (!bsa || !game::active_env().valid() || !build().bsa_set_action_verb)
    return -1;
  // Clear slot->flags bit 1 ("already requested this frame") so a late request isn't dropped.
  if (slot <= 4u && mapped(bsa + kBsaActionSlots + static_cast<usize>(slot) * 8u, 8)) {
    const uptr slot_obj = ptr(bsa + kBsaActionSlots + static_cast<usize>(slot) * 8u);
    if (aligned_ok(slot_obj) && mapped(slot_obj + kBsaSlotFlags, 1, true))
      wr<u8>(slot_obj + kBsaSlotFlags, static_cast<u8>(rd<u8>(slot_obj + kBsaSlotFlags) & ~2u));
  }
  alignas(8) std::array<u8, 0x60> req{};
  const auto put32 = [&](usize off, u32 v) noexcept { store_le(req.data() + off, v); };
  put32(0x00, 0x7FC00000u);
  put32(0x0C, 0x7FC00000u);
  put32(0x18, 0x7FC00000u);
  put32(0x24, 4u);
  put32(0x28, 0x11Au);
  put32(0x2C, 0x7FC00000u);
  put32(0x30, 0x7FC00000u);
  put32(0x34, 0x10u);
  put32(0x48, slot);
  put32(0x4C, verb);
  store_le(req.data() + 0x50, flags);
  return call_bsa_set_verb(bsa, req.data());
}

uptr cucco_drown_unit(uptr actor, uptr* ctrl_out) noexcept {
  if (ctrl_out)
    *ctrl_out = 0;
  const uptr bsa = actor_bsa_comp(actor);
  if (!bsa)
    return 0;
  const uptr holder = ptr(bsa + kBsaActionHolder);
  const uptr ctrl = aligned_ok(holder) && mapped(holder, 0x88u) ? ptr(holder + 0x80u) : 0;
  if (!aligned_ok(ctrl) || !mapped(ctrl, 0x200u) || ptr(ctrl + 0x1F0u) != actor)
    return 0;
  u32 n_defs = 0;
  if (!rd32(ctrl + 0x168u, n_defs) || !n_defs || n_defs > 0x15Eu)
    return 0;
  const uptr defs = ptr(ctrl + 0x170u);
  if (!aligned_ok(defs) || !mapped(defs, static_cast<usize>(n_defs) * 8u))
    return 0;
  uptr def = 0;
  for (u32 i = 0; i < n_defs; ++i) {
    const uptr d = ptr(defs + static_cast<usize>(i) * 8u);
    const uptr file = aligned_ok(d) && mapped(d, 0x18u) ? ptr(d + 0x10u) : 0;
    if (!file || !mapped(file, 0x80u) || !bytes_equal_guest(file, "AIB ", 4))
      continue;
    const u32 pool = rd<u32>(file + 0x24u);
    if (pool < 0x80u || pool > 0x1000000u || !mapped(file + pool, 40))
      continue;
    std::array<char, 40> head{};
    if (!mem().read_bytes(file + pool, {reinterpret_cast<u8*>(head.data()), head.size()}))
      continue;
    if (istarts_with(std::string_view(head.data(), head.size()), "Kokko.action.interruptdrown.module")) {
      def = d;
      break;
    }
  }
  if (!def)
    return 0;
  u32 n_units = 0;
  if (!rd32(ctrl + 0x18u, n_units) || !n_units || n_units > 64u)
    return 0;
  const uptr units = ptr(ctrl + 0x20u);
  if (!aligned_ok(units) || !mapped(units, static_cast<usize>(n_units) * 0x18u))
    return 0;
  for (u32 j = 0; j < n_units; ++j) {
    const uptr unit = ptr(units + static_cast<usize>(j) * 0x18u);
    if (aligned_ok(unit) && mapped(unit, 0x90u) && ptr(unit + 0x10u) == def) {
      if (ctrl_out)
        *ctrl_out = ctrl;
      return unit;
    }
  }
  return 0;
}

uptr unit_counter_node(uptr unit, u16 idx) noexcept {
  if (!unit || !game::active_env().valid())
    return 0;
  const uptr vt = main_base() + build().vt_frame_counter_node;
  u32 n_nodes = 0;
  if (rd32(unit + 0x60u, n_nodes) && idx < n_nodes && n_nodes <= 512u) {
    const uptr arr = ptr(unit + 0x68u);
    if (aligned_ok(arr) && mapped(arr + static_cast<usize>(idx) * 8u, 8)) {
      const uptr node = ptr(arr + static_cast<usize>(idx) * 8u);
      if (aligned_ok(node) && mapped(node, 0x60u, true) && ptr(node) == vt && ptr(node + 8u) == unit &&
          rd<u16>(node + 0x1Cu) == idx)
        return node;
    }
  }
  // Fallback scan right after the unit (as drownview does).
  usize span = 0x8000u;
  while (span >= 0x1000u && !mapped(unit, span))
    span /= 2u;
  if (span < 0x1000u)
    return 0;
  for (uptr w = unit; w < unit + span; w += 8u) {
    if (rd<u64>(w) != vt)
      continue;
    if (mapped(w, 0x60u, true) && ptr(w + 8u) == unit && rd<u16>(w + 0x1Cu) == idx)
      return w;
  }
  return 0;
}

bool unit_node_counting(uptr unit, uptr node, u16 idx) noexcept {
  if (!unit || !node || !mapped(node, 0x60u))
    return false;
  // AIControllerUnit+0x88 bitmap: slot 7 (enter) clears bit idx, slot 9 (leave) sets bit idx.
  u32 bits = 0;
  if (rd32(unit + 0x80u, bits) && idx < bits && bits <= 512u) {
    const uptr bmp = ptr(unit + 0x88u);
    const uptr word_at = bmp + static_cast<usize>(idx >> 5) * 4u;
    if (bmp && !(bmp & 3u) && mapped(word_at, 4)) {
      if (rd<u32>(word_at) & (1u << (idx & 31u)))
        return false;
    }
  }
  if (!(rd<u32>(node + 0x18u) & 2u))
    return false;
  return rd<u8>(node + 0x1Eu) == rd<u8>(node + 0x58u);
}

// Module-local blackboard ([unit + 0x20], else [ctrl + 0x1F8]).
uptr unit_local_blackboard(uptr unit, uptr ctrl, bool write) noexcept {
  const uptr ubb = unit && mapped(unit + 0x20u, 8) ? ptr(unit + 0x20u) : 0;
  if (aligned_ok(ubb) && mapped(ubb, kBbStructLen, write))
    return ubb;
  const uptr cbb = ctrl && mapped(ctrl + 0x1F8u, 8) ? ptr(ctrl + 0x1F8u) : 0;
  return aligned_ok(cbb) && mapped(cbb, kBbStructLen, write) ? cbb : 0;
}

uptr actor_model_comp(uptr actor, bool write) noexcept {
  const uptr model = actor_comp(actor, kCompModel);
  return model && mapped(model, 0x140u, write) ? model : 0;
}

uptr actor_vis_flags_addr(uptr actor, bool write) noexcept {
  const uptr vis = actor_comp(actor, kCompVis);
  return vis && mapped(vis + kVisFadeFlags, 1, write) ? vis + kVisFadeFlags : 0;
}

void capture_model_fade(uptr actor, MemfileCucco& c, bool in_drown) noexcept {
  const uptr model = actor_model_comp(actor, false);
  if (!model)
    return;
  const f32 alpha = rd<f32>(model + kModelAlpha);
  const f32 step = rd<f32>(model + kModelFadeStep);
  const u32 fflags = rd<u32>(model + kModelFadeFlags);
  const u8 active = rd<u8>(model + kModelFadeActive);
  const uptr vis_p = actor_vis_flags_addr(actor, false);
  const u8 vflags = vis_p ? rd<u8>(vis_p) : 0;
  if (!(alpha >= 0.0f && alpha <= 1.0f))
    return;
  // Ignore the normal LOD spawn fade-in (bit 0x04, active 0) on Cuccos that aren't drowning.
  const bool fading_out_or_hidden = (fflags & 0x08u) || active || (vflags & 0x30u);
  const bool fading_any = fading_out_or_hidden || alpha < 0.999f || (fflags & 0x0Cu);
  if (in_drown ? fading_any : fading_out_or_hidden) {
    c.flags |= kCuccoFFade;
    c.model_alpha = alpha;
    c.model_fade_step = (step > 0.0f && step <= 1.0f) ? step : (1.0f / 6.0f);
    c.model_fade_flags = fflags;
    c.model_fade_active = active;
    c.model_vis_flags = vflags;
  }
}

void restore_model_fade(uptr actor, const MemfileCucco& c) noexcept {
  if (!(c.flags & kCuccoFFade))
    return;
  const uptr model = actor_model_comp(actor, true);
  if (!model)
    return;
  const f32 alpha = c.model_alpha;
  if (!(alpha >= 0.0f && alpha <= 1.0f))
    return;
  const f32 step = (c.model_fade_step > 0.0f && c.model_fade_step <= 1.0f) ? c.model_fade_step : (1.0f / 6.0f);
  wr<f32>(model + kModelAlpha, alpha);
  wr<f32>(model + kModelAlphaPrev, alpha);
  wr<f32>(model + kModelFadeStep, step);
  const u32 fflags = (rd<u32>(model + kModelFadeFlags) & ~0x40CCu) | (c.model_fade_flags & 0x40CCu);
  wr<u32>(model + kModelFadeFlags, fflags);
  wr<u32>(model + kModelDirtyFlags, rd<u32>(model + kModelDirtyFlags) | 0x2500u);
  wr<u8>(model + kModelFadeActive, c.model_fade_active);
  if (const uptr vis_p = actor_vis_flags_addr(actor, true)) {
    const u8 cur = rd<u8>(vis_p);
    wr<u8>(vis_p, static_cast<u8>((cur & ~0x30u) | (c.model_vis_flags & 0x30u)));
  }
}

uptr actor_water_contact_info(uptr actor, bool write) noexcept {
  if (!actor || !mapped(actor + kActorComponents, 8))
    return 0;
  const uptr comps = ptr(actor + kActorComponents);
  const uptr phys = aligned_ok(comps) && mapped(comps + kCompPhysics, 8) ? ptr(comps + kCompPhysics) : 0;
  const uptr p20 = aligned_ok(phys) && mapped(phys + 0x20u, 8) ? ptr(phys + 0x20u) : 0;
  const uptr cct = aligned_ok(p20) && mapped(p20 + 0x10u, 8) ? ptr(p20 + 0x10u) : 0;
  const uptr c8 = aligned_ok(cct) && mapped(cct + 0x08u, 8) ? ptr(cct + 0x08u) : 0;
  const uptr wi = aligned_ok(c8) && mapped(c8 + 0x38u, 8) ? ptr(c8 + 0x38u) : 0;
  return aligned_ok(wi) && mapped(wi, 0x1D2u, write) ? wi : 0;
}

void capture_water_contact(uptr actor, MemfileCucco& out) noexcept {
  const uptr wi = actor_water_contact_info(actor, false);
  if (!wi)
    return;
  const u16 f1d0 = rd<u16>(wi + 0x1D0u);
  const u8 f190 = rd<u8>(wi + 0x190u);
  f32 depth = rd<f32>(wi + 0x120u);
  if (depth != depth || depth < -1e6f || depth > 1e6f)
    depth = 0.0f;
  if ((out.flags & kCuccoFDrown) || (f1d0 & 1u) || (f190 & 1u)) {
    out.water_1d0 = f1d0;
    out.water_190 = f190;
    out.water_depth = depth;
    out.flags |= kCuccoFWater;
  }
}

void restore_water_contact(uptr actor, const MemfileCucco& c) noexcept {
  if (!(c.flags & kCuccoFWater))
    return;
  const uptr wi = actor_water_contact_info(actor, true);
  if (!wi)
    return;
  wr<u16>(wi + 0x1D0u, c.water_1d0);
  wr<u8>(wi + 0x190u, c.water_190);
  if (c.water_depth == c.water_depth && c.water_depth > -1e6f && c.water_depth < 1e6f)
    wr<f32>(wi + 0x120u, c.water_depth);
}

void cucco_arm_water_contact(uptr actor) noexcept {
  const uptr wi = actor_water_contact_info(actor, true);
  if (!wi)
    return;
  wr<u16>(wi + 0x1D0u, static_cast<u16>(rd<u16>(wi + 0x1D0u) | 1u));
  wr<u8>(wi + 0x190u, static_cast<u8>(rd<u8>(wi + 0x190u) | 1u));
  wr<f32>(wi + 0x120u, 100.0f);
}

bool capture_cucco_state(uptr actor, u64 instance_id, u32 name_hash, MemfileCucco& out) noexcept {
  out = MemfileCucco{};
  out.instance_id = instance_id;
  out.name_hash = name_hash;
  out.active_node = 0xFFFFu;
  out.air_val = -1.0f;
  out.model_alpha = 0.0f;
  if (read_home_pos(actor, out.home_pos))
    out.flags |= kCuccoFHome;

  uptr ctrl = 0;
  const uptr unit = cucco_drown_unit(actor, &ctrl);
  if (unit && ctrl) {
    static constexpr std::array<u16, 6> kOrder = {
        kCuccoNodeSink, kCuccoNodeFadeIn, kCuccoNodeLand, kCuccoNodeJump, kCuccoNodeLook, kCuccoNodeInWater,
    };
    const uptr bsa = actor_bsa_comp(actor);
    u32 cur_verb = 0;
    const bool in_drown = bsa && rd32(bsa + kBsaCurVerb, cur_verb) && cur_verb == kActionVerbDrown;
    for (const u16 idx : kOrder) {
      const uptr n = unit_counter_node(unit, idx);
      if (n && unit_node_counting(unit, n, idx)) {
        const f32 val = rd<f32>(n + 0x20u);
        if (val == val && val >= 0.0f && val < 10000.0f) {
          out.active_node = idx;
          out.counter_val = val;
          out.flags |= kCuccoFDrown;
          break;
        }
      }
    }
    if (in_drown && !(out.flags & kCuccoFDrown))
      out.flags |= kCuccoFDrown;
    if (out.active_node == kCuccoNodeJump) {
      const uptr air = unit_counter_node(unit, kCuccoNodeJumpAir);
      if (air && unit_node_counting(unit, air, kCuccoNodeJumpAir)) {
        const f32 aval = rd<f32>(air + 0x20u);
        if (aval == aval && aval >= 0.0f && aval < 1000.0f)
          out.air_val = aval;
      }
    }
    if (const uptr local_bb = unit_local_blackboard(unit, ctrl, false)) {
      i32 lwc = 0;
      if (bb_read_s32(local_bb, "LandingWaterCount", lwc))
        out.landing_water_count = lwc;
    }
  }
  capture_model_fade(actor, out, (out.flags & kCuccoFDrown) != 0);
  capture_water_contact(actor, out);
  if (out.flags & (kCuccoFDrown | kCuccoFFade)) {
    platform::log_printf(
        "memfile save: cucco id=%#lx flags=%#x node=%u ctr=%.1f lwc=%d alpha=%.2f fflags=%#x fact=%u vflags=%#x "
        "w=(%#x,%#x,%.2f)",
        static_cast<unsigned long>(instance_id), static_cast<unsigned>(out.flags),
        static_cast<unsigned>(out.active_node), static_cast<double>(out.counter_val),
        static_cast<int>(out.landing_water_count), static_cast<double>(out.model_alpha),
        static_cast<unsigned>(out.model_fade_flags), static_cast<unsigned>(out.model_fade_active),
        static_cast<unsigned>(out.model_vis_flags), static_cast<unsigned>(out.water_1d0),
        static_cast<unsigned>(out.water_190), static_cast<double>(out.water_depth));
  }
  return out.flags != 0;
}

// --- post-load jobs: Cucco drown/fade/respawn fast-forward, watches, held blackboard re-apply ------

struct DrownJob {
  bool active = false;
  uptr actor = 0;
  MemfileCucco cucco{};
  i32 frames = 0;
  i32 delay = 0;
  bool lwc_set = false;
  bool logged_req = false;
  bool logged_enter = false;
};

struct CuccoWatch {
  bool active = false;
  uptr actor = 0;
  i32 frames = 0;
  u32 last_state = 0;
  u32 last_verb = 0;
  u8 last_force_ret = 0;
  bool logged_fade = false;
  std::array<f32, 3> last_pos{};
};

struct PostLoadState {
  std::array<DrownJob, kDrownJobsMax> drown_jobs{};
  std::array<CuccoWatch, kCuccoWatchMax> cucco_watches{};
  uptr held_reapply_actor = 0;
  i32 held_reapply_frames = 0;
  i32 held_reapply_slot = 0;
  uptr held_watch_actor = 0;
  i32 held_watch_frames = 0;
  u32 held_watch_lstate = 0;
  u32 held_watch_astate = 0;
  u32 held_watch_verb = 0;
  uptr held_spawn_handle = 0;
  uptr held_target_actor = 0;
  i32 held_settle_frames = 0;
  bool held_spawn_tried = false;
  std::array<uptr, kHeldSpawnedMax> spawned_held_actors{};
  i32 spawned_held_count = 0;
};

constinit PostLoadState g_post{};

void clear_jobs() noexcept {
  g_post.drown_jobs = {};
  g_post.cucco_watches = {};
  g_post.held_reapply_actor = 0;
  g_post.held_reapply_frames = 0;
  g_post.held_watch_actor = 0;
  g_post.held_watch_frames = 0;
  g_post.held_target_actor = 0;
  g_post.held_settle_frames = 0;
  g_post.held_spawn_tried = false;
  if (g_post.held_spawn_handle)
    spawn_cancel(g_post.held_spawn_handle);
}

f32 actor_model_alpha(uptr actor) noexcept {
  const uptr model = actor_model_comp(actor, false);
  return model ? rd<f32>(model + kModelAlpha) : 1.0f;
}

u32 actor_cur_verb(uptr actor) noexcept {
  const uptr bsa = actor_bsa_comp(actor);
  u32 v = 0;
  return bsa && rd32(bsa + kBsaCurVerb, v) ? v : 0u;
}

void watch_nearby_cucco(uptr actor, const MemfileSlot& st) noexcept {
  if (!actor || !st.have_pos || !mapped(actor + kActorPos, 12))
    return;
  std::array<f32, 3> p{};
  (void)read_pod(mem(), actor + kActorPos, p);
  const f32 dx = p[0] - static_cast<f32>(st.x), dy = p[1] - static_cast<f32>(st.y),
            dz = p[2] - static_cast<f32>(st.z);
  if (dx * dx + dy * dy + dz * dz > 15.0f * 15.0f)
    return;
  for (const auto& w : g_post.cucco_watches)
    if (w.active && w.actor == actor)
      return;
  for (auto& w : g_post.cucco_watches) {
    if (w.active)
      continue;
    const u32 astate = actor_state(actor);
    const u32 verb = actor_cur_verb(actor);
    u8 fr = 0;
    (void)bb_read_bool(actor_own_blackboard(actor), "DoForceReturnHome", fr);
    const f32 alpha = actor_model_alpha(actor);
    w = CuccoWatch{true, actor, 0, astate, verb, fr, alpha < 0.95f, p};
    platform::log_printf("memfiles: watch cucco %#lx pos=%.1f,%.1f,%.1f state=%u verb=%#x alpha=%.2f force_ret=%u",
                         static_cast<unsigned long>(actor), static_cast<double>(p[0]), static_cast<double>(p[1]),
                         static_cast<double>(p[2]), static_cast<unsigned>(astate), static_cast<unsigned>(verb),
                         static_cast<double>(alpha), static_cast<unsigned>(fr));
    return;
  }
}

bool cucco_fade_active(const MemfileCucco& c) noexcept {
  return (c.flags & kCuccoFFade) &&
         (c.model_alpha < 0.999f || (c.model_fade_flags & 0x0Cu) || c.model_fade_active ||
          (c.model_vis_flags & 0x30u));
}

// The drown module's Enter sets IsForceWarp = !IsSafeLandedFromDrown: early stages want 1 (no
// straight jump to FadeOut + SINK), SINK/FADE_IN/LAND want 0.
bool cucco_want_force_warp(const MemfileCucco& c) noexcept {
  if (c.active_node == kCuccoNodeSink || c.active_node == kCuccoNodeFadeIn || c.active_node == kCuccoNodeLand)
    return true;
  if (c.active_node == 0xFFFFu)
    return cucco_fade_active(c);
  return false;
}

void cucco_prep_drown_enter(uptr actor, const MemfileCucco& c) noexcept {
  if (const uptr own_bb = actor_own_blackboard(actor))
    (void)bb_write_bool(own_bb, "IsSafeLandedFromDrown", cucco_want_force_warp(c) ? 0u : 1u);
}

u32 bsa_slot0_verb(uptr bsa) noexcept {
  if (!bsa || !mapped(bsa + kBsaActionSlots, 8))
    return 0;
  const uptr slot0 = ptr(bsa + kBsaActionSlots);
  if (!aligned_ok(slot0) || !mapped(slot0, 0x50u))
    return 0;
  const u32 v28 = rd<u32>(slot0 + 0x28u), v4c = rd<u32>(slot0 + 0x4Cu);
  return v28 == 0x11Au ? v4c : v28;
}

bool aib_file_has_name(uptr file, const char* needle) noexcept {
  if (!file || !mapped(file, 0x80u) || !bytes_equal_guest(file, "AIB ", 4))
    return false;
  const u32 pool = rd<u32>(file + 0x24u);
  const u32 fn_off = rd<u32>(file + 0x08u);
  const std::array<u32, 2> offs = {pool, fn_off && fn_off < 0x100000u ? pool + fn_off : 0u};
  for (const u32 off : offs) {
    if (off < 0x80u || off > 0x1000000u)
      continue;
    const usize span = mapped(file + off, 96) ? 96u : (mapped(file + off, 32) ? 32u : 0u);
    if (!span)
      continue;
    std::array<char, 96> name{};
    if (!mem().read_bytes(file + off, {reinterpret_cast<u8*>(name.data()), span}))
      continue;
    for (usize i = 0; i < span && name[i]; ++i)
      if (istarts_with(std::string_view(name.data() + i, span - i), needle))
        return true;
  }
  return false;
}

// An AIController's AINB name, through its root unit or its definitions array.
bool ai_wrapper_has_name(uptr wrapper, const char* needle) noexcept {
  if (!aligned_ok(wrapper) || !mapped(wrapper, 0x1B0u, true))
    return false;
  const uptr p = ptr(wrapper + 0x20u);
  const uptr unit = aligned_ok(p) && mapped(p, 8) ? ptr(p) : 0;
  const uptr def = aligned_ok(unit) && mapped(unit, 0x18u) ? ptr(unit + 0x10u) : 0;
  const uptr file = aligned_ok(def) && mapped(def, 0x18u) ? ptr(def + 0x10u) : 0;
  if (aib_file_has_name(file, needle))
    return true;
  u32 n_defs = 0;
  if (rd32(wrapper + 0x168u, n_defs) && n_defs && n_defs <= 0x15Eu) {
    const uptr defs = ptr(wrapper + 0x170u);
    if (aligned_ok(defs) && mapped(defs, static_cast<usize>(n_defs) * 8u)) {
      for (u32 i = 0; i < n_defs; ++i) {
        const uptr d = ptr(defs + static_cast<usize>(i) * 8u);
        const uptr f = aligned_ok(d) && mapped(d, 0x18u) ? ptr(d + 0x10u) : 0;
        if (aib_file_has_name(f, needle))
          return true;
      }
    }
  }
  return false;
}

uptr bsa_interruptseq_ctrl(uptr actor, uptr bsa) noexcept {
  if (!bsa || !mapped(bsa + kBsaInterruptSlot, 8))
    return 0;
  const uptr p1 = ptr(bsa + kBsaInterruptSlot);
  const uptr p2 = aligned_ok(p1) && mapped(p1, 8) ? ptr(p1) : 0;
  const uptr w = aligned_ok(p2) && mapped(p2, 0x20u) ? ptr(p2 + 0x18u) : 0;
  if (ai_wrapper_has_name(w, "interruptseq"))
    return w;
  if (aligned_ok(w) && mapped(w, 0x200u, true) && ptr(w + 0x1F0u) == actor)
    return w;
  return 0;
}

// Enters InterruptDrown (0x9D) through InterruptSeq, as the game does (FINDINGS 9.50); falls back
// to BSAComponent::setActionVerb with flags 0x501.
int cucco_trigger_drown_interrupt(uptr actor, uptr bsa, const MemfileCucco& c, int* via_out) noexcept {
  if (via_out)
    *via_out = 0;
  cucco_prep_drown_enter(actor, c);
  if (bsa && game::active_env().valid() && build().ai_controller_update) {
    const uptr intseq = bsa_interruptseq_ctrl(actor, bsa);
    const uptr comps = mapped(actor + kActorComponents, 8) ? ptr(actor + kActorComponents) : 0;
    const uptr phys = aligned_ok(comps) && mapped(comps + kCompPhysics, 8) ? ptr(comps + kCompPhysics) : 0;
    const uptr p20 = aligned_ok(phys) && mapped(phys + 0x20u, 8) ? ptr(phys + 0x20u) : 0;
    if (intseq && aligned_ok(p20) && mapped(p20, 0x18u)) {
      const uptr cct = ptr(p20 + 0x10u);
      uptr winfo = 0, water = 0;
      u16 orig_1d0 = 0;
      u8 orig_190 = 0;
      f32 orig_depth = 0.0f, orig_f78 = 0.0f, orig_f38 = 0.0f;
      bool armed = false;

      if (aligned_ok(cct) && mapped(cct + 0x08u, 8)) {
        const uptr c8 = ptr(cct + 0x08u);
        const uptr wi = aligned_ok(c8) && mapped(c8 + 0x38u, 8) ? ptr(c8 + 0x38u) : 0;
        if (aligned_ok(wi) && mapped(wi, 0x1D2u, true)) {
          winfo = wi;
          orig_1d0 = rd<u16>(winfo + 0x1D0u);
          orig_190 = rd<u8>(winfo + 0x190u);
          orig_depth = rd<f32>(winfo + 0x120u);
          wr<u16>(winfo + 0x1D0u, static_cast<u16>(orig_1d0 | 1u));
          wr<u8>(winfo + 0x190u, static_cast<u8>(orig_190 | 1u));
          wr<f32>(winfo + 0x120u, 100.0f);
          armed = true;
        }
      } else if (mapped(p20, 0x198u)) {
        const uptr body = ptr(p20 + 0x190u);
        if (aligned_ok(body) && mapped(body, 0x218u)) {
          const uptr w = ptr(body + 0x210u);
          if (aligned_ok(w) && mapped(w, 0x7Cu, true)) {
            const f32 body_y = rd<f32>(body + 0x9Cu);
            water = w;
            orig_f78 = rd<f32>(water + 0x78u);
            orig_f38 = rd<f32>(water + 0x38u);
            wr<f32>(water + 0x78u, 1.0f);
            wr<f32>(water + 0x38u, body_y + 100.0f);
            armed = true;
          }
        }
      }

      if (armed) {
        // Clear slot0's "already requested this frame" so the interrupt's enter isn't rejected.
        if (mapped(bsa + kBsaActionSlots, 8)) {
          const uptr slot0 = ptr(bsa + kBsaActionSlots);
          if (aligned_ok(slot0) && mapped(slot0 + kBsaSlotFlags, 1, true))
            wr<u8>(slot0 + kBsaSlotFlags, static_cast<u8>(rd<u8>(slot0 + kBsaSlotFlags) & ~2u));
        }
        // Clear bit 3 ("forbid interrupt") on cur_verb's flag entry for the call.
        const u32 sv = bsa_slot0_verb(bsa);
        uptr vflag_p = 0;
        u8 orig_vflag = 0;
        if (sv < 282u && mapped(bsa + 0x4B0u + static_cast<usize>(sv) * 16u + 9u, 1, true)) {
          vflag_p = bsa + 0x4B0u + static_cast<usize>(sv) * 16u + 9u;
          orig_vflag = rd<u8>(vflag_p);
          if (orig_vflag & 8u)
            wr<u8>(vflag_p, static_cast<u8>(orig_vflag & ~8u));
          else
            vflag_p = 0;
        }

        f32 dt0 = 1.0f / 60.0f, dt1 = 1.0f / 60.0f;
        if (mapped(bsa + 0x38u, 8)) {
          const f32 a = rd<f32>(bsa + 0x38u), b = rd<f32>(bsa + 0x3Cu);
          if (a == a && a > 0.0f && a < 10.0f)
            dt0 = a;
          if (b == b && b > 0.0f && b < 10.0f)
            dt1 = b;
        }

        if (g_hooks && g_hooks->ai_ctrl_update)
          g_hooks->ai_ctrl_update(intseq, dt0, dt1);
        else
          game::call_game<void(uptr, f32, f32)>(main_base(), build().ai_controller_update, intseq, dt0, dt1);

        if (vflag_p)
          wr<u8>(vflag_p, orig_vflag);
        if (winfo) {
          wr<u16>(winfo + 0x1D0u, orig_1d0);
          wr<u8>(winfo + 0x190u, orig_190);
          wr<f32>(winfo + 0x120u, orig_depth);
        } else if (water) {
          wr<f32>(water + 0x78u, orig_f78);
          wr<f32>(water + 0x38u, orig_f38);
        }

        if (bsa_slot0_verb(bsa) == kActionVerbDrown) {
          if (via_out)
            *via_out = 1;
          return 0;
        }
      }
    }
  }
  if (via_out)
    *via_out = 2;
  return bsa_request_verb(bsa, kActionVerbDrown, 0, kBsaVerbForceDirect);
}

void queue_drown_job(uptr actor, const MemfileCucco& c, i32 delay) noexcept {
  if (!actor || !(c.flags & kCuccoFDrown))
    return;
  for (const auto& j : g_post.drown_jobs)
    if (j.active && j.actor == actor)
      return;
  for (auto& j : g_post.drown_jobs) {
    if (j.active)
      continue;
    j = DrownJob{};
    j.active = true;
    j.actor = actor;
    j.cucco = c;
    j.delay = delay;
    cucco_prep_drown_enter(actor, c);
    if (delay <= 0 && mapped(actor + kActorState, 4) && actor_state(actor) == 4u) {
      const uptr bsa = actor_bsa_comp(actor);
      u32 cur_verb = 0;
      if (bsa && (!rd32(bsa + kBsaCurVerb, cur_verb) || cur_verb != kActionVerbDrown)) {
        int via = 0;
        const int rc = cucco_trigger_drown_interrupt(actor, bsa, c, &via);
        j.logged_req = true;
        platform::log_printf("memfiles: drown_job req %#lx node=%u ctr=%.1f lwc=%d verb=%#x slot0=%#x via=%d rc=%d",
                             static_cast<unsigned long>(actor), static_cast<unsigned>(c.active_node),
                             static_cast<double>(c.counter_val), static_cast<int>(c.landing_water_count),
                             static_cast<unsigned>(cur_verb), static_cast<unsigned>(bsa_slot0_verb(bsa)), via, rc);
      }
    }
    return;
  }
}

void set_counter_elapsed(uptr node, f32 val) noexcept {
  if (node && mapped(node + 0x20u, 4, true))
    wr<f32>(node + 0x20u, val);
}

void step_drown_job(DrownJob& j) noexcept {
  if (!mapped(j.actor, kActorPreActor + 8u)) {
    j.active = false;
    return;
  }
  const u32 state = actor_state(j.actor);
  if (state >= 7u) {
    j.active = false;
    return;
  }
  if (j.delay > 0) {
    j.delay--;
    return;
  }
  j.frames++;
  if (j.frames > kDrownRestoreTimeout) {
    platform::log_printf("memfiles: drown_job timeout %#lx want=%u verb=%#x slot0=%#x state=%u",
                         static_cast<unsigned long>(j.actor), static_cast<unsigned>(j.cucco.active_node),
                         static_cast<unsigned>(actor_cur_verb(j.actor)),
                         static_cast<unsigned>(bsa_slot0_verb(actor_bsa_comp(j.actor))), static_cast<unsigned>(state));
    j.active = false;
    return;
  }
  // Wait for LOD-paused / waking Cuccos (state 5/6) to reach state 4 before spending verb retries.
  // Keep IsSafeLandedFromDrown prepared until InterruptDrown enters (held BB re-apply can clobber it).
  if (state != 4u) {
    cucco_prep_drown_enter(j.actor, j.cucco);
    return;
  }
  uptr ctrl = 0;
  const uptr unit = cucco_drown_unit(j.actor, &ctrl);
  if (!unit || !ctrl)
    return;
  const uptr bsa = actor_bsa_comp(j.actor);
  u32 cur_verb = 0;
  const bool in_drown = bsa && rd32(bsa + kBsaCurVerb, cur_verb) && cur_verb == kActionVerbDrown;
  if (!in_drown) {
    cucco_prep_drown_enter(j.actor, j.cucco);
    // InterruptSeq may have switched slot0 last frame: give bsa+0x54 a tick to confirm it.
    if (bsa_slot0_verb(bsa) == kActionVerbDrown && j.frames < 4)
      return;
    if (j.frames <= 20) {
      int via = 0;
      const int rc = cucco_trigger_drown_interrupt(j.actor, bsa, j.cucco, &via);
      if (!j.logged_req) {
        j.logged_req = true;
        platform::log_printf("memfiles: drown_job req %#lx node=%u ctr=%.1f lwc=%d verb=%#x slot0=%#x via=%d rc=%d",
                             static_cast<unsigned long>(j.actor), static_cast<unsigned>(j.cucco.active_node),
                             static_cast<double>(j.cucco.counter_val), static_cast<int>(j.cucco.landing_water_count),
                             static_cast<unsigned>(cur_verb), static_cast<unsigned>(bsa_slot0_verb(bsa)), via, rc);
      }
    }
    return;
  }
  if (!j.logged_enter) {
    j.logged_enter = true;
    platform::log_printf("memfiles: drown_job entered %#lx want=%u ctr=%.1f lwc=%d (+%df)",
                         static_cast<unsigned long>(j.actor), static_cast<unsigned>(j.cucco.active_node),
                         static_cast<double>(j.cucco.counter_val), static_cast<int>(j.cucco.landing_water_count),
                         j.frames);
  }
  // Keep the saved WaterContactInfo applied while entering and fast-forwarding InterruptDrown.
  restore_water_contact(j.actor, j.cucco);

  const uptr local_bb = unit_local_blackboard(unit, ctrl, true);
  const u16 want = j.cucco.active_node;
  if (want == 0xFFFFu) {
    if (cucco_fade_active(j.cucco))
      restore_model_fade(j.actor, j.cucco);
    j.active = false;
    return;
  }

  const uptr n35 = unit_counter_node(unit, kCuccoNodeInWater);
  const uptr n125 = unit_counter_node(unit, kCuccoNodeLook);
  const uptr n77 = unit_counter_node(unit, kCuccoNodeJump);
  const uptr n14 = unit_counter_node(unit, kCuccoNodeSink);
  const uptr n18 = unit_counter_node(unit, kCuccoNodeFadeIn);
  const uptr n31 = unit_counter_node(unit, kCuccoNodeLand);

  if (want == kCuccoNodeInWater) {
    if (n35 && unit_node_counting(unit, n35, kCuccoNodeInWater)) {
      set_counter_elapsed(n35, j.cucco.counter_val);
      j.active = false;
    }
    return;
  }
  if (want == kCuccoNodeLook) {
    if (n35 && unit_node_counting(unit, n35, kCuccoNodeInWater))
      set_counter_elapsed(n35, 30.0f);
    if (n125 && unit_node_counting(unit, n125, kCuccoNodeLook)) {
      set_counter_elapsed(n125, j.cucco.counter_val);
      j.active = false;
    }
    return;
  }
  if (want == kCuccoNodeJump) {
    if (n35 && unit_node_counting(unit, n35, kCuccoNodeInWater))
      set_counter_elapsed(n35, 30.0f);
    if (n125 && unit_node_counting(unit, n125, kCuccoNodeLook)) {
      if (local_bb && !j.lwc_set) {
        (void)bb_write_s32(local_bb, "LandingWaterCount", j.cucco.landing_water_count);
        j.lwc_set = true;
      }
      set_counter_elapsed(n125, 120.0f);
    }
    if (n77 && unit_node_counting(unit, n77, kCuccoNodeJump)) {
      if (local_bb && !j.lwc_set) {
        (void)bb_write_s32(local_bb, "LandingWaterCount", j.cucco.landing_water_count);
        j.lwc_set = true;
      }
      set_counter_elapsed(n77, j.cucco.counter_val);
      const uptr n119 = unit_counter_node(unit, kCuccoNodeJumpAir);
      if (n119 && unit_node_counting(unit, n119, kCuccoNodeJumpAir)) {
        if (j.cucco.air_val >= 0.0f)
          set_counter_elapsed(n119, j.cucco.air_val);
        else if (j.cucco.counter_val >= 10.0f)
          set_counter_elapsed(n119, 10.0f);
      }
      j.active = false;
    }
    return;
  }

  // SINK, FADE_IN or LAND: skip the jump loop through IsForceWarp / LandingWaterCount = 4.
  if (local_bb) {
    (void)bb_write_bool(local_bb, "IsForceWarp", 1);
    (void)bb_write_s32(local_bb, "LandingWaterCount", 4);
  }
  if (n35 && unit_node_counting(unit, n35, kCuccoNodeInWater))
    set_counter_elapsed(n35, 30.0f);
  if (n125 && unit_node_counting(unit, n125, kCuccoNodeLook))
    set_counter_elapsed(n125, 120.0f);
  if (n77 && unit_node_counting(unit, n77, kCuccoNodeJump))
    set_counter_elapsed(n77, 600.0f);

  if (want == kCuccoNodeSink) {
    if (n14 && unit_node_counting(unit, n14, kCuccoNodeSink)) {
      set_counter_elapsed(n14, j.cucco.counter_val);
      restore_model_fade(j.actor, j.cucco);
      j.active = false;
    }
    return;
  }
  if (n14 && unit_node_counting(unit, n14, kCuccoNodeSink))
    set_counter_elapsed(n14, 60.0f);
  if (want == kCuccoNodeFadeIn) {
    if (n18 && unit_node_counting(unit, n18, kCuccoNodeFadeIn)) {
      set_counter_elapsed(n18, j.cucco.counter_val);
      restore_model_fade(j.actor, j.cucco);
      j.active = false;
    }
    return;
  }
  if (n18 && unit_node_counting(unit, n18, kCuccoNodeFadeIn))
    set_counter_elapsed(n18, 10.0f);
  if (want == kCuccoNodeLand && n31 && unit_node_counting(unit, n31, kCuccoNodeLand)) {
    set_counter_elapsed(n31, j.cucco.counter_val);
    restore_model_fade(j.actor, j.cucco);
    j.active = false;
  }
}

// --- the actor tree -----------------------------------------------------------------------------

i32 actor_track_priority(std::string_view name, bool has_life, u32 state) noexcept {
  if (starts_with(name, "Enemy_") || starts_with(name, "Npc_"))
    return 2;
  if (starts_with(name, "Animal_") || starts_with(name, "Horse") || starts_with(name, "Epona") ||
      starts_with(name, "Cucco"))
    return 1;
  if ((starts_with(name, "Obj_") || starts_with(name, "DgnObj_") || starts_with(name, "Gimmick_")) &&
      (has_life || state >= 7u))
    return 1;
  return 0;
}

uptr actor_mgr() noexcept {
  const auto& env = game::active_env();
  if (!env.valid() || !env.build->actor_mgr_ptr)
    return 0;
  const uptr mgr = ptr(env.main_base + env.build->actor_mgr_ptr);
  return aligned_ok(mgr) && mapped(mgr + kAmgrTreeRoot, 8) ? mgr : 0;
}

// In-order walk of ActorMgr's tree; each node's entry (node - 0x08) and its duplicate chain
// (entry + 0x38) hold an actor at entry + 0x28.
template <typename Fn>
void walk_actor_tree(Fn&& fn) noexcept {
  const uptr mgr = actor_mgr();
  if (!mgr)
    return;
  std::array<uptr, kTreeMaxDepth> stack{};
  i32 depth = 0, visits = 0;
  uptr node = ptr(mgr + kAmgrTreeRoot);
  while ((node || depth) && visits < kTreeMaxVisits) {
    while (node && depth < kTreeMaxDepth) {
      if ((node & 7u) || !mapped(node, 16))
        return;
      stack[static_cast<usize>(depth++)] = node;
      node = ptr(node + kAnodeLeft);
    }
    if (node)
      return;
    node = stack[static_cast<usize>(--depth)];
    for (uptr entry = node - kAentryNode; entry && visits < kTreeMaxVisits; entry = ptr(entry + kAentryNext)) {
      visits++;
      if ((entry & 7u) || !mapped(entry, kAentrySize))
        break;
      const uptr actor = ptr(entry + kAentryActor);
      if (aligned_ok(actor) && mapped(actor, kActorPreActor + 8u))
        fn(actor);
    }
    node = ptr(node + kAnodeRight);
  }
}

// The player camera's actor: the camera holder's followed actor when it has a valid camera
// component, else Link.
uptr camera_actor() noexcept {
  const auto& env = game::active_env();
  if (!env.valid())
    return 0;
  const auto camera_ok = [&](uptr actor) noexcept -> bool {
    if (!aligned_ok(actor) || !mapped(actor + kActorComponents, 8))
      return false;
    const uptr comps = ptr(actor + kActorComponents);
    if (!aligned_ok(comps) || !mapped(comps + game::off::kPlayerCameraComponent, 8))
      return false;
    const uptr camera_c = ptr(comps + game::off::kPlayerCameraComponent);
    const usize state_span = game::off::kPlayerCameraState + 0x914u;
    const usize need = state_span > 0x2F0u ? state_span : 0x2F0u;
    if (!aligned_ok(camera_c) || !mapped(camera_c, need, true))
      return false;
    const uptr vt = ptr(camera_c);
    return vt >= env.main_base && vt - env.main_base < kMainVtableMax;
  };
  if (env.build->player_camera_holder) {
    const uptr slot_p = ptr(env.main_base + env.build->player_camera_holder);
    const uptr holder = slot_p && mapped(slot_p, 8) ? ptr(slot_p) : 0;
    const uptr holder_actor = holder ? memfile_handle_actor(mem(), holder + 0x38u) : 0;
    if (camera_ok(holder_actor))
      return holder_actor;
  }
  const uptr link = link_actor_now();
  return camera_ok(link) ? link : 0;
}

// Capture: every tracked actor once; IDs seen twice are poisoned.
struct CaptureCtx {
  MemfileSlot* st = nullptr;
  std::span<MemfileActor> actors{};
  std::span<MemfileCucco> cuccos{};
  std::span<u8> bb_pool{};
  u32 actor_count = 0;
  u32 cucco_count = 0;
  u32 bb_at = 0;
  uptr link = 0, cam_actor = 0;
  std::array<u8, kMemfileActorsMax> prio{};
  std::array<u64, kSeenIdsMax> seen_id{};
  std::array<u8, kSeenIdsMax> seen_dup{};
  u32 seen_count = 0, dup_count = 0;
};

constinit CaptureCtx g_cap{};

bool mark_id_unique(CaptureCtx& c, u64 id) noexcept {
  for (u32 i = 0; i < c.seen_count; ++i) {
    if (c.seen_id[i] != id)
      continue;
    if (!c.seen_dup[i]) {
      c.seen_dup[i] = 1;
      c.dup_count++;
      // Drop an entry already captured with this colliding ID.
      for (u32 k = 0; k < c.actor_count; ++k) {
        if (c.actors[k].instance_id == id) {
          const u32 last = --c.actor_count;
          c.actors[k] = c.actors[last];
          c.prio[k] = c.prio[last];
          break;
        }
      }
    }
    return false;
  }
  if (c.seen_count < kSeenIdsMax) {
    c.seen_id[c.seen_count] = id;
    c.seen_dup[c.seen_count] = 0;
    c.seen_count++;
  }
  return true;
}

void capture_actor_cb(CaptureCtx& c, uptr actor) noexcept {
  if (actor == c.link || actor == c.cam_actor)
    return;
  u64 id = 0;
  if (!actor_preactor_id(actor, id) || !mark_id_unique(c, id))
    return;
  FixedString<65> name{};
  if (!actor_name(actor, name))
    return;
  const u32 state = actor_state(actor);
  uptr cur_hp = 0, max_hp = 0;
  const bool has_life = actor_life_ptrs(actor, cur_hp, max_hp, false);
  const i32 prio = actor_track_priority(name.view(), has_life, state);
  if (!prio)
    return;

  u32 dst_idx = c.actor_count;
  if (dst_idx >= kMemfileActorsMax) {
    c.st->actors_truncated = true;
    if (prio < 2)
      return;
    u32 victim = kMemfileActorsMax;
    for (u32 i = 0; i < kMemfileActorsMax; ++i) {
      if (c.prio[i] < 2) {
        victim = i;
        break;
      }
    }
    if (victim >= kMemfileActorsMax)
      return;
    dst_idx = victim;
  } else {
    c.actor_count++;
  }

  MemfileActor& e = c.actors[dst_idx];
  e = MemfileActor{};
  e.instance_id = id;
  e.name_hash = fnv1a_str(name.view());
  (void)read_pod(mem(), actor + kActorPos, e.pos);
  (void)read_pod(mem(), actor + kActorRot, e.rot);
  e.state = static_cast<u8>(std::min(state, 255u));
  e.flags = static_cast<u8>((has_life ? kActorFLife : 0) | (state >= 7u ? kActorFDead : 0) |
                            (starts_with(name.view(), "Enemy_") ? kActorFEnemy : 0));
  if (has_life) {
    e.life = rd<i32>(cur_hp);
    e.max_life = rd<i32>(max_hp);
  }
  if (state < 7u && !c.bb_pool.empty()) {
    const uptr bb = actor_blackboard(actor);
    u32 got = 0;
    if (bb && c.bb_at < kMemfileBbPoolMax && capture_bb_blob(bb, c.bb_pool.subspan(c.bb_at), got)) {
      e.bb_off = c.bb_at;
      e.bb_len = got;
      c.bb_at += got;
      e.flags |= kActorFBb;
    }
  }
  if (state < 7u && is_cucco_name(name.view()) && c.cucco_count < kMemfileCuccosMax) {
    MemfileCucco cs{};
    if (capture_cucco_state(actor, id, e.name_hash, cs))
      c.cuccos[c.cucco_count++] = cs;
  }
  c.prio[dst_idx] = static_cast<u8>(prio);
}

bool transform_differs(uptr actor, const std::array<f32, 3>& pos, const std::array<f32, 9>& rot) noexcept {
  std::array<f32, 3> cp{};
  std::array<f32, 9> cr{};
  (void)read_pod(mem(), actor + kActorPos, cp);
  (void)read_pod(mem(), actor + kActorRot, cr);
  for (usize i = 0; i < 3; ++i) {
    const f32 d = cp[i] - pos[i];
    if (d > 0.01f || d < -0.01f)
      return true;
  }
  for (usize i = 0; i < 9; ++i) {
    const f32 d = cr[i] - rot[i];
    if (d > 0.001f || d < -0.001f)
      return true;
  }
  return false;
}

void actor_apply_transform(uptr actor, const std::array<f32, 3>& pos, const std::array<f32, 9>& rot) noexcept {
  if (!finite_vec3(pos))
    return;
  const bool ok_rot = finite_mat33(rot);
  bool phys_ok = false;
  const uptr phys = actor_physics_comp(actor);
  if (phys && build().actor_force_set_pos) {
    std::array<f32, 9> nan_rot{};
    nan_rot.fill(std::bit_cast<f32>(0x7FC00000u));
    phys_ok = call_force_set_pos(phys, pos.data(), ok_rot ? rot.data() : nan_rot.data());
  }
  if (!phys_ok) {
    if (mapped(actor + kActorForcePos, 12, true))
      (void)write_pod(mem(), actor + kActorForcePos, pos);
    if (mapped(actor + kActorFlags, 4, true))
      wr<u32>(actor + kActorFlags, rd<u32>(actor + kActorFlags) & ~0x8000u);
  }
  // forceSetPosAndRot only writes the physics body: LOD-paused distant actors would stay at their
  // old position, so the actor's own position and rotation are written too.
  if (mapped(actor + kActorPos, 12, true))
    (void)write_pod(mem(), actor + kActorPos, pos);
  if (ok_rot && mapped(actor + kActorRot, 36, true))
    (void)write_pod(mem(), actor + kActorRot, rot);
}

bool restore_actor_bb(const MemfileSlot& st, const MemfileActor& e, uptr actor) noexcept {
  if (!(e.flags & kActorFBb) || !st.actor_bb || e.bb_len < kBbTablesN * sizeof(u16) ||
      e.bb_off > st.actor_bb.size() || e.bb_len > st.actor_bb.size() - e.bb_off)
    return false;
  return restore_bb_blob(actor_blackboard(actor), {st.actor_bb.data() + e.bb_off, e.bb_len});
}

struct RestoreTotals {
  u32 moved = 0, hp = 0, bb = 0, dead = 0, missing = 0;
};

constinit RestoreTotals g_rest_tot{};
constinit std::array<u8, kMemfileActorsMax> g_actor_bb_done{};

void restore_actor_cb(const MemfileSlot& st, uptr actor, uptr link, uptr cam_actor,
                      std::array<u8, kMemfileActorsMax>& used, RestoreTotals& t) noexcept {
  if (actor == link || actor == cam_actor)
    return;
  u64 id = 0;
  if (!actor_preactor_id(actor, id))
    return;
  FixedString<65> name{};
  if (!actor_name(actor, name))
    return;
  const u32 state = actor_state(actor);
  const u32 nhash = fnv1a_str(name.view());
  const auto* saved = st.actors ? st.actors.as<MemfileActor>() : nullptr;

  i32 match_idx = -1;
  for (u32 i = 0; saved && i < st.actor_count; ++i) {
    if (saved[i].instance_id == id && (!saved[i].name_hash || saved[i].name_hash == nhash)) {
      match_idx = static_cast<i32>(i);
      break;
    }
  }

  if (match_idx >= 0) {
    if (used[static_cast<usize>(match_idx)])
      return;  // one live actor per saved entry
    uptr cur_hp = 0, max_hp = 0;
    const bool has_life = actor_life_ptrs(actor, cur_hp, max_hp, false);
    if (!actor_track_priority(name.view(), has_life, state))
      return;
    used[static_cast<usize>(match_idx)] = 1;
    const MemfileActor& match = saved[match_idx];
    if (match.flags & kActorFDead) {
      if (state < 7u && build().actor_delete) {
        call_request_delete(actor);
        t.dead++;
      }
      return;
    }
    if (state >= 7u)
      return;
    if (transform_differs(actor, match.pos, match.rot)) {
      actor_apply_transform(actor, match.pos, match.rot);
      t.moved++;
    }
    if ((match.flags & kActorFLife) && actor_life_ptrs(actor, cur_hp, max_hp, true)) {
      i32 want = std::max(match.life, 0);
      const i32 top = rd<i32>(max_hp);
      if (top > 0 && want > top)
        want = top;
      if (rd<i32>(cur_hp) != want) {
        wr<i32>(cur_hp, want);
        t.hp++;
      }
    }
    if (!g_actor_bb_done[static_cast<usize>(match_idx)] && restore_actor_bb(st, match, actor)) {
      g_actor_bb_done[static_cast<usize>(match_idx)] = 1;
      t.bb++;
    }
    if (is_cucco_name(name.view())) {
      const bool is_held = st.held.valid && st.held.instance_id && st.held.instance_id == id;
      const auto* cuccos = st.cuccos ? st.cuccos.as<MemfileCucco>() : nullptr;
      for (u32 ci = 0; cuccos && ci < st.cucco_count; ++ci) {
        const MemfileCucco& cc = cuccos[ci];
        if (cc.instance_id != id || (cc.name_hash && cc.name_hash != nhash))
          continue;
        if (cc.flags & kCuccoFHome)
          (void)write_home_pos(actor, cc.home_pos);
        // The held Cucco's drown/fade waits for the held phase: the bind would interrupt it.
        if (!is_held) {
          if (cc.flags & kCuccoFDrown)
            queue_drown_job(actor, cc, 0);
          else if (cucco_fade_active(cc))
            restore_model_fade(actor, cc);
        }
        break;
      }
      watch_nearby_cucco(actor, st);
    }
    return;
  }

  // Not saved: a nearby running enemy wasn't there at save time (dead then), unless the list was cut.
  if (st.actors_truncated || !st.have_pos || !build().actor_delete)
    return;
  if (state < 4u || state > 6u || !starts_with(name.view(), "Enemy_"))
    return;
  std::array<f32, 3> pos{};
  (void)read_pod(mem(), actor + kActorPos, pos);
  const f32 dx = pos[0] - static_cast<f32>(st.x), dy = pos[1] - static_cast<f32>(st.y),
            dz = pos[2] - static_cast<f32>(st.z);
  if (dx * dx + dy * dy + dz * dz <= kActorDeadRadius * kActorDeadRadius) {
    call_request_delete(actor);
    t.missing++;
  }
}

// --- the held actor -----------------------------------------------------------------------------

uptr link_lifter_comp(uptr link) noexcept {
  const uptr lifter = actor_comp(link, kCompLifter);
  return lifter && mapped(lifter, kLifterState + 4u) ? lifter : 0;
}

uptr actor_liftable_comp(uptr actor) noexcept {
  const uptr liftable = actor_comp(actor, kCompLiftable);
  return liftable && mapped(liftable, 0x280u) ? liftable : 0;
}

uptr lifter_held_actor(uptr lifter) noexcept {
  if (!lifter)
    return 0;
  u32 st = 0;
  if (!rd32(lifter + kLifterState, st) || (st & ~1u) != 2u)
    return 0;
  const uptr target = memfile_handle_actor(mem(), lifter + kLifterTargetLink);
  if (!aligned_ok(target) || !mapped(target, kActorPreActor + 8u))
    return 0;
  return actor_state(target) >= 7u ? 0 : target;
}

void record_spawned_held_actor(uptr actor) noexcept {
  if (!actor)
    return;
  for (i32 i = 0; i < g_post.spawned_held_count; ++i)
    if (g_post.spawned_held_actors[static_cast<usize>(i)] == actor)
      return;
  if (g_post.spawned_held_count < kHeldSpawnedMax)
    g_post.spawned_held_actors[static_cast<usize>(g_post.spawned_held_count++)] = actor;
  else
    g_post.spawned_held_actors[kHeldSpawnedMax - 1] = actor;
}

void apply_held_actor_state(uptr target, const MemfileHeld& h) noexcept {
  actor_apply_transform(target, h.pos, h.rot);
  if (h.flags & kHeldFLife) {
    uptr cur_hp = 0, max_hp = 0;
    if (actor_life_ptrs(target, cur_hp, max_hp, true)) {
      i32 want = std::max(h.life, 0);
      const i32 top = rd<i32>(max_hp);
      if (top > 0 && want > top)
        want = top;
      wr<i32>(cur_hp, want);
    }
  }
  if (h.actor_bb && h.actor_bb.size())
    (void)restore_bb_blob(actor_own_blackboard(target), h.actor_bb.span());
  if (h.ai_bb && h.ai_bb.size())
    (void)restore_bb_blob(actor_ai_blackboard(target), h.ai_bb.span());
  if (h.flags & kHeldFCucco) {
    if (h.cucco.flags & kCuccoFHome)
      (void)write_home_pos(target, h.cucco.home_pos);
    if (h.cucco.flags & kCuccoFWater)
      restore_water_contact(target, h.cucco);
    if (!(h.cucco.flags & kCuccoFDrown) && cucco_fade_active(h.cucco))
      restore_model_fade(target, h.cucco);
  }
}

// Link's player component, when it and his base component point back at him.
uptr link_player_component(uptr link) noexcept {
  const uptr player = actor_comp(link, kCompPlayer);
  const uptr base = actor_comp(link, game::off::kCompBase);
  if (!player || !base || !mapped(player, 0x1914u, true) || !mapped(base, 0x18A4u, true) ||
      ptr(player + 0x18u) != link || ptr(base + 0x1340u) != link)
    return 0;
  return player;
}

bool bind_held_actor(uptr link, uptr target) noexcept {
  const auto& b = build();
  if (!b.actor_link_set || !b.lifter_force_lift || !b.player_lift_anim || !b.bsa_set_action_verb)
    return false;
  const uptr lifter = link_lifter_comp(link);
  if (!lifter)
    return false;
  const uptr mb = main_base();
  alignas(8) std::array<u64, 3> link_obj = {
      b.event_req_sub_vt ? mb + b.event_req_sub_vt + 0x10u : 0u,
      0u,
      0x1FFFFFFFFull,
  };
  if (g_hooks && g_hooks->link_set)
    g_hooks->link_set(link_obj.data(), target, 0);
  else
    game::call_game<void(void*, uptr, u16)>(mb, b.actor_link_set, link_obj.data(), target, u16{0});
  static constexpr char kEmptyKey[] = "";
  const char* key_ptr = kEmptyKey;
  const bool ok = (g_hooks && g_hooks->force_lift)
                      ? g_hooks->force_lift(lifter, link_obj.data(), &key_ptr, true)
                      : game::call_game<bool(uptr, void*, const char* const*, bool)>(
                            mb, b.lifter_force_lift, lifter, link_obj.data(), &key_ptr, true);
  int bsa_rc = -1;
  if (ok) {
    if (g_hooks && g_hooks->lift_anim)
      g_hooks->lift_anim(link, link_obj.data());
    else
      game::call_game<void(uptr, void*)>(mb, b.player_lift_anim, link, link_obj.data());
    const uptr player = link_player_component(link);
    if (player && mapped(player + kPlayerLiftFlags, 4, true))
      wr<u32>(player + kPlayerLiftFlags, rd<u32>(player + kPlayerLiftFlags) | 2u);
    if (const uptr link_bsa = actor_bsa_comp(link))
      bsa_rc = bsa_request_verb(link_bsa, kActionVerbLift, 1u, 0x101u);
  }
  u32 lst_after = 0;
  (void)rd32(lifter + kLifterState, lst_after);
  platform::log_printf("memfiles: bind_held_actor target=%#lx force_lift=%d state=%u bsa_lift_rc=%d",
                       static_cast<unsigned long>(target), ok ? 1 : 0, static_cast<unsigned>(lst_after), bsa_rc);
  if (b.event_req_sub_dtor) {
    if (g_hooks && g_hooks->link_dtor)
      g_hooks->link_dtor(link_obj.data());
    else
      game::call_game<void(void*)>(mb, b.event_req_sub_dtor, link_obj.data());
  }
  return ok;
}

}  // namespace

i32 memfile_cucco_drown(uptr actor, i32* via, bool tick) noexcept {
  if (via)
    *via = 0;
  const uptr bsa = actor_bsa_comp(actor);
  if (!actor || !bsa || !game::active_env().valid())
    return -1;
  MemfileCucco c{};
  cucco_prep_drown_enter(actor, c);
  cucco_arm_water_contact(actor);
  if (!tick)
    return 0;
  if (!build().ai_controller_update)
    return -1;
  i32 local_via = 0;
  const i32 rc = cucco_trigger_drown_interrupt(actor, bsa, c, &local_via);
  if (via)
    *via = local_via;
  if (rc == 0)
    cucco_arm_water_contact(actor);
  return rc;
}

void memfile_set_actor_hooks(const MemfileActorHooks* hooks) noexcept { g_hooks = hooks; }

// --- blackboard blobs ---------------------------------------------------------------------------

bool capture_bb_blob(uptr bb, std::span<u8> dst, u32& len_out) noexcept {
  len_out = 0;
  if (!bb || !game::active_env().valid())
    return false;
  std::array<u16, kBbTablesN> counts{};
  std::array<uptr, kBbTablesN> ptrs{};
  u32 total = static_cast<u32>(kBbTablesN * sizeof(u16));
  bool any = false;
  for (usize t = 0; t < kBbTablesN; ++t) {
    u32 cnt = 0;
    if (!rd32(bb + kBbTables[t].count_off, cnt) || !cnt || cnt > kBbTableMax)
      continue;
    const uptr p = ptr(bb + kBbTables[t].ptr_off);
    const usize bytes = static_cast<usize>(cnt) * kBbTables[t].elem_size;
    if (!p || !mapped(p, bytes))
      continue;
    counts[t] = static_cast<u16>(cnt);
    ptrs[t] = p;
    total += static_cast<u32>(bytes);
    any = true;
  }
  if (!any || total > dst.size())
    return false;
  u32 at = 0;
  std::memcpy(dst.data(), counts.data(), sizeof(counts));
  at += static_cast<u32>(sizeof(counts));
  for (usize t = 0; t < kBbTablesN; ++t) {
    if (!counts[t])
      continue;
    const u32 bytes = static_cast<u32>(counts[t]) * kBbTables[t].elem_size;
    if (!mem().read_bytes(ptrs[t], {dst.data() + at, bytes}))
      return false;
    at += bytes;
  }
  len_out = total;
  return true;
}

bool restore_bb_blob(uptr bb, std::span<const u8> src) noexcept {
  if (!bb || !game::active_env().valid() || src.size() < kBbTablesN * sizeof(u16))
    return false;
  std::array<u16, kBbTablesN> counts{};
  std::memcpy(counts.data(), src.data(), sizeof(counts));
  u32 at = static_cast<u32>(sizeof(counts));
  bool wrote = false;
  for (usize t = 0; t < kBbTablesN; ++t) {
    const u32 bytes = static_cast<u32>(counts[t]) * kBbTables[t].elem_size;
    if (!counts[t])
      continue;
    if (at + bytes > src.size())
      break;
    u32 live_cnt = 0;
    if (rd32(bb + kBbTables[t].count_off, live_cnt) && live_cnt == counts[t]) {
      const uptr dst = ptr(bb + kBbTables[t].ptr_off);
      if (dst && mapped(dst, bytes, true)) {
        if (kBbTables[t].is_float) {
          for (u32 k = 0; k < bytes / 4u; ++k) {
            const f32 v = load_le<f32>(src.data() + at + k * 4u);
            if (v == v && v > -1e9f && v < 1e9f) {
              wr<f32>(dst + k * 4u, v);
              wrote = true;
            }
          }
        } else if (mem().write_bytes(dst, {src.data() + at, bytes})) {
          wrote = true;
        }
      }
    }
    at += bytes;
  }
  return wrote;
}

// --- scene actors -------------------------------------------------------------------------------

// The capture's three arrays come from the game scratch, each 16-aligned: all must fit, or a save in a
// scene with cuccos would index an empty span.
static_assert(kMemfileBbPoolMax + 15 + sizeof(MemfileActor) * kMemfileActorsMax + 15 +
                  sizeof(MemfileCucco) * kMemfileCuccosMax <=
              kGameScratchBytes);

bool capture_actors(MemfileSlot& slot, MemfilePool& pool) noexcept {
  if (!game::active_env().valid() || !actor_mgr())
    return true;
  auto scratch = game_scratch();
  g_cap.st = &slot;
  g_cap.actor_count = g_cap.cucco_count = g_cap.bb_at = 0;
  g_cap.seen_count = g_cap.dup_count = 0;
  g_cap.bb_pool = scratch.array<u8>(kMemfileBbPoolMax);
  g_cap.actors = scratch.array<MemfileActor>(kMemfileActorsMax);
  g_cap.cuccos = scratch.array<MemfileCucco>(kMemfileCuccosMax);
  g_cap.link = link_actor_now();
  g_cap.cam_actor = camera_actor();
  walk_actor_tree([](uptr actor) noexcept { capture_actor_cb(g_cap, actor); });
  if (g_cap.dup_count)
    platform::log_printf("memfiles: skipped %u colliding actor ID(s) during capture",
                         static_cast<unsigned>(g_cap.dup_count));
  const u32 bb_used = g_cap.bb_at;
  if (g_cap.actor_count) {
    slot.actors = MemfileBuf::alloc_array<MemfileActor>(pool, g_cap.actor_count);
    if (!slot.actors) {
      platform::log_printf("memfile save: out of pool memory for %u actors (%u bytes, %u KiB free)",
                           static_cast<unsigned>(g_cap.actor_count),
                           static_cast<unsigned>(g_cap.actor_count * sizeof(MemfileActor)),
                           static_cast<unsigned>(pool.free_bytes() >> 10));
      slot.actor_count = 0;
      return false;
    }
    std::memcpy(slot.actors.data(), g_cap.actors.data(), g_cap.actor_count * sizeof(MemfileActor));
    slot.actor_count = g_cap.actor_count;
  }
  if (bb_used) {
    slot.actor_bb = MemfileBuf::alloc(pool, bb_used);
    if (!slot.actor_bb) {
      platform::log_printf("memfile save: out of pool memory for actor blackboard (%u bytes, %u KiB free)",
                           static_cast<unsigned>(bb_used), static_cast<unsigned>(pool.free_bytes() >> 10));
      return false;
    }
    std::memcpy(slot.actor_bb.data(), g_cap.bb_pool.data(), bb_used);
  }
  if (g_cap.cucco_count) {
    slot.cuccos = MemfileBuf::alloc_array<MemfileCucco>(pool, g_cap.cucco_count);
    if (!slot.cuccos) {
      platform::log_printf("memfile save: out of pool memory for %u cuccos (%u bytes, %u KiB free)",
                           static_cast<unsigned>(g_cap.cucco_count),
                           static_cast<unsigned>(g_cap.cucco_count * sizeof(MemfileCucco)),
                           static_cast<unsigned>(pool.free_bytes() >> 10));
      return false;
    }
    std::memcpy(slot.cuccos.data(), g_cap.cuccos.data(), g_cap.cucco_count * sizeof(MemfileCucco));
    slot.cucco_count = g_cap.cucco_count;
  }
  slot.have_actors = true;
  return true;
}

void restore_actors_pass(const MemfileSlot& slot, usize slot_idx, bool first, bool last) noexcept {
  if (!slot.have_actors || !game::active_env().valid())
    return;
  if (first) {
    g_rest_tot = RestoreTotals{};
    g_actor_bb_done = {};
  }
  const uptr cam_actor = camera_actor();
  const uptr link = link_actor_now();
  std::array<u8, kMemfileActorsMax> used{};
  RestoreTotals t{};
  walk_actor_tree([&](uptr actor) noexcept { restore_actor_cb(slot, actor, link, cam_actor, used, t); });
  g_rest_tot.moved += t.moved;
  g_rest_tot.hp += t.hp;
  g_rest_tot.bb += t.bb;
  g_rest_tot.dead += t.dead;
  g_rest_tot.missing += t.missing;
  if (last) {
    platform::log_printf(
        "memfile %d load: actors restored (%u moved, %u hp, %u bb, %u dead, %u missing enemies removed)",
        static_cast<int>(slot_idx + 1), static_cast<unsigned>(g_rest_tot.moved), static_cast<unsigned>(g_rest_tot.hp),
        static_cast<unsigned>(g_rest_tot.bb), static_cast<unsigned>(g_rest_tot.dead),
        static_cast<unsigned>(g_rest_tot.missing));
  }
}

// --- the held actor -----------------------------------------------------------------------------

bool capture_held_actor(MemfileSlot& slot, MemfilePool& pool) noexcept {
  if (!game::active_env().valid())
    return true;
  const uptr link = link_actor_now();
  const uptr target = lifter_held_actor(link_lifter_comp(link));
  if (!target || target == link)
    return true;
  FixedString<65> name{};
  if (!actor_name(target, name))
    return true;
  FixedString<64> pack{};
  const std::string_view pack_name =
      game::actor_pack_name(target, pack) && !pack.empty() ? pack.view() : name.view();

  MemfileHeld& h = slot.held;
  h.clear();
  h.valid = true;
  (void)actor_preactor_id(target, h.instance_id);
  h.name_hash = fnv1a_str(name.view());
  const usize pn = std::min(pack_name.size(), kHeldNameLen - 1);
  std::memcpy(h.pack_name.data(), pack_name.data(), pn);
  h.pack_name[pn] = '\0';
  (void)read_pod(mem(), target + kActorPos, h.pos);
  (void)read_pod(mem(), target + kActorRot, h.rot);

  uptr cur_hp = 0, max_hp = 0;
  if (actor_life_ptrs(target, cur_hp, max_hp, false)) {
    h.flags |= kHeldFLife;
    h.life = rd<i32>(cur_hp);
    h.max_life = rd<i32>(max_hp);
  }

  const auto keep_bb = [&](uptr bb, MemfileBuf& dst) noexcept {
    auto scratch = game_scratch();
    const auto bb_scratch = scratch.array<u8>(kHeldBbMax);
    u32 len = 0;
    if (!capture_bb_blob(bb, bb_scratch, len) || !len)
      return true;
    dst = MemfileBuf::alloc(pool, len);
    if (!dst)
      return false;
    std::memcpy(dst.data(), bb_scratch.data(), len);
    return true;
  };
  if (!keep_bb(actor_own_blackboard(target), h.actor_bb) || !keep_bb(actor_ai_blackboard(target), h.ai_bb))
    return false;

  if (is_cucco_name(name.view()) || is_cucco_name(std::string_view(h.pack_name.data()))) {
    if (capture_cucco_state(target, h.instance_id, h.name_hash, h.cucco))
      h.flags |= kHeldFCucco;
  }
  return true;
}

bool held_restore_possible(const MemfileSlot& slot) noexcept {
  const auto& env = game::active_env();
  return slot.held.valid && env.valid() && env.build->actor_link_set && env.build->lifter_force_lift;
}

void begin_held_restore() noexcept {
  g_post.held_target_actor = 0;
  g_post.held_settle_frames = 0;
  g_post.held_spawn_tried = false;
  if (g_post.held_spawn_handle)
    spawn_cancel(g_post.held_spawn_handle);
}

bool step_held_restore(const MemfileSlot& st, usize slot_idx, i32 phase_frames) noexcept {
  const MemfileHeld& h = st.held;
  const uptr link = link_actor_now();
  if (!h.valid || !link || !game::active_env().valid())
    return true;
  const int n = static_cast<int>(slot_idx + 1);
  const char* pack = h.pack_name.data();
  if (st.have_pos && !memfile_link_at(st, 0))
    (void)memfile_move_link(st);

  const auto give_up = [&]() noexcept {
    memfile_restore_link_extra(st);
    return true;
  };

  if (!g_post.held_target_actor) {
    if (g_post.held_spawn_handle) {
      uptr spawned = 0;
      const auto sp = spawn_poll(g_post.held_spawn_handle, spawned);
      if (sp == game::SpawnPollResult::Made && spawned) {
        g_post.held_target_actor = spawned;
        record_spawned_held_actor(spawned);
      } else if (sp == game::SpawnPollResult::Failed || phase_frames > kHeldSpawnTimeout) {
        if (g_post.held_spawn_handle)
          spawn_cancel(g_post.held_spawn_handle);
        platform::log_printf("memfile %d load: held actor %s failed to spawn", n, pack);
        return give_up();
      } else {
        return false;
      }
    } else {
      if (h.instance_id) {
        // Any live Banc actor with the ID and name (state 5/6 included): wake or wait for the real
        // one rather than spawn a copy.
        uptr found = 0;
        walk_actor_tree([&](uptr actor) noexcept {
          if (found || actor == link)
            return;
          u64 id = 0;
          if (!actor_preactor_id(actor, id) || id != h.instance_id)
            return;
          FixedString<65> name{};
          if (!actor_name(actor, name))
            return;
          if (h.name_hash && fnv1a_str(name.view()) != h.name_hash)
            return;
          if (actor_state(actor) >= 7u)
            return;
          found = actor;
        });
        if (found)
          g_post.held_target_actor = found;
      }
      if (!g_post.held_target_actor) {
        if (h.instance_id && phase_frames < kHeldFindFrames)
          return false;
        if (!g_post.held_spawn_tried && pack[0]) {
          g_post.held_spawn_tried = true;
          delete_spawned_held_actors();
          const Vec3 spos{st.have_pos ? static_cast<f32>(st.x) : h.pos[0],
                          st.have_pos ? static_cast<f32>(st.y) : h.pos[1],
                          st.have_pos ? static_cast<f32>(st.z) : h.pos[2]};
          const f32 yaw = std::atan2(h.rot[2], h.rot[0]) * kRadToDeg;
          if (spawn_handle(std::string_view(pack), spos, yaw, g_post.held_spawn_handle))
            return false;
        }
        platform::log_printf("memfile %d load: held actor %s not found", n, pack);
        return give_up();
      }
    }
  }

  const uptr target = g_post.held_target_actor;
  if (!mapped(target, kActorPreActor + 8u))
    return give_up();
  const u32 tstate = actor_state(target);
  if (tstate >= 7u) {
    platform::log_printf("memfile %d load: held actor %s deleted before bind", n, pack);
    return give_up();
  }
  if ((tstate & ~1u) != 4u || !actor_liftable_comp(target)) {
    // Keep the Banc actor at Link while it wakes (state 6/init -> 4/5).
    actor_apply_transform(target, h.pos, h.rot);
    if (phase_frames > kHeldSpawnTimeout) {
      platform::log_printf("memfile %d load: held actor %s never became liftable (state=%u)", n, pack,
                           static_cast<unsigned>(tstate));
      return give_up();
    }
    return false;
  }

  const uptr lifter = link_lifter_comp(link);
  u32 lst = 0;
  if (lifter && rd32(lifter + kLifterState, lst) && lst != 0u) {
    drop_link_held_actor();
    if (phase_frames <= kHeldSpawnTimeout)
      return false;
  }

  if (g_post.held_settle_frames > 0) {
    g_post.held_settle_frames--;
    actor_apply_transform(target, h.pos, h.rot);
    if (g_post.held_settle_frames > 0)
      return false;
  } else if (mapped(target + kActorPos, 12)) {
    std::array<f32, 3> cur{};
    (void)read_pod(mem(), target + kActorPos, cur);
    const f32 dx = cur[0] - h.pos[0], dy = cur[1] - h.pos[1], dz = cur[2] - h.pos[2];
    if (dx * dx + dy * dy + dz * dz > 4.0f) {
      // A distant target (a grotto, an untracked pot): move it first, let LOD and physics wake.
      apply_held_actor_state(target, h);
      g_post.held_settle_frames = kHeldSettleFrames;
      return false;
    }
  }

  apply_held_actor_state(target, h);
  const bool bound = bind_held_actor(link, target);
  platform::log_printf("memfile %d load: held actor %s %#lx %s (astate=%u verb=%#x)", n, pack,
                       static_cast<unsigned long>(target), bound ? "bound" : "bind failed",
                       static_cast<unsigned>(tstate), static_cast<unsigned>(actor_cur_verb(target)));
  if (bound) {
    if (h.actor_bb && h.actor_bb.size()) {
      g_post.held_reapply_actor = target;
      g_post.held_reapply_frames = kHeldReapplyBb;
      g_post.held_reapply_slot = static_cast<i32>(slot_idx);
    }
    if ((h.flags & kHeldFCucco) && (h.cucco.flags & kCuccoFDrown))
      queue_drown_job(target, h.cucco, 0);
    g_post.held_watch_actor = target;
    g_post.held_watch_frames = kHeldWatchFrames;
    g_post.held_watch_lstate = 3u;
    if (lifter)
      (void)rd32(lifter + kLifterState, g_post.held_watch_lstate);
    g_post.held_watch_astate = tstate;
    g_post.held_watch_verb = actor_cur_verb(target);
  } else if ((h.flags & kHeldFCucco) && (h.cucco.flags & kCuccoFDrown)) {
    queue_drown_job(target, h.cucco, 0);
  }
  g_post.held_target_actor = 0;
  g_post.held_settle_frames = 0;
  memfile_restore_link_extra(st);
  return true;
}

void drop_link_held_actor() noexcept {
  const auto& env = game::active_env();
  if (!env.valid() || !env.build->lifter_drop)
    return;
  const uptr lifter = link_lifter_comp(link_actor_now());
  u32 lst = 0;
  if (lifter && rd32(lifter + kLifterState, lst) && (lst & ~1u) == 2u) {
    if (g_hooks && g_hooks->lifter_drop)
      (void)g_hooks->lifter_drop(lifter, 0, 1.0f, 0.0f);
    else
      (void)game::call_game<bool(uptr, int, f32, f32)>(env.main_base, env.build->lifter_drop, lifter, 0, 1.0f, 0.0f);
  }
}

void delete_spawned_held_actors() noexcept {
  const auto& env = game::active_env();
  if (!g_post.spawned_held_count || !env.valid() || !env.build->actor_delete)
    return;
  const uptr link = link_actor_now();
  u32 deleted = 0;
  walk_actor_tree([&](uptr actor) noexcept {
    if (actor == link)
      return;
    u64 id = 0;
    if (actor_preactor_id(actor, id))
      return;  // never a Banc actor, even at a reused address
    if (actor_state(actor) >= 7u)
      return;
    for (i32 i = 0; i < g_post.spawned_held_count; ++i) {
      auto& a = g_post.spawned_held_actors[static_cast<usize>(i)];
      if (a == actor) {
        call_request_delete(actor);
        a = 0;
        deleted++;
        break;
      }
    }
  });
  g_post.spawned_held_count = 0;
  if (deleted)
    platform::log_printf("memfiles: cleaned up %u previously spawned held actor(s)", static_cast<unsigned>(deleted));
}

void clear_post_load_jobs() noexcept { clear_jobs(); }

void step_post_load_jobs() noexcept {
  if (!game::active_env().valid())
    return;
  const uptr link = link_actor_now();
  if (map_loading() || !link) {
    clear_jobs();
    g_post.spawned_held_count = 0;
    return;
  }
  if (game_paused())
    return;
  if (g_post.held_reapply_frames > 0 && g_post.held_reapply_actor) {
    g_post.held_reapply_frames--;
    const uptr a = g_post.held_reapply_actor;
    if (g_post.held_reapply_slot >= 0 && g_post.held_reapply_slot < static_cast<i32>(kMemfileSlots) &&
        mapped(a, kActorPreActor + 8u) && actor_state(a) < 7u) {
      const MemfileHeld& h = memfile_feature().slot(static_cast<usize>(g_post.held_reapply_slot)).held;
      if (h.valid && h.actor_bb && h.actor_bb.size())
        (void)restore_bb_blob(actor_own_blackboard(a), h.actor_bb.span());
    } else {
      g_post.held_reapply_frames = 0;
    }
    if (g_post.held_reapply_frames <= 0)
      g_post.held_reapply_actor = 0;
  }
  for (auto& j : g_post.drown_jobs)
    if (j.active)
      step_drown_job(j);
  if (g_post.held_watch_frames > 0 && g_post.held_watch_actor) {
    g_post.held_watch_frames--;
    const i32 f = kHeldWatchFrames - g_post.held_watch_frames;
    const uptr w = g_post.held_watch_actor;
    const uptr lifter = link_lifter_comp(link);
    u32 lst = 99u;
    if (lifter)
      (void)rd32(lifter + kLifterState, lst);
    const bool is_mapped = mapped(w, kActorPreActor + 8u);
    const u32 ast = is_mapped ? actor_state(w) : 99u;
    const u32 verb = is_mapped ? actor_cur_verb(w) : 0u;
    if (lst != g_post.held_watch_lstate || ast != g_post.held_watch_astate || verb != g_post.held_watch_verb) {
      std::array<f32, 3> p{};
      if (is_mapped && mapped(w + kActorPos, 12))
        (void)read_pod(mem(), w + kActorPos, p);
      const f32 alpha = is_mapped ? actor_model_alpha(w) : -1.0f;
      platform::log_printf(
          "memfiles: held +%df target=%#lx lifter_st=%u->%u astate=%u->%u verb=%#x->%#x alpha=%.2f pos=%.1f,%.1f,%.1f",
          f, static_cast<unsigned long>(w), static_cast<unsigned>(g_post.held_watch_lstate), static_cast<unsigned>(lst),
          static_cast<unsigned>(g_post.held_watch_astate), static_cast<unsigned>(ast),
          static_cast<unsigned>(g_post.held_watch_verb), static_cast<unsigned>(verb), static_cast<double>(alpha),
          static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<double>(p[2]));
      g_post.held_watch_lstate = lst;
      g_post.held_watch_astate = ast;
      g_post.held_watch_verb = verb;
    }
    if (!is_mapped || ast >= 7u || g_post.held_watch_frames <= 0)
      g_post.held_watch_actor = 0;
  }
  for (auto& w : g_post.cucco_watches) {
    if (!w.active)
      continue;
    w.frames++;
    if (w.frames > kCuccoWatchFrames || !mapped(w.actor, kActorPreActor + 8u)) {
      if (w.frames <= kCuccoWatchFrames)
        platform::log_printf("memfiles: cucco +%df %#lx unmapped", w.frames, static_cast<unsigned long>(w.actor));
      w.active = false;
      continue;
    }
    const u32 ast = actor_state(w.actor);
    const u32 verb = actor_cur_verb(w.actor);
    u8 fr = 0;
    (void)bb_read_bool(actor_own_blackboard(w.actor), "DoForceReturnHome", fr);
    const f32 alpha = actor_model_alpha(w.actor);
    std::array<f32, 3> p{};
    if (mapped(w.actor + kActorPos, 12))
      (void)read_pod(mem(), w.actor + kActorPos, p);
    const f32 dx = p[0] - w.last_pos[0], dy = p[1] - w.last_pos[1], dz = p[2] - w.last_pos[2];
    const bool jumped = dx * dx + dy * dy + dz * dz > 25.0f;
    const bool fade_now = alpha < 0.95f && !w.logged_fade;
    if (ast != w.last_state || verb != w.last_verb || fr != w.last_force_ret || fade_now || jumped) {
      platform::log_printf(
          "memfiles: cucco +%df %#lx state=%u->%u verb=%#x->%#x alpha=%.2f force_ret=%u pos=%.1f,%.1f,%.1f",
          w.frames, static_cast<unsigned long>(w.actor), static_cast<unsigned>(w.last_state),
          static_cast<unsigned>(ast), static_cast<unsigned>(w.last_verb), static_cast<unsigned>(verb),
          static_cast<double>(alpha), static_cast<unsigned>(fr), static_cast<double>(p[0]), static_cast<double>(p[1]),
          static_cast<double>(p[2]));
      w.last_state = ast;
      w.last_verb = verb;
      w.last_force_ret = fr;
      if (fade_now)
        w.logged_fade = true;
      w.last_pos = p;
    }
    if (ast >= 7u)
      w.active = false;
  }
}

}  // namespace gz::features
