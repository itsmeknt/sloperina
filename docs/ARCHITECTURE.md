# sloperinaGZ — C++23 Architecture

This document specifies the **C++23** architecture for **sloperinaGZ**, designed for a freestanding Nintendo Switch 2 AArch64 Horizon NSO (`subsdk9` / `subsdk1`) with native C++ interop against the game's engine and `nn::` SDK.

It documents:
1. Toolchain, freestanding C++23 rules, and ABI guarantees.
2. Codebase directory layout and strict 6-layer dependency boundaries.
3. Detailed design of every layer and how the 39 modular features bolt onto the core.
4. Implementation notes, freestanding gotchas, and tracked divergences.

---

## 1. Design Principles & Freestanding C++23 Contract

### 1.1 Why C++23 Here
- **Native C++ game interop:** Nintendo's `sdk` and the game's `main` are C++. Declaring `namespace nn::fs`, `namespace nn::hid`, and `namespace nn::time` in `platform/nn_sdk.hpp` lets the compiler emit exact Itanium C++ ABI symbols with zero hand-mangled `_ZN2nn...` static imports (while optional runtime-probed APIs such as `nn::swkbd`, `nn::fs` directory/delete-tree helpers, and ELF GOT-hook targets use `got_export`/`got_hook` at runtime), and lets reverse-engineered engine subsystems (`GameData`, `Actor`, `Pouch`, `Phive`) expose typed facades with `static_assert` layout verification.
- **Zero-cost abstractions over raw memory and state:** `std::expected` (with C++23 monadic `.and_then`/`.transform`), `std::span`, `std::string_view`, `std::variant`, `consteval` offset validation (`ReqOff`/`OptOff`), RAII scoped guards (`ScopeExit`, `ScopedHandle`, `GameBuf`, `PoolBuf`), operator-overloaded 3D math (`Vec3`, `Mat34`, `Mat44`), and zero-heap small-buffer closures (`SmallFn<Sig, 24>`) express memory safety, UI bindings, and state machines directly without runtime overhead.
- **Pinned toolchain:** `docker-make` pins `devkitpro/devkita64` by digest, shipping **`aarch64-none-elf-g++ 15.2.0`** with complete C++23 language and freestanding library support.

### 1.2 Compiler, Linker & Runtime Rules
The module is a freestanding, zero-runtime Horizon shared object (`-shared -nostdlib -nostartfiles`) with three page-aligned segments (`text`, `rodata`, `data+bss`), `MOD0` header, and `DT_INIT = ootgz_module_init`.

