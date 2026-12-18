#include "features/debug/objectorder.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <span>

#include "app/binds.hpp"
#include "app/remote_args.hpp"
#include "app/ui/builder.hpp"
#include "core/binary.hpp"
#include "core/math.hpp"
#include "core/string.hpp"
#include "core/version.hpp"
#include "game/actors.hpp"
#include "game/env.hpp"
#include "game/gamedata.hpp"
#include "game/link.hpp"
#include "game/offsets.hpp"
#include "game/phive.hpp"
#include "platform/fs.hpp"
#include "platform/log.hpp"
#include "platform/memory.hpp"
#include "platform/time.hpp"

// Object order, OORD v7: see objectorder.hpp and sloperina/src/ootgz/objectorder.c (the original
// notes) plus docs/FINDINGS.md 9.53-9.58. This is a straight C++23 port of the old C recorder:
// the record and header layouts are unchanged, so object_order_read.py reads both builds' logs.
namespace gz::features {

namespace {

using platform::MemPerm;

constexpr u32 kMagic = 0x44524F4Fu;  // "OORD"
constexpr u16 kVersion = 7u;
constexpr usize kRecSize = 72u;
constexpr usize kStrMax = 59u;
constexpr u32 kRingRecords = 16384u;
constexpr std::string_view kDir = platform::sd_path<"object-order">();
constexpr std::string_view kSupportedVersion = "1.1.1";

enum Kind : u8 {
  kArm = 1,
  kLoad = 2,
  kActorAdd = 4,
  kActorDel = 5,
  kBodyAdd = 6,
  kBodyDel = 7,
  kStr = 9,
  kEnd = 10,
  kScene = 13,
  kSceneComp = 14,
  kActorPhive = 15,
  kShape = 16,
  kShapeInst = 17,
  kScmgr = 18,
  kTile = 19,
  kOwner = 20,
  kBodyMeta = 21,
  kMesh = 22,
  kMeshOrder = 25,
};

struct Record {
  u32 frame;
  u8 kind;
  u8 sub;
  u16 name_id;
  u32 a, b, c, d;
  u64 addr, id, x0;
  f32 f[6];
};
static_assert(sizeof(Record) == kRecSize, "the record layout the reader expects");

struct Header {
  u32 magic;
  u16 version;
  u16 rec_size;
  u32 game_rev;
  u32 main_base;
  u32 start_frame;
  u32 tick_hz;
  u32 flags;
  std::array<char, 40> version_str;
  std::array<char, 40> map;
};
static_assert(sizeof(Header) == 108, "the header layout the reader expects");

struct StrEntry {
  u16 id;
  FixedString<64> text;
};

struct OwnerSig {
  uptr owner, actor, vt;
  u64 flags, iid;
};

struct TileSig {
  uptr slot, loaded, handle;
  u32 flags, coords;
};

constexpr usize kStrCache = 256;
constexpr usize kSetSlots = 4096;
constexpr usize kActorsMax = 1024;
constexpr usize kBodiesMax = 2048;
constexpr u32 kMaxBodies = 20000;
constexpr usize kOwnersSeenSlots = 4096;
constexpr usize kShapeSeenSlots = 8192;
constexpr usize kMeshSeenSlots = 4096;
constexpr usize kMeshQueueCap = kMeshSeenSlots;
constexpr usize kSceneComponentsMax = 64;
constexpr usize kScmgrSlotCount = 16;
constexpr usize kStreamThreshold = 64;
constexpr u32 kStreamMaxFrames = 30;
constexpr usize kStreamChunk = 64u * 1024u;

constexpr u32 kActorPreActor = 0x3D8u;
constexpr u32 kPreDynamic = 0xB0u;
constexpr u32 kPrePhive = 0xC0u;
constexpr u32 kBymlDict = 0xC1u;
constexpr u32 kActorState = 0x2C;

constexpr u32 kBodySize = 0xC0u;
constexpr u32 kBodiesPerPage = 42u;
constexpr u32 kBodyPos = 0x30u;
constexpr u32 kBodyFlags = 0x50u;
constexpr u32 kBodyId = 0x58u;
constexpr u32 kBodyFilter = 0x5Cu;
constexpr u32 kBodyBox = 0x60u;
constexpr u32 kBodyShape = 0x78u;
constexpr u32 kBodyMotion = 0x80u;
constexpr u32 kBodyOwner = 0xB8u;
constexpr u32 kOwnerState = 0x70u;
constexpr u32 kOwnerActor = 0x108u;
constexpr u32 kOwnerHitMask = 0x120u;
constexpr u32 kOwnerLayer = 0x150u;

constexpr u32 kWorldBodyBlocks = 0x48u;
constexpr u32 kWorldBodyCapacity = 0x130u;

constexpr u32 kShapeTypeCompound = 9u;
constexpr u32 kShapeTypeMesh = 7u;
constexpr u32 kShapeInstanceSize = 0x40u;
constexpr u32 kShapeInstanceShape = 0x30u;
constexpr u32 kShapeInstanceMax = 8192u;
constexpr int kShapeDepthMax = 3;

constexpr u32 kMeshBitScaleInv = 0x50u;
constexpr u32 kMeshSections = 0x88u;
constexpr u32 kMeshSectionSize = 0x40u;
constexpr u32 kMeshSectionPrimitives = 0x08u;
constexpr u32 kMeshSectionVertices = 0x10u;
constexpr u32 kMeshSectionOffset = 0x20u;
constexpr i32 kMeshUnquantised = 0x7FFFFFFF;
constexpr f32 kMeshFloorY = 0.5f;
constexpr u32 kMeshMaxSections = 256u;
constexpr u32 kMeshMaxTris = 2000000u;
constexpr u32 kMeshHashChunk = 1024u;
constexpr u32 kMeshTimesliceUs = 2000u;
constexpr u32 kMeshWorkPerFrameMax = 32768u;
constexpr usize kMeshHashBytesPerFrameMax = 512u * 1024u;

constexpr u32 kSceneCurrent = 0x1F0u;
constexpr u32 kSceneCount = 0x50u;
constexpr u32 kSceneComponents = 0x58u;
constexpr u32 kSceneScmgrSlot = 10u;

constexpr u32 kScmgrSlotOff = 0x40u;
constexpr u32 kScmgrSlotStride = 0x48u;
constexpr u32 kScmgrTileList = 5u;
constexpr u32 kTileSlotSize = 0x40u;

enum MeshStage : u8 {
  kMeshStageInit = 0,
  kMeshStageNextSection,
  kMeshStageHashVerts,
  kMeshStageHashPrims,
  kMeshStageTriangles,
  kMeshStageFinish,
};

struct MeshJob {
  uptr shape;
  u32 frame;
  uptr sec_at;
  uptr prim;
  uptr verts;
  u64 order_hash;
  u64 geom_hash;
  std::array<f32, 3> inv;
  f32 total, floor_a, wall_a, ceil_a;
  u32 sections, sec_n, si;
  u32 tris, prim_total, vert_total;
  u32 prim_n, vert_bytes, vcount, pi, hash_off;
  std::array<i32, 3> so;
  u8 stage;
  bool inv_ok, unq;
};

struct ActorWalk {
  uptr ptr;
  u32 state;
  Vec3 pos;
  FixedString<64> name;
  FixedString<64> pack;
};

struct State {
  std::array<Record, kRingRecords> ring{};
  u32 records = 0;
  bool armed = false;
  u32 start_frame = 0;
  u32 ticks = 0;
  u64 cost_sum = 0;
  u64 cost_max = 0;
  std::array<char, 40> map_name{};

  std::array<StrEntry, kStrCache> str_cache{};
  usize str_cache_n = 0;
  u16 str_next_id = 0;

  std::array<uptr, kSetSlots> ht_prev{};
  std::array<uptr, kSetSlots> ht_cur{};

  std::array<ActorWalk, kActorsMax> cur_actors{};
  std::array<uptr, kActorsMax> prev_actors{};
  usize n_prev_actors = 0;

  std::array<uptr, kBodiesMax> cur_bodies{};
  std::array<uptr, kBodiesMax> prev_bodies{};
  std::array<u32, kBodiesMax> cur_body_where{};
  std::array<u32, kBodiesMax> prev_body_where{};
  usize n_cur_bodies = 0;
  usize n_prev_bodies = 0;
  std::array<uptr, kBodiesMax> new_shapes{};
  usize n_new_shapes = 0;

