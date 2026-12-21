# 1 GB physical memory: the project side (for integration)

The SDK side is the series in `tools/sdk015/sdk-patches/50-bigmem/` (codegen `[physical_ext]`, then the second
physical block, `runtime.physical_ext`). This folder holds what the project needs on top. `project/` belongs to the
stage 2 port, so this stage keeps it as a patch file.

## What is in it

| File | What | Applies to |
|---|---|---|
| `0001-Memory-the-project-side-of-the-second-physical-block.patch` | `project/src/physical_ext.h` (the game's address conversions with the second block known) and its use in the native renderer files and `stubs.cpp` instead of their 29-bit masks; `main.cpp` sets `runtime.physical_ext` from `physical_ext.txt` (default 0); `render_fixes.cpp`'s 10 s MEMORY line counts the console's 512 MB once and the block apart; the `[entrypoint.physical_ext]` table in `project/saintsrow_manifest.toml` | `sdk015/integration` at `28c464b` (`git apply --check` passes). Needs 50-bigmem in the SDK: without it the codegen warns about the unknown table and `runtime.physical_ext` is an unknown setting |
| `manifest-physical_ext.toml` | the same codegen table on its own (the stage 1 bare title appends it to its manifest) | v0.15 manifest |

## What is different on v0.15

1. **The switch is an SDK setting, off by default.** v0.10 read `physical_ext.txt` inside the SDK (default 1).
   v0.15 has `runtime.physical_ext` (0 off, 1 allocations that ask, 2 spill, 3 first; locked in game), default 0. The
   patch reads `physical_ext.txt` in `OnConfigure` and keeps **0** as the default until the whole game has been tested
   with the block on v0.15 (the bare title plays with 0, 1 and 3); v0.10 defaulted to 1.
2. **The block turns on only when the graphics driver covers it.** At start it is pending: nothing is allocated there
   until the driver reports its size (`IPhysicalMemory::SetCoveredPhysicalSize`); an allocation that wants the block
   waits for that (at most 10 s). Direct3D 12 covers 1 GB on AMD (`gpu.d3d12.physical_ext_any_vendor` for others, the
   old `physical_ext_anygpu` file) with 4 GB of video memory when committed in full; Vulkan and the null driver report
   512 MB, which turns the block off.
3. **Code without the table is refused.** Codegen stamps the image (`PPCCodegenFlags::physical_ext`); with a nonzero
   `runtime.physical_ext` and an unstamped image the title load fails with "runtime.physical_ext needs code generated
   with a [physical_ext] manifest table".
4. **The codegen keys are a table**, `[entrypoint.physical_ext]` with `d3d_start`, `d3d_end`, `rewrites`, `left`
   (v0.10: four top-level `physical_ext_*` keys). The v0.15 codegen finds the v0.10 sites on this game (198 masks,
   16 `addis`) and 10 more, the library's GPU to CPU subtractions (below): 224 conversions, 21 masks left alone.
5. **`physical_log.txt` is gone.** Each allocation in the second block is a `debug` line of the `system` log category.
6. `MmQueryStatistics` reports the block once it is on (`highest_physical_page` 0x3FFFF, `system.available_pages` =
   free 4 KB pages of the block), so the co-op mod's `HighFreeMb` / `HighBlock` (`tools/bigmem/coop-high-memory*.patch`
   in the research repo) work unchanged; before the driver reported, they see no block.
7. The `stubs.cpp` hunk (`TranslatePhysical(gpu_addr)` without the mask) is inside `#if SR_GPU_DIRECT_SUBMIT`, whose
   block still uses the v0.10 API (`REX_KERNEL_STATE()`); stage 4 ports that block, the hunk only drops the mask.

## Checks after integrating

- Codegen log: `[physical_ext] 224 address conversions emitted for the second physical block, 21 other 29 bit masks
  left as they are`; other numbers fail the codegen.
- Game log with `physical_ext.txt` = 1: `Physical memory: 512 MiB and a second 512 MiB block at 0xC0000000
  (runtime.physical_ext 1), on once the graphics driver covers it`, then `Shared memory: GPU side 1024 MB, ...` and
  `Physical memory: the second block is on (...)`. With 0: none of these, and the layout is the console's.

## The library's subtractions (why v0.10 needed no more)

The Direct3D library also converts GPU to CPU addresses as a subtraction: `lis rX,0x4000` (or `0x4100`) and later
`subf rD,rX,rGPU`, i.e. + 0xC0000000 (or + 0xBF000000), in 10 places (`sub_825D2958`, `sub_825D2A60`, `sub_825D3218`
twice, `sub_825D3DA8`, `sub_825D6DC8`, `sub_825D9B78`, `sub_825DA050`, `sub_825DFA70`, `sub_825DFBF8`). With the block
on, those sent first-block addresses to 0xC0000000, now the second block: the deferred tiling executor
(`sub_825DF708`) read zeros and called null callbacks at the first world load. v0.10 never ran them because the
project always had the direct-submit hooks (`SR_GPU_DIRECT_SUBMIT` came with the v0.15 port). The 50-bigmem codegen
emits such a `lis` as 0x60000000 (subtracted, + 0xA0000000) when it is in the Direct3D range and feeds a `subf`. With
it the bare title on the stock path plays with modes 0, 1 and 3. Details, and what was ruled out on the way:
`saints-reborn-research/notes/server/sdk_v015_stage6_perf.md`, Part B.
