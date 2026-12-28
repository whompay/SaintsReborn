# How it works

## Static recompilation

The Xbox 360 runs PowerPC code. Instead of emulating that CPU at runtime, the
[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) translates every function
in the game's executable (`default.xex`) to C++ ahead of time. The result is
compiled with Clang into a normal x86-64 Windows program. The SDK also provides
the rest of the console: the kernel and system libraries, the Xenos GPU
(translated to Direct3D 12), XMA audio and controller input.

Saints Row needs some game-specific help on top of that. This document lists
what was changed and why.

## Recompiler configuration

`project/saintsrow_manifest.toml` (the build runs the recompiler with it):

- **Extra functions.** Nineteen small functions (mostly C++ adjustor thunks and
  virtual-call forwarders) are only reached through vtables, so static analysis
  does not find them. They are listed explicitly; without them, those virtual
  calls do nothing.
- **Mid-function hooks.** Two places inside functions get a short C++ hook:
  a voice-list loop in the audio code that can hit empty (null) slots, and a
  streaming routine whose byte-sized loop bounds are kept within 8 bits.
- **Exact dot products.** By default the recompiler emits the VMX dot products
  (`vmsum3fp128`, `vmsum4fp128`) as `dpps`, which rounds every product and
  partial sum. The `exact` setting computes them bit for bit as the console
  does. Without it, thin background geometry in the opening cutscene (a ledge
  under a window, a phone booth) blinks on random frames. The native matrix
  multiply and shadow-volume builder (`native_math.inc`, `native_shadow.inc`)
  use the same functions.

## Game code overrides

`project/src/stubs.cpp` replaces some recompiled functions with C++ versions
that call the original where appropriate:

- **Rendering.** Saints Row uses the Xbox 360's predicated tiling: it records
  commands once and replays them per screen tile through nested indirect
  buffers, synchronised with interrupts and CPU-written fences. The overrides
  keep the game's tiling executor, fence handling and command-buffer
  submission consistent with how the SDK processes GPU commands, and guard
  against command buffers whose memory has already been reused.
- **Audio.** The XAudio engine is created with a bounded number of worker
  threads, and the loader no longer waits forever for sounds whose playback
  state never reports completion.
- **Kernel objects.** A few semaphore, event and thread-creation calls are
  adjusted for differences between the SDK and real hardware.
- **Occlusion queries.** Lights, lens flares and similar effects are only
  drawn when the game's visibility queries report them as visible. The
  query-result function would skip the actual results while the device's
  "direct" mode is on, which this port needs for tiled rendering; the override
  reads the real results instead.
- **Null-pointer paths.** Several string and lookup routines are regularly
  called with null pointers. On the console those reads are harmless; on PC each
  one would raise an exception. Guards return the same result without the
  fault.
- **System.** Sign-in and content-licence queries report a signed-in local
  profile and the full game.

