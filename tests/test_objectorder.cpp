// Host tests for object order (OORD v7): record layout, actors, bodies, owners, shapes/meshes,
// scene/tile tables, streaming and the SD file. Uses a mapped host heap so the game's pointer
// range checks see plausible addresses, and a FakeFileSystem for the card.
#include <sys/mman.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS 0x20
#endif

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/binary.hpp"
#include "core/math.hpp"
#include "core/string.hpp"
#include "fakes/fake_fs.hpp"
#include "features/debug/objectorder.hpp"
#include "game/builds.hpp"
#include "game/env.hpp"
#include "game/gamedata.hpp"
#include "game/patch_abi.hpp"
#include "platform/memory.hpp"

using namespace gz;
using namespace gz::features;

namespace {

class HostMemory final : public platform::IMemory {
 public:
  void add(const void* p, usize n) { regions_.push_back({reinterpret_cast<uptr>(p), n}); }
  void begin_frame() noexcept override {}
  bool is_mapped(uptr addr, usize size, platform::MemPerms perm) noexcept override {
    return find(addr, size);
  }
  Result<void, platform::MemError> read_bytes(uptr addr, std::span<u8> out) noexcept override {
    if (!find(addr, out.size()))
      return Err(platform::MemError::Unmapped);
    std::memcpy(out.data(), reinterpret_cast<const void*>(addr), out.size());
    return {};
  }
  Result<void, platform::MemError> write_bytes(uptr addr, std::span<const u8> in) noexcept override {
    if (!find(addr, in.size()))
      return Err(platform::MemError::Unmapped);
    std::memcpy(reinterpret_cast<void*>(addr), in.data(), in.size());
    return {};
  }

