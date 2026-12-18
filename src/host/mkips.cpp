// mkips: writes sloperinaGZ's IPS32 patch for main (host build tool).
// Usage: mkips <out.ips>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>

#include "core/binary.hpp"
#include "core/types.hpp"
#include "game/builds.hpp"
#include "game/patch_abi.hpp"

namespace {

using namespace gz;
using namespace gz::game;

constexpr u32 kNsoHeader = 0x100;
constexpr int kX16 = 16;
constexpr int kX17 = 17;
constexpr usize kStubInsns = 5;
constexpr usize kStoreInsns = 9;
constexpr usize kPairInsns = 17;
constexpr usize kNoVoidInsns = 6;
constexpr usize kDrownInsns = 10;
constexpr usize kMarkerSize = 16;

constexpr u32 kPacibsp = 0xD503237Fu;
constexpr u32 kRet = 0xD65F03C0u;
constexpr u32 kStpX16X17Pre = 0xA9BF47F0u;
constexpr u32 kLdpX16X17Post = 0xA8C147F0u;
constexpr u32 kMrsX17Nzcv = 0xD53B4211u;
constexpr u32 kMsrNzcvX17 = 0xD51B4211u;
constexpr u32 kBlrX16 = 0xD63F0200u;
constexpr u32 kMovX0X26 = 0xAA1A03E0u;
constexpr u32 kTrailFrame = 0x2A0;

constexpr u32 insn_b(u32 from, u32 to) noexcept {
  return 0x14000000u | (static_cast<u32>(static_cast<i32>(to - from) >> 2) & 0x3FFFFFFu);
}

constexpr u32 insn_adrp(int rd, u32 from, u32 to) noexcept {
  const i32 pages = static_cast<i32>((to & ~0xFFFu) - (from & ~0xFFFu)) >> 12;
  const u32 immlo = static_cast<u32>(pages) & 3u;
  const u32 immhi = (static_cast<u32>(pages) >> 2) & 0x7FFFFu;
  return 0x90000000u | (immlo << 29) | (immhi << 5) | static_cast<u32>(rd);
}

constexpr u32 insn_ldr_x(int rt, int rn, u32 off) noexcept {
  return 0xF9400000u | ((off / 8u) << 10) | (static_cast<u32>(rn) << 5) | static_cast<u32>(rt);
}

constexpr u32 insn_cbz_x(int rt, u32 from, u32 to) noexcept {
  return 0xB4000000u | ((static_cast<u32>(static_cast<i32>(to - from) >> 2) & 0x7FFFFu) << 5) |
         static_cast<u32>(rt);
}

constexpr u32 insn_bcond(u32 cond, u32 from, u32 to) noexcept {
  return 0x54000000u | ((static_cast<u32>(static_cast<i32>(to - from) >> 2) & 0x7FFFFu) << 5) |
         (cond & 15u);
}

constexpr u32 insn_br(int rn) noexcept { return 0xD61F0000u | (static_cast<u32>(rn) << 5); }

constexpr u32 insn_tbnz(int rt, u32 bit, u32 from, u32 to) noexcept {
  return 0x37000000u | ((bit & 31u) << 19) |
         ((static_cast<u32>(static_cast<i32>(to - from) >> 2) & 0x3FFFu) << 5) |
         static_cast<u32>(rt);
}

// Load/store direction: the L bit (1 << 22) is the only difference between stp/ldp and str/ldr.
enum class Mem : u32 { Store = 0, Load = 1u << 22 };

// stp/ldp (signed offset, base sp); `quad` selects Q registers (16-byte scale) over X registers.
constexpr u32 insn_pair(Mem m, bool quad, int a, int b, u32 off) noexcept {
  const u32 scale = quad ? 16u : 8u;
  return (quad ? 0xAD000000u : 0xA9000000u) | static_cast<u32>(m) |
         (((off / scale) & 0x7Fu) << 15) | (static_cast<u32>(b) << 10) | (31u << 5) |
         static_cast<u32>(a);
}

// str/ldr Xt, [sp, #off] (unsigned offset).
constexpr u32 insn_mem_x_sp(Mem m, int t, u32 off) noexcept {
  return 0xF9000000u | static_cast<u32>(m) | ((off / 8u) << 10) | (31u << 5) | static_cast<u32>(t);
}

constexpr u32 insn_sub_sp(u32 imm) noexcept { return 0xD10003FFu | (imm << 10); }
constexpr u32 insn_add_sp(u32 imm) noexcept { return 0x910003FFu | (imm << 10); }
constexpr u32 insn_fmov_d(int d, int n) noexcept {
  return 0x1E604000u | (static_cast<u32>(n) << 5) | static_cast<u32>(d);
}

usize build_trail_stub(const BuildOffsets& build, u32 at, std::span<u32> code) noexcept {
  usize n = 0;
  code[n++] = kStpX16X17Pre;
  code[n] = insn_adrp(kX16, at + 4u * static_cast<u32>(n), build.trail_slot);
  ++n;
  code[n++] = insn_ldr_x(kX16, kX16, build.trail_slot & 0xFFFu);
  const usize cbz = n++;
  code[n++] = insn_sub_sp(kTrailFrame);
  for (int r = 0; r < 16; r += 2)
    code[n++] = insn_pair(Mem::Store, false, r, r + 1, static_cast<u32>(8 * r));
  code[n++] = insn_pair(Mem::Store, false, 18, 30, 0x80);
  code[n++] = kMrsX17Nzcv;
  code[n++] = insn_mem_x_sp(Mem::Store, kX17, 0x90);
  for (int r = 0; r < 32; r += 2)
    code[n++] = insn_pair(Mem::Store, true, r, r + 1, static_cast<u32>(0xA0 + 16 * r));
  code[n++] = kMovX0X26;
  code[n++] = insn_fmov_d(2, 1);
  code[n++] = insn_fmov_d(1, 3);
  code[n++] = insn_fmov_d(0, 4);
  code[n++] = kBlrX16;
  code[n++] = insn_mem_x_sp(Mem::Load, kX17, 0x90);
  code[n++] = kMsrNzcvX17;
  for (int r = 0; r < 32; r += 2)
    code[n++] = insn_pair(Mem::Load, true, r, r + 1, static_cast<u32>(0xA0 + 16 * r));
  code[n++] = insn_pair(Mem::Load, false, 18, 30, 0x80);
  for (int r = 0; r < 16; r += 2)
    code[n++] = insn_pair(Mem::Load, false, r, r + 1, static_cast<u32>(8 * r));
  code[n++] = insn_add_sp(kTrailFrame);
  const usize skip_at = n;
  code[n++] = kLdpX16X17Post;
  code[n++] = kTrailOriginalInsn;
  code[n] = insn_b(at + 4u * static_cast<u32>(n), build.trail_site + 4u);
  ++n;
  code[cbz] = insn_cbz_x(kX16, at + 4u * static_cast<u32>(cbz), at + 4u * static_cast<u32>(skip_at));
  return n;
}

struct FileCloser {
  void operator()(FILE* f) const noexcept {
    if (f)
      std::fclose(f);
  }
};
using FilePtr = std::unique_ptr<FILE, FileCloser>;

bool write_record(FILE* f, u32 main_off, std::span<const u8> data) {
  std::array<u8, 6> hdr{};
  BinaryWriter w(hdr);
  if (!w.write_be32(main_off + kNsoHeader) || !w.write_be16(static_cast<u16>(data.size())))
    return false;
  return std::fwrite(hdr.data(), 1, hdr.size(), f) == hdr.size() &&
         std::fwrite(data.data(), 1, data.size(), f) == data.size();
}

bool write_insns(FILE* f, u32 main_off, std::span<const u32> insns) {
  std::array<u8, 512> buf{};
  BinaryWriter w(buf);
  for (u32 insn : insns) {
    if (!w.write_le(insn))
      return false;
  }
  return write_record(f, main_off, w.written());
}

// Writes `b <to>` over the instruction at `from`.
bool write_branch(FILE* f, u32 from, u32 to) {
  const std::array<u32, 1> code = {{insn_b(from, to)}};
  return write_insns(f, from, code);
}

// The build whose ID names the patch file at `path`; nullptr when none does.
const BuildOffsets* build_for(std::string_view path) {
  if (const usize slash = path.find_last_of("/\\"); slash != std::string_view::npos)
    path.remove_prefix(slash + 1);
  for (const auto& b : kBuilds) {
    if (path.size() == b.build_id.size() + 4 && path.starts_with(b.build_id) && path.ends_with(".ips"))
      return &b;
  }
  return nullptr;
}

u32 stub_at(const BuildOffsets& b) { return b.cave_start + kStubOffset; }
u32 stores_at(const BuildOffsets& b) { return b.cave_start + kStoresOffset; }
u32 no_void_at(const BuildOffsets& b) { return b.cave_start + kNoVoidOffset; }
u32 trail_at(const BuildOffsets& b) { return b.cave_start + kTrailOffset; }
u32 drown_at(const BuildOffsets& b) { return b.cave_start + kDrownOffset; }

u32 stores_size(const BuildOffsets& b) {
  return (b.pair ? static_cast<u32>(kPairInsns * 4u) : 0u) +
         static_cast<u32>(b.stores.size() * kStoreInsns * 4u);
}

// Why the build's slots or code cave can't hold the patch; nullptr when they can.
const char* layout_problem(const BuildOffsets& b) {
  if ((b.hook_slot & 7u) || stub_at(b) + kStubInsns * 4u > b.cave_end)
    return "invalid hook slot or code cave";
  if ((b.pair || !b.stores.empty()) &&
      ((b.lock_slot & 7u) || stores_at(b) + stores_size(b) > b.cave_end))
    return "invalid lock slot or code cave";
  if (b.abyss_check &&
      ((b.lock_slot & 7u) || !b.lock_slot || stores_at(b) + stores_size(b) > no_void_at(b) ||
       no_void_at(b) + kNoVoidInsns * 4u > b.cave_end))
    return "no room for the no-void stub, or no lock slot,";
  if (b.trail_site) {
    std::array<u32, 80> code{};
    const usize n = build_trail_stub(b, trail_at(b), code);
    if (trail_at(b) < no_void_at(b) + kNoVoidInsns * 4u ||
        trail_at(b) + 4u * static_cast<u32>(n) > b.cave_end || (b.trail_slot & 7u) || !b.trail_slot)
      return "no room for the trail stub, or no trail slot,";
  }
  const bool have_drown_check = b.drown_check.has_value();
  const bool have_drown_slot = b.drown_slot.has_value();
  if (have_drown_check != have_drown_slot ||
      (have_drown_check && (!*b.drown_check || (*b.drown_slot & 7u))))
    return "invalid drowning stub offsets,";
  if (have_drown_check &&
      (drown_at(b) < no_void_at(b) + kNoVoidInsns * 4u ||
       drown_at(b) + kDrownInsns * 4u > b.cave_end))
    return "no room for the drowning stub,";
  return nullptr;
}

// The patch marker and the per-frame hook stub, branched to from the frame site.
bool write_hook(FILE* f, const BuildOffsets& b) {
  std::array<u8, kMarkerSize> marker{};
  BinaryWriter w(marker);
  (void)w.write_bytes({reinterpret_cast<const u8*>(kPatchMarker), 8});
  (void)w.write_le(kPatchVersion);
  (void)w.write_le(b.revision);

  const u32 at = stub_at(b);
  const std::array<u32, kStubInsns> stub = {{
      insn_adrp(kX16, at, b.hook_slot),
      insn_ldr_x(kX16, kX16, b.hook_slot & 0xFFFu),
      insn_cbz_x(kX16, at + 8u, at + 16u),
      insn_br(kX16),
      insn_b(at + 16u, b.gd_unlock),
  }};
  return write_record(f, b.cave_start, marker) && write_insns(f, at, stub) &&
         write_branch(f, b.frame_site, at);
}

// The lock stubs: the X/Y pair site, then one per single-axis store, each skipped while its lock
// bit is set.
bool write_locks(FILE* f, const BuildOffsets& b) {
  u32 at = stores_at(b);
  if (b.pair) {
    const LockPair& p = *b.pair;
    const u32 site_at = p.off;
    const u32 back = site_at + 4u;
    const std::array<u32, kPairInsns> pair_code = {{
        kStpX16X17Pre,
        insn_adrp(kX16, at + 4u, b.lock_slot),
        insn_ldr_x(kX17, kX16, b.lock_slot & 0xFFFu),
        insn_tbnz(kX17, kLockBitX, at + 12u, at + 32u),
        insn_tbnz(kX17, kLockBitY, at + 16u, at + 48u),
        kLdpX16X17Post,
        p.original,
        insn_b(at + 28u, back),
        insn_tbnz(kX17, kLockBitY, at + 32u, at + 60u),
        kLdpX16X17Post,
        p.x_held,
        insn_b(at + 44u, back),
        kLdpX16X17Post,
        p.y_held,
        insn_b(at + 56u, back),
        kLdpX16X17Post,
        insn_b(at + 64u, back),
    }};
    if (!write_insns(f, at, pair_code) || !write_branch(f, site_at, at))
      return false;
    at += static_cast<u32>(kPairInsns * 4u);
  }

  for (const auto& store : b.stores) {
    const u32 site_at = store.off;
    const u32 skip = at + 7u * 4u;
    const u32 back = site_at + 4u;
    const std::array<u32, kStoreInsns> store_code = {{
        kStpX16X17Pre,
        insn_adrp(kX16, at + 4u, b.lock_slot),
        insn_ldr_x(kX17, kX16, b.lock_slot & 0xFFFu),
        insn_tbnz(kX17, store.bit, at + 12u, skip),
        kLdpX16X17Post,
        store.original,
        insn_b(at + 24u, back),
        kLdpX16X17Post,
        insn_b(at + 32u, back),
    }};
    if (!write_insns(f, at, store_code) || !write_branch(f, site_at, at))
      return false;
    at += static_cast<u32>(kStoreInsns * 4u);
  }
  return true;
}

// The no-void stub: returns from the abyss check while kPatchBitNoVoid is set.
bool write_no_void(FILE* f, const BuildOffsets& b) {
  if (!b.abyss_check)
    return true;
  const u32 site_at = b.abyss_check;
  const u32 a = no_void_at(b);
  const std::array<u32, kNoVoidInsns> no_void_code = {{
      insn_adrp(kX16, a, b.lock_slot),
      insn_ldr_x(kX16, kX16, b.lock_slot & 0xFFFu),
      insn_tbnz(kX16, kPatchBitNoVoid, a + 8u, a + 20u),
      kPacibsp,
      insn_b(a + 16u, site_at + 4u),
      kRet,
  }};
  return write_insns(f, a, no_void_code) && write_branch(f, site_at, a);
}

bool write_trail(FILE* f, const BuildOffsets& b) {
  if (!b.trail_site)
    return true;
  const u32 a = trail_at(b);
  std::array<u32, 80> code{};
  const usize n = build_trail_stub(b, a, code);
  return write_insns(f, a, std::span(code).first(n)) && write_branch(f, b.trail_site, a);
}

bool write_drown(FILE* f, const BuildOffsets& b) {
  if (!b.drown_check || !b.drown_slot)
    return true;
  const u32 site_at = *b.drown_check;
  const u32 slot = *b.drown_slot;
  const u32 a = drown_at(b);
  const std::array<u32, kDrownInsns> code = {{
      insn_adrp(kX16, a, slot),
      insn_ldr_x(kX16, kX16, slot & 0xFFFu),
      insn_cbz_x(kX16, a + 8u, a + 32u),
      0xF9400011u,  // ldr x17, [x0]: the actor it checks
      0xEB11021Fu,  // cmp x16, x17
      insn_bcond(1u, a + 20u, a + 32u),  // ne: the original
      0x52800020u,  // mov w0, #1: that actor drowns
      kRet,
      kPacibsp,
      insn_b(a + 36u, site_at + 4u),
  }};
  return write_insns(f, a, code) && write_branch(f, site_at, a);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: mkips <out.ips>\n");
    return 1;
  }

  const BuildOffsets* build = build_for(argv[1]);
  if (!build) {
    std::fprintf(stderr, "unknown game build ID in patch filename: %s\n", argv[1]);
    return 1;
  }
  if (const char* problem = layout_problem(*build)) {
    std::fprintf(stderr, "%s for %.*s\n", problem, static_cast<int>(build->version.size()),
                 build->version.data());
    return 1;
  }

  FilePtr file(std::fopen(argv[1], "wb"));
  if (!file) {
    std::perror(argv[1]);
    return 1;
  }
  FILE* f = file.get();
  const bool ok = std::fwrite("IPS32", 1, 5, f) == 5 && write_hook(f, *build) &&
                  write_locks(f, *build) && write_no_void(f, *build) && write_trail(f, *build) &&
                  write_drown(f, *build) && std::fwrite("EEOF", 1, 4, f) == 4;
  if (std::fclose(file.release()) != 0 || !ok) {
    std::perror(argv[1]);
    return 1;
  }
  return 0;
}
