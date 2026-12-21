// Stage 4 test title: the hooks that feed the native renderer bridge, cut down
// from project/src/render_fixes.cpp and stubs.cpp to their bridge parts only.
// Off (no dist file native_bridge_verify in the working directory) each hook
// costs one relaxed atomic load and runs the original function, as in the game.

#include <bit>
#include <cstdint>
#include <cstdio>

#include <rex/gpu/graphics_system.h>

#include "generated/default/saintsrow_init.h"
#include "native_renderer_bridge.h"
#include "saintsrow_config.h"

namespace {

inline uint32_t Rd32(uint8_t* base, uint32_t addr) {
  return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr));
}

}  // namespace

// Engine draw writers: every draw packet a call writes becomes one bridge
// record keyed by its command-buffer address (render_fixes.cpp
// SR_FRAMECAP_HOOK and sub_825D2478, without the frame capture and the M3 path).
#define SR_BRIDGE_WRITER(addr, path)                                                         \
  extern "C" void __imp__sub_##addr(PPCContext& ctx, uint8_t* base);                         \
  PPC_FUNC(sub_##addr) {                                                                     \
    if (native_renderer_bridge::Enabled()) [[unlikely]] {                                    \
      native_renderer_bridge::WriterCall bridge_call(                                        \
          base, native_renderer_bridge::path,                                                \
          {ctx.r3.u32, uint32_t(ctx.lr), ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32,     \
           ctx.r8.u32, ctx.r9.u32});                                                         \
      __imp__sub_##addr(ctx, base);                                                          \
      return;                                                                                \
    }                                                                                        \
    __imp__sub_##addr(ctx, base);                                                            \
  }
SR_BRIDGE_WRITER(825D2478, kPathDrawIndexed)
SR_BRIDGE_WRITER(825D1680, kPathDrawUP)
SR_BRIDGE_WRITER(825D1B78, kPathDraw1B78)
SR_BRIDGE_WRITER(825D2070, kPathDraw2070)
SR_BRIDGE_WRITER(825D15D0, kPathDrawVertices)
SR_BRIDGE_WRITER(825D7620, kPathDraw7620)
SR_BRIDGE_WRITER(825D8490, kPathResolve)
SR_BRIDGE_WRITER(825E49C0, kPathClear)
#undef SR_BRIDGE_WRITER

// Object instance and mesh pass scopes (records carry instance, pass and mesh).
extern "C" void __imp__sub_822347C0(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_822347C0) {
  native_renderer_bridge::InstanceScope bridge_instance_scope(ctx.r3.u32);
  __imp__sub_822347C0(ctx, base);
}

extern "C" void __imp__sub_8223E8D8(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8223E8D8) {
  native_renderer_bridge::MeshScope bridge_mesh_scope(
      ctx.r6.u32, native_renderer_bridge::Enabled() ? Rd32(base, ctx.r3.u32 + 24) : 0u);
  __imp__sub_8223E8D8(ctx, base);
}

// The game frame was joined / reset.
extern "C" void __imp__sub_82194BD8(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_82194BD8) {
  __imp__sub_82194BD8(ctx, base);
  native_renderer_bridge::FrameBoundary();
  // Test of the SDK's SubmitCommandStream route (dist file sr_submit_test): one harmless stream per
  // game frame (a type-3 NOP), then the frame-boundary sync the game's present hook makes. The
  // game's own command buffers still go through the ring here (stubs.cpp's direct submission
  // needs the D3D guards that stage 2 ports).
  static const bool submit_test = [] {
    FILE* f = nullptr;
    if (fopen_s(&f, "sr_submit_test", "rb") == 0 && f) {
      std::fclose(f);
      return true;
    }
    return false;
  }();
  if (submit_test) {
    static const uint32_t nop_stream[2] = {std::byteswap(0xC0001000u), std::byteswap(0x53525354u)};
    rex::gpu::IGraphicsSystem* graphics = REX_GRAPHICS();
    if (graphics) {
      graphics->SubmitCommandStream(reinterpret_cast<const uint8_t*>(nop_stream), sizeof(nop_stream));
      graphics->SubmitCommandStream(nullptr, 1);
    }
  }
}

// Segment kick (r3 device, r4 -> {dwords, GPU address}): the bridge walks the
// segment for draws no hooked writer recorded. The original still queues it in
// the ring (the game's direct SubmitCommandStream path is not ported yet).
extern "C" void __imp__sub_825D3218(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_825D3218) {
  ++native_renderer_bridge::t_m3_kicks;
  const bool bridge = native_renderer_bridge::Enabled();
  const bool bridge_lock = bridge && native_renderer_bridge::KickLock();
  if (bridge) [[unlikely]] {
    const uint32_t desc = ctx.r4.u32;
    if (bridge_lock) native_renderer_bridge::LockSubmit();
    native_renderer_bridge::OnKick(base, ctx.r3.u32, Rd32(base, desc + 4), Rd32(base, desc + 0));
  }
  __imp__sub_825D3218(ctx, base);
  if (bridge_lock) [[unlikely]] native_renderer_bridge::UnlockSubmit();
}