 private:
  struct Region {
    uptr base;
    usize size;
  };
  bool find(uptr addr, usize size) const noexcept {
    if (addr < 0x1000u || addr + size < addr)
      return false;
    for (const auto& r : regions_)
      if (addr >= r.base && addr + size <= r.base + r.size)
        return true;
    return false;
  }
  std::vector<Region> regions_;
};

const game::BuildOffsets& kBuild = game::kBuilds[1];
constexpr usize kRegionSize = 0x400000;
constexpr usize kHeapOffset = 0x220000;
constexpr usize kHeapEnd = 0x3F0000;

HostMemory g_mem;
u8* g_region = nullptr;
uptr g_main_base = 0;
uptr g_bump = 0;

uptr H(uptr off) noexcept { return reinterpret_cast<uptr>(g_region) + kHeapOffset + off; }

uptr alloc(usize n) noexcept {
  n = (n + 7u) & ~usize{7};
  const uptr p = g_bump;
  g_bump += n;
  assert(g_bump <= H(kHeapEnd - kHeapOffset));
  return p;
}

uptr main_slot(u32 off) noexcept { return g_main_base + off; }

template <typename T>
void put(uptr addr, const T& v) noexcept {
  std::memcpy(reinterpret_cast<void*>(addr), &v, sizeof(T));
}
void put_ptr(uptr addr, uptr p) noexcept { put<uptr>(addr, p); }
void put_str(uptr addr, std::string_view s) noexcept {
  std::memcpy(reinterpret_cast<void*>(addr), s.data(), s.size());
  *reinterpret_cast<char*>(addr + s.size()) = '\0';
}
void set_frame(u32 f) noexcept { put<u32>(main_slot(kBuild.frame_counter), f); }

void setup_gamedata() noexcept {
  const uptr holder = alloc(8);
  const uptr mgr = alloc(0x700);
  const uptr int_obj = alloc(8);
  const uptr int_table = alloc(8);
  const uptr str_obj = alloc(game::kStrStride);
  const uptr str_table = alloc(16 * 8);
  const uptr text = alloc(64);
  put_ptr(main_slot(kBuild.gd_mgr_ptr), holder);
  put_ptr(holder, mgr);

  // Int type: ready() sees an Int object's vtable.
  const uptr it = mgr + game::kGdIntType;
  put_ptr(it + 0x00, g_main_base + kBuild.vt_int_type);
  put<u32>(it + 0x08, 1);
  put_ptr(it + 0x10, int_obj);
  put_ptr(it + 0x18, int_table);
  put<u32>(it + 0x24, 1);
  put_ptr(int_obj, g_main_base + kBuild.vt_int_field);

  // String64 type: Sequence_CurrentBanc = "TestMap".
  const uptr st = mgr + game::kGdStringType;
  put<u32>(st + 0x08, 1);
  put_ptr(st + 0x10, str_obj);
  put_ptr(st + 0x18, str_table);
  put<u32>(st + 0x24, 16);
  const u32 hash = game::field::kCurrentMap.hash;
  const u32 slot = hash % 16u;
  put<u32>(str_table + static_cast<uptr>(slot) * 8u, hash);
  put<u32>(str_table + static_cast<uptr>(slot) * 8u + 4u, 0);
  put_ptr(str_obj + game::kStrValue, text);
  put<u32>(str_obj + game::kStrValue + sizeof(uptr), 64);
  put_str(text, "TestMap");
}

struct FakeActor {
  uptr actor, entry, pre, name, pack, dyn_file, phive_file;
};

FakeActor make_actor(u32 id, u32 state, std::string_view name, std::string_view pack, Vec3 pos,
                     bool has_layout) noexcept {
  FakeActor a{};
  a.actor = alloc(0x440);
  a.entry = alloc(0x40);
  a.pre = alloc(0xE0);
  a.name = alloc(32);
  a.pack = alloc(64);
  put_str(a.name, name);
  put_str(a.pack, pack);
  put_ptr(a.actor + 0x20, a.name);
  put<u32>(a.actor + 0x2C, state);
  put<Vec3>(a.actor + 0x31C, pos);
  put_ptr(a.actor + 0x260, a.pack);
  put_ptr(a.actor + 0x3D8, a.pre);
  put<u64>(a.pre + 0x88, id);
  if (has_layout) {
    a.dyn_file = alloc(16);
    a.phive_file = alloc(16);
    put_str(a.dyn_file, "Dyn");
    put_str(a.phive_file, "Phi");
    put_ptr(a.pre + 0xB0, a.dyn_file);
    put<u32>(a.pre + 0xB8, 0x40);
    put<u32>(a.pre + 0xBC, 0xC1);
    put_ptr(a.pre + 0xC0, a.phive_file);
    put<u32>(a.pre + 0xC8, 0x2C);
    put<u32>(a.pre + 0xCC, 0xC1);
  }
  put_ptr(a.entry + 0x28, a.actor);
  return a;
}

void setup_env() {
  g_region = reinterpret_cast<u8*>(
      mmap(reinterpret_cast<void*>(0x2000000000ull), kRegionSize, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  assert(g_region != reinterpret_cast<u8*>(MAP_FAILED));
  const uptr base = reinterpret_cast<uptr>(g_region);
  assert(base > 0x10000000ull && base < 0x8000000000ull);
  std::memset(g_region, 0, kRegionSize);
  g_mem.add(g_region, kRegionSize);
  g_main_base = base - static_cast<u32>(kBuild.phive_mgr_ptr);
  g_bump = H(0);
  game::set_active_env(game::GameEnv{&g_mem, g_main_base, &kBuild});
  set_frame(100);

  setup_gamedata();

  // Actors: root Actor_One, right child Actor_Two.
  const FakeActor a1 = make_actor(0x1111u, 4, "Actor_One", "Pack_A", Vec3{1, 2, 3}, true);
  const FakeActor a2 = make_actor(0, 3, "Actor_Two", "Pack_B", Vec3{4, 5, 6}, false);
  put_ptr(a1.entry + 0x08, 0);
  put_ptr(a1.entry + 0x10, a2.entry + 8);
  put_ptr(a1.entry + 0x38, 0);
  put_ptr(a2.entry + 0x08, 0);
  put_ptr(a2.entry + 0x10, 0);
  put_ptr(a2.entry + 0x38, 0);
  const uptr amgr = alloc(0x50);
  put_ptr(amgr + 0x38, a1.entry + 8);
  put_ptr(main_slot(kBuild.actor_mgr_ptr), amgr);

  // Scene: 41 components; slot 10 is our StaticCompoundBodyMgr.
  const uptr scene_mgr = alloc(0x200);
  const uptr scene = alloc(0x60);
  const uptr comp_table = alloc(41 * 8);
  const uptr scmgr = alloc(0x800);
  put_ptr(main_slot(kBuild.scene_mgr_ptr), scene_mgr);
  put_ptr(scene_mgr + 0x1F0, scene);
  put<u32>(scene + 0x50, 41);
  put_ptr(scene + 0x58, comp_table);
  for (u32 i = 0; i < 41; ++i) {
    const uptr comp = i == 10 ? scmgr : alloc(0x10);
    put_ptr(comp_table + i * 8u, comp);
    put_ptr(comp, g_main_base + (i == 10 ? 0x4BA1FE8u : (0x4BA1000u + i * 0x100u)));
  }
  put<i32>(scmgr + 0x2C, 8);
  put<i32>(scmgr + 0x30, 8);
  put<u32>(scmgr + 0x4C4, 1);
  put<f32>(scmgr + 0x4B8, -23.5f);
  put<f32>(scmgr + 0x4C0, 50.5f);
  const uptr builtin = scmgr + 0x6F0;
  put<u8>(builtin + 0x08, 2);
  const uptr builtin_loaded = alloc(8);
  put_ptr(builtin + 0x30, builtin_loaded);
  for (u32 k = 0; k < 2; ++k) {
    const uptr slot = scmgr + 0x40 + k * 0x48;
    put<u64>(slot + 0x00, 0x000000030000010Aull);
    put_ptr(slot + 0x08, alloc(8));
    put_ptr(slot + 0x28, alloc(8));
    const u32 tx = k == 0 ? 1u : 2u, tz = 2u;
    put<u64>(slot + 0x38, static_cast<u64>(tx) | (static_cast<u64>(tz) << 32));
  }

  // Phive world 0: one body whose owner is Actor_One and shape is a compound of two meshes.
  const uptr holder = alloc(8);
  const uptr phive_mgr = alloc(0x100);
  const uptr pworld = alloc(0x100);
  const uptr wrap = alloc(0x100);
  const uptr world = alloc(0x160);
  put_ptr(main_slot(kBuild.phive_mgr_ptr), holder);
  put_ptr(holder, phive_mgr);
  put_ptr(phive_mgr + 0xC0, pworld);
  put_ptr(pworld + 0xC8, wrap);
  put_ptr(wrap + 0xE0, world);
  put<u32>(world + 0x130, 1);
  const uptr blocks = alloc(8);
  const uptr page = alloc(42 * 0xC0);
  put_ptr(world + 0x48, blocks);
  put_ptr(blocks, page);
  const uptr body = page;

  const uptr owner = alloc(0x160);
  const uptr link = alloc(0x10);
  const uptr lh = alloc(0x10);
  put_ptr(body + 0xB8, owner);
  put_ptr(body + 0x78, 0);
  put<u32>(body + 0x80, 77);
  put<Vec3>(body + 0x30, Vec3{1.0f, 2.0f, 3.0f});
  put<f32>(body + 0x60, 0.5f);
  put<f32>(body + 0x64, 0.5f);
  put<f32>(body + 0x68, 0.5f);
  put<f32>(body + 0x6C, -0.5f);
  put<f32>(body + 0x70, -0.25f);
  put<f32>(body + 0x74, -0.125f);
  put<u64>(body + 0x50, 0x2Dull);
  put<u32>(body + 0x58, 0x12345678u);
  put<u32>(body + 0x5C, 0x9ABCDEF0u);
  put_ptr(owner, g_main_base + 0x4C34658u);
  put<u64>(owner + 0x70, 0x0000020000000840ull);
  put_ptr(owner + 0x108, link);
  put_ptr(link + 8, a1.actor);
  put<u64>(owner + 0x120, 0x80004u);
  put_ptr(owner + 0x150, lh);
  put<u64>(lh + 0x08, 3);
  put<u32>(lh + 0x0C, 0x20);

  const uptr shape = alloc(0x50);
  const uptr instances = alloc(2 * 0x40);
  put_ptr(body + 0x78, shape);
  put_ptr(shape, g_main_base + 0x4B0000u);
  put<u8>(shape + 0x18, 9);  // hknpCompoundShape
  put<u32>(shape + 0x08, 184);
  put<i64>(shape + 0x38, static_cast<i64>(instances) - static_cast<i64>(shape + 0x38));
  put<i32>(shape + 0x40, 2);
  const uptr mesh0 = alloc(0x100);
  const uptr mesh1 = alloc(0x100);
  for (u32 i = 0; i < 2; ++i) {
    const uptr inst = instances + i * 0x40;
    const uptr child = i == 0 ? mesh0 : mesh1;
    put<f32>(inst + 0x10, static_cast<f32>(10 + i * 30));
    put<f32>(inst + 0x14, static_cast<f32>(20 + i * 30));
    put<f32>(inst + 0x18, static_cast<f32>(30 + i * 30));
    put<u32>(inst + 0x1C, i == 0 ? 0x1234u : 0x5678u);
    put<u16>(inst + 0x2C, static_cast<u16>(5 + i));
    put<i64>(inst + 0x30, static_cast<i64>(child) - static_cast<i64>(inst + 0x30));
    put_ptr(child, g_main_base + 0x4B1000u + i * 0x100u);
    put<u8>(child + 0x18, 7);  // hknpMeshShape
  }

  // Mesh 0: quantised one-triangle floor mesh, area 50.
  put<f32>(mesh0 + 0x50, 1.0f);
  put<f32>(mesh0 + 0x54, 1.0f);
  put<f32>(mesh0 + 0x58, 1.0f);
  const uptr sec0 = alloc(0x40);
  const uptr prim0 = alloc(4);
  const uptr verts0 = alloc(18);
  put<i32>(mesh0 + 0x88, static_cast<i32>(static_cast<isize>(sec0) - static_cast<isize>(mesh0 + 0x88)));
  put<i32>(mesh0 + 0x8C, 1);
  put<i32>(sec0 + 0x08, static_cast<i32>(static_cast<isize>(prim0) - static_cast<isize>(sec0 + 0x08)));
  put<i32>(sec0 + 0x0C, 1);
  put<i32>(sec0 + 0x10, static_cast<i32>(static_cast<isize>(verts0) - static_cast<isize>(sec0 + 0x10)));
  put<i32>(sec0 + 0x14, 18);
  const std::array<u8, 4> p0{0, 1, 2, 2};
  std::memcpy(reinterpret_cast<void*>(prim0), p0.data(), p0.size());
  const std::array<u16, 9> v0{0, 0, 0, 0, 0, 10, 10, 0, 0};
  std::memcpy(reinterpret_cast<void*>(verts0), v0.data(), sizeof(v0));

  // Mesh 1: unquantised with zero bitScale16Inv (as static tile ground meshes are), area 50.
  const uptr sec1 = alloc(0x40);
  const uptr prim1 = alloc(4);
  const uptr verts1 = alloc(36);
  put<i32>(mesh1 + 0x88, static_cast<i32>(static_cast<isize>(sec1) - static_cast<isize>(mesh1 + 0x88)));
  put<i32>(mesh1 + 0x8C, 1);
  put<i32>(sec1 + 0x08, static_cast<i32>(static_cast<isize>(prim1) - static_cast<isize>(sec1 + 0x08)));
  put<i32>(sec1 + 0x0C, 1);
  put<i32>(sec1 + 0x10, static_cast<i32>(static_cast<isize>(verts1) - static_cast<isize>(sec1 + 0x10)));
  put<i32>(sec1 + 0x14, 36);
  put<i32>(sec1 + 0x20, 0x7FFFFFFF);
  put<i32>(sec1 + 0x24, 0x7FFFFFFF);
  put<i32>(sec1 + 0x28, 0x7FFFFFFF);
  std::memcpy(reinterpret_cast<void*>(prim1), p0.data(), p0.size());
  const std::array<f32, 9> v1{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f, 0.0f};
  std::memcpy(reinterpret_cast<void*>(verts1), v1.data(), sizeof(v1));
}

struct Record {
  u32 frame;
  u8 kind;
  u8 sub;
  u16 name_id;
  u32 a, b, c, d;
  u64 addr, id, x0;
  f32 f[6];
};
struct Header {
  u32 magic;
  u16 version;
  u16 rec_size;
  u32 game_rev;
  u32 main_base;
  u32 start_frame;
  u32 tick_hz;
  u32 flags;
  char version_str[40];
  char map[40];
};
static_assert(sizeof(Record) == 72 && sizeof(Header) == 108);

constexpr std::string_view kLogPath = "ootgz:/sloperinaGZ/object-order/unit_100.bin";

Record rec_at(std::string_view raw, usize i) noexcept {
  Record r{};
  std::memcpy(&r, raw.data() + sizeof(Header) + i * sizeof(Record), sizeof(r));
  return r;
}

int count_kind(std::string_view raw, u8 kind) {
  assert(raw.size() >= sizeof(Header));
  const usize n = (raw.size() - sizeof(Header)) / sizeof(Record);
  int c = 0;
  for (usize i = 0; i < n; ++i)
    if (rec_at(raw, i).kind == kind)
      ++c;
  return c;
}

std::string file_str(std::string_view raw, u16 id) {
  const usize n = (raw.size() - sizeof(Header)) / sizeof(Record);
  for (usize i = 0; i < n; ++i) {
    const Record r = rec_at(raw, i);
    if (r.kind == 9 && r.a == id) {
      std::string text(raw.data() + sizeof(Header) + i * sizeof(Record) + 12, 59);
      const auto z = text.find('\0');
      if (z != std::string::npos)
        text.resize(z);
      return text;
    }
  }
  return {};
}

void test_build_gate() {
  test::FakeFileSystem fs;
  assert(fs.mount());
  auto& f = objectorder_feature();
  game::set_active_env(game::GameEnv{&g_mem, g_main_base, &game::kBuilds[0]});
  assert(!f.start_into(fs, "unsupported"));
  assert(!f.recording());
  game::set_active_env(game::GameEnv{&g_mem, g_main_base, &kBuild});
  assert(!fs.exists("ootgz:/sloperinaGZ/object-order/unsupported_100.bin"));
}

void test_recording() {
  test::FakeFileSystem fs;
  assert(fs.mount());
  auto& f = objectorder_feature();
  assert(!f.recording());
  assert(f.want_object_order());
  assert(f.set_want_object_order(false));
  assert(!f.want_object_order());
  assert(!f.start_into(fs, "off"));
  assert(!f.recording());
  assert(!fs.exists("ootgz:/sloperinaGZ/object-order/off_100.bin"));
  assert(f.set_want_object_order(true));
  assert(f.start_into(fs, "unit"));

  // While recording the checkbox is refused.
  assert(!f.set_want_object_order(false));
  assert(f.want_object_order());

  set_frame(100);
  f.on_frame(false);
  assert(f.recording());

  {
    std::array<char, 320> buf{};
    StringSink sink(buf);
    f.status_text(sink);
    assert(sink.view().find("unit_100.bin") != std::string_view::npos);
  }

  set_frame(101);
  f.stop();
  assert(!f.recording());
  assert(f.set_want_object_order(false));
  assert(!f.want_object_order());
  assert(f.set_want_object_order(true));

  assert(fs.exists(kLogPath));
  const std::string raw = fs.read_text(kLogPath);
  assert(raw.size() >= sizeof(Header));
  Header hdr{};
  std::memcpy(&hdr, raw.data(), sizeof(hdr));
  assert(hdr.magic == 0x44524F4Fu && hdr.version == 7 && hdr.rec_size == 72);
  assert(hdr.game_rev == kBuild.revision);
  assert(hdr.main_base == static_cast<u32>(g_main_base));
  assert(hdr.start_frame == 100);
  assert(hdr.tick_hz == 19200000u);
  assert(std::string_view(hdr.map) == "TestMap");

  const usize n = (raw.size() - sizeof(Header)) / sizeof(Record);
  assert(n > 10);
  const Record end = rec_at(raw, n - 1);
  assert(end.kind == 10 && end.frame == 101 && end.a == n - 1 && end.b == 1);

  assert(count_kind(raw, 1) == 1);    // ARM
  assert(count_kind(raw, 2) == 1);    // LOAD
  assert(count_kind(raw, 4) == 2);    // ACTOR_ADD
  assert(count_kind(raw, 15) == 1);   // ACTOR_PHIVE
  assert(count_kind(raw, 6) == 1);    // BODY_ADD
  assert(count_kind(raw, 20) == 1);   // OWNER
  assert(count_kind(raw, 21) == 1);   // BODY_META
  assert(count_kind(raw, 13) == 1);   // SCENE
  assert(count_kind(raw, 14) == 41);  // SCENE_COMP
  assert(count_kind(raw, 18) == 2);   // SCMGR
  assert(count_kind(raw, 19) == 3);   // TILE
  assert(count_kind(raw, 16) == 1);   // SHAPE
  assert(count_kind(raw, 17) == 2);   // SHAPE_INST
  assert(count_kind(raw, 22) == 2);   // MESH
  assert(count_kind(raw, 25) == 2);   // MESH_ORDER

  const Record arm = rec_at(raw, 0);
  assert(arm.kind == 1 && arm.a == 1 && arm.frame == 100);
  const Record load = rec_at(raw, 2);
  assert(load.kind == 2 && file_str(raw, load.name_id) == "TestMap");

  // Actor_One's add: walk 0, state 4, Dynamic offset 0x40/type 0xC1, InstanceId 0x1111.
  bool found_a1 = false, found_a2 = false, found_phive = false, found_owner = false;
  bool found_body = false, found_meta = false, found_scene_comp = false;
  bool found_tile0 = false, found_tile1 = false, found_mesh0 = false, found_mesh1 = false;
  bool found_order = false;
  for (usize i = 0; i < n; ++i) {
    const Record r = rec_at(raw, i);
    if (r.kind == 4) {
      const std::string nm = file_str(raw, r.name_id);
      if (nm == "Actor_One") {
        found_a1 = true;
        assert(r.a == 0 && r.b == 4 && r.id == 0x1111 && r.c == 0x40);
        assert((r.d >> 16) == 0xC1 && r.x0 != 0);
        assert(r.f[0] == 1.0f && r.f[1] == 2.0f && r.f[2] == 3.0f);
      } else if (nm == "Actor_Two") {
        found_a2 = true;
        assert(r.a == 1 && r.b == 3 && r.id == 0);
      }
    } else if (r.kind == 15) {
      found_phive = r.id == 0x1111 && r.a == 0x2C && r.b == 0xC1 && r.x0 != 0;
    } else if (r.kind == 20) {
      found_owner = r.id != 0 && r.sub == 4 && r.c == 0x1111 && r.d == 0;
      assert(r.a == 0x840u && r.b == 0x200u);
      assert(file_str(raw, r.name_id) == "Actor_One");
    } else if (r.kind == 6) {
      found_body = r.a == 0 && r.d == 77;
      assert(r.f[0] == 1.0f && r.f[1] == 2.0f && r.f[2] == 3.0f);
    } else if (r.kind == 21) {
      found_meta = r.a == 0x2Du && r.b == 0 && r.c == 0x12345678u && r.d == 0x9ABCDEF0u;
      assert(r.f[0] == 0.5f && r.f[5] == -0.125f);
    } else if (r.kind == 14) {
      if (r.a == 10) {
        found_scene_comp = r.x0 != 0;
      }
    } else if (r.kind == 19) {
      const std::string nm = file_str(raw, r.name_id);
      if (nm == "TestMap_X1_Z2.Nin_Ounce_NVN2.bphsc")
        found_tile0 = true;
      if (nm == "TestMap_X2_Z2.Nin_Ounce_NVN2.bphsc")
        found_tile1 = true;
    } else if (r.kind == 22) {
      if (r.a == 1 && r.b == 1 && r.c == 1 && r.f[0] == 50.0f && r.f[1] == 50.0f) {
        if (!found_mesh0)
          found_mesh0 = true;
        else
          found_mesh1 = true;
      }
    } else if (r.kind == 25) {
      if (r.a == 1 && r.b == 1 && r.c == 1 && r.d == 3 && r.id != 0 && r.x0 != 0)
        found_order = true;
    }
  }
  assert(found_a1 && found_a2 && found_phive && found_owner && found_body && found_meta);
  assert(found_scene_comp && found_tile0 && found_tile1 && found_mesh0 && found_mesh1 && found_order);

  // No SD card: recording stays in the ring, no file is made.
  test::FakeFileSystem fs2;
  fs2.no_card = true;
  assert(!fs2.mount());
  assert(!f.start_into(fs2, "quiet"));
  assert(f.recording());
  set_frame(200);
  f.on_frame(false);
  f.stop();
  assert(!fs2.exists("ootgz:/sloperinaGZ/object-order/quiet_200.bin"));
  assert(fs2.open_file_count() == 0);
}

void test_remote_status() {
  auto& f = objectorder_feature();
  std::array<char, 512> buf{};
  StringSink sink(buf);
  assert(f.remote_advanced_logs("status", sink));
  assert(sink.view().find("advanced_logs: off") != std::string_view::npos);
  sink.clear();
  assert(f.remote_advanced_logs("object_order off", sink));
  assert(!f.want_object_order());
  sink.clear();
  assert(!f.remote_advanced_logs("on", sink));
  assert(!f.recording());
  sink.clear();
  assert(f.remote_advanced_logs("object_order on", sink));
  assert(f.want_object_order());
  sink.clear();
  assert(!f.remote_advanced_logs("object_order maybe", sink));
}

}  // namespace

int main() {
  setup_env();
  test_build_gate();
  test_recording();
  test_remote_status();
  std::puts("test_objectorder: all checks passed");
  return 0;
}