  std::array<OwnerSig, kOwnersSeenSlots> owner_seen{};
  std::array<uptr, kShapeSeenSlots> shape_seen{};
  std::array<uptr, kMeshSeenSlots> mesh_seen{};
  std::array<MeshJob, kMeshQueueCap> mesh_jobs{};
  u32 mesh_head = 0;
  u32 mesh_tail = 0;
  u32 mesh_count = 0;

  uptr scene_last = 0, scene_last_mgr = 0, scene_last_components = 0;
  u32 scene_last_count = 0;
  std::array<uptr, kSceneComponentsMax> scene_last_ptr{};
  std::array<uptr, kSceneComponentsMax> scene_last_vt{};
  bool scene_have = false;
  uptr scmgr_ptr = 0;

  std::array<TileSig, kScmgrSlotCount> active_prev{};
  int active_prev_n = 0;
  uptr builtin_prev_loaded = 0;
  u8 builtin_prev_state = 0;
  uptr builtin_prev_mgr = 0;
  u32 builtin_prev_grid = 0, builtin_prev_active = 0;
  bool builtin_prev_valid = false;

  std::array<char, 160> stream_path{};
  std::array<char, 64> stream_name{};
  bool stream_ok = false;
  u32 flushed = 0;
  u32 flush_wait = 0;
  u32 last_records = 0;
  platform::IFileSystem* fs_ptr = nullptr;
  std::array<u8, kStreamChunk> stream_buf{};

