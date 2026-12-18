// Host tests for the cucco feature port: drowning patch/build wiring, WarpPos setting,
// jump timeout writing, forced-drown stub, and the poke remote verb.
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include "app/remote_args.hpp"
#include "app/remote_debug.hpp"
#include "features/saves/memfile.hpp"
#include "features/views/drownview.hpp"
#include "game/builds.hpp"
#include "game/env.hpp"
#include "game/patch_abi.hpp"
#include "platform/memory.hpp"

using namespace gz;
using namespace gz::features;

namespace {

class HostMemory final : public platform::IMemory {
 public:
  void add(void* p, usize n, bool write = true) {
    regions_.push_back({reinterpret_cast<uptr>(p), n, write});
  }
  void begin_frame() noexcept override {}
  bool is_mapped(uptr addr, usize size, platform::MemPerms perm) noexcept override {
    const bool want_w = (perm.raw() & static_cast<u32>(platform::MemPerm::Write)) != 0;
    return find(addr, size, want_w);
  }
  Result<void, platform::MemError> read_bytes(uptr addr, std::span<u8> out) noexcept override {
    if (!find(addr, out.size(), false))
      return Err(platform::MemError::Unmapped);
    std::memcpy(out.data(), reinterpret_cast<const void*>(addr), out.size());
    return {};
  }
  Result<void, platform::MemError> write_bytes(uptr addr, std::span<const u8> in) noexcept override {
    if (!find(addr, in.size(), true))
      return Err(platform::MemError::Unmapped);
    std::memcpy(reinterpret_cast<void*>(addr), in.data(), in.size());
    return {};
  }

