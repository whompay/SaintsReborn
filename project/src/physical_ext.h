#pragma once
// Extended physical memory (the SDK's runtime.physical_ext): the guest's
// 0xC0000000 view is a second 512 MB block, physical 0x20000000-0x3FFFFFFF.
// These are the game's address conversions with that block known; for the
// console's own 512 MB they give what the 29-bit mask gave.
#include <atomic>
#include <cstdint>

#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>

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

// The guest memory of the calling thread (a game thread; null on a host thread).
inline rex::kernel::GuestAddressSpace* GameAddressSpace() {
  auto* state = rex::kernel::ThreadState::Get();
  return state ? state->GetAddressSpace() : nullptr;
}
// Whether the 0xC0000000 view is the second block (runtime.physical_ext not
// 0) rather than another view of the first 512 MB. Fixed for the run: the
// first game thread that asks decides; before that, and on host threads, no.
inline bool SecondBlockMapped() {
  static std::atomic<int> mapped{-1};
  int known = mapped.load(std::memory_order_relaxed);
  if (known < 0) {
    auto* memory = GameAddressSpace();
    if (!memory) return false;
    known = memory->GetExtendedPhysicalHeap() != nullptr ? 1 : 0;
    mapped.store(known, std::memory_order_relaxed);
  }
  return known != 0;
}
// Whether the graphics driver turned the block on (it can also turn it off:
// non-AMD, Vulkan, too little video memory). Asked on a game thread; once on
// it stays on.
inline bool SecondBlockOn() {
  static std::atomic<bool> on{false};
  if (!on.load(std::memory_order_relaxed) && SecondBlockMapped()) {
    auto* memory = GameAddressSpace();
    if (memory && memory->GetPhysicalExtMode() != 0) on.store(true, std::memory_order_relaxed);
  }
  return on.load(std::memory_order_relaxed);
}
// A GPU address as the SDK converts it (GPUPhysicalAddress): with the block
// on, an address of the block stays one; otherwise the low 29 bits.
inline uint32_t GpuPhysical(uint32_t a) { return SecondBlockOn() ? PhysMask(a) : a & 0x1FFFFFFFu; }
}  // namespace sr
