// exports.cpp - see exports.h; and the kernel exports the port wraps.

#include "exports.h"
#include "saintsrow_config.h"
#include "saintsrow_init.h"
#include "sr_runtime.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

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
static void CreateXAudioEngine(PPCContext& ctx, uint8_t* base) {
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

// XAudio effect table, as the library reads it: {u8 count; u32 entries}, and
// 12-byte entries {u8 id; u32 get_size; u32 create}. The engine's effect types
// come only from the table of the init that creates it (r4 + 4; null means the
// library default at 0x82087360, effects 0-3). XAudioInitialize (sub_82604B00)
// ignores the table when an engine already exists, and sub_82604C10, which
// would release the first engine, is stubbed (stubs.cpp). Only the game's own
// call (sub_821063B0) passes the table with effect 4, the "Exterior" filter
// (0x8203B568: effects 0-3 plus 4), and the engine exists before it. So all 128
// filter voices (sub_82105FE8, effect 4) fail and the filter never plays.
// When the creating table has no effect 4, give the engine a copy of it with
// the game's effect-4 entry appended: the other effects resolve as before.
// Only with two or more voice categories, as the filter voices are category 1.
namespace {
constexpr uint32_t kXAudioDefaultEffectTable = 0x82087360u;
constexpr uint32_t kXAudioEngine = 0x837102B4u;
constexpr uint32_t kGameExteriorEntry = 0x8203B598u;  // {4, 0x821071F8, 0x82107208}
constexpr uint8_t kExteriorEffectId = 4;

// Host pointer for a guest address (see SrHostOffset) and a big-endian read.
uint8_t* GuestPtr(uint8_t* base, uint32_t addr) {
    return base + addr + SrHostOffset(addr);
}
uint32_t GRd32(uint8_t* base, uint32_t addr) {
    return PPC_LOAD_U32(addr);
}

// The table's ids, e.g. " 0 1 2 3", and whether `id` is among them.
bool XAudioTableHas(uint8_t* base, uint32_t table, uint8_t id, std::string* ids) {
    bool found = false;
    const uint8_t count = *GuestPtr(base, table);
    const uint32_t entries = GRd32(base, table + 4);
    for (uint32_t i = 0; i < count && entries; ++i) {
        const uint8_t e = *GuestPtr(base, entries + i * 12);
        if (e == id) found = true;
        if (ids) *ids += " " + std::to_string(e);
    }
    return found;
}

// A copy of `table` with the game's effect-4 entry appended (guest heap).
uint32_t XAudioTableWithExterior(uint8_t* base, uint32_t table) {
    const uint8_t count = *GuestPtr(base, table);
    const uint32_t entries = GRd32(base, table + 4);
    if (count == 0xFF) return 0;
    const uint32_t size = 8 + (uint32_t(count) + 1) * 12;
    const uint32_t t = sr::SystemHeapAlloc(size);
    if (!t) return 0;
    uint8_t* p = GuestPtr(base, t);
    std::memset(p, 0, size);
    p[0] = uint8_t(count + 1);
    *reinterpret_cast<uint32_t*>(p + 4) = __builtin_bswap32(t + 8);
    if (count && entries) std::memcpy(p + 8, GuestPtr(base, entries), size_t(count) * 12);
    std::memcpy(p + 8 + size_t(count) * 12, GuestPtr(base, kGameExteriorEntry), 12);
    return t;
}

// Guest return addresses above the current frame (back chain; LR at -8).
std::string GuestCallers(uint8_t* base, uint32_t sp) {
    std::string out;
    for (int i = 0; i < 5; ++i) {
        if (sp < 0x10000u || sp >= 0x80000000u) break;
        const uint32_t back = GRd32(base, sp);
        if (back <= sp || back >= 0x80000000u) break;
        char b[16];
        std::snprintf(b, sizeof(b), " %08X", GRd32(base, back - 8));
        out += b;
        sp = back;
    }
    return out;
}
}  // namespace

PPC_FUNC(sub_8260CC50) {
    const uint32_t init = ctx.r4.u32;
    const uint8_t categories = init ? *GuestPtr(base, init + 1) : 0;
    const uint32_t given = init ? GRd32(base, init + 4) : 0;
    const uint32_t table = given ? given : kXAudioDefaultEffectTable;
    std::string ids;
    const bool has_exterior = XAudioTableHas(base, table, kExteriorEffectId, &ids);
    uint32_t* table_field = nullptr;
    uint32_t saved_field = 0;
    uint32_t merged = 0;
    if (init && !has_exterior && categories >= 2) {
        static uint32_t cached_from = 0, cached = 0;  // engine creation is serialised
        if (cached_from != table || !cached) {
            cached = XAudioTableWithExterior(base, table);
            cached_from = table;
        }
        merged = cached;
        if (merged) {
            table_field = reinterpret_cast<uint32_t*>(GuestPtr(base, init + 4));
            saved_field = *table_field;
            *table_field = __builtin_bswap32(merged);
        }
    }
    const std::string callers = GuestCallers(base, ctx.r1.u32);
    char raw[40] = "";
    if (init) {
        const uint8_t* b = GuestPtr(base, init);
        std::snprintf(raw, sizeof(raw), "%02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X", b[0], b[1],
                      b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11]);
    }
    CreateXAudioEngine(ctx, base);
    if (table_field) *table_field = saved_field;
    static int logged = 0;
    if (logged < 4) {
        ++logged;
        REXLOG_INFO("Audio: XAudio engine created ({} voice categories, effect table {:08X}, ids{}{}): {:08X} | "
                    "init {:08X} [{}] | callers{}",
                    categories, table, ids, merged ? ", game effects added" : "", ctx.r3.u32, init, raw, callers);
    }
}

// XAudio create voice (init r3, r4, out r5). Logs the first failures: the
// HRESULT, the voice's channels, category and first effect id, and the effect
// ids and voice categories the engine has.
extern "C" void __imp__sub_8260F990(PPCContext& ctx, uint8_t* base);
PPC_FUNC(sub_8260F990) {
    const uint32_t init = ctx.r3.u32;
    const uint32_t lr = uint32_t(ctx.lr);
    __imp__sub_8260F990(ctx, base);
    if (ctx.r3.s32 >= 0 || !init) return;
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) >= 4) return;
    uint32_t effect = 0xFFFFFFFFu;
    const uint32_t chain = GRd32(base, init + 12);
    if (chain && *GuestPtr(base, chain)) {
        const uint32_t first = GRd32(base, GRd32(base, chain + 4));
        if (first) effect = *GuestPtr(base, first);
    }
    uint32_t engine_effects = 0, engine_categories = 0;
    const uint32_t engine = GRd32(base, kXAudioEngine);
    if (engine) {
        engine_categories = *GuestPtr(base, engine + 128);
        // engine+60 points at the registry's count (registry + 8): 1 + highest id.
        const uint32_t reg = GRd32(base, engine + 60);
        if (reg) engine_effects = GRd32(base, reg);
    }
    REXLOG_INFO("Audio: voice creation failed {:08X} ({} ch, category {}, effect {}; engine {:08X} has effect ids "
                "below {}, {} categories) | callers {:08X}{}",
                ctx.r3.u32, *GuestPtr(base, init + 1), *GuestPtr(base, init + 10),
                effect == 0xFFFFFFFFu ? -1 : int(effect), engine, engine_effects, engine_categories, lr,
                GuestCallers(base, ctx.r1.u32));
}