  // inverted so the constinit State stays all zero (.bss): default is on
  bool object_order_off = false;
};

constinit State g{};

// --- readers (through IMemory, so host fakes and SafeMem use the same paths) -------------------

template <typename T>
T rd(const game::GameEnv& env, uptr addr) noexcept {
  if (!env || !addr || (addr & (alignof(T) - 1u)) != 0)
    return T{};
  return env.mem->read<T>(addr).value_or(T{});
}

template <typename T>
T rd_any(const game::GameEnv& env, uptr addr) noexcept {
  T v{};
  if (!env || !addr || !env.mem->read_bytes(addr, bytes_of(v)).has_value())
    return T{};
  return v;
}

uptr rdptr(const game::GameEnv& env, uptr addr) noexcept { return rd<uptr>(env, addr); }

bool mapped(const game::GameEnv& env, uptr addr, usize size) noexcept {
  return env && env.mem->is_mapped(addr, size, MemPerm::Read);
}

bool sane_f(f32 f) noexcept { return is_bounded(f, 1e7f); }

bool same_text(std::string_view a, std::string_view b) noexcept { return a == b; }

bool supported_build(const game::GameEnv& env) noexcept {
  return env && env.build && env.build->version == kSupportedVersion;
}

template <usize N>
std::string_view cstr_of(const std::array<char, N>& buf) noexcept {
  return cstr_view(buf.data(), buf.size());
}

// --- strings -----------------------------------------------------------------------------------

Record* emit(u8 kind, u32 frame) noexcept {
  const u32 i = g.records++;
  Record& r = g.ring[i % kRingRecords];
  r = Record{};
  r.kind = kind;
  r.frame = frame;
  return &r;
}

u16 str_id(std::string_view s, u32 frame) noexcept {
  if (s.empty())
    return 0;
  for (usize i = 0; i < g.str_cache_n; ++i)
    if (g.str_cache[i].text.view() == s)
      return g.str_cache[i].id;
  usize len = 0;
  while (len < s.size() && len < kStrMax && s[len] != '\0')
    ++len;
  u16 id = g.str_next_id++;
  if (!id)
    id = g.str_next_id = 1;
  Record* r = emit(kStr, frame);
  r->a = id;
  if (len)
    std::memcpy(reinterpret_cast<u8*>(r) + 12, s.data(), len);
  if (g.str_cache_n < kStrCache) {
    StrEntry& e = g.str_cache[g.str_cache_n++];
    e.id = id;
    e.text.assign(sv_slice(s, 0, len));
  }
  return id;
}

// --- address sets ------------------------------------------------------------------------------

void ht_clear(std::array<uptr, kSetSlots>& ht) noexcept { ht.fill(0); }

u32 ht_slot(uptr v) noexcept { return static_cast<u32>((v >> 4) * 2654435761u) & (kSetSlots - 1u); }

void ht_add(std::array<uptr, kSetSlots>& ht, uptr v) noexcept {
  const u32 i = ht_slot(v);
  for (u32 k = 0; k < kSetSlots; ++k) {
    const u32 j = (i + k) & (kSetSlots - 1u);
    if (!ht[j] || ht[j] == v) {
      ht[j] = v;
      return;
    }
  }
}

bool ht_has(const std::array<uptr, kSetSlots>& ht, uptr v) noexcept {
  const u32 i = ht_slot(v);
  for (u32 k = 0; k < kSetSlots; ++k) {
    const u32 j = (i + k) & (kSetSlots - 1u);
    if (!ht[j])
      return false;
    if (ht[j] == v)
      return true;
  }
  return false;
}

// --- actors ------------------------------------------------------------------------------------

void actor_layout_field(const game::GameEnv& env, uptr actor, uptr field_off, u32& off, u32& type,
                        uptr& file) noexcept {
  off = type = 0;
  file = 0;
  const uptr pre = rdptr(env, actor + kActorPreActor);
  if (!pre || (pre & 7u) || !mapped(env, pre + field_off, 16))
    return;
  const uptr f = rdptr(env, pre + field_off);
  const u32 o = rd<u32>(env, pre + field_off + 8);
  const u32 t = rd<u32>(env, pre + field_off + 12);
  if (!f || t != kBymlDict)
    return;
  off = o;
  type = t;
  file = f;
}

usize actors_step(const game::GameEnv& env, u32 frame) noexcept {
  const uptr link = game::link_actor();
  usize n = 0;
  game::for_each_actor_base([&](const game::ActorInfo& a) noexcept {
    if (a.ptr == link || n >= kActorsMax)
      return true;
    if (a.name.empty() || a.name.view() == "?")
      return true;
    ActorWalk& w = g.cur_actors[n];
    w.ptr = a.ptr;
    w.state = a.state;
    w.pos = a.pos;
    w.name = a.name;
    FixedString<64> pack{};
    if (!game::actor_pack_name(a.ptr, pack))
      pack.clear();
    w.pack = pack;
    ++n;
    return true;
  });

  ht_clear(g.ht_prev);
  for (usize i = 0; i < g.n_prev_actors; ++i)
    ht_add(g.ht_prev, g.prev_actors[i]);
  ht_clear(g.ht_cur);
  for (usize i = 0; i < n; ++i)
    ht_add(g.ht_cur, g.cur_actors[i].ptr);

  for (usize i = 0; i < n; ++i) {
    const ActorWalk& a = g.cur_actors[i];
    if (ht_has(g.ht_prev, a.ptr))
      continue;
    const u64 id = game::actor_instance_id(a.ptr).value_or(0);
    u32 off = 0, type = 0, phive_off = 0, phive_type = 0;
    uptr file = 0, phive_file = 0;
    actor_layout_field(env, a.ptr, kPreDynamic, off, type, file);
    actor_layout_field(env, a.ptr, kPrePhive, phive_off, phive_type, phive_file);
    const u16 name = str_id(a.name.view(), frame);
    const u16 pack = a.pack.empty() ? 0 : str_id(a.pack.view(), frame);
    Record* r = emit(kActorAdd, frame);
    r->name_id = name;
    r->a = static_cast<u32>(i);
    r->b = a.state;
    r->c = off;
    r->d = static_cast<u32>(pack) | (type << 16);
    r->addr = a.ptr;
    r->id = id;
    r->x0 = file;
    r->f[0] = a.pos.x;
    r->f[1] = a.pos.y;
    r->f[2] = a.pos.z;
    if (phive_file) {
      Record* pr = emit(kActorPhive, frame);
      pr->addr = a.ptr;
      pr->id = id;
      pr->x0 = phive_file;
      pr->a = phive_off;
      pr->b = phive_type;
    }
  }
  for (usize i = 0; i < g.n_prev_actors; ++i)
    if (!ht_has(g.ht_cur, g.prev_actors[i])) {
      Record* r = emit(kActorDel, frame);
      r->addr = g.prev_actors[i];
      r->a = static_cast<u32>(i);
    }
  const usize keep = std::min(n, kActorsMax);
  for (usize i = 0; i < keep; ++i)
    g.prev_actors[i] = g.cur_actors[i].ptr;
  g.n_prev_actors = keep;
  return n;
}

// --- owners and bodies -------------------------------------------------------------------------

void owners_forget() noexcept { g.owner_seen.fill(OwnerSig{}); }

bool owner_actor_name(const game::GameEnv& env, uptr actor, FixedString<64>& out) noexcept {
  out.clear();
  if (!actor)
    return false;
  auto name_ptr = env.follow(actor, {game::off::kActorName});
  if (!name_ptr)
    return false;
  auto text = env.read_cstr<64>(*name_ptr);
  if (!text || text->empty())
    return false;
  for (const char c : text->view()) {
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
      return false;
  }
  out = *text;
  return true;
}

void owner_note(const game::GameEnv& env, uptr owner, u32 frame) noexcept {
  if (!owner || !mapped(env, owner, 8))
    return;
  const uptr vt = rdptr(env, owner);
  const u64 flags = rd<u64>(env, owner + kOwnerState);
  const uptr link = rdptr(env, owner + kOwnerActor);
  const uptr actor = link ? rdptr(env, link + 8) : 0;
  const u64 iid = actor ? game::actor_instance_id(actor).value_or(0) : 0;
  const u32 astate = actor ? rd<u32>(env, actor + kActorState) : 0;
  FixedString<64> aname{};
  const bool has_name = actor && owner_actor_name(env, actor, aname);

  const u32 i = static_cast<u32>((owner >> 4) * 2654435761u) & (kOwnersSeenSlots - 1u);
  u32 at = static_cast<u32>(kOwnersSeenSlots);
  for (u32 k = 0; k < kOwnersSeenSlots; ++k) {
    const u32 j = (i + k) & (kOwnersSeenSlots - 1u);
    if (g.owner_seen[j].owner == owner || !g.owner_seen[j].owner) {
      at = j;
      break;
    }
  }
  if (at == kOwnersSeenSlots)
    return;
  OwnerSig& slot = g.owner_seen[at];
  if (slot.owner == owner && slot.actor == actor && slot.vt == vt && slot.flags == flags && slot.iid == iid)
    return;
  slot = OwnerSig{owner, actor, vt, flags, iid};

  const u16 name = has_name ? str_id(aname.view(), frame) : 0;
  Record* r = emit(kOwner, frame);
  r->addr = owner;
  r->id = actor;
  r->x0 = vt;
  r->name_id = name;
  r->a = static_cast<u32>(flags);
  r->b = static_cast<u32>(flags >> 32);
  r->c = static_cast<u32>(iid);
  r->d = static_cast<u32>(iid >> 32);
  r->sub = static_cast<u8>(astate & 0xFFu);
}

void body_meta_note(const game::GameEnv& env, uptr body, u32 frame) noexcept {
  Record* r = emit(kBodyMeta, frame);
  const u64 flags = rd<u64>(env, body + kBodyFlags);
  r->addr = body;
  r->a = static_cast<u32>(flags);
  r->b = static_cast<u32>(flags >> 32);
  r->c = rd<u32>(env, body + kBodyId);
  r->d = rd<u32>(env, body + kBodyFilter);
  for (u32 i = 0; i < 6; ++i)
    r->f[i] = rd<f32>(env, body + kBodyBox + i * 4u);
}

void bodies_step(const game::GameEnv& env, u32 frame) noexcept;

// --- shapes and meshes (forward declarations) --------------------------------------------------

void shape_note(const game::GameEnv& env, uptr shape, u32 frame, int depth) noexcept;

void mesh_jobs_clear() noexcept {
  g.mesh_head = 0;
  g.mesh_tail = 0;
  g.mesh_count = 0;
}

void shapes_forget() noexcept {
  g.shape_seen.fill(0);
  g.mesh_seen.fill(0);
  mesh_jobs_clear();
}

bool shape_once(uptr shape) noexcept {
  const u32 i = static_cast<u32>((shape >> 4) * 2654435761u) & (kShapeSeenSlots - 1u);
  for (u32 k = 0; k < kShapeSeenSlots; ++k) {
    const u32 j = (i + k) & (kShapeSeenSlots - 1u);
    if (!g.shape_seen[j]) {
      g.shape_seen[j] = shape;
      return true;
    }
    if (g.shape_seen[j] == shape)
      return false;
  }
  return false;
}

bool mesh_once(uptr shape) noexcept {
  const u32 i = static_cast<u32>((shape >> 4) * 2654435761u) & (kMeshSeenSlots - 1u);
  for (u32 k = 0; k < kMeshSeenSlots; ++k) {
    const u32 j = (i + k) & (kMeshSeenSlots - 1u);
    if (!g.mesh_seen[j]) {
      g.mesh_seen[j] = shape;
      return true;
    }
    if (g.mesh_seen[j] == shape)
      return false;
  }
  return false;
}

bool mesh_view(const game::GameEnv& env, uptr base, uptr field, uptr& at, u32& count, usize elem) noexcept {
  if (!mapped(env, base + field, 8))
    return false;
  const i32 off = rd_any<i32>(env, base + field);
  const i32 n = rd_any<i32>(env, base + field + 4);
  if (n < 0)
    return false;
  if (!n) {
    at = 0;
    count = 0;
    return true;
  }
  if (static_cast<usize>(n) > 100000000u / (elem ? elem : 1))
    return false;
  const isize p = static_cast<isize>(base + field) + static_cast<isize>(off);
  if (p <= 0 || !mapped(env, static_cast<uptr>(p), static_cast<usize>(n) * elem))
    return false;
  at = static_cast<uptr>(p);
  count = static_cast<u32>(n);
  return true;
}

bool mesh_vertex(const game::GameEnv& env, uptr verts, bool unq, const std::array<i32, 3>& so,
                 const std::array<f32, 3>& inv, u8 idx, std::array<f32, 3>& out) noexcept {
  if (unq) {
    const uptr at = verts + static_cast<uptr>(idx) * 12u;
    if (!mapped(env, at, 12))
      return false;
    out[0] = rd_any<f32>(env, at);
    out[1] = rd_any<f32>(env, at + 4);
    out[2] = rd_any<f32>(env, at + 8);
    return true;
  }
  const uptr at = verts + static_cast<uptr>(idx) * 6u;
  if (!mapped(env, at, 6))
    return false;
  out[0] = (static_cast<f32>(so[0]) + static_cast<f32>(rd_any<u16>(env, at))) * inv[0];
  out[1] = (static_cast<f32>(so[1]) + static_cast<f32>(rd_any<u16>(env, at + 2))) * inv[1];
  out[2] = (static_cast<f32>(so[2]) + static_cast<f32>(rd_any<u16>(env, at + 4))) * inv[2];
  return true;
}

void mesh_triangle(const std::array<f32, 3>& a, const std::array<f32, 3>& b,
                   const std::array<f32, 3>& c, f32& total, f32& floor_a, f32& wall_a,
                   f32& ceil_a) noexcept {
  const f32 ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
  const f32 vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
  const f32 nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
  const f32 len = fast_sqrtf(nx * nx + ny * ny + nz * nz);
  if (!(len > 0.0f) || !(len < 1e9f))
    return;
  const f32 area = 0.5f * len;
  total += area;
  if (ny / len > kMeshFloorY)
    floor_a += area;
  else if (ny / len < -kMeshFloorY)
    ceil_a += area;
  else
    wall_a += area;
}

constexpr u64 kFnvBasis = 14695981039346656037ull;
constexpr u64 kFnvPrime = 1099511628211ull;

void fnv_update(u64& h, const u8* data, usize n) noexcept {
  for (usize i = 0; i < n; ++i) {
    h ^= data[i];
    h *= kFnvPrime;
  }
}

void fnv_u32(u64& h, u32 v) noexcept {
  for (int i = 0; i < 4; ++i) {
    h ^= static_cast<u8>(v >> (8 * i));
    h *= kFnvPrime;
  }
}

void fnv_f32(u64& h, f32 f) noexcept { fnv_u32(h, std::bit_cast<u32>(f)); }

void mesh_pop() noexcept {
  if (!g.mesh_count)
    return;
  g.mesh_head = (g.mesh_head + 1u) % static_cast<u32>(kMeshQueueCap);
  --g.mesh_count;
}

void mesh_note(const game::GameEnv& env, uptr shape, u32 frame) noexcept {
  if (!game::plausible_heap_ptr(shape) || !mapped(env, shape, 0x90))
    return;
  if (!mesh_once(shape))
    return;
  if (g.mesh_count >= kMeshQueueCap) {
    platform::log_printf("object order: mesh queue full, dropping %#lx",
                         static_cast<unsigned long>(shape));
    return;
  }
  MeshJob& j = g.mesh_jobs[g.mesh_tail];
  j = MeshJob{};
  j.shape = shape;
  j.frame = frame;
  g.mesh_tail = (g.mesh_tail + 1u) % static_cast<u32>(kMeshQueueCap);
  ++g.mesh_count;
}

void mesh_job_next_section(const game::GameEnv& env, MeshJob& j) noexcept {
  while (j.si < j.sec_n && j.tris < kMeshMaxTris) {
    const uptr sec = j.sec_at + static_cast<uptr>(j.si) * kMeshSectionSize;
    uptr prim = 0, verts = 0;
    u32 prim_n = 0, vert_bytes = 0;
    std::array<i32, 3> so{};
    if (!mesh_view(env, sec, kMeshSectionPrimitives, prim, prim_n, 4) ||
        !mesh_view(env, sec, kMeshSectionVertices, verts, vert_bytes, 1) ||
        !mapped(env, sec + kMeshSectionOffset, 12)) {
      ++j.si;
      continue;
    }
    for (u32 i = 0; i < 3; ++i)
      so[i] = rd_any<i32>(env, sec + kMeshSectionOffset + i * 4u);
    const bool unq = so[0] == kMeshUnquantised && so[1] == kMeshUnquantised &&
                     so[2] == kMeshUnquantised;
    if (!unq && !j.inv_ok) {
      ++j.si;
      continue;
    }
    j.prim = prim;
    j.verts = verts;
    j.prim_n = prim_n;
    j.vert_bytes = vert_bytes;
    j.so = so;
    j.unq = unq;
    j.vcount = unq ? vert_bytes / 12u : vert_bytes / 6u;
    j.prim_total += prim_n;
    j.vert_total += j.vcount;
    fnv_u32(j.order_hash, j.si);
    for (u32 k = 0; k < 3; ++k)
      fnv_u32(j.order_hash, static_cast<u32>(so[k]));
    fnv_u32(j.order_hash, prim_n);
    fnv_u32(j.order_hash, vert_bytes);
    j.hash_off = 0;
    j.stage = kMeshStageHashVerts;
    return;
  }
  j.stage = kMeshStageFinish;
}

void mesh_job_emit(MeshJob& j) noexcept {
  u32 cls = 0;
  f32 ff = 0, wf = 0;
  if (j.total > 0.0f) {
    ff = j.floor_a / j.total;
    wf = j.wall_a / j.total;
    const f32 cf = j.ceil_a / j.total;
    if (ff >= 0.6f)
      cls = 1;
    else if (wf >= 0.6f)
      cls = 2;
    else if (cf >= 0.6f)
      cls = 3;
    else
      cls = 4;
  }
  Record* r = emit(kMesh, j.frame);
  r->addr = j.shape;
  r->a = j.tris;
  r->b = cls;
  r->c = j.sections;
  r->d = 0;
  r->f[0] = j.total;
  r->f[1] = j.floor_a;
  r->f[2] = j.wall_a;
  r->f[3] = j.ceil_a;
  r->f[4] = ff;
  r->f[5] = wf;
  Record* orr = emit(kMeshOrder, j.frame);
  orr->addr = j.shape;
  orr->a = j.tris;
  orr->b = j.sections;
  orr->c = j.prim_total;
  orr->d = j.vert_total;
  orr->id = j.order_hash;
  orr->x0 = j.geom_hash;
}

void mesh_process(const game::GameEnv& env) noexcept {
  if (!g.mesh_count)
    return;
  const u64 hz = platform::tick_frequency();
  const u64 budget_ticks = hz ? hz * static_cast<u64>(kMeshTimesliceUs) / 1000000ull : 0ull;
  const u64 start = platform::monotonic_ticks();
  u32 work_used = 0;
  usize hash_used = 0;
  std::array<u8, kMeshHashChunk> hash_buf{};
  auto over_budget = [&]() noexcept {
    if (work_used >= kMeshWorkPerFrameMax || hash_used >= kMeshHashBytesPerFrameMax)
      return true;
    return budget_ticks && (platform::monotonic_ticks() - start) >= budget_ticks;
  };
  while (g.mesh_count) {
    MeshJob& j = g.mesh_jobs[g.mesh_head];
    if (j.stage == kMeshStageInit) {
      if (!game::plausible_heap_ptr(j.shape) || !mapped(env, j.shape, 0x90)) {
        mesh_pop();
        continue;
      }
      j.order_hash = kFnvBasis;
      j.geom_hash = kFnvBasis;
      j.inv_ok = mapped(env, j.shape + kMeshBitScaleInv, 12);
      if (j.inv_ok) {
        for (u32 i = 0; i < 3; ++i)
          j.inv[i] = rd<f32>(env, j.shape + kMeshBitScaleInv + i * 4u);
        for (u32 i = 0; i < 3; ++i)
          if (!sane_f(j.inv[i]) || j.inv[i] == 0.0f)
            j.inv_ok = false;
      }
      uptr sec_at = 0;
      u32 sec_n = 0;
      if (mesh_view(env, j.shape, kMeshSections, sec_at, sec_n, kMeshSectionSize) &&
          sec_n <= kMeshMaxSections) {
        j.sections = sec_n;
        j.sec_n = sec_n;
        j.sec_at = sec_at;
      }
      j.si = 0;
      j.stage = kMeshStageNextSection;
      continue;
    }
    if (j.stage == kMeshStageNextSection) {
      mesh_job_next_section(env, j);
      continue;
    }
    if (j.stage == kMeshStageHashVerts || j.stage == kMeshStageHashPrims) {
      if (over_budget())
        break;
      const bool verts_part = j.stage == kMeshStageHashVerts;
      const uptr at = verts_part ? j.verts : j.prim;
      const usize total = verts_part ? static_cast<usize>(j.vert_bytes)
                                     : static_cast<usize>(j.prim_n) * 4u;
      if (j.hash_off >= total) {
        if (verts_part) {
          j.hash_off = 0;
          j.stage = kMeshStageHashPrims;
        } else if (!j.vcount) {
          ++j.si;
          j.stage = kMeshStageNextSection;
        } else {
          if (j.prim_n > kMeshMaxTris)
            j.prim_n = kMeshMaxTris;
          j.pi = 0;
          j.stage = kMeshStageTriangles;
        }
        continue;
      }
      usize chunk = std::min(static_cast<usize>(kMeshHashChunk), total - j.hash_off);
      const usize hash_left =
          hash_used < kMeshHashBytesPerFrameMax ? kMeshHashBytesPerFrameMax - hash_used : 0;
      if (!hash_left)
        break;
      if (chunk > hash_left)
        chunk = hash_left;
      if (!env.mem->read_bytes(at + j.hash_off,
                               std::span<u8>(hash_buf.data(), chunk))
               .has_value()) {
        j.hash_off = static_cast<u32>(total);
      } else {
        fnv_update(j.order_hash, hash_buf.data(), chunk);
        j.hash_off += static_cast<u32>(chunk);
        hash_used += chunk;
      }
      if (j.hash_off >= total) {
        if (verts_part) {
          j.hash_off = 0;
          j.stage = kMeshStageHashPrims;
        } else if (!j.vcount) {
          ++j.si;
          j.stage = kMeshStageNextSection;
        } else {
          if (j.prim_n > kMeshMaxTris)
            j.prim_n = kMeshMaxTris;
          j.pi = 0;
          j.stage = kMeshStageTriangles;
        }
      }
      continue;
    }
    if (j.stage == kMeshStageTriangles) {
      if (over_budget())
        break;
      if (j.pi >= j.prim_n || j.tris >= kMeshMaxTris) {
        ++j.si;
        j.stage = kMeshStageNextSection;
        continue;
      }
      std::array<u8, 4> idx{};
      const u32 pi = j.pi++;
      ++work_used;
      if (!env.mem->read_bytes(j.prim + static_cast<uptr>(pi) * 4u, std::span<u8>(idx))
               .has_value())
        continue;
      if (idx[0] >= j.vcount || idx[1] >= j.vcount || idx[2] >= j.vcount || idx[3] >= j.vcount)
        continue;
      std::array<f32, 3> a{}, b{}, c{}, d{};
      if (!mesh_vertex(env, j.verts, j.unq, j.so, j.inv, idx[0], a) ||
          !mesh_vertex(env, j.verts, j.unq, j.so, j.inv, idx[1], b) ||
          !mesh_vertex(env, j.verts, j.unq, j.so, j.inv, idx[2], c))
        continue;
      for (u32 k = 0; k < 3; ++k)
        fnv_f32(j.geom_hash, a[k]);
      for (u32 k = 0; k < 3; ++k)
        fnv_f32(j.geom_hash, b[k]);
      for (u32 k = 0; k < 3; ++k)
        fnv_f32(j.geom_hash, c[k]);
      mesh_triangle(a, b, c, j.total, j.floor_a, j.wall_a, j.ceil_a);
      ++j.tris;
      ++work_used;
      if (idx[3] != idx[2] && j.tris < kMeshMaxTris &&
          mesh_vertex(env, j.verts, j.unq, j.so, j.inv, idx[3], d)) {
        for (u32 k = 0; k < 3; ++k)
          fnv_f32(j.geom_hash, a[k]);
        for (u32 k = 0; k < 3; ++k)
          fnv_f32(j.geom_hash, c[k]);
        for (u32 k = 0; k < 3; ++k)
          fnv_f32(j.geom_hash, d[k]);
        mesh_triangle(a, c, d, j.total, j.floor_a, j.wall_a, j.ceil_a);
        ++j.tris;
        ++work_used;
      }
      if (j.pi >= j.prim_n || j.tris >= kMeshMaxTris) {
        ++j.si;
        j.stage = kMeshStageNextSection;
      }
      continue;
    }
    if (j.stage == kMeshStageFinish) {
      mesh_job_emit(j);
      mesh_pop();
    }
  }
}

void shape_note(const game::GameEnv& env, uptr shape, u32 frame, int depth) noexcept {
  if (!game::plausible_heap_ptr(shape) || !mapped(env, shape, 0x48))
    return;
  if (!shape_once(shape))
    return;
  const u8 type = rd<u8>(env, shape + 0x18);
  const uptr vt = rdptr(env, shape);
  uptr instances = 0;
  u32 count = 0;
  bool compound = false;
  if (type == kShapeTypeCompound) {
    const i64 rel = rd<i64>(env, shape + 0x38);
    const i32 n = rd<i32>(env, shape + 0x40);
    if (n >= 0 && static_cast<u32>(n) <= kShapeInstanceMax) {
      const isize at = static_cast<isize>(shape + 0x38) + static_cast<isize>(rel);
      if (!n) {
        compound = true;
      } else if (at > 0 && game::plausible_heap_ptr(static_cast<uptr>(at)) &&
                 mapped(env, static_cast<uptr>(at), static_cast<usize>(n) * kShapeInstanceSize)) {
        instances = static_cast<uptr>(at);
        count = static_cast<u32>(n);
        compound = true;
      }
    }
  }
  Record* r = emit(kShape, frame);
  r->addr = shape;
  r->x0 = vt;
  r->a = type;
  r->b = count;
  r->c = compound ? 1u : 0u;
  r->d = rd<u32>(env, shape + 0x08);
  if (type == kShapeTypeMesh)
    mesh_note(env, shape, frame);
  if (!compound || !count || depth >= kShapeDepthMax)
    return;
  for (u32 i = 0; i < count; ++i) {
    const uptr p = instances + static_cast<uptr>(i) * kShapeInstanceSize;
    const i64 rel = rd<i64>(env, p + kShapeInstanceShape);
    if (!rel)
      continue;
    const isize cat = static_cast<isize>(p + kShapeInstanceShape) + static_cast<isize>(rel);
    if (cat <= 0 || !game::plausible_heap_ptr(static_cast<uptr>(cat)) ||
        !mapped(env, static_cast<uptr>(cat), 0x20))
      continue;
    const uptr child = static_cast<uptr>(cat);
    const u8 child_type = rd<u8>(env, child + 0x18);
    const uptr child_vt = rdptr(env, child);
    Record* ir = emit(kShapeInst, frame);
    ir->addr = shape;
    ir->id = child;
    ir->x0 = child_vt;
    ir->a = i;
    ir->b = rd<u32>(env, p + 0x1C);
    ir->c = rd<u16>(env, p + 0x2C);
    ir->d = child_type;
    ir->f[0] = rd<f32>(env, p + 0x10);
    ir->f[1] = rd<f32>(env, p + 0x14);
    ir->f[2] = rd<f32>(env, p + 0x18);
    if (child_type == kShapeTypeCompound)
      shape_note(env, child, frame, depth + 1);
    else if (child_type == kShapeTypeMesh)
      mesh_note(env, child, frame);
  }
}

void bodies_step(const game::GameEnv& env, u32 frame) noexcept {
  ht_clear(g.ht_prev);
  for (usize i = 0; i < g.n_prev_bodies; ++i)
    ht_add(g.ht_prev, g.prev_bodies[i]);
  ht_clear(g.ht_cur);
  g.n_cur_bodies = 0;
  g.n_new_shapes = 0;
  for (u32 w = 0; w < 2; ++w) {
    const uptr world = game::phive_world_ptr(w);
    const u32 capacity = rd<u32>(env, world ? world + kWorldBodyCapacity : 0);
    if (!world || capacity > kMaxBodies)
      continue;
    const uptr blocks = rdptr(env, world + kWorldBodyBlocks);
    const u32 n_blocks = (capacity + kBodiesPerPage - 1u) / kBodiesPerPage;
    if (!blocks || !mapped(env, blocks, static_cast<usize>(n_blocks) * 8u))
      continue;
    for (u32 b = 0; b < n_blocks; ++b) {
      const uptr page = rdptr(env, blocks + static_cast<uptr>(b) * 8u);
      if (!game::plausible_heap_ptr(page) ||
          !mapped(env, page, static_cast<usize>(kBodiesPerPage) * kBodySize))
        continue;
      for (u32 i = 0; i < kBodiesPerPage; ++i) {
        const u32 idx = b * kBodiesPerPage + i;
        if (idx >= capacity)
          break;
        const uptr body = page + static_cast<uptr>(i) * kBodySize;
        const uptr owner = rd<uptr>(env, body + kBodyOwner);
        if (!game::plausible_heap_ptr(owner) || !mapped(env, owner + kOwnerState, 8))
          continue;
        if (g.n_cur_bodies < kBodiesMax) {
          g.cur_body_where[g.n_cur_bodies] = (idx << 1) | w;
          g.cur_bodies[g.n_cur_bodies++] = body;
          ht_add(g.ht_cur, body);
        }
        if (ht_has(g.ht_prev, body))
          continue;
        owner_note(env, owner, frame);
        const uptr shape = rdptr(env, body + kBodyShape);
        const Vec3 pos{rd<f32>(env, body + kBodyPos), rd<f32>(env, body + kBodyPos + 4),
                       rd<f32>(env, body + kBodyPos + 8)};
        const f32 topx = rd<f32>(env, body + kBodyBox);
        const f32 topy = rd<f32>(env, body + kBodyBox + 4);
        const f32 topz = rd<f32>(env, body + kBodyBox + 8);
        const int in_world = sane_f(topx) && sane_f(topy) && sane_f(topz);
        const u64 mask = rd<u64>(env, owner + kOwnerHitMask);
        u32 layer = 0, number = 0;
        const uptr lh = rdptr(env, owner + kOwnerLayer);
        if (lh && !(lh & 7u) && mapped(env, lh + 8, 8)) {
          layer = static_cast<u32>(rd<u64>(env, lh + 8) & 0x1Fu);
          number = rd<u32>(env, lh + 0xC);
        }
        const u32 motion = rd<u32>(env, body + kBodyMotion);
        Record* r = emit(kBodyAdd, frame);
        r->addr = body;
        r->id = owner;
        r->x0 = shape;
        r->a = idx;
        r->b = w | (layer << 8) | ((number & 0xFFu) << 16) | (static_cast<u32>(in_world) << 24);
        r->c = static_cast<u32>(mask);
        r->d = motion;
        r->f[0] = pos.x;
        r->f[1] = pos.y;
        r->f[2] = pos.z;
        body_meta_note(env, body, frame);
        if (shape && g.n_new_shapes < kBodiesMax)
          g.new_shapes[g.n_new_shapes++] = shape;
      }
    }
  }
  for (usize i = 0; i < g.n_prev_bodies; ++i)
    if (!ht_has(g.ht_cur, g.prev_bodies[i])) {
      Record* r = emit(kBodyDel, frame);
      r->addr = g.prev_bodies[i];
      r->a = g.prev_body_where[i] >> 1;
      r->b = g.prev_body_where[i] & 1u;
    }
  for (usize i = 0; i < g.n_cur_bodies; ++i) {
    g.prev_bodies[i] = g.cur_bodies[i];
    g.prev_body_where[i] = g.cur_body_where[i];
  }
  g.n_prev_bodies = g.n_cur_bodies;
  for (usize i = 0; i < g.n_new_shapes; ++i)
    shape_note(env, g.new_shapes[i], frame, 0);
}

// --- scene and StaticCompoundBodyMgr tiles -----------------------------------------------------

void tile_forget() noexcept {
  g.active_prev_n = -1;
  g.builtin_prev_valid = false;
  g.builtin_prev_mgr = 0;
}

void scene_forget() noexcept {
  g.scene_last = g.scene_last_mgr = g.scene_last_components = 0;
  g.scene_last_count = 0;
  g.scene_last_ptr.fill(0);
  g.scene_last_vt.fill(0);
  g.scene_have = false;
  g.scmgr_ptr = 0;
}

void scene_step(const game::GameEnv& env, u32 frame) noexcept {
  const uptr mgr = (env.main_base && env.build && env.build->scene_mgr_ptr)
                       ? rdptr(env, env.main_base + env.build->scene_mgr_ptr)
                       : 0;
  const uptr scene = mgr ? rdptr(env, mgr + kSceneCurrent) : 0;
  uptr components = 0;
  u32 count = 0;
  if (scene) {
    const auto n = env.mem->read<u32>(scene + kSceneCount);
    if (n.has_value() && *n <= kSceneComponentsMax) {
      count = *n;
      components = rdptr(env, scene + kSceneComponents);
      if (components && !mapped(env, components, static_cast<usize>(count) * sizeof(uptr)))
        components = 0;
    }
  }
  std::array<uptr, kSceneComponentsMax> ptrs{};
  std::array<uptr, kSceneComponentsMax> vts{};
  if (components) {
    for (u32 i = 0; i < count; ++i) {
      ptrs[i] = rdptr(env, components + static_cast<usize>(i) * sizeof(uptr));
      vts[i] = ptrs[i] ? rdptr(env, ptrs[i]) : 0;
    }
  }
  const bool new_scene = scene != g.scene_last;
  bool changed = !g.scene_have || new_scene || mgr != g.scene_last_mgr ||
                 components != g.scene_last_components || count != g.scene_last_count;
  const u32 old_count = g.scene_have ? g.scene_last_count : 0;
  const u32 slots = std::max(count, old_count);
  if (!changed) {
    for (u32 i = 0; i < slots; ++i) {
      const uptr p = i < count ? ptrs[i] : 0;
      const uptr v = i < count ? vts[i] : 0;
      if (p != g.scene_last_ptr[i] || v != g.scene_last_vt[i]) {
        changed = true;
        break;
      }
    }
  }
  if (!changed) {
    g.scmgr_ptr = count > kSceneScmgrSlot ? ptrs[kSceneScmgrSlot] : 0;
    return;
  }
  if (new_scene && g.scene_last)
    platform::log_printf("object order: scene changed to %#lx (%u components)",
                         static_cast<unsigned long>(scene), static_cast<unsigned>(count));
  Record* sr = emit(kScene, frame);
  sr->addr = scene;
  sr->id = mgr;
  sr->x0 = components;
  sr->a = count;
  sr->b = new_scene ? 1u : 0u;
  for (u32 i = 0; i < slots; ++i) {
    const uptr p = i < count ? ptrs[i] : 0;
    const uptr v = i < count ? vts[i] : 0;
    if (!new_scene && i < old_count && p == g.scene_last_ptr[i] && v == g.scene_last_vt[i])
      continue;
    if (!new_scene && i >= old_count && !p && !v)
      continue;
    Record* cr = emit(kSceneComp, frame);
    cr->addr = p;
    cr->id = scene;
    cr->x0 = v;
    cr->a = i;
  }
  if (new_scene) {
    shapes_forget();
    tile_forget();
    owners_forget();
  }
  g.scene_last = scene;
  g.scene_last_mgr = mgr;
  g.scene_last_components = components;
  g.scene_last_count = count;
  g.scene_last_ptr = ptrs;
  g.scene_last_vt = vts;
  g.scene_have = true;
  g.scmgr_ptr = count > kSceneScmgrSlot ? ptrs[kSceneScmgrSlot] : 0;
}

void scmgr_step(const game::GameEnv& env, u32 frame) noexcept {
  const uptr mgr = g.scmgr_ptr;
  if (!mgr || !game::plausible_heap_ptr(mgr) || !mapped(env, mgr, 0x790))
    return;
  const uptr builtin = mgr + 0x6F0;
  const u8 bstate = rd<u8>(env, builtin + 0x08);
  const uptr bloaded = rdptr(env, builtin + 0x30);
  const i32 gx = rd<i32>(env, mgr + 0x2C);
  const i32 gz = rd<i32>(env, mgr + 0x30);
  u32 grid = 0;
  if (gx >= 0 && gx <= 65535 && gz >= 0 && gz <= 65535)
    grid = static_cast<u32>(gx) | (static_cast<u32>(gz) << 16);
  const u32 active = rd<u32>(env, mgr + 0x4C4);
  const f32 cx = rd<f32>(env, mgr + 0x4B8);
  const f32 cz = rd<f32>(env, mgr + 0x4C0);
  const bool bchanged = !g.builtin_prev_valid || g.builtin_prev_mgr != mgr ||
                        g.builtin_prev_loaded != bloaded || g.builtin_prev_state != bstate ||
                        g.builtin_prev_grid != grid || g.builtin_prev_active != active;
  if (bchanged) {
    Record* r = emit(kScmgr, frame);
    r->addr = mgr;
    r->id = bloaded;
    r->a = 0;
    r->b = bstate;
    r->c = grid;
    r->d = active;
    r->f[0] = cx;
    r->f[1] = cz;
    Record* tr = emit(kTile, frame);
    tr->addr = builtin;
    tr->id = bloaded;
    tr->a = 0;
    tr->b = 0;
    tr->c = bstate;
    tr->d = 0xFFFFFFFFu;
    g.builtin_prev_valid = true;
    g.builtin_prev_mgr = mgr;
    g.builtin_prev_loaded = bloaded;
    g.builtin_prev_state = bstate;
    g.builtin_prev_grid = grid;
    g.builtin_prev_active = active;
  }
  std::array<TileSig, kScmgrSlotCount> cur{};
  int n = 0;
  for (u32 k = 0; k < kScmgrSlotCount; ++k) {
    const uptr slot = mgr + kScmgrSlotOff + static_cast<uptr>(k) * kScmgrSlotStride;
    if (!mapped(env, slot, kTileSlotSize))
      continue;
    const u64 flagsword = rd<u64>(env, slot);
    const uptr handle = rdptr(env, slot + 0x08);
    const uptr loaded = rdptr(env, slot + 0x28);
    const u64 cword = rd<u64>(env, slot + 0x38);
    const i32 tx = static_cast<i32>(static_cast<u32>(cword));
    const i32 tz = static_cast<i32>(static_cast<u32>(cword >> 32));
    if (!loaded || tx < 0 || tz < 0 || tx >= gx || tz >= gz)
      continue;
    cur[static_cast<usize>(n)] = TileSig{slot, loaded, handle, static_cast<u32>(flagsword),
                                         static_cast<u32>(static_cast<u16>(tx)) |
                                             (static_cast<u32>(static_cast<u16>(tz)) << 16)};
    ++n;
  }
  bool changed = g.active_prev_n != n;
  if (!changed) {
    for (int i = 0; i < n; ++i) {
      const TileSig& a = g.active_prev[static_cast<usize>(i)];
      const TileSig& b = cur[static_cast<usize>(i)];
      if (a.slot != b.slot || a.loaded != b.loaded || a.handle != b.handle || a.flags != b.flags ||
          a.coords != b.coords) {
        changed = true;
        break;
      }
    }
  }
  if (!changed)
    return;
  Record* mr = emit(kScmgr, frame);
  mr->addr = mgr;
  mr->a = kScmgrTileList;
  mr->b = static_cast<u32>(n);
  for (int i = 0; i < n; ++i) {
    const TileSig& t = cur[static_cast<usize>(i)];
    const u32 packed = t.coords;
    const i32 tx = static_cast<i16>(packed & 0xFFFFu);
    const i32 tz = static_cast<i16>(packed >> 16);
    std::array<char, 96> name{};
    if (g.map_name[0])
      std::snprintf(name.data(), name.size(), "%.*s_X%d_Z%d.Nin_Ounce_NVN2.bphsc",
                    static_cast<int>(cstr_of(g.map_name).size()), g.map_name.data(), tx, tz);
    const u16 id = name[0] ? str_id(cstr_view(name.data(), name.size()), frame) : 0;
    Record* tr = emit(kTile, frame);
    tr->addr = t.slot;
    tr->id = t.loaded;
    tr->x0 = t.handle;
    tr->name_id = id;
    tr->a = kScmgrTileList;
    tr->b = static_cast<u32>((t.slot - mgr - kScmgrSlotOff) / kScmgrSlotStride);
    tr->c = t.flags;
    tr->d = packed;
    g.active_prev[static_cast<usize>(i)] = t;
  }
  g.active_prev_n = n;
}

// --- the SD stream -----------------------------------------------------------------------------

bool stream_append(const u8* data, usize len) noexcept {
  if (!g.fs_ptr || !g.stream_ok)
    return false;
  const auto r = platform::append_file(*g.fs_ptr, cstr_view(g.stream_path.data(), g.stream_path.size()),
                                       std::span<const u8>(data, len));
  return r.has_value();
}

void stream_flush(bool final) noexcept {
  if (!g.stream_ok || !g.fs_ptr)
    return;
  const u32 total = g.records;
  if (total - g.flushed > kRingRecords) {
    const u32 lost = total - g.flushed - kRingRecords;
    g.flushed = total - kRingRecords;
    platform::log_printf("object order: the file fell %u records behind: they were overwritten",
                         static_cast<unsigned>(lost));
  }
  const u32 pending = total - g.flushed;
  if (!final && pending < kStreamThreshold && g.flush_wait < kStreamMaxFrames) {
    ++g.flush_wait;
    return;
  }
  if (!pending) {
    g.flush_wait = 0;
    return;
  }
  const u32 batch = static_cast<u32>(kStreamChunk / kRecSize);
  while (g.flushed < total) {
    u32 cnt = total - g.flushed;
    if (cnt > batch)
      cnt = batch;
    for (u32 i = 0; i < cnt; ++i)
      std::memcpy(g.stream_buf.data() + static_cast<usize>(i) * kRecSize,
                  &g.ring[(g.flushed + i) % kRingRecords], kRecSize);
    if (!stream_append(g.stream_buf.data(), static_cast<usize>(cnt) * kRecSize)) {
      platform::log_printf("object order: write to %.*s failed",
                           static_cast<int>(cstr_of(g.stream_path).size()), g.stream_path.data());
      g.stream_ok = false;
      return;
    }
    g.flushed += cnt;
  }
  g.last_records = g.flushed;
  g.flush_wait = 0;
}

void clock_text(std::array<char, 32>& out) noexcept {
  out[0] = '\0';
  if (const auto cal = platform::now_calendar()) {
    std::snprintf(out.data(), out.size(), "%04d%02d%02d-%02d%02d%02d", static_cast<int>(cal->year),
                  static_cast<int>(cal->month), static_cast<int>(cal->day), static_cast<int>(cal->hour),
                  static_cast<int>(cal->minute), static_cast<int>(cal->second));
  }
  if (!out[0])
    std::snprintf(out.data(), out.size(), "%u", static_cast<unsigned>(game::frame_counter()));
}

u32 cost_us(u64 ticks_sum) noexcept {
  const u64 hz = platform::tick_frequency();
  return static_cast<u32>(ticks_sum * 1000000ull / (hz ? hz : 1));
}

FixedString<64> current_map_ready() noexcept {
  const auto gd = game::active_gamedata();
  if (!gd.has_value() || !gd->ready())
    return {};
  return gd->get_str(game::field::kCurrentMap).value_or(FixedString<64>{});
}

void forget_all() noexcept {
  g.str_cache_n = 0;
  g.str_next_id = 1;
  g.n_prev_actors = 0;
  g.n_prev_bodies = 0;
  g.n_new_shapes = 0;
  shapes_forget();
  tile_forget();
  scene_forget();
  owners_forget();
  g.ticks = 0;
  g.cost_sum = g.cost_max = 0;
}

// --- the feature interface ---------------------------------------------------------------------

}  // namespace

void ObjectOrderFeature::on_init() noexcept {
  const auto& env = game::active_env();
  if (!env)
    return;
  if (!supported_build(env)) {
    platform::log_printf("object order: unavailable on this game build (needs %.*s)",
                         static_cast<int>(kSupportedVersion.size()), kSupportedVersion.data());
    return;
  }
  platform::log_printf("object order: ready (actors, bodies, owners, shapes, scene components and loads)");
}

bool ObjectOrderFeature::recording() const noexcept { return g.armed; }

bool ObjectOrderFeature::want_object_order() const noexcept { return !g.object_order_off; }

bool ObjectOrderFeature::set_want_object_order(bool on) noexcept {
  if (g.armed)
    return false;
  g.object_order_off = !on;
  return true;
}

void ObjectOrderFeature::start(std::string_view label) noexcept {
  (void)start_into(platform::sd_fs(), label);
}

bool ObjectOrderFeature::start_into(platform::IFileSystem& fs, std::string_view label) noexcept {
  if (g.armed)
    return false;
  const auto& env = game::active_env();
  if (!supported_build(env)) {
    platform::log_printf("object order: not supported on this game build");
    return false;
  }
  if (!want_object_order()) {
    platform::log_printf("advanced_logs: nothing selected to record");
    return false;
  }
  g.armed = false;
  g.records = 0;
  g.flushed = 0;
  g.flush_wait = 0;
  g.last_records = 0;
  forget_all();
  g.start_frame = game::frame_counter();
  g.map_name[0] = '\0';
  g.stream_ok = false;
  g.stream_path.fill(0);
  g.stream_name.fill(0);
  g.fs_ptr = &fs;

  const FixedString<64> start_map = current_map_ready();
  const std::string_view start_map_view = start_map.view();
  if (!fs.is_mounted()) {
    platform::log_printf("object order: the SD card isn't mounted: recording in the ring only (%u records)",
                         static_cast<unsigned>(kRingRecords));
  } else {
    std::array<char, 32> when{};
    clock_text(when);
    std::array<char, 36> tag{};
    usize tn = 0;
    const std::string_view from = !label.empty() ? label
                                                 : (!start_map_view.empty() ? start_map_view
                                                                            : std::string_view("object-order"));
    for (const char c : from) {
      if (tn >= tag.size() - 1)
        break;
      tag[tn++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '-' || c == '_')
                      ? c
                      : '_';
    }
    tag[tn] = '\0';
    if (!tag[0])
      std::snprintf(tag.data(), tag.size(), "%s", "object-order");
    std::snprintf(g.stream_name.data(), g.stream_name.size(), "%.35s_%.15s.bin", tag.data(),
                  when.data());
    std::snprintf(g.stream_path.data(), g.stream_path.size(), "%.*s/%s",
                  static_cast<int>(kDir.size()), kDir.data(), g.stream_name.data());
    (void)platform::ensure_dir_path(fs, kDir);
    Header hdr{};
    hdr.magic = kMagic;
    hdr.version = kVersion;
    hdr.rec_size = static_cast<u16>(sizeof(Record));
    hdr.game_rev = env.build ? env.build->revision : 0;
    hdr.main_base = static_cast<u32>(env.main_base);
    hdr.start_frame = g.start_frame;
    const u64 hz = platform::tick_frequency();
    hdr.tick_hz = static_cast<u32>(hz ? hz : 1);
    copy_to_array(hdr.version_str, kBuildVersion);
    copy_to_array(hdr.map, start_map_view);
    bool written = false;
    if (fs.create_file(cstr_view(g.stream_path.data(), g.stream_path.size()),
                       static_cast<i64>(sizeof(hdr)))
            .has_value()) {
      auto file = fs.open_scoped_file(cstr_view(g.stream_path.data(), g.stream_path.size()),
                                      platform::OpenMode::Write);
      if (file.has_value()) {
        written = file->write_at(0, bytes_of(hdr), true).has_value();
      }
    }
    if (!written) {
      platform::log_printf("object order: couldn't create %.*s: recording in the ring only",
                           static_cast<int>(cstr_view(g.stream_path.data(), g.stream_path.size()).size()),
                           g.stream_path.data());
    } else {
      g.stream_ok = true;
    }
  }

  g.armed = true;
  Record* r = emit(kArm, g.start_frame);
  r->a = 1;
  platform::log_printf("object order: recording started (frame %u)%s%s",
                       static_cast<unsigned>(g.start_frame), g.stream_ok ? ": " : "",
                       g.stream_ok ? g.stream_name.data() : "");
  return g.stream_ok;
}

void ObjectOrderFeature::stop() noexcept {
  if (!g.armed)
    return;
  g.armed = false;
  if (g.stream_ok) {
    if (const auto& env = game::active_env()) {
      while (g.mesh_count)
        mesh_process(env);
    }
  }
  stream_flush(true);
  const u32 before = g.records;
  if (g.stream_ok) {
    Record* r = emit(kEnd, game::frame_counter());
    r->a = before;
    r->b = game::frame_counter() - g.start_frame;
    r->c = g.ticks ? cost_us(g.cost_sum / g.ticks) : 0u;
    r->d = cost_us(g.cost_max);
    r->addr = g.ticks;
    stream_flush(true);
  }
  if (g.stream_ok) {
    platform::log_printf("object order: stopped: %u records in %s", static_cast<unsigned>(before),
                         g.stream_name.data());
  } else {
    platform::log_printf("object order: stopped: %u records (not written: %s)",
                         static_cast<unsigned>(before),
                         g.fs_ptr && g.fs_ptr->is_mounted() ? "no file" : "no SD card");
  }
  g.stream_ok = false;
  g.last_records = before;
  g.fs_ptr = nullptr;
}

void ObjectOrderFeature::toggle() noexcept {
  if (g.armed)
    stop();
  else
    start();
}

void ObjectOrderFeature::status_text(StringSink& out) const noexcept {
  std::array<char, 320> buf{};
  if (g.armed) {
    std::snprintf(buf.data(), buf.size(), "%u records, %u frames -> %s",
                  static_cast<unsigned>(g.records), static_cast<unsigned>(g.ticks),
                  g.stream_ok ? g.stream_name.data() : "(ring only, not streaming)");
  } else if (g.stream_name[0] && g.last_records) {
    std::snprintf(buf.data(), buf.size(), "off, last: %s (%u records)", g.stream_name.data(),
                  static_cast<unsigned>(g.last_records));
  } else {
    std::snprintf(buf.data(), buf.size(), "off");
  }
  out.append(cstr_view(buf.data(), buf.size()));
}

void ObjectOrderFeature::on_frame(bool menu_open) noexcept {
  if (!menu_open && app::binds().triggered(app::Command::AdvancedLogs))
    toggle();
  if (!g.armed)
    return;
  const auto& env = game::active_env();
  if (!env)
    return;
  const u64 t0 = platform::monotonic_ticks();
  const u32 frame = game::frame_counter();
  const FixedString<64> map = current_map_ready();
  if (!map.empty() && !same_text(map.view(), cstr_of(g.map_name))) {
    copy_to_array(g.map_name, map.view());
    const u16 id = str_id(cstr_of(g.map_name), frame);
    Record* r = emit(kLoad, frame);
    r->name_id = id;
    shapes_forget();
    tile_forget();
    owners_forget();
  }
  scene_step(env, frame);
  scmgr_step(env, frame);
  (void)actors_step(env, frame);
  bodies_step(env, frame);
  mesh_process(env);
  const u64 dt = platform::monotonic_ticks() - t0;
  g.cost_sum += dt;
  if (dt > g.cost_max)
    g.cost_max = dt;
  ++g.ticks;
  stream_flush(false);
}

void ObjectOrderFeature::on_menu(app::MenuBuilder& root) noexcept {
  root.submenu("debug", [this](app::MenuBuilder& d) {
    d.submenu("advanced logs", [this](app::MenuBuilder& m) {
      m.action("start record", [this]() noexcept { start(); })
          .hint("starts the object order log, streamed to sloperinaGZ/object-order")
          .action("stop record", [this]() noexcept { stop(); })
          .hint("flushes the log and closes its file")
          .check("object_order", [this]() noexcept { return want_object_order(); },
                 [this](bool on) noexcept { (void)set_want_object_order(on); })
          .hint("record the actors' and bodies' creation, walk, layout, owner, shape and tile orders")
          .back("return")
          .dynamic_value("", [](StringSink& out) noexcept { objectorder_feature().status_text(out); })
          .footer_rows(1);
    });
  });
}

bool ObjectOrderFeature::remote_advanced_logs(std::string_view args, StringSink& out) noexcept {
  app::ArgReader ar(args);
  const std::string_view what = ar.word();
  FixedString<320> status{};
  auto status_text_now = [&]() noexcept {
    status.clear();
    StringSink sink(status.sink());
    status_text(sink);
  };
  if (what.empty() || iequals(what, "status")) {
    status_text_now();
    return app::reply_printf(out, true, "advanced_logs: %s", status.c_str());
  }
  if (iequals(what, "on")) {
    if (!want_object_order())
      return app::reply_err(out, "advanced_logs: nothing selected to record");
    const std::string_view name = ar.word();
    start(name);
    status_text_now();
    return app::reply_printf(out, recording(), "advanced_logs on: %s", status.c_str());
  }
  if (iequals(what, "off")) {
    stop();
    status_text_now();
    return app::reply_printf(out, true, "advanced_logs off: %s", status.c_str());
  }
  if (iequals(what, "object_order") || iequals(what, "objectorder")) {
    const std::string_view v = ar.word();
    const bool on = iequals(v, "on") || iequals(v, "1") || iequals(v, "true");
    const bool off = iequals(v, "off") || iequals(v, "0") || iequals(v, "false");
    if (!on && !off)
      return app::reply_err(out, "advanced_logs: object_order on|off");
    const bool ok = set_want_object_order(on);
    status_text_now();
    return app::reply_printf(out, ok, "advanced_logs object_order %s: %s", on ? "on" : "off",
                             ok ? status.c_str() : "recording (stop first)");
  }
  if (iequals(what, "trajectory_physics") || iequals(what, "trajectoryphysics"))
    return app::reply_err(out, "advanced_logs: trajectory_physics is not ported yet");
  return app::reply_err(out, "advanced_logs: status | on [name] | off | object_order on|off");
}

std::span<const app::FeatureVerb> ObjectOrderFeature::remote_verbs() const noexcept {
  static constexpr std::array kVerbs{
      app::feature_verb("advanced_logs", &ObjectOrderFeature::remote_advanced_logs),
      app::feature_verb("advancedlogs", &ObjectOrderFeature::remote_advanced_logs)};
  return kVerbs;
}

constinit ObjectOrderFeature g_objectorder{};

}  // namespace gz::features