| Rule | Flag / Mechanism | Rationale |
|---|---|---|
| Standard | `-std=c++23` | `std::expected`, `deducing this`, `if consteval`, `std::to_underlying`, `std::byteswap`, `<bit>`, `<span>`. |
| No exceptions / RTTI | `-fno-exceptions -fno-rtti` | No unwind tables (`-fno-unwind-tables -fno-asynchronous-unwind-tables`), no `__cxa_throw` / `libstdc++` runtime dependency. |
| No static init guards or atexit | `-fno-threadsafe-statics -fno-use-cxa-atexit` | Eliminates `__cxa_guard_acquire` / `__cxa_atexit` imports; safe during `DT_INIT`. |
| Explicit initialization only | **`constinit` globals + explicit `init()`** | Never rely on `.init_array` running before/after `DT_INIT` under Horizon `rtld`. Build check rejects non-empty `.init_array` in `ootgz.elf`. The linker script discards `.fini_array` and `.text.exit`: the module is never unloaded, so global destructors never run. |
| `.bss` zero-init discipline | Keep large arrays all-zero & outside polymorphic globals | Any non-zero default or vtable pointer puts a `constinit` object into `.data` (bloating `subsdk9` on disk). Use XOR-encoded zero-init (see `TripleBuffer<T>`) and store large feature buffers in separate plain `.bss` globals rather than inside `Feature` subclasses. Build check rejects any `.data` object of 4 KiB or more. |
| No hidden heap allocations | Omit global `operator new` / `operator delete` & use `protected: ~Interface() = default;` | `lib/imports.txt` rejects any accidental allocation or deleting destructor (`_ZdlPv`/`_ZdlPvm`). Every dynamic allocation names its allocator explicitly (`FixedPool` / `PoolBuf`, `ScratchArena`, or `GameBuf` backed by `main`'s `aligned_alloc`/`free`), preventing silent `nnMain` heap exhaustion. |
| Strict import allowlist | `lib/imports.txt` check on `ootgz.elf` | A link-time guarantee that every `UND` symbol (38 in all) is verified exported by `main` or `sdk` on both `1.0.0` and `1.1.1`. |
| Safe `sdk` libc imports | Expand `lib/imports.txt` only with **ABI-safe pure functions** | `sdk` (musl-based) exports pure functions (`memchr`, `memcmp`, `memcpy`, `memmove`, `memset`, `strlen`, `snprintf`, `vsnprintf`, `sinf`, `cosf`, `tanf`, `atan2f`, `hypotf`, etc.). **Never** import functions whose types differ between devkitA64's newlib headers and Nintendo's musl `sdk` (`FILE*`, `struct stat`, `struct tm`, `errno`, `pthread_*`, `<ctype.h>` macros). |
| No throwing STL accessors | Forbid `.value()` / `.at()` / `string_view::substr()` | Calling throwing accessors pulls in `std::__throw_*` from `libstdc++` (caught immediately by the `lib/imports.txt` link check). Use `has_value()` + `*x`, `value_or()`, `.and_then()`/`.transform()`, and `gz::sv_slice()` instead. |

### 1.3 Strict Dependency Direction (6 Layers)

```mermaid
flowchart TD
    L0["Layer 0: core/ (pure C++23, zero OS/game deps)"]
    L1["Layer 1: platform/ (Horizon OS, svc, nn::, GOT, SafeMem, SD)"]
    L2["Layer 2: game/ (OoT Switch 2 ABI, offsets, typed engine facades)"]
    L3["Layer 3: render/ (NVN2, GPU/CPU UI, fonts, images, 3D overlay)"]
    L4["Layer 4: app/ (frame loop, Feature registry, declarative UI, binds, settings, remote)"]
    L5["Layer 5: features/ (bolt-on practice & debug features)"]
    L6["Layer 6: host/ & tests/ (mkips, host unit tests)"]

    L1 --> L0
    L2 --> L1
    L2 --> L0
    L3 --> L2
    L3 --> L1
    L3 --> L0
    L4 --> L3
    L4 --> L2
    L4 --> L1
    L4 --> L0
    L5 --> L4
    L5 --> L3
    L5 --> L2
    L5 --> L1
    L5 --> L0
    L6 --> L5
    L6 --> L4
    L6 --> L3
    L6 --> L2
    L6 --> L1
    L6 --> L0
```

> [!NOTE]
> `L5 --> L1` is restricted to portable platform interface headers (`fs.hpp`, `input.hpp`, `time.hpp`, `log.hpp`, `memory.hpp` types). Low-level OS/ELF plumbing (`platform/got.hpp`, `platform/svc.hpp`, `platform/nn_sdk.hpp`) belongs strictly in Layers 1–2 (and Layer 4 startup). Enforced by `make check-layers`.

> [!NOTE]
> `make check-layers` enforces exactly these rules: `features/` never includes `platform/{svc,got,nn_sdk}.hpp`; `core/`, `platform/`, `game/` and `render/` never include `app/` or `features/`; `core/`, `platform/` and `game/` never include `render/`; `core/` includes nothing outside `core/`. It does not forbid `app/ -> features/` (`L4 --> L5`), and the code has that edge in three places: `app/runtime.cpp` includes the headers of the features the frame loop calls in a fixed order around the menu, binds and frame advance (actors menu, flag log, free camera, placer, hookshot store, levitate, ragdoll, return to title, save backup, markers, watches), and `app/remote_debug.cpp` / `app/remote_game.cpp` include guard view and warps for their remote verbs. Every other feature reaches the app only through the `Feature` hooks.

**Golden rule for testability:** `core/`, `game/` domain logic, `app/`, and `features/` access memory, filesystem, and input through lightweight typed interfaces (`platform::IMemory`, `platform::IFileSystem`, `platform::IInput`). On Switch 2 these resolve to zero-overhead direct Horizon implementations (or compile-time policy/singletons); on host (`x86_64`) unit tests inject fakes directly and link the real units, without including source files into the tests.

---

## 2. Codebase Layout

```text
src/
├── core/                         # Layer 0: Pure freestanding C++23 utilities (host + Switch)
│   ├── types.hpp                 # u8..u64, i8..i64, f32, f64, usize, Result<T, E>, Err, to_optional, GZ_TRY, NonCopyable,
│   │                             # GZ_OUTLINE (one out-of-line copy of a helper large enough to cost at every call)
│   ├── math.hpp                  # Vec2, Vec3, Vec4, Mat34, Mat44, kPi/kTwoPi/kDegToRad/kRadToDeg, is_bounded, fast_sqrtf
│   ├── string.hpp                # StringSink (cat with Hex/Fixed/Pad), FixedString<N>, sv_slice, copy_to_array, cstr_view, trim/iequals/istarts_with/icontains, parse_u64/i64
│   ├── containers.hpp            # FixedVec<T, N> (data/resize/remove_at/erase_if/find/insert_evict_front/assign_active), RingBuf<T, N>,
│   │                             # BitFlags<E>
│   ├── alloc.hpp                 # ScopeExit, ScopedHandle, GameBuf, ScratchArena (array<T>), game_scratch(), FixedPool<N>, PoolBuf<N>
│   ├── binary.hpp                # BinaryReader / BinaryWriter (bounds-checked LE/BE ser/de via std::byteswap), load_le<T> / store_le, bytes_of
│   ├── text_formats.hpp          # LineTokenizer, IniEntry, parse_ini_line
│   ├── hash.hpp                  # constexpr MurmurHash3_32 (compile-time & runtime GameData field hashes)
│   ├── triple_buffer.hpp         # Lock-free, all-zero .bss TripleBuffer<T> (game-thread -> render-thread)
│   ├── state_machine.hpp         # Overloaded visitor helper & FrameTimer
│   ├── fn_ref.hpp                # FnRef<R(Args...)>: non-owning callable reference (C++26 function_ref, trimmed)
│   ├── jump.hpp                  # Longjmp escape hatch for C third_party (zstd, stb_truetype)
│   └── version.hpp               # kBuildVersion, from obj/build_version.hpp that the Makefile writes ("unknown" on the host)
│
├── platform/                     # Layer 1: Horizon OS & Switch 2 runtime boundary
│   ├── crt0.S                    # MOD0 header & __nx_module_runtime
│   ├── runtime.cpp               # Minimal C++ ABI stub (__cxa_pure_virtual only; operator new/delete omitted)
│   ├── svc.hpp / svc.cpp         # Inline AArch64 SVCs (QueryMemory, Sleep, GetInfo, OutputDebugString)
│   ├── time.hpp / time.cpp       # nn::time wall clock + cntpct_el0/cntfrq_el0 monotonic ticks & ms
│   ├── log.hpp / log.cpp         # Prefixed svcOutputDebugString + in-memory ring buffer for UI log
│   ├── memory.hpp / memory.cpp   # IMemory, SafeMem (4-slot cached svcQueryMemory), GamePtr<T>, span_at
│   ├── regions.cpp               # Region queries: region_at/is_executable/for_each_region, heap/ASLR ranges, memory totals
│   ├── got.hpp / got.cpp         # ELF MOD0 / .dynamic (shared parse_dynamic) / GOT hooker & export lookup
│   ├── nn_sdk.hpp                # Real C++ declarations for nn::fs, nn::hid, nn::time
│   ├── fs.hpp / fs.cpp           # IFileSystem, ScopedFile/ScopedDir, SdFs (nn::fs native/debug + kaiHEN fallback),
│   │                             # kSdDir + sd_path<"rel">(), ensure_dir_path, append_file
│   ├── sd_ipc.hpp / sd_ipc.cpp   # Minimal CMIF client for kaiHEN homebrew SD API
│   ├── buttons.hpp               # Switch button bitmasks (btn::, btn_idx::), bind packing & button names
│   ├── input.hpp / input.cpp     # IInput, InputArbitrator, NpadInput (GOT-hooked nn::hid::GetNpadStates)
│   ├── swkbd.hpp / swkbd.cpp     # Switch system keyboard (runtime-probed nn::swkbd via got_export)
│   └── libc_imports.hpp          # Explicit extern "C" decls for ABI-safe sdk libc functions
│
├── game/                         # Layer 2: OoT Switch 2 ABI, assets & typed engine facades
│   ├── build_info.hpp            # ReqOff/OptOff wrappers, BuildOffsets struct & consteval validator
│   ├── builds.hpp                # 1.0.0 & 1.1.1 BuildOffsets tables (shared with host mkips)
│   ├── env.hpp / env.cpp         # GameEnv (IMemory*, main_base, BuildOffsets*, call/singleton/virtual_fn/has_vtable/read_cstr,
│   │                             # read_opt/read_or/read_ptr, follow/follow_main/read_at pointer chains), active_env(),
│   │                             # call_game<Sig>(), scene_components() (current scene component table)
│   ├── offsets.hpp               # gz::game::off: struct-member offsets identical in every build (actor, components, probe)
│   ├── world.hpp / .cpp          # WorldManager singleton & clock: time of day get/set
│   ├── patch_abi.hpp             # Shared IPS patch magic/version & lock/patch bit constants
│   ├── romfs.hpp / romfs.cpp     # Reading "content:" RomFS files & SARC archive lookup
│   ├── zstd.hpp / zstd.cpp       # C++ wrapper around third_party/zstd_decompress
│   ├── astc.hpp / astc.cpp       # ASTC 4x4 LDR decoder
│   ├── gamedata.hpp / .cpp       # Typed GameData facade + consteval GdField<T> / GdTraits<T> handles
│   ├── link.hpp / .cpp           # Link actor, health/rupees/magic/age, frame counter & JS height
│   ├── actors.hpp / .cpp         # ActorMgr traversal (for_each_actor(FnRef)), ActorInfo, actor_alive, PerActorSet<E, N>,
│   │                             # spawning/deletion, life/position
│   ├── pouch.hpp / .cpp          # PouchMgr direct calls & multi-frame inventory mutations
│   ├── events.hpp / .cpp         # EventMgr request builder/submitter & running check
│   ├── camera.hpp / .cpp         # World/view/projection extraction & CameraSteer vtable hijack
│   ├── phive.hpp / .cpp          # Phive PhysicsMgr, Havok world traversal, raycasts, CCT body/property
│   ├── pause_mgr.hpp / .cpp      # PauseMgr bitmasks & request counts
│   ├── safety_mgr.hpp / .cpp     # GameSafetyMgr vtable lookup & applied safety settings
│   ├── nav_state.hpp / .cpp      # UIMgr message window & active screen inspection
│   ├── game_patch.hpp / .cpp     # Runtime RomFS/pack file patching framework
│   ├── save_commit.hpp / .cpp    # GOT hooks on main's nn::fs::CommitSaveData and nn::fs::Commit (save backups)
│   └── generated/                # Generated C11 tables (tools/gendata.py, actornames.py) + C++23 std::span adapters; strref.h: Str<strs>
│       ├── data.h / .c
│       ├── flagnames.h / .c
│       ├── actornames.h / .c
│       └── memfilefields.h / .c
│
├── render/                       # Layer 3: NVN2 hooking, 2D UI & 3D world overlays
│   ├── nvn_types.hpp             # Opaque NVN/NVN2 storage types, pool/sync wrappers & constants
│   ├── nvn_hook.hpp / .cpp       # Bootstrap/GetProcAddress hook, swapchain tracking, fences, NvnTraceHooks
│   ├── scene_depth.hpp / .cpp    # Capturing the game's scene depth buffer for occluded 3D overlays
│   ├── ui_shader.hpp / .cpp      # Loading Layout2 MergeShader from RomFS
│   ├── ui_theme.hpp              # Shared UI color palette & native-preview layout theme constants
│   ├── ui_curves.hpp             # Easing & fade curves (smooth, hermite, fade_ramp)
│   ├── gpu_ui.hpp                # Public GPU UI init/render entry points
│   ├── gpu/                      # Modular GPU NVN2 renderer
│   │   ├── gpu_context.hpp/.cpp  # GPU UI API; NVN procs, pools, shaders, textures & frame submission
│   │   ├── gpu_state.hpp         # State shared by gpu_context / gpu_atlas / gpu_draw
│   │   ├── gpu_atlas.cpp         # Glyph/shape atlas, text, 2D lines & triangles
│   │   ├── gpu_draw.cpp          # Quad batcher: rects, bands, strips & depth-tested quads
│   │   ├── gpu_shapes.cpp        # gz's shapes (chevrons, crosses, icons, checkboxes), discs & button glyphs
│   │   ├── gpu_menu.cpp          # Game-styled feathered menu panel layout & smooth open/page animations
│   │   ├── gpu_hud_internal.hpp  # Shared internal helpers between gpu_hud and gpu_input_display
│   │   ├── gpu_hud.cpp           # Watches, notices, guide, splash & pause icon
│   │   ├── gpu_input_display.cpp # Input display (row, minimal, controller picture)
│   │   ├── gpu_overlay3d.cpp     # Depth-tested 3D lines, triangles, floating HP bars & world labels
│   │   └── ui_text.hpp / .cpp    # The words the GPU UI draws itself, translated on the game thread into the frame
│   ├── ui_frame.hpp / .cpp       # UiFrame / TextPanel snapshot model & notice queue
│   ├── game_font.hpp / .cpp      # RomFS Clarimo UD PE / button glyph rasterizer (stb_truetype)
│   ├── game_image.hpp / .cpp     # Controller & item icon loader (RomFS -> ASTC -> GPU texture)
│   ├── overlay_palette.hpp       # Shared 3D overlay colour constants across visualization features
│   └── overlay3d.hpp / .cpp      # Unified 3D primitive batcher (lines, tris, rings, beams, boxes, bars, labels),
│                                 # BudgetedOverlay (line/face budget, x-ray)
│
├── app/                          # Layer 4: Practice-ROM shell & bolt-on extension framework
│   ├── feature.hpp               # Feature base interface (on_module_init/init/input/frame/pause/overlay/ui/menu/settings/remote)
│   ├── runtime.hpp / .cpp        # ootgz_module_init, frame hook entry, frame advance, 10 root menus, dispatch loop
│   ├── job_queue.hpp / .cpp      # Keyed one-step-per-frame deferred JobQueue (dedup/replace/cancel)
│   ├── binds.hpp / .cpp          # Command enum, chord state machine, rebinding
│   ├── ui/                       # Declarative menu framework
│   │   ├── menu.hpp / .cpp       # SmallFn<Sig, 24>, std::variant MenuItemPayload, MenuItems (shared chunk pool), navigation, scrolling, editing
│   │   ├── builder.hpp           # Fluent/lambda MenuBuilder (auto-merging submenu, toggle, choice, enum choice, action),
│   │   │                         # environment_page()
│   │   └── osk.hpp / .cpp        # On-screen keyboard (gz grid + swkbd bridge)
│   ├── settings.hpp / .cpp       # INI load/save visitor (including enum overload; features register their own keys)
│   ├── lang.hpp / .cpp           # Translation lookup table (sd:/sloperinaGZ/lang/)
│   ├── remote.hpp / .cpp         # Dual-protocol file-driven script runner + per-feature command router
│   ├── remote_args.hpp           # ArgReader (word/dec/hex/real), reply_err, RemoteVerb tables & find_verb/run_verb
│   ├── remote_game.hpp / .cpp    # Game-state remote commands (wait, until, trace, pause/step)
│   ├── remote_menu.hpp / .cpp    # Menu navigation & inspection remote commands
│   └── remote_debug.hpp / .cpp   # Memory/actor/debug inspection remote commands
│
├── features/                     # Layer 5: Self-contained bolt-on features (40 registered)
│   ├── registry.cpp              # Single registry of all 39 enabled Feature instances, and the frame's order (frame_order())
│   ├── link/
│   │   ├── cheats.hpp / .cpp     # Infinite HP/MP/rupees/ammo, 2x speed, mute BGM
│   │   ├── link_menu.hpp / .cpp  # Health, hearts, rupees, equips, inventory & collection menus
│   │   ├── age.hpp / .cpp        # Age override & scene reload
│   │   ├── position.hpp / .cpp   # Save/load position + coordinate editor
│   │   ├── lock.hpp / .cpp       # Axis locks (X/Y/Z) & no-void patch bits
│   │   ├── levitate.hpp / .cpp   # Levitation, hover, CCT no-hit & fall protection
│   │   ├── hsstore.hpp / .cpp    # Hookshot storage watch & force trigger (1.0.0)
│   │   ├── ragdoll.hpp / .cpp    # On-demand ragdoll trigger
│   │   ├── tpose.hpp / .cpp      # Ocarina-breath T-pose lock
│   │   ├── lank.hpp / .cpp       # Lank / Lonk animation-pack patch
│   │   ├── remake.hpp / .cpp     # Rebuild Link actor on demand
│   │   └── title.hpp / .cpp      # Return to title screen from any state
│   ├── scene/
│   │   ├── warp.hpp / .cpp       # Immediate Dm_SY_BancChangeGo warps & exit-override fallback
│   │   ├── timeofday.hpp / .cpp  # WorldMgr clock view/edit
│   │   ├── eventskip.hpp / .cpp  # Skip active cutscene/dialogue/chest flow
│   │   └── quests.hpp / .cpp     # Story quest stages & tutorial flags
│   ├── saves/
│   │   ├── memfile.hpp / .cpp    # Memfile snapshot engine; its save/load steps an enum Phase, each with its frame counts
│   │   ├── memfile_szm.cpp       # .szm binary format encode/decode
│   │   ├── memfile_actors.hpp/.cpp # Actor, Blackboard, held-actor & Cucco state capture/restore
│   │   ├── memfile_camera.cpp    # Player camera component capture & post-load restore
│   │   ├── memfile_browser.cpp   # SD folder/file browser & slot/import/delete UI pages
│   │   └── savebackup.hpp / .cpp # Automatic SD save mirror & named/numbered archives + caption refresh
│   ├── views/
│   │   ├── watches.hpp / .cpp    # Built-in & memory watches, locks, timer, lag counter
│   │   ├── enemyhp.hpp / .cpp    # Floating enemy HP bars
│   │   ├── airwall.hpp / .cpp    # Air wall outlines & containment check
│   │   ├── airwall_geom.hpp      # WallFrame, find_airmap, wall/shape penetration & draw_wall (airwall, voidmap, levitate)
│   │   ├── voidmap.hpp / .cpp    # Voxel ground map & deadly void cells
│   │   ├── hitview.hpp / .cpp    # Actor hitbox/bounds visualization
│   │   ├── interactview.hpp/.cpp # Actor interaction/grab/open radii
│   │   ├── guardview.hpp / .cpp  # Guard vision cones & patrol paths
│   │   ├── savepos.hpp / .cpp    # AutoSaveMgr slot view & safety search
│   │   ├── drownview.hpp / .cpp  # Drowning animal timers & respawn beams
│   │   ├── trail.hpp / .cpp      # Cucco teleport substep trail hook
│   │   └── markers.hpp / .cpp    # Coordinate markers, rings/beams & markers.txt persistence
│   └── debug/
│       ├── actors_menu.hpp/.cpp  # Nearby actor browser, inspector & spawner
│       ├── placer.hpp / .cpp     # Free-placement actor spawner
│       ├── freecam.hpp / .cpp    # Free camera controller
│       ├── memview.hpp / .cpp    # 64-bit hex/value memory viewer & pointer follower
│       ├── menu_keys.hpp         # The menu's commands (and their repeat) for rows edited in place
│       ├── debuginfo.hpp / .cpp  # Build, memory-region & runtime diagnostics menu
│       ├── flaglog.hpp / .cpp    # Saved progress flag diff logger
│       ├── frametrace.hpp / .cpp # NVN frame command stream trace
│       ├── physdump.hpp / .cpp   # Havok physics world dump to SD
│       ├── divetest.hpp / .cpp   # Automated water dive depth test
│       ├── cuccotest.hpp / .cpp  # Automated Cucco drowning test
│       └── objectorder.hpp / .cpp # Object order log (OORD v7) to SD
│
├── third_party/                  # Unmodified C third-party libs (compiled as C, wrapped in game/render)
│   ├── stb_truetype.h
│   ├── zstd_decompress.c / .h    # zstd's educational decoder (built through zstd_stream.c)
│   ├── zstd_stream.c             # The decoder with a frame's blocks reachable one at a time (game/zstd.cpp's stream)
│   └── zstd_shim.h
│
└── host/                         # Layer 6: Host build utilities
    └── mkips.cpp                 # IPS32 patch generator (reads game/builds.hpp directly; no awk script!)

tests/                            # Real C++23 host unit tests (15 suites linking core/ + game/ + app/ + features/)
├── fakes/                        # fake_fs.hpp, fake_got.hpp, fake_log.hpp, fake_svc.hpp, host_sdfs_stub.cpp, host_stubs.cpp
├── golden/                       # expected output: test_memfile_szm_golden's .szm files (rewriting them: §3.6)
├── test_core.cpp
├── test_fs_adapter.cpp
├── test_gamepatch.cpp
├── test_lang.cpp
├── test_memfile.cpp
├── test_memfile_actors.cpp
├── test_memfile_core.cpp
├── test_memfile_szm_golden.cpp
├── test_remote.cpp
├── test_save_caption_reload.cpp
├── test_savebackup_numbers.cpp
├── test_sd_ipc.cpp
├── test_sdfs.cpp
└── test_settings.cpp
```

---

## 3. Specifics of Each Part's Implementation

### 3.1 Layer 0 (`core/`) — Freestanding Foundation
- **`Result<T, E>` (`core/types.hpp`):** Thin alias over `std::expected<T, E>` with non-throwing helpers (`Err(...)`, `to_optional()`, `GZ_TRY(var, expr)`), alongside C++23 monadic `.and_then()` / `.transform()`.
- **Fixed-capacity containers (`core/containers.hpp`):** `FixedVec<T, N>` is the tree's array with a count: `push_back` / `emplace_back` report a full vector (`false` / `nullptr`) instead of growing, `resize(n)` refuses more than `N` and sets the elements it adds to `T{}`, `data()` gives the elements to an index loop or an offset, and `find(pred)` returns the element or `nullptr`. `clear()` and `pop_back()` leave the elements past `size()` as they were.
- **`GZ_OUTLINE` (`core/types.hpp`):** `[[gnu::noinline, gnu::noipa]]` on a helper inlined at many call sites, so the module keeps one copy (StringSink's number and text formatting, MenuBuilder's row functions). Not for small accessors or the per-frame hot path (`IMemory::read`, `game::read_opt`).
- **Compile-time & runtime field hashing (`core/hash.hpp`):** `constexpr u32 murmur3(std::string_view)` computes GameData field hashes at compile time (and supports runtime hashing for remote/user input) — replacing magic hex constants with self-documenting `GdField<T>("...")` / `murmur3("...")`.
- **Explicit allocators & RAII guards (`core/alloc.hpp`):**
  - `ScopeExit` and `ScopedHandle<H, CloseFn, Invalid>` provide zero-overhead deterministic cleanup under `-fno-exceptions`.
  - `FixedPool<N>` encapsulates the 4 MiB `.bss` pool, paired with RAII `PoolBuf<N>` (with optional `aligned_alloc` fallback when the fixed pool is full).
  - `GameBuf` wraps `aligned_alloc` / `free` from `main` as a move-only RAII buffer, eliminating manual leak paths.
- **Bounds-checked serialization (`core/binary.hpp`):** `BinaryReader` / `BinaryWriter` operate on `std::span<const u8>` / `std::span<u8>` with typed `read_le<T>()`/`read_be<T>()`/`write_le<T>()`/`write_be<T>()` (using `std::byteswap`) and automatic cursor/EOF checking.
- **Lock-free, all-zero `.bss` render handoff (`core/triple_buffer.hpp`):** Generic `TripleBuffer<T>` template whose slot indices are XOR-encoded (`shared_` encodes `slot ^ 1`, `read_idx_` encodes `slot ^ 2`) so the entire object zero-initializes into `.bss` instead of bloating `.data`. `write_buf_carry()` copies the last snapshot with `T::copy_active_from` when `T` has one (`Overlay3DList` copies only its lists' used elements).
- **3D Math (`core/math.hpp`):** Value types `Vec2`, `Vec3`, `Vec4`, `Mat34`, `Mat44` with `constexpr` operators (`+`, `-`, `*`, `dot`, `cross`, `len_sq`, `bounded`), the `kPi` family of angle constants, `is_bounded`, and `fast_sqrtf` (`__builtin_sqrtf` under `-fno-math-errno`, avoiding a `sqrtf` import). Clamping and absolute values use `std::clamp` / `std::abs`.

### 3.2 Layer 1 (`platform/`) — Horizon OS & Native `nn::` Interop
- **Native `nn::` declarations (`platform/nn_sdk.hpp`):** Core imports (`nn::fs` file ops, `nn::hid::GetNpadStates`, `nn::time`) use real C++ namespace declarations so `aarch64-none-elf-g++` emits exact Itanium ABI symbols verified against `lib/imports.txt`. Optional or probe-at-runtime SDK APIs (`nn::swkbd`, `nn::fs` directory/delete-tree helpers, `nn::sm::GetServiceHandle`) resolve dynamically via `got_export(sdk_module(), ...)` so missing symbols degrade gracefully (e.g., `swkbd` falls back to the built-in OSK).
- **Typed safe memory (`platform/memory.hpp`):**
  - `SafeMem` caches 4 `svcQueryMemory` regions per frame, exposed via `IMemory` (with `protected: ~IMemory() = default;` so no deleting destructor is emitted).
  - **`GamePtr<T>`** wraps a guest `uintptr_t` and **never** allows raw `*ptr` dereferencing. Reading requires `.read()` -> `Result<T, MemError>` or `.follow<U>(offset)` -> `Result<GamePtr<U>, MemError>`, chaining cleanly via `.and_then()`.
  - **Typed reads:** `IMemory::read<T>` / `write<T>` (and `game::read_opt` / `read_or`) take any byte address, as a plain load does: a low or unmapped address, or one without the permission, fails, but alignment is not checked (the game packs some of its data, such as the ground map's node words). Pointers are the exception: `read_ptr`, `follow`, `follow_main`, `singleton` and `game::read_ptr` read only 8-aligned addresses. Where a check needs 4-aligned fields it says so itself (`guardview.cpp`'s `readable`).
- **Filesystem (`platform/fs.hpp`):** `IFileSystem` interface implemented by `SdFs` (tries `nn::fs::MountSdCard`, then `MountSdCardForDebug`, then kaiHEN CMIF IPC in `sd_ipc.cpp`). RAII `ScopedFile` / `ScopedDir` close handles automatically on scope exit.
- **Input & GOT hooking (`platform/got.hpp`, `platform/input.hpp`):** `got_hook<Fn>()` parses `MOD0`/`.dynamic`/`.rela.plt` and swaps a typed slot; `NpadInput` drives layered `InputArbitrator` precedence (`block/hold/freecam` → `force` → `hide_from_game` → `remote` → `title_buttons`).
- **Time (`platform/time.hpp`):** Exposes `nn::time` wall-clock queries (`now_calendar()`) and AArch64 `cntpct_el0`/`cntfrq_el0` monotonic ticks/ms.

### 3.3 Layer 2 (`game/`) — Reverse-Engineered Engine Facades & `consteval` Dual-Build Validation
- **Compile-time dual-build validation (`game/build_info.hpp`, `game/builds.hpp`):**
  - `BuildOffsets` uses non-default-constructible `ReqOff` (`consteval` constructor rejecting `0`) and `OptOff` (`std::optional<u32>`) wrappers so omitting any required offset or setting it to `0` is an immediate compile error for both `1.0.0` and `1.1.1`, and `ootgz.elf` and `host/mkips` share one source of truth.
- **Ambient runtime environment (`game/env.hpp`):**
  - `GameEnv` bundles `platform::IMemory*`, `main_base`, and `const BuildOffsets*`, accessed via `game::active_env()` (bindable to `FakeMemory` in host tests), plus `call_game<Sig>(main_base, offset, args...)` for direct engine calls.
- **Typed game facades (`game/*.hpp`):**
  - `GameData` (paired with `consteval GdField<T>` / `GdTraits<T>` typed handles) and `CameraSteer` are classes; the remaining subsystems (`link`, `actors`, `pouch`, `events`, `phive`, `pause_mgr`, `safety_mgr`, `nav_state`, `game_patch`, `romfs`) are exposed as cohesive free-function namespaces over `active_env()`.
  - Generated lookup tables live in `src/game/generated/*.{h,c}` with typed C++23 `std::span` adapters in `gz::game::data::*`. Each generated `.c` keeps its strings in one char array (`data_strs`, `flagnames_strs`, `memfilefields_strs`, `actornames_strs`) and a string field is its `uint32_t` offset there (0 for none); C++ sees the field as `Str<strs>` (`strref.h`), which converts to `const char*` (nullptr for none) and `std::string_view`. The tables hold no pointers, so they sit in `.rodata` with no relocations.

### 3.4 Layer 3 (`render/`) — NVN2 & Unified 3D/2D Presentation
- **Strict thread separation:** Game-thread code never calls NVN directly. It writes frame snapshots into all-zero `.bss` `TripleBuffer<T>` channels (`UiFrame`, `Overlay3DList`), and the NVN present hook (`nvn_hook.cpp`) consumes the latest complete snapshot on the render thread.
- **Modular GPU renderer (`src/render/gpu/` + `ui_theme.hpp`):** Split into focused units sharing the drawing API in `gpu_context.hpp` (and, for the first three, the NVN state in `gpu_state.hpp`):
  - `gpu_context.cpp` — NVN procs, pools, shaders, textures & frame submission
  - `gpu_atlas.cpp` — glyph/shape atlas, text, 2D lines & triangles
  - `gpu_draw.cpp` — quad batching, rects, bands & depth-tested quads
  - `gpu_shapes.cpp` — SDF checkboxes/chevrons/discs & centred button glyphs
  - `gpu_menu.cpp` — feathered native menu panel & smooth animations
  - `gpu_hud.cpp` — watches, notices, guide, splash & pause icon
  - `gpu_input_display.cpp` — input display (minimal/picture)
  - `gpu_overlay3d.cpp` — depth-tested 3D lines, triangles, HP bars & labels (using `scene_depth`)
- **Unified `Overlay3D` (`render/overlay3d.hpp`):** Every visualization feature emits typed primitives (`line()`, `tri()`, `ring()`, `beam()`, `box()`, `bar()`, `label()`) into one shared `TripleBuffer<Overlay3DList>` with depth-test flags, which `gpu_overlay3d.cpp` renders in a single unified pass.

### 3.5 Layer 4 (`app/`) — Extensible Bolt-On Shell & Declarative UI
This is the core of making features cleanly "bolt on":

1. **The `Feature` Extension Contract (`app/feature.hpp`):**
   Every feature implements the lightweight `Feature` interface (`protected: ~Feature() = default;`, each a named `constinit` global `features::g_x` declared `extern` in its header with an `inline x_feature()` accessor; `features/registry.cpp` lists their addresses in a `constinit` array whose order is the menu order):
   - `name()` — feature identifier
   - `on_module_init(uptr main_base)` — early hook/patch setup during `DT_INIT` (game file patches are registered here, before `game_patch_hook_game` wraps main's `nn::fs` imports)
   - `on_init()` — one-time setup on the first game frame after build detection
   - `on_input(InputArbitrator&)` — per-frame input masking/injection, run right after the feature's own `on_frame()`
   - `on_frame()` / `on_frame_end()` — per-frame game-thread ticks, in the order `frame_order()` lists (below)
   - `on_overlay(Overlay3D&)` — optional 3D world overlay submission
   - `on_ui_frame(UiFrame&)` — optional HUD widget snapshot submission (watches, input display, etc.)
   - `on_menu(MenuBuilder&)` — registers menu items into the 10 pre-registered root tabs
   - `on_settings(SettingsVisitor&)` — single bidirectional visitor (including C++23 `std::is_enum_v` overload) handling **both** INI load and INI save
   - `remote_verbs()` — the feature's remote-control verbs: a `std::span<const FeatureVerb>` of `{name, member function}` (built with `feature_verb()`), each called with the verb's arguments

2. **Declarative Menu Builder (`app/ui/builder.hpp`, `app/ui/menu.hpp`):**
   Uses `SmallFn<Sig, 24>` zero-heap closures, a trivially-copyable `std::variant` `MenuItemPayload`, and fluent builders:
   - `menu.toggle(...)` / `menu.setting_toggle(...)` — direct `bool&` binding (settings.ini is saved when its text changes)
   - `menu.choice(...)` — supports `i32&`, getter/setter lambdas, and scoped `enum class` references via `std::to_underlying`
   - `menu.action(...)`, `menu.dynamic_value(...)`, `menu.bind_item(...)`
   - `menu.submenu("debug", [&](MenuBuilder& sub){ ... })` — auto-merges into existing submenus with the same title on the current page, plus `on_enter` dynamic page builders.

3. **Keyed `JobQueue` (`app/job_queue.hpp`) & Runtime Orchestrator (`app/runtime.hpp`):**
   - `JobQueue` runs one deferred step per frame with `JobKey` deduplication, replacement, and cancellation.
   - `ootgz_module_init`: identifies build (`&nnMain - build.nnmain`), validates IPS patch marker & hook slot, installs GOT hooks (`nvnBootstrapLoader`, `nn::hid::GetNpadStates`), calls `Feature::on_module_init`, installs frame hook pointer.
   - `ootgz_frame_entry`: clears `SafeMem` cache, updates `NpadInput` & `Binds`, writes the debugging captures, runs a remote script's lines, then the menu, then the steps of `frame_order()` (`features/registry.cpp`): each feature's `on_frame` then its `on_input`, with the runtime's own steps between them (game file patch search, `JobQueue`, game pictures, settings save, log flush) and the cucco test's and flag log's `on_frame_end`; then it publishes the UI and the 3D overlay (`TripleBuffer` snapshots for `render/nvn_hook.cpp`) after every feature, and last handles frame advance's hold/step loop.

### 3.6 Layer 6 (`host/` & `tests/`) — Host Tools & Real Unit Testing
- **`host/mkips.cpp`:** Includes `game/builds.hpp` and `game/patch_abi.hpp` directly. Because `builds.hpp` validates offsets with `consteval`, `mkips` needs no external `awk` step.
- **Host Unit Tests (`tests/`):** 14 C++23 test suites compiled with host `g++ -std=c++23 -Wall -Wextra -Werror` and linked against `obj/host_lib/libhost.a` (built from all non-Switch-only units derived via `filter-out $(NSO_ONLY_SRCS)` plus `tests/fakes/*.cpp`; `platform/fs.cpp` is built for the host and linked only into `test_fs_adapter`). `make test` also runs `check-layers`, `check-lang` (`lang/template.json` must be what `tools/lang_template.py` makes of the sources) and host `-fsyntax-only` checks of every Switch-only unit; `make test-asan` runs the suites again under AddressSanitizer and UndefinedBehaviorSanitizer.
- **Goldens (`tests/golden/`):** running `test_memfile_szm_golden` with `GZ_GOLDEN_WRITE=1` writes its golden `.szm` files from this build instead of comparing, then fails. Rewrite them from the repository's top with GCC 14 or newer (`docker run --rm -u "$(id -u):$(id -g)" -v "$PWD":/src -w /src gcc:14 sh -c '…'` gives the same compiler as `./docker-make test`, which passes no environment through): `make obj/tests/test_memfile_szm_golden`, then `GZ_GOLDEN_WRITE=1 obj/tests/test_memfile_szm_golden`. Check `git diff tests/golden/`, then `make test` must pass.

---

## 4. Implementation Notes, Gotchas & Tracked Divergences

Concrete freestanding, NVN, and architectural notes to keep in mind for ongoing maintenance:

### 4.1 Freestanding C++23 Runtime & Linker Contract
- **Eliminating deleting destructors (`_ZdlPvm`/`_ZdlPv`) & `std::__throw_out_of_range_fmt` cleanly:** Rather than keeping trap stubs in `src/platform/runtime.cpp`, every interface base class (`IMemory`, `IInput`, `IFileSystem`, `Feature`, `SettingsVisitor`) uses a non-virtual **`protected: ~Interface() = default;`** destructor (zero deleting destructors emitted), and **`gz::sv_slice()`** in `core/string.hpp` replaces `std::string_view::substr()` (zero out-of-range throw stubs). As a result, `src/platform/runtime.cpp` only needs `__cxa_pure_virtual()`, and `lib/imports.txt` catches any accidental `operator new`/`delete` or throwing STL call immediately at link time.
- **Zero-initialized `.bss` vs `.data` bloat:** `TripleBuffer<T>` XOR-encodes its slot indices (`shared_` = `slot ^ 1`, `read_idx_` = `slot ^ 2`, `write_idx_` = `0`) so the entire triple buffer is all-zero bytes and lives in `.bss` instead of `.data`. Similarly, large feature arrays (e.g., `trail.cpp`'s 40 KiB `RingBuf`) must be stored as separate plain `constinit` globals in `.bss` rather than inside polymorphic `Feature` subclasses (whose vtable pointers force the entire object into `.data` in `subsdk9`).
- **GCC 14 host vs GCC 15 cross-compiler:** Host tests require GCC 14+ (`./docker-make test` uses a pinned `gcc:14` image) while `devkitpro/devkita64` ships `aarch64-none-elf-g++ 15.2.0`. Helper lambdas inside `consteval` functions (`validate_build`) are kept `constexpr`, and `BitFlags::operator==` keeps an explicit `const BitFlags&` parameter for `= default`.
- **Safe `sdk` libc imports:** `lib/imports.txt` stays minimal at 38 symbols across `1.0.0` and `1.1.1` (including pure musl `memchr`, `memcmp`, `atan2f`, `cosf`, `sinf`, `tanf`, `hypotf`). Struct/macro-dependent libc APIs (`FILE*`, `stat`, `errno`, `<ctype.h>`) remain strictly forbidden. Always pass `f32` to `std::atan2` (so it calls `atan2f`, not `atan2`), use `fast_sqrtf()` (compiled with `-fno-math-errno`, lowering to a single `fsqrt`) instead of `sqrtf`, and compare strings with `std::string_view ==` instead of `std::strcmp`.
- **`constinit` + `PoolBuf` + `std::variant` under `-fno-exceptions`:**
  - Any RAII buffer stored inside a `constinit` feature global (such as `PoolBuf<CapacityBytes>` inside `MemfileFeature`) must have a `constexpr` destructor whose non-constexpr `reset()` path is guarded by `if (data_)` so constant initialization succeeds with zero `.init_array`.
  - Keep every alternative inside a `std::variant` state machine trivially copyable/destructible (store owning `PoolBuf`s as sibling members on the feature rather than inside a variant state). Non-trivial `std::variant` states cause GCC under `-fno-exceptions` to emit `valueless_by_exception` -> `abort()` calls inside `std::visit`, which fail the `lib/imports.txt` allowlist check.
- **Container safety traps caught by host tests:**
  - `ScratchArena::alloc()` must align the absolute address `base_ + offset_`, not just `offset_`.
  - `game_scratch()` is a `ScratchArena` over one 152 KiB `.bss` block shared by game-thread work that is done with it before returning (memfile captures, icon downsampling); only one user may hold it at a time.
  - `FixedString::assign(view)` is now self-alias-safe via `std::memmove` (and a temp copy under `if consteval`); prefer `FixedString::pop_back()` / `FixedVec::pop_back()` for single-element truncation.
  - `GamePtr<void>::read`/`write` must template on `U = T` to avoid forming `const void&` during class instantiation.

### 4.2 NVN 2 GPU Native UI & Swapchain Rendering
- **`NVNvertexAttribState` is 4 bytes (not 16) and `NVNvertexStreamState` is 8 bytes:** Allocating `g_attribs[2][16]` caused attribute 0 (`_p0` position) to work while attribute 1 (`_u0` texture UV) read zeros from bytes `4..7`, making solid `MergeShader` quads render while textured glyph quads rendered invisibly. Using `alignas(16) u8 g_attribs[2][4]` and `alignas(16) u8 g_streams[1][8]` fixed textured glyph rendering immediately.
- **Texture upload & descriptor barriers:** Uploading newly rasterized `ClarimoUDPE` glyph rows to the `1024x1024` `RG8` atlas requires:
  1. `nvnTextureBuilderSetFlags(&tb, 0)` (block-linear layout).
  2. `nvnCommandBufferSetCopyRowStride(cmd, 0)` (tightly packed staging rows).
  3. `BARRIER_INVALIDATE_TEXTURE_DESCRIPTOR` (`0x40`) once after registering the atlas/sampler descriptors.
  4. `BARRIER_ORDER_PRIMITIVES | BARRIER_ORDER_FRAGMENTS | BARRIER_INVALIDATE_TEXTURE` (`0x13`) after `CopyBufferToTexture`.
  5. Binding `kElementSize` (`0x100`) bytes for VS storage buffer 6 per quad.
- **Capture `g_device` in `hook_getproc` too:** Because `subsdk9` hooks `nvnBootstrapLoader` after `nvnDeviceInitialize` may already have run, capturing `if (dev && !g_device) g_device = dev;` in `hook_getproc` means the hook has a device even then.
- **Memory & command buffer sizing:** Keep per-slot CPU pixel fallback buffers modest (`0x180000` / 1.5 MiB) so `aligned_alloc` succeeds on the game's constrained heap, while giving command memory `0x40000` (256 KiB) + control memory `0x8000` (32 KiB) so 1,000+ GPU glyph draw calls never exhaust command space.
- **Modular GPU renderer & Native UI styling:** `src/render/gpu/` (`gpu_context.cpp`, `gpu_shapes.cpp`, `gpu_menu.cpp`, `gpu_hud.cpp`, `gpu_input_display.cpp`, `gpu_overlay3d.cpp`) + `src/render/ui_theme.hpp` uses `MergeShader`'s per-corner vertex colors (`Quad::c[4]`) to render the smoothstep-feathered warm charcoal `#12100E` `draw_band()` backdrop, `#F5D685` gold title with faded hairline, `#FFF4DC` faded selection band with top/bottom hairlines, warm ivory `#ECE8DE` labels, right-aligned chevrons, and framed toggle checkboxes. `src/render/gpu/*.cpp` and the other Switch-only units are not linked into the host tests, but `make test` syntax-checks them on host (`syntax-check` target); still verify with `./docker-make`.

### 4.3 Game Internals & Feature Architecture Improvements
- **Auto-merging `MenuBuilder::submenu()` & 10 canonical root categories:** Making `MenuBuilder::submenu(title, fn)` merge into an existing submenu with the same title on the current page prevents duplicate top-level menus (e.g., multiple features each adding items to `"link"`, `"scene"`, `"save / memfile management"`, or `"debug"`). Pre-registering the 10 canonical root categories (`link`, `warps`, `scene`, `cheats`, `inventory`, `watches`, `save / memfile management`, `debug`, `settings`, `about`) in `app/runtime.cpp` guarantees deterministic top-level ordering while keeping features completely decoupled.
- **Strict layer decoupling via `game::active_env()`, `NvnTraceHooks`, and `Feature` virtual hooks:**
  - All Layer 5 features access guest memory and build offsets through `game::active_env()` (zero direct `platform::safe_mem()` calls in `src/features/`), `GameData` provides `consteval GdField<T>` typed handles, and `BuildOffsets` uses `ReqOff`/`OptOff` so missing offsets are a `consteval` compile error for both `1.0.0` and `1.1.1`.
  - Layer 3 (`render/nvn_hook`) exposes `NvnTraceHooks` for `features/debug/frametrace`, and Layer 4 (`app/feature`) exposes optional `on_module_init`, `on_input(InputArbitrator&)`, `on_frame_end()`, and `on_ui_frame()` hooks — no `L3 -> L5` dependency, and `L4 -> L5` only where the frame loop and remote control name a feature (see the note under 1.3).
  - `platform::IFileSystem` path joining with Horizon mount prefixes (e.g. `"save:"`) must always insert `'/'` (`"save:/child"`, not `"save:child"`).
  - Each practice/debug capability is a single-responsibility bolt-on `Feature` (40 total registered in `src/features/registry.cpp`), with `SmallFn<Sig, 24>` / `SmallAction<24>` powering zero-heap menu callbacks, `ChoiceData` enum overloads, and dynamic `on_enter` pages; `memfile` is split into 5 files (`memfile`, `memfile_szm`, `memfile_actors`, `memfile_camera`, `memfile_browser`).
- **Dual remote protocol support:** `src/app/remote.cpp` supports both `tools/remote.py`'s `sd:/sloperinaGZ/remote/cmd.txt` -> `out.txt` (`id <tag>`, `<frame> <tag> <line> ok|err ...`, `<frame> <tag> end`) and direct `sd:/sloperinaGZ/remote_cmd.txt` -> `remote_out.txt`.
- **Generated tables & host test caching:** Generated C11 tables live in `src/game/generated/` with C++23 `std::span` adapters (`gz::game::data::*`), `tools/gendata.py` and `tools/actornames.py` emit there directly, and `GD_STR_*` constants live in `data.h` to avoid circular header dependencies. `Makefile` tracks header dependencies via `-MMD -MP`, caches shared host library objects (`.SECONDARY: $(HOST_LIB_OBJS)`) into `obj/host_lib/libhost.a`, and links each of the 14 unit test binaries against the archive.

### 4.4 Known Architectural Gaps & Tracked Divergences
The following deviations between the current implementation and the target architecture above are tracked for cleanup:
- **Layer 2 facades:** actor component lookups read the actor's component table with the offsets in `game/offsets.hpp`, and event-flow inspection and skipping live in `game/events`. The memfile-specific blackboard and actor-tree walks stay in `memfile_actors.cpp`. Memory-region queries go through the `platform/regions.cpp` helpers; only `platform/` calls `svc::query_memory` directly.
- **`.data` & stack budget conventions:** a polymorphic `Feature` global lands in `.data` (its vptr is non-zero), so large per-feature storage lives in separate all-zero `constinit` globals (`MemfileStore`, `WatchesStore`, marker / settings I/O buffers) reached through a `store()` accessor; any non-zero default member initialiser in such storage moves it to `.data`, so prefer zero defaults (e.g. `std::optional`, inverted `hidden` flags).
- **GOT hook ordering:** `got_hook<Fn>(..., Fn& next, ...)` writes the trampoline before swapping the slot, so a replacement never runs with `next` unset; use it rather than assigning a returned trampoline after the fact.