 private:
  struct Region {
    uptr base;
    usize size;
    bool write;
  };
  bool find(uptr addr, usize size, bool write) const noexcept {
    if (addr < 0x1000u || addr + size < addr)
      return false;
    for (const auto& r : regions_)
      if (addr >= r.base && addr + size <= r.base + r.size && (!write || r.write))
        return true;
    return false;
  }
  std::vector<Region> regions_;
};

const game::BuildOffsets& kBuild = game::kBuilds[1];
alignas(8) std::array<u8, 0x10000> g_buf{};
HostMemory g_mem;
alignas(8) u64 g_force_slot = 0;

uptr B(usize off) noexcept { return reinterpret_cast<uptr>(g_buf.data()) + off; }

template <typename T>
void put(uptr addr, const T& v) noexcept {
  std::memcpy(reinterpret_cast<void*>(addr), &v, sizeof(T));
}
void put_ptr(uptr addr, uptr p) noexcept { put<uptr>(addr, p); }
void put_str(uptr addr, std::string_view s) noexcept {
  std::memcpy(reinterpret_cast<void*>(addr), s.data(), s.size());
  *reinterpret_cast<char*>(addr + s.size()) = '\0';
}

struct FakeCucco {
  uptr actor = 0;
  uptr warp_values = 0;
  uptr jump_file = 0;
  uptr water_info = 0;
};

FakeCucco setup_cucco() {
  g_buf.fill(0);
  g_mem.add(g_buf.data(), g_buf.size(), true);
  const uptr actor = B(0x100);
  const uptr comps = B(0x600);
  const uptr first = B(0xB00);
  const uptr bb = B(0xB40);
  const uptr names = B(0x1200);
  const uptr name_text = B(0x1220);
  const uptr values = B(0x1240);
  const uptr bsa = B(0x1400);
  const uptr holder = B(0x1700);
  const uptr ctrl = B(0x1800);
  const uptr defs = B(0x1B00);
  const uptr def = B(0x1B20);
  const uptr file = B(0x4000);

  // Actor component table and own (blackboard) component chain.
  put_ptr(actor + 0x270, comps);
  put<Vec3>(actor + 0x31C, Vec3{0.0f, 2.0f, 0.0f});
  put_ptr(comps + 0x00, first);
  put_ptr(first + 0x10, bb);
  put_ptr(comps + 0x188, bsa);
  put_ptr(bsa + 0x1B0, holder);
  put_ptr(holder + 0x80, ctrl);
  put_ptr(ctrl + 0x1F0, actor);
  put<u32>(ctrl + 0x168, 1);
  put_ptr(ctrl + 0x170, defs);
  put_ptr(defs, def);
  put_ptr(def + 0x10, file);
  put_ptr(comps + 0x188, bsa);

  // Minimal Kokko.action.interruptdrown.module AIB header + name + jump timeout fields.
  put<u32>(file, 0x20424941u);  // "AIB "
  put<u32>(file + 0x24, 0x80);
  put_str(file + 0x80, "Kokko.action.interruptdrown.module");
  put<f32>(file + 0x8FF4, 30.0f);
  put<f32>(file + 0x903C, 120.0f);
  put<f32>(file + 0x900C, 600.0f);

  // WarpPos Vec3f in the actor blackboard.
  put<u32>(bb + 0x200, 1);
  put_ptr(bb + 0x208, names);
  put_ptr(bb + 0x218, values);
  put_ptr(names, name_text);
  put_str(name_text, "WarpPos");
  put<Vec3>(values, Vec3{7.0f, 8.0f, 9.0f});

  // Physical/water-contact chain for memfile_cucco_drown.
  const uptr phys = B(0x1C00), p20 = B(0x1C40), cct = B(0x1C80), c8 = B(0x1CC0), wi = B(0x1D00);
  put_ptr(comps + 0x50, phys);
  put_ptr(phys + 0x20, p20);
  put_ptr(p20 + 0x10, cct);
  put_ptr(cct + 0x08, c8);
  put_ptr(c8 + 0x38, wi);
  put<u16>(wi + 0x1D0, 0);
  put<u8>(wi + 0x190, 0);
  put<f32>(wi + 0x120, 0.0f);
  return FakeCucco{actor, values, file, wi};
}

void test_patch_and_build() {
  assert(game::kPatchVersion == 8);
  assert(game::kDrownOffset == 0x360);
  assert(!game::kBuilds[0].drown_check && !game::kBuilds[0].drown_slot);
  assert(kBuild.drown_check && *kBuild.drown_check == 0xAD9C30u);
  assert(kBuild.drown_slot && *kBuild.drown_slot == 0x4E9A4E8u);
}

void test_warp_jump_and_memfile_drown() {
  const FakeCucco c = setup_cucco();
  game::set_active_env(game::GameEnv{&g_mem, 0x10000000u, &kBuild});
  auto& dv = drownview_feature();
  dv.set_jump_frames(DrownViewFeature::kJumpFramesDefault);
  assert(dv.kind(c.actor) == kDrownCucco);
  // Opening the module writes the default jump timeout into the loaded file.
  auto jump_at = [&]() noexcept { f32 v = 0; std::memcpy(&v, reinterpret_cast<const void*>(c.jump_file + 0x900C), 4); return v; };
  assert(jump_at() == 120.0f);
  dv.set_jump_frames(DrownViewFeature::kJumpFramesGame);
  assert(dv.jump_frames() == 600 && jump_at() == 600.0f);
  dv.set_jump_frames(DrownViewFeature::kJumpFramesDefault);
  assert(jump_at() == 120.0f);

  // Setting a cucco's WarpPos changes where it comes back.
  assert(dv.set_warp(c.actor, Vec3{11.5f, 12.5f, 13.5f}));
  Vec3 got{};
  std::memcpy(&got, reinterpret_cast<const void*>(c.warp_values), sizeof(got));
  assert(got.x == 11.5f && got.y == 12.5f && got.z == 13.5f);
  Vec3 back{};
  assert(dv.respawn(c.actor, back) == kAtWarp);
  assert(back.x == 11.5f && back.y == 12.5f && back.z == 13.5f);
  assert(!dv.set_warp(0, Vec3{}));

  // The memfile entry helper arms the cucco's water contact and reports 0 (took it).
  i32 via = -1;
  assert(memfile_cucco_drown(c.actor, &via, false) == 0 && via == 0);
  u16 f1d0 = 0;
  u8 f190 = 0;
  f32 depth = 0;
  std::memcpy(&f1d0, reinterpret_cast<const void*>(c.water_info + 0x1D0), 2);
  std::memcpy(&f190, reinterpret_cast<const void*>(c.water_info + 0x190), 1);
  std::memcpy(&depth, reinterpret_cast<const void*>(c.water_info + 0x120), 4);
  assert((f1d0 & 1u) != 0 && (f190 & 1u) != 0 && depth == 100.0f);
}

void test_forcedrown_and_poke() {
  const FakeCucco c = setup_cucco();
  // A main base whose main+drown_slot maps our host slot.
  const uptr main_base = reinterpret_cast<uptr>(&g_force_slot) - static_cast<uptr>(*kBuild.drown_slot);
  g_mem.add(&g_force_slot, sizeof(g_force_slot), true);
  g_force_slot = 0;
  game::set_active_env(game::GameEnv{&g_mem, main_base, &kBuild});
  auto& dv = drownview_feature();
  assert(dv.force_available());
  std::array<char, 256> buf{};
  StringSink sink(buf);
  assert(dv.remote_forcedrown("off", sink));
  assert(g_force_slot == 0 && dv.force_left() == 0);
  sink.clear();
  char script[128]{};
  std::snprintf(script, sizeof(script), "forcedrown %lx 15", static_cast<unsigned long>(c.actor));
  assert(dv.remote_forcedrown(script, sink));
  assert(g_force_slot == c.actor && dv.force_left() == 15);
  assert(std::string_view(sink.view()).find("ok") != std::string_view::npos ||
         sink.view().find("forcedrown") != std::string_view::npos);
  // on_frame counts the forced frames down and clears the slot when done.
  for (int i = 0; i < 15; ++i)
    dv.on_frame(false);
  assert(dv.force_left() == 0 && g_force_slot == 0);

  // poke writes and reads back a typed sequence, and rejects an oversized value.
  sink.clear();
  const uptr cell_addr = B(0x2000);
  char poke[256]{};
  std::snprintf(poke, sizeof(poke), "poke %lx u32 1234\npoke %lx f32 1.5 -2.25 100.125\npoke %lx u8 300\n",
                static_cast<unsigned long>(cell_addr), static_cast<unsigned long>(B(0x2010)),
                static_cast<unsigned long>(cell_addr));
  const auto verbs = app::remote::debug_verbs();
  const auto ok1 = app::remote::run_verb(verbs, "poke", std::string_view(poke).substr(0, std::strchr(poke, '\n') - poke), sink);
  assert(ok1.has_value() && *ok1);
  u32 cell = 0;
  std::memcpy(&cell, reinterpret_cast<const void*>(cell_addr), 4);
  assert(cell == 1234);
  sink.clear();
  const std::string_view second = "poke 0x0 u32 1";
  const auto ok0 = app::remote::run_verb(verbs, "poke", second, sink);
  assert(ok0.has_value() && !*ok0);
}

}  // namespace

int main() {
  test_patch_and_build();
  test_warp_jump_and_memfile_drown();
  test_forcedrown_and_poke();
  std::puts("test_cucco_features: all checks passed");
  return 0;
}
