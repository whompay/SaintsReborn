// exports.cpp - see exports.h; and the kernel exports the port wraps.

#include "exports.h"
#include "saintsrow_config.h"
#include "saintsrow_init.h"

#include <atomic>
#include <cstdint>

#include <rex/kernel/object/object_pin.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/object/semaphore_object.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>

namespace sr {

PPCFunc* SdkExport(rex::kernel::ExportModule module, std::string_view name) {
    for (const rex::kernel::ExportEntry& entry : rex::kernel::GetExports(module)) {
        if (entry.type == rex::kernel::ExportType::kFunction && entry.name == name && entry.fn) return entry.fn;
    }
    REXLOG_ERROR("Export {} not found in the SDK's export table", name);
    return nullptr;
}

}  // namespace sr

// ============================================================================
// Kernel object overrides
// ============================================================================

namespace {

// Set while sub_8260CC50 runs in thread-reuse mode (see below).
std::atomic<bool> g_skip_thread_creation{false};
uint32_t g_io_thread_handles[8] = {};
int g_io_thread_handle_count = 0;

}  // namespace

// KeInitializeSemaphore(semaphore, count, limit). The game re-initializes its
// IO semaphores in place while its IO threads wait on them. The SDK would
// then forget the semaphore it made for that address and make a new one, and
// the waiting threads would never wake. On re-init the existing semaphore is
// kept with its count, and only the guest header is written: type, limit and
// the requested count (0 becomes 2, one per IO thread), as the v0.10 override
// did. The SDK reads the header's count only when it makes a semaphore.
// (Events are kept by the SDK itself on re-init.)
SR_EXPORT_RAW(__imp__KeInitializeSemaphore) {
    const uint32_t sem_addr = ctx.r3.u32;
    const uint32_t count = ctx.r4.u32;
    const uint32_t limit = ctx.r5.u32;
    if (auto* runtime = REX_RUNTIME(); runtime && sem_addr) {
        if (rex::kernel::Pinned<rex::kernel::SemaphoreObject> existing(runtime->GetObjectTable().GetByAddress(sem_addr));
            existing) {
            PPC_STORE_U8(sem_addr + 0, 5);                         // header type: semaphore
            PPC_STORE_U32(sem_addr + 4, count == 0 ? 2 : count);   // header signal_state
            PPC_STORE_U32(sem_addr + 16, limit);
            return;
        }
    }
    static PPCFunc* const sdk_init = sr::SdkExport(rex::kernel::ExportModule::kXboxkrnl, "KeInitializeSemaphore");
    if (sdk_init) sdk_init(ctx, base);
}

// ExCreateThread: remember the first 8 thread handles created. While
// g_skip_thread_creation is set, hand out one of those (round-robin) instead
// of creating a thread; the caller only references, re-prioritizes and resumes
// it, which is harmless on a running thread.
SR_EXPORT_RAW(__imp__ExCreateThread) {
    const uint32_t handle_out_addr = ctx.r3.u32;

    if (g_skip_thread_creation.load()) {
        if (g_io_thread_handle_count > 0 && handle_out_addr) {
            static int reuse_idx = 0;
            const uint32_t handle = g_io_thread_handles[reuse_idx % g_io_thread_handle_count];
            reuse_idx++;
            PPC_STORE_U32(handle_out_addr, handle);
            ctx.r3.u64 = 0;  // success
        } else {
            ctx.r3.s64 = -1;
        }
        return;
    }

    static PPCFunc* const sdk_create = sr::SdkExport(rex::kernel::ExportModule::kXboxkrnl, "ExCreateThread");
    if (!sdk_create) {
        ctx.r3.s64 = -1;
        return;
    }
    sdk_create(ctx, base);
    if (ctx.r3.u32 == 0 && handle_out_addr && g_io_thread_handle_count < 8) {
        const uint32_t new_handle = PPC_LOAD_U32(handle_out_addr);
        if (new_handle) {
            g_io_thread_handles[g_io_thread_handle_count++] = new_handle;
        }
    }
}

// XAudio engine creation. It is called repeatedly and creates worker threads
// each time; after 200 re-creations, reuse existing thread handles instead of
// creating more threads, which otherwise ends in STATUS_NO_MEMORY.
extern "C" void __imp__sub_8260CC50(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8260CC50) {
    static bool first_call_done = false;
    if (!first_call_done) {
        first_call_done = true;
        __imp__sub_8260CC50(ctx, base);
        return;
    }
    static int real_count = 0;
    const bool reuse = (real_count >= 200);
    if (reuse) {
        g_skip_thread_creation.store(true);
    } else {
        real_count++;
    }
    __imp__sub_8260CC50(ctx, base);
    if (reuse) {
        g_skip_thread_creation.store(false);
    }
}
