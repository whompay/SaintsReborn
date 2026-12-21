// saintsrow_config.h - convenience macros for the hand-written sources.
// The image base/size macros (REX_IMAGE_BASE, REX_CODE_BASE, ...) and the
// REX_LOAD_* / REX_STORE_* macros come from the generated saintsrow_pch.h.
#pragma once

#include <cstdint>

// PPC_FUNC(name) overrides a recompiled function. The generated code makes
// every recompiled function a weak extern "C" symbol `name` that aliases
// `__imp__name`; defining a strong symbol with the same name and signature
// replaces it at link time (the definition must be in an OBJECT library, see
// CMakeLists.txt). The original body stays callable as `__imp__name`.
#define PPC_FUNC(x) extern "C" void x(PPCContext& __restrict ctx, uint8_t* base)

// Guest memory access (base-relative, byte-swapped); aliases of the
// generated code's REX_LOAD_* / REX_STORE_* macros. A byte load is a value,
// not the volatile byte itself (so it formats and compares as uint8_t).
#define PPC_LOAD_U8(x)      static_cast<uint8_t>(REX_LOAD_U8(x))
#define PPC_LOAD_U16(x)     REX_LOAD_U16(x)
#define PPC_LOAD_U32(x)     REX_LOAD_U32(x)
#define PPC_LOAD_U64(x)     REX_LOAD_U64(x)
#define PPC_STORE_U8(x, y)  REX_STORE_U8(x, y)
#define PPC_STORE_U16(x, y) REX_STORE_U16(x, y)
#define PPC_STORE_U32(x, y) REX_STORE_U32(x, y)
#define PPC_STORE_U64(x, y) REX_STORE_U64(x, y)

// Host offset of a guest address. The 0xE0000000 range shows physical memory
// from its second 4 KB page; the SDK maps that view at offset 0x1000 on hosts
// with 4 KB pages (Windows), so the host address is base + guest address
// there, and only builds with REX_PHYSICAL_OFFSET_IN_CODE add the 0x1000.
inline constexpr uint32_t SrHostOffset(uint32_t address) {
#if REX_PHYSICAL_OFFSET_IN_CODE
    return address >= 0xE0000000u ? 0x1000u : 0u;
#else
    (void)address;
    return 0u;
#endif
}
