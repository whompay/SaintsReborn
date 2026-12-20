#pragma once
// Extended physical memory (the SDK's xmemory.h): the guest's 0xC0000000 view
// is a second 512 MB block, physical 0x20000000-0x3FFFFFFF. These are the
// game's address conversions with that block known; for the console's own
// 512 MB they give what the 29-bit mask gave.
#include <cstdint>

namespace sr {
// CPU address (any physical view) -> physical, without 0xE0000000's +0x1000.
constexpr uint32_t PhysMask(uint32_t a) {
  if (a - 0xC0000000u < 0x20000000u) return a - 0xA0000000u;
  if (a - 0x20000000u < 0x20000000u) return a;   // already an extension address
  return a & 0x1FFFFFFFu;
}
// Physical -> the guest view the CPU reads it through.
constexpr uint32_t PhysCpuView(uint32_t gpu) {
  return gpu - 0x20000000u < 0x20000000u ? gpu + 0xA0000000u : 0xA0000000u | (gpu & 0x1FFFFFFFu);
}
constexpr uint32_t kPhysicalEnd = 0x40000000u;
}  // namespace sr
