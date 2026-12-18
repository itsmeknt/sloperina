#include "app/remote_debug.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "app/remote_args.hpp"
#include "core/binary.hpp"
#include "features/views/guardview.hpp"
#include "game/actors.hpp"
#include "game/env.hpp"
#include "game/link.hpp"
#include "game/offsets.hpp"
#include "game/phive.hpp"
#include "platform/memory.hpp"
#include "render/nvn_hook.hpp"

namespace gz::app::remote {

namespace {

constexpr usize kMaxNamed = 8;
constexpr i32 kMaxFound = 24;
constexpr u32 kCompScan = 0x800;
constexpr u32 kCompBytes = 0x2000;
constexpr u32 kInnerBytes = 0x200;
constexpr u32 kAttention = 0x578;
constexpr u32 kAttentionSlot = 0x1A70;
constexpr u32 kAttentionSender = 0x160;
constexpr u32 kActorId = 0x18;
constexpr u32 kBsaFlags = 0x24;
constexpr u32 kCompAs = 0x40;
constexpr u32 kAsSlotSize = 0x48;
constexpr u32 kHoldGuard = 0x10;
constexpr u32 kOwnerState = 0x70;
constexpr u32 kActorPre = 0x3D8;
constexpr u32 kPreInstance = 0x88;

constinit std::array<uptr, kMaxNamed> g_named{};
constinit std::array<u8, kCompBytes> g_comp{};
constinit std::array<u8, kInnerBytes> g_inner{};

platform::IMemory* memory() noexcept {
  const auto& env = game::active_env();
  return env ? env.mem : nullptr;
}

// The 8-aligned pointer stored at addr, or 0.
uptr rd_ptr(platform::IMemory& mem, uptr addr) noexcept {
  const uptr p = game::read_ptr(&mem, addr);
  return (p & 7) ? 0 : p;
}

// "actor <name>": the addresses of the actors with that name (any state), their instance ids and
// the rails they walk, for findref and a debugger.
bool run_actor(std::string_view args, StringSink& out) noexcept {
  const std::string_view name = next_token(args);
  const usize n = name.empty() ? 0 : game::actors_named(name, g_named);
  platform::IMemory* mem = memory();
  for (usize i = 0; i < n; ++i) {
    // The instance id as stored ([[actor+0x3D8]+0x88]), not-set values included.
    const uptr pre = mem ? game::read_ptr(mem, g_named[i] + kActorPre) : 0;
    const u64 instance = pre && !(pre & 7) ? game::read_or<u64>(mem, pre + kPreInstance) : 0;
    reply_printf(out, true, "actor: %.*s %#lx instance %llu rails %d", pf_len(name), name.data(),
                 static_cast<unsigned long>(g_named[i]), static_cast<unsigned long long>(instance),
                 static_cast<int>(features::guardview_feature().rails_of(g_named[i])));
  }
  return reply_printf(out, n > 0, "actor: %d named %.*s", static_cast<int>(n), pf_len(name),
                      name.data());
}

// "attention": Link, his attention object ([[link+0x270]+0x578]) and what its do-action slot
// (+0x1A70) holds, for a debugger's watchpoint.
bool run_attention(std::string_view /*args*/, StringSink& out) noexcept {
  platform::IMemory* mem = memory();
  const uptr link = game::link_actor();
  const uptr comps = mem && link ? rd_ptr(*mem, link + game::off::kActorComponents) : 0;
  const uptr attention = comps ? rd_ptr(*mem, comps + kAttention) : 0;
  const uptr record = attention ? rd_ptr(*mem, attention + kAttentionSlot) : 0;
  const uptr target = record ? rd_ptr(*mem, record + 8) : 0;
  return reply_printf(
      out, true,
      "attention: link %#lx components %#lx attention %#lx slot %#lx record %#lx target %#lx main "
      "%#lx",
      static_cast<unsigned long>(link), static_cast<unsigned long>(comps),
      static_cast<unsigned long>(attention), static_cast<unsigned long>(attention + kAttentionSlot),
      static_cast<unsigned long>(record), static_cast<unsigned long>(target),
      static_cast<unsigned long>(game::active_env().main_base));
}

// "findref <hex>": where Link's components hold that value (an actor's address, say): each
// component [[link+0x270]+k] read 0x2000 bytes deep, and one more pointer down. For an actor's
// address also its components, its attention sender and its id.
bool run_findref(std::string_view args, StringSink& out) noexcept {
  platform::IMemory* mem = memory();
  const u64 value = parse_hex_prefix(next_token(args));
  const uptr link = game::link_actor();
  if (!value || !link || !mem ||
      !mem->is_mapped(link + game::off::kActorComponents, 8, platform::MemPerm::Read))
    return reply_err(out, "findref: a hex value, with Link there");
  const uptr components = game::read_ptr(mem, link + game::off::kActorComponents);
  std::array<u64, 4> values{value, 0, 0, 0};
  static constexpr std::array<const char*, 4> kWhat{"actor", "components", "sender", "id"};
  if (!(value & 7) && mem->is_mapped(value + game::off::kActorComponents, 8, platform::MemPerm::Read)) {
    values[1] = game::read_ptr(mem, value + game::off::kActorComponents);
    if (values[1] && mem->is_mapped(values[1] + kAttentionSender, 8, platform::MemPerm::Read))
      values[2] = game::read_ptr(mem, values[1] + kAttentionSender);
    values[3] = game::read_or<u32>(mem, value + kActorId);
  }
  i32 found = 0;
  for (u32 k = 0; k < kCompScan && found < kMaxFound; k += 8) {
    if (!mem->is_mapped(components + k, 8, platform::MemPerm::Read))
      break;
    const uptr c = game::read_ptr(mem, components + k);
    if (!c || (c & 7) || !mem->read_bytes(c, g_comp).has_value())
      continue;
    for (u32 o = 0; o < kCompBytes && found < kMaxFound; o += 4) {
      for (usize w = 0; w < values.size(); ++w) {
        if (!values[w])
          continue;
        const bool hit = w == 3 ? load_le<u32>(g_comp.data() + o) == static_cast<u32>(values[w])
                                : !(o & 7) && load_le<u64>(g_comp.data() + o) == values[w];
        if (hit) {
          reply_printf(out, true, "findref: %s at [comp+%#x]+%#x", kWhat[w], k, o);
          ++found;
        }
      }
      if (o & 7)
        continue;
      const u64 v = load_le<u64>(g_comp.data() + o);
      if (!v || (v & 7) || !mem->read_bytes(v, g_inner).has_value())
        continue;
      for (u32 p = 0; p < kInnerBytes && found < kMaxFound; p += 8)
        for (usize w = 0; w < 3; ++w)
          if (values[w] && load_le<u64>(g_inner.data() + p) == values[w]) {
            reply_printf(out, true, "findref: %s at [[comp+%#x]+%#x]+%#x", kWhat[w], k, o, p);
            ++found;
          }
    }
  }
  return reply_printf(out, true, "findref: %d found", found);
}

// "peek <hex address> [bytes]": memory as 8-byte words (up to 256 bytes).
bool run_peek(std::string_view args, StringSink& out) noexcept {
  platform::IMemory* mem = memory();
  const std::string_view word = next_token(args);
  u64 addr = 0;
  for (const char c : word.size() >= 2 && word[0] == '0' && (word[1] == 'x' || word[1] == 'X')
                          ? sv_slice(word, 2)
                          : word) {
    const int d = c >= '0' && c <= '9'   ? c - '0'
                  : c >= 'a' && c <= 'f' ? c - 'a' + 10
                  : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                         : -1;
    if (d < 0)
      return reply_err(out, "peek: a hex address, then how many bytes (up to 256)");
    addr = addr * 16 + static_cast<u64>(d);
  }
  i32 size = 64;
  if (const std::string_view count = next_token(args); !count.empty()) {
    const auto n = parse_int(count);
    if (!n || *n < 8 || *n > 256)
      return reply_err(out, "peek: a hex address, then how many bytes (up to 256)");
    size = *n;
  }
  addr &= ~static_cast<u64>(7);
  std::array<u8, 264> buf{};
  const usize want = (static_cast<usize>(size) + 7) & ~usize{7};
  if (!mem || !addr ||
      !mem->is_mapped(addr, static_cast<usize>(size), platform::MemPerm::Read) ||
      !mem->read_bytes(addr, std::span<u8>(buf.data(), want)).has_value())
    return reply_printf(out, false, "peek: %#llx isn't readable", static_cast<unsigned long long>(addr));
  for (i32 o = 0; o < size; o += 16) {
    const u64 q0 = load_le<u64>(buf.data() + o);
    if (o + 8 < size)
      reply_printf(out, true, "| +%#05x %016llx %016llx", static_cast<unsigned>(o),
                   static_cast<unsigned long long>(q0),
                   static_cast<unsigned long long>(load_le<u64>(buf.data() + o + 8)));
    else
      reply_printf(out, true, "| +%#05x %016llx", static_cast<unsigned>(o),
                   static_cast<unsigned long long>(q0));
  }
  return reply_printf(out, true, "peek %#llx %d", static_cast<unsigned long long>(addr), size);
}

// "poke <hex address> <u8|u16|u32|u64|f32> <value> ...": bytes written and read back.
constexpr usize kPokeMax = 8;
bool parse_poke_u64(std::string_view s, u64& out) noexcept {
  if (s.empty())
    return false;
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    if (s.size() == 2)
      return false;
    u64 v = 0;
    for (const char c : sv_slice(s, 2)) {
      const int d = c >= '0' && c <= '9'   ? c - '0'
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                           : -1;
      if (d < 0)
        return false;
      v = v * 16 + static_cast<u64>(d);
    }
    out = v;
    return true;
  }
  u64 v = 0;
  for (const char c : s) {
    if (c < '0' || c > '9')
      return false;
    v = v * 10 + static_cast<u64>(c - '0');
  }
  out = v;
  return true;
}

bool run_poke(std::string_view args, StringSink& out) noexcept {
  platform::IMemory* mem = memory();
  const u64 address = parse_hex_prefix(next_token(args));
  const std::string_view kind = next_token(args);
  const bool is_f32 = iequals(kind, "f32");
  const usize size = iequals(kind, "u8") ? 1u
                     : iequals(kind, "u16") ? 2u
                     : iequals(kind, "u32") ? 4u
                     : iequals(kind, "u64") ? 8u
                     : is_f32 ? 4u
                              : 0u;
  if (!address || !size)
    return reply_err(out, "poke: <hex address> u8|u16|u32|u64|f32 <value> ...");
  std::array<u8, kPokeMax * 8> bytes{};
  usize n = 0;
  for (std::string_view word = next_token(args); !word.empty(); word = next_token(args)) {
    if (n >= kPokeMax)
      return reply_err(out, "poke: at most 8 values at once");
    u64 bits = 0;
    if (is_f32) {
      const auto v = parse_decimal(word);
      if (!v)
        return reply_printf(out, false, "poke: %.*s is not a number", pf_len(word), word.data());
      const f32 f = static_cast<f32>(*v);
      std::memcpy(&bits, &f, 4);
    } else if (!parse_poke_u64(word, bits)) {
      return reply_printf(out, false, "poke: %.*s is not a number", pf_len(word), word.data());
    } else if (size < 8 && (bits >> (size * 8u)) != 0) {
      return reply_printf(out, false, "poke: %.*s doesn't fit a %.*s", pf_len(word), word.data(),
                          pf_len(kind), kind.data());
    }
    std::memcpy(bytes.data() + n * size, &bits, size);
    ++n;
  }
  if (!n)
    return reply_err(out, "poke: a value to write");
  const usize total = n * size;
  if (!mem || !mem->is_mapped(address, total, platform::MemPerm::ReadWrite) ||
      !mem->write_bytes(address, std::span<const u8>(bytes.data(), total)).has_value())
    return reply_printf(out, false, "poke: %#lx (%d bytes) isn't writable",
                        static_cast<unsigned long>(address), static_cast<int>(total));
  std::array<u8, kPokeMax * 8> back{};
  if (!mem->read_bytes(address, std::span<u8>(back.data(), total)).has_value())
    return reply_printf(out, false, "poke: couldn't read back %#lx",
                        static_cast<unsigned long>(address));
  std::array<char, 160> now{};
  int used = 0;
  for (usize i = 0; i < n && used < static_cast<int>(now.size()) - 24; ++i) {
    if (is_f32) {
      f32 f = 0;
      std::memcpy(&f, back.data() + i * size, 4);
      used += std::snprintf(now.data() + used, now.size() - static_cast<usize>(used), "%s%.4f",
                            i ? " " : "", static_cast<double>(f));
    } else {
      u64 bits = 0;
      std::memcpy(&bits, back.data() + i * size, size);
      used += std::snprintf(now.data() + used, now.size() - static_cast<usize>(used), "%s%llu",
                            i ? " " : "", static_cast<unsigned long long>(bits));
    }
  }
  return reply_printf(out, true, "poke %#lx %.*s %d: %s", static_cast<unsigned long>(address),
                      pf_len(kind), kind.data(), static_cast<int>(n), now.data());
}

// "nohit <owner hex> <0|1>": a body's ForceNoHit.
bool run_nohit(std::string_view args, StringSink& out) noexcept {
  platform::IMemory* mem = memory();
  const u64 owner = parse_hex_prefix(next_token(args));
  const auto on = parse_int(trim_ascii(args));
  if (!mem || !owner || !mem->is_mapped(owner + kOwnerState, 8, platform::MemPerm::Read) || !on ||
      *on < 0 || *on > 1 ||
      !game::cct_force_no_hit(game::CctHandles{.body = owner}, *on != 0)) {
    return reply_err(out, "nohit: a body owner (hex), then 0 or 1");
  }
  return reply_printf(out, true, "nohit %#llx %d", static_cast<unsigned long long>(owner), *on);
}

// "guardbits <actor name>": an actor's BSA flags (bit 5 guard), which of its animation slots hold
// a guard event, its facing and its life.
bool run_guardbits(std::string_view args, StringSink& out) noexcept {
  platform::IMemory* mem = memory();
  const std::string_view name = next_token(args);
  const usize n = (mem && !name.empty()) ? game::actors_named(name, g_named) : 0;
  for (usize i = 0; i < n; ++i) {
    const uptr actor = g_named[i];
    const uptr comps = game::read_ptr(mem, actor + game::off::kActorComponents);
    const uptr bsa = comps ? game::read_ptr(mem, comps + game::off::kCompActions) : 0;
    const u32 flags = bsa ? game::read_or<u32>(mem, bsa + kBsaFlags) : 0;
    const f32 rot2 = game::read_or<f32>(mem, actor + game::off::kActorRot + 2 * 4);
    const f32 rot8 = game::read_or<f32>(mem, actor + game::off::kActorRot + 8 * 4);
    f64 yaw = std::atan2(rot2, rot8) * 57.29578f;
    const uptr as = comps ? game::read_ptr(mem, comps + kCompAs) : 0;
    const uptr a1 = as ? game::read_ptr(mem, as + 0x18) : 0;
    const uptr ctl = a1 ? game::read_ptr(mem, a1 + 0x18) : 0;
    const u32 n_slots = ctl ? game::read_or<u32>(mem, ctl + 0x18) : 0;
    const uptr slots = ctl ? game::read_ptr(mem, ctl + 0x20) : 0;
    u32 holds = 0;
    for (u32 k = 0; slots && k < n_slots && k < 8; ++k) {
      const uptr e = game::read_ptr(mem, slots + k * kAsSlotSize);
      const uptr h = e ? game::read_ptr(mem, e + 0x58) : 0;
      if (h && (game::read_or<u32>(mem, h + 0x40) & kHoldGuard))
        holds |= 1u << k;
    }
    game::ActorInfo a{};
    const bool got = game::actor_read(actor, a);
    reply_printf(out, true,
                 "guardbits %#lx: bsa %#lx flags %#x guard %d, as slots %u guard holds %#x, facing "
                 "%.1f, life %d at %.2f %.2f",
                 static_cast<unsigned long>(actor), static_cast<unsigned long>(bsa), flags,
                 static_cast<int>((flags >> 5) & 1), n_slots, holds, yaw < 0 ? yaw + 360 : yaw,
                 got && a.has_life ? a.hp : -1, got ? static_cast<double>(a.pos.x) : 0.0,
                 got ? static_cast<double>(a.pos.z) : 0.0);
  }
  return reply_printf(out, true, "guardbits: %d", static_cast<int>(n));
}

// "hudtest <hex target> [<hex cmd> <nth bind>] | on | off".
bool run_hudtest(std::string_view args, StringSink& out) noexcept {
  static constinit uptr g_cmd = 0;
  static constinit int g_bind = 0;
  const std::string_view what = next_token(args);
  uptr target = 0;
  if (!iequals(what, "off") && !iequals(what, "on")) {
    target = static_cast<uptr>(parse_hex_prefix(what));
    const std::string_view cmd = next_token(args);
    g_cmd = cmd.empty() ? 0 : static_cast<uptr>(parse_hex_prefix(cmd));
    g_bind = parse_int(next_token(args)).value_or(0);
  }
  render::nvn_set_hud_test(target, g_cmd, target && g_bind > 0 ? g_bind : 0);
  return reply_printf(out, true, "hudtest %#lx %#lx %d", static_cast<unsigned long>(target),
                      static_cast<unsigned long>(g_cmd), g_bind);
}

bool run_rtbinds(std::string_view /*args*/, StringSink& out) noexcept {
  std::array<uptr, 16> cmds{};
  std::array<int, 16> runs{};
  const usize n = render::nvn_hud_binds(cmds, runs);
  for (usize i = 0; i < n; ++i)
    reply_printf(out, true, "rtbinds: cmd %#lx: %d binds", static_cast<unsigned long>(cmds[i]),
                 runs[i]);
  reply_printf(out, true, "rtbinds: %d command buffers", static_cast<int>(n));
  static constinit FixedString<3072> log{};
  log.clear();
  auto ls = log.sink();
  render::nvn_hud_bind_log(ls);
  std::string_view text = log.view();
  while (!text.empty()) {
    const usize nl = text.find('\n');
    out.cat("rtbinds: ", sv_slice(text, 0, nl), '\n');
    text = nl == std::string_view::npos ? std::string_view{} : sv_slice(text, nl + 1);
  }
  return true;
}

}  // namespace

std::span<const RemoteVerb> debug_verbs() noexcept {
  static constexpr std::array<RemoteVerb, 9> kVerbs{{
    {"actor", run_actor},
    {"attention", run_attention},
    {"findref", run_findref},
    {"peek", run_peek},
    {"poke", run_poke},
    {"nohit", run_nohit},
    {"guardbits", run_guardbits},
    {"hudtest", run_hudtest},
    {"rtbinds", run_rtbinds},
  }};
  return kVerbs;
}

}  // namespace gz::app::remote