`project/src/kbm.cpp` turns the keyboard and mouse into controller input,
laid out like Saints Row 2 on PC. The mouse turns the gameplay camera directly
(bypassing the game's stick acceleration), points in the weapon wheel, pans the
pause map and, while tagging, turns the left stick in the direction it moves.
Keys mean different things on foot, in vehicles, in menus and in the character
creator; the game's own state tells which applies.

`project/src/glyphs.cpp` swaps the button prompts. The game draws them from
DXT textures (HUD sprite sheets, the `px_btn*` textures and button characters
in its fonts). `dist\kbm_ui.bin` holds, for each of these, the original blocks
and a keyboard/mouse version for each context. A background thread finds the
loaded textures in guest memory when the input device or context changes and
writes the matching version; the GPU texture cache sees the write and uploads
it. The file contains parts of the game's textures, so it is never distributed:
`tools/glyphgen` builds it during setup from the player's own packfiles and our
own pictures (`tools/glyphgen/art.png`). When a mod replaces one of these
textures (a HUD reskin), the mod's version is read at start-up and the keyboard
pictures go on it instead.

Performance: the guest C library's `memset` and `memcpy` run natively; a
background copy of the game (for example a second window) is limited to 30 FPS;
the frame rate cap uses a waitable timer.

`project/src/main.cpp` sets up guest memory (including the low "null page" the
game expects to be readable), creates the window, loads the GPU backend and
starts the game.

## SDK changes

The game runs on ReXGlue SDK v0.15.0 with a patch series in
`patches/rexglue-sdk`, one folder per topic, applied in folder order.

- **`00-core`: calls to unknown functions** return 0 and are logged instead of
  terminating the program.
- **`10-small`:**
  - Direct3D 12 upload pages get 64 KiB of padding (a crash with AMD's RADV
    driver under Proton);
  - relative shader constant indices are clamped (out-of-range reads);
  - `XamCreateEnumeratorHandle` gives the title its private block and an empty
    list (the Marketplace offer check before joining an invite, and the pause
    menu's Audio Player);
  - map packs are found in `kernel.marketplace_content_root`;
  - profile setting loads and saves are logged;
  - `REX_GPU_PGO` builds the Direct3D 12 driver with profile-guided
    optimisation.
- **`20-gpu`: the renderer**, the GPU work v0.10 carried in its own SDK patch,
  rebuilt on v0.15's GPU code:
  - queued command streams: the game's command buffers go to the Direct3D 12
    command processor directly (`SR_GPU_DIRECT_SUBMIT`, on by default) instead
    of through the emulated ring buffer, replayed on their own thread, which
    also presents; the syncs, scratch write-back and occlusion queries that
    path needs;
  - direct resolves in the render target and texture caches (cube faces,
    half-pixel fill, fast paths), and GPU copies of guest memory invalidated
    when the command processor writes it;
  - upload batching and content checks, white textures for unbound slots,
    zero viewport scales and small resolves;
  - the scene post-process, Modern Look, photo capture and the world beams and
    meshes;
  - V-Sync at present, apart from the game's vertical blank pacing (the frame
    rate cap);
  - the native renderer bridge (a C interface, its verification mode and the
    M3 executor), off by default;
  - shader compiler messages without the working folder; the SDK's unit tests
    build and pass with these patches.
- **`30-online`: network hooks** let the online layer (`project/src/online`,
  Xbox Live and System Link over Epic Online Services) see and redirect the
  game's sockets.
- **`40-perf`: guest memory commits** skip pages that are already committed.
- **`50-bigmem`: a second 512 MB physical memory block** (`runtime.physical_ext`)
  in the guest's 0xC0000000 range. Mode 1, the default, gives it only to the
  allocations that ask for it: the co-op mod's clothing and bodies for other
  players. `physical_ext.txt` next to the exe sets the mode (`0` is the
  console's 512 MB only); `--runtime.physical_ext` overrides it. The Direct3D 12
  driver reads the block on AMD GPUs; Vulkan, and Direct3D 12 on other GPUs,
  turn it off for the run. The game's address conversions that know the block
  come from `[entrypoint.physical_ext]` in `saintsrow_manifest.toml` and
  `project/src/physical_ext.h`. Its first patch makes `MmQueryStatistics`
  count the whole 512 MB when the title has no memory budget, as v0.10 did.
- **`60-mac`: the Mac build:** Objective-C only for a macOS target (so the
  Windows build also configures on a Mac), packed mip levels copied without a
  source box, and Modern Look as pixel shaders when no compute shader builds
  (Wine's shader compiler). Every platform applies them; the two run time
  changes are taken only under Wine on a Mac.
- **`70-textures`: textures placed in 64 MB heaps** instead of a heap each.
  Making a heap waits for the system, which froze the game for a moment at the
  first look at each street. The file `texture_pool.off` next to the exe turns
  it off. On a Mac, where it gains nothing and takes 0.5 GB more, it is off
  unless a file `texture_pool.on` exists.
- **`80-input`: controller polls without waiting** for the window's thread at
  each one, which cost the game's main thread 6.5 % of its time.

The game's own overrides of SDK functions (kernel exports, XAM, the online
layer) are project code: `REX_EXPORT` in `project/src/exports.cpp` and
`project/src/online`.
