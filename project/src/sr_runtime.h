// sr_runtime.h - the loaded game as the hand-written sources reach it.
#pragma once

#include <cstdint>

#include <rex/kernel/heap.h>
#include <rex/kernel/title_runtime.h>

namespace sr {

// Host address of guest address 0; null while no game is loaded.
inline uint8_t* GuestBase() {
    auto* runtime = REX_RUNTIME();
    return runtime ? runtime->GetMembase().GetBase() : nullptr;
}

// Zeroed guest memory from the system range (the SDK's system heap); 0 when
// it fails or no game is loaded.
inline uint32_t SystemHeapAlloc(uint32_t size) {
    auto* runtime = REX_RUNTIME();
    return runtime ? runtime->GetGuestHeap().SystemHeapAlloc(size) : 0u;
}

}  // namespace sr
