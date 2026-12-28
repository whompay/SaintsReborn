// Saints Row (Xbox 360, 2006) - ReXGlue recompiled project.
// The app: settings the port starts with, the window's keys, and the work
// done when the game is loaded and launched (rex::app::TitleApp).

#include <chrono>
#include <cstdio>
#include <cstring>
#include "chat.h"
#include "coop_menu.h"
#include "photo_mode.h"
#include "world_studio_bridge.h"
#include "online_integrity.h"
#include "discord_presence.h"
#include "saintsrow_config.h"
#include "saintsrow_init.h"
#include "fps_overlay.h"
#include "glyphs.h"
#include "options_menu.h"
#include "hw_profile.h"
#include "kbm.h"
#include "perf_monitor.h"
#include "profiler.h"
#include "online/online.h"
#include "sr_online.h"
#include "sr_settings.h"
#include "user_data_migration.h"
#include "wml/mod_loader.h"
#include "wml/wml_internal.h"

#include <rex/app/title_app.h>
#include <rex/filesystem/mount.h>
#include <rex/hid/input_system.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/path_settings.h>
#include <rex/platform/file.h>
#include <rex/platform/process.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/string/text.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/ui_system.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef SR_PGO_GEN
// Instrumented (PGO "gen") build: the profile is written every 30 s and on
// close (the shutdown watchdog may end the process before atexit runs).
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_set_filename(const char*);
namespace {
void StartPgoWriter() {
    __llvm_profile_set_filename("pgo_saintsrow.profraw");
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            __llvm_profile_write_file();
        }
    }).detach();
    REXLOG_INFO("PGO: instrumented build, profile -> pgo_saintsrow.profraw every 30 s");
}
}  // namespace
#endif

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#include "wml_pagequery.h"

// fast_fma.h (x86-64-v2 build): file "fma_crt" = always the C runtime's fma.
extern "C" bool sr_fma_use_crt = false;

// Saints Reborn on Mac: under Wine there SDL's WASAPI output leaves
// sub-millisecond gaps in the sound, about ten a second (heard as crackle,
// worst in the menu music); DirectSound output has none. SDL reads its
// environment once SDL3.dll is in use, and the SDK loads it later with its
// window and audio modules, so the variable is set before main(). File
// "audio_wasapi" next to the exe = SDL's default output.
static bool g_wine_directsound = false;
static bool g_wine_sdl_loaded_early = false;  // SDL3.dll was already there: too late
namespace {
struct WineAudioSetup {
    WineAudioSetup() {
        if (!sr::WineOnMac() || GetFileAttributesW(L"audio_wasapi") != INVALID_FILE_ATTRIBUTES) return;
        if (GetEnvironmentVariableA("SDL_AUDIO_DRIVER", nullptr, 0)) return;  // the player's own choice
        SetEnvironmentVariableA("SDL_AUDIO_DRIVER", "directsound");
        g_wine_directsound = true;
        g_wine_sdl_loaded_early = GetModuleHandleW(L"SDL3.dll") != nullptr;
    }
} g_wine_audio_setup;
}  // namespace

// ============================================================================
// Guest memory safety net
// ============================================================================
//
// The recompiled game dereferences null and garbage pointers in several
// places that happened to be harmless on the console. The pieces below turn
// those accesses into reads of zero / skipped instructions instead of crashes.
// The handler runs after the SDK's own (guest page protection, write watches
// and MMIO), so it only sees faults the SDK does not handle.

// Host address of the zeroed "null object" page at guest 0x0F000000. A call
// whose target lands inside it is treated like a call through a null pointer.
static uint64_t g_null_object_host_addr = 0;

// Host address of guest address 0 (the SDK chooses where guest memory goes).
static uint64_t g_guest_base = 0x100000000ull;

static void InitNullObjectPage(uint8_t* membase) {
    uint8_t* host = membase + 0x0F000000;
    if (VirtualAlloc(host, 0x10000, MEM_COMMIT, PAGE_READWRITE)) {
        g_null_object_host_addr = (uint64_t)host;
        memset(host, 0, 0x10000);
    }
}

// Commit guest 0x00000000-0x00FFFFFF as zero-filled read-write memory, so
// near-null reads return 0 and near-null writes land in scratch memory without
// taking an exception each time. Committed in 64 KB chunks so one failure
// does not lose the whole range.
static void InitNullZeroRegion(uint8_t* membase) {
    const size_t kNullZeroSize = 0x01000000;
    const size_t kChunk = 0x10000;
    for (size_t off = 0; off < kNullZeroSize; off += kChunk) {
        VirtualAlloc(membase + off, kChunk, MEM_COMMIT, PAGE_READWRITE);
    }
}

// Length of an FF /r or F6/F7 /r instruction (opcode at `ci`, after any REX
// prefix) including its ModRM, SIB and displacement bytes. With
// `sib_base_disp32`, the disp32 implied by SIB base=5 under mod=0 is counted
// too; the call-skip paths below do not count it.
static int ModRmInstructionLength(const uint8_t* ip, int ci, bool sib_base_disp32) {
    const uint8_t modrm = ip[ci + 1];
    const int mod = modrm >> 6;
    const int rm = modrm & 7;
    int len = ci + 2;
    const bool sib = (rm == 4 && mod != 3);
    if (sib) len += 1;
    if (mod == 0 && (rm == 5 || (sib_base_disp32 && sib && (ip[ci + 2] & 7) == 5))) len += 4;
    else if (mod == 1) len += 1;
    else if (mod == 2) len += 4;
    return len;
}

static thread_local int g_veh_depth = 0;
// Main/UI thread id; faults on other threads that cannot be decoded end the
// faulting thread instead of the process.
static DWORD g_main_thread_id = 0;

static LONG WINAPI NullPageHandler(EXCEPTION_POINTERS* ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;

    // Writes to write-protected physical texture pages belong to the SDK's own
    // handler (it invalidates GPU caches before unprotecting them).
    if (code == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2 &&
        ep->ExceptionRecord->ExceptionInformation[0] == 1) {
        const auto address = ep->ExceptionRecord->ExceptionInformation[1];
        if (address >= g_guest_base + 0xA0000000ull && address < g_guest_base + 0x100000000ull) {
            // One-page query (wml_pagequery.h): VirtualQuery here walked the
            // whole uniform region on every write-watch fault.
            DWORD protect = 0;
            bool committed = false;
            if (WmlQueryPage(reinterpret_cast<void*>(address), &protect, &committed) && committed &&
                ((protect & 0xFF) == PAGE_READONLY || (protect & 0xFF) == PAGE_EXECUTE_READ)) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
        }
    }

    if (code != EXCEPTION_ACCESS_VIOLATION &&
        code != EXCEPTION_BREAKPOINT &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION) {
        // Thread naming, C++ exceptions and stack overflows go to their normal handlers.
        if (code == 0x406D1388 || code == 0xE06D7363 || code == 0xC00000FD) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        // Integer divide by zero in native code: skip the DIV/IDIV with a zero
        // result. Anything that does not decode as F6/F7 /6 or /7 is left alone.
        if (code == EXCEPTION_INT_DIVIDE_BY_ZERO) {
            uint8_t* ip = (uint8_t*)ep->ContextRecord->Rip;
            int ci = 0;
            if ((ip[ci] & 0xF0) == 0x40) ci++;  // REX
            if (ip[ci] == 0xF7 || ip[ci] == 0xF6) {
                const int reg = (ip[ci + 1] >> 3) & 7;
                if (reg == 6 || reg == 7) {
                    ep->ContextRecord->Rip += ModRmInstructionLength(ip, ci, true);
                    ep->ContextRecord->Rax = 0;
                    ep->ContextRecord->Rdx = 0;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }

    // A fault inside this handler: skip one byte rather than recurse.
    if (g_veh_depth > 0) {
        ep->ContextRecord->Rip += 1;
        ep->ContextRecord->Rax = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // Calls through a known corrupted vtable pointer (0x8000001E): skip the
    // call and return 0.
    if (code == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->ExceptionInformation[1] == 0x8000001E) {
        uint8_t* ip = (uint8_t*)ep->ContextRecord->Rip;
        int ci = 0;
        if ((ip[ci] & 0xF0) == 0x40) ci++;  // REX
        if (ip[ci] == 0xFF) {
            ep->ContextRecord->Rip += ModRmInstructionLength(ip, ci, false);
        } else {
            ep->ContextRecord->Rip += 1;
        }
        ep->ContextRecord->Rax = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    g_veh_depth++;
    struct VEHGuard { ~VEHGuard() { g_veh_depth--; } } guard;

    // int 3 from SDK assertions: skip it.
    if (code == EXCEPTION_BREAKPOINT) {
        ep->ContextRecord->Rip += 1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // ud2 from __builtin_trap in SDK code: skip it.
    if (code == EXCEPTION_ILLEGAL_INSTRUCTION) {
        uint8_t* ip = (uint8_t*)ep->ContextRecord->Rip;
        if (ip[0] == 0x0F && ip[1] == 0x0B) {
            ep->ContextRecord->Rip += 2;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if (code != EXCEPTION_ACCESS_VIOLATION) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Execution jumped to a null function pointer (or into the null object
    // page): simulate a return with RAX=0. If the same call site keeps doing
    // this, return 1 after 20 repeats to break the caller's loop, and after
    // 100 repeats also return from the caller.
    const auto fault_rip = ep->ContextRecord->Rip;
    if (fault_rip < 0x10000 ||
        (g_null_object_host_addr && fault_rip >= g_null_object_host_addr &&
         fault_rip < g_null_object_host_addr + 0x10000)) {
        uint64_t* rsp = (uint64_t*)ep->ContextRecord->Rsp;
        ep->ContextRecord->Rip = *rsp;
        ep->ContextRecord->Rsp += 8;
        ep->ContextRecord->Rax = 0;
        static uint64_t last_ret_addr = 0;
        static int repeat_count = 0;
        const uint64_t ret_addr = ep->ContextRecord->Rip;
        if (ret_addr == last_ret_addr) {
            repeat_count++;
            if (repeat_count > 20) {
                ep->ContextRecord->Rax = 1;
                if (repeat_count > 100) {
                    uint64_t* caller_rsp = (uint64_t*)ep->ContextRecord->Rsp;
                    ep->ContextRecord->Rip = caller_rsp[0];
                    ep->ContextRecord->Rsp += 8;
                }
            }
        } else {
            last_ret_addr = ret_addr;
            repeat_count = 0;
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    const auto fault_addr = ep->ExceptionRecord->ExceptionInformation[1];

    if (fault_addr < 0x10000) {
        // Host near-null: handled by the instruction decoder below.
    } else if (fault_addr >= g_guest_base && fault_addr < g_guest_base + 0x100000000ull) {
        // Guest memory (host = guest base + guest address).
        const uint32_t guest_addr = (uint32_t)(fault_addr - g_guest_base);
        if (guest_addr < 0x10000000) {
            // Low guest addresses are never used legitimately; treat as null.
            // Inside the zero region, re-commit the 64 KB page (at most 4 times
            // per page) and retry, since the boot-time commit can be undone.
            if (guest_addr < 0x01000000) {
                constexpr uint8_t kNullZeroRetries = 4;
                static uint8_t nullzero_retry[256] = {};
                const uint32_t nz_page = guest_addr >> 16;
                if (nullzero_retry[nz_page] < kNullZeroRetries) {
                    void* nz_base = (void*)(fault_addr & ~0xFFFFull);
                    if (VirtualAlloc(nz_base, 0x10000, MEM_COMMIT, PAGE_READWRITE)) {
                        nullzero_retry[nz_page]++;
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
            }
            goto null_page_handler;
        }
        // GPU MMIO range: handled by the SDK's MMIO handler.
        if (guest_addr >= 0x7FC80000 && guest_addr < 0x7FD00000) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        // Demand-commit the page and retry: 64 KB, then 4 KB, then
        // reserve+commit the enclosing 64 KB. If all fail, decode and skip.
        void* page_addr = (void*)(fault_addr & ~0xFFFull);
        void* result = VirtualAlloc(page_addr, 0x10000, MEM_COMMIT, PAGE_READWRITE);
        if (!result) {
            result = VirtualAlloc(page_addr, 0x1000, MEM_COMMIT, PAGE_READWRITE);
        }
        if (!result) {
            void* res_addr = (void*)(fault_addr & ~0xFFFFull);
            result = VirtualAlloc(res_addr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        }
        if (!result) {
            goto null_page_handler;
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    } else {
        // Fault while reading the target of an indirect call (FF /2 or /3):
        // no return address has been pushed yet, so skip the call with RAX=0.
        uint8_t* call_ip = (uint8_t*)ep->ContextRecord->Rip;
        int ci = 0;
        if ((call_ip[ci] & 0xF0) == 0x40) ci++;  // REX
        if (call_ip[ci] == 0xFF) {
            const int reg_field = (call_ip[ci + 1] >> 3) & 7;
            if (reg_field == 2 || reg_field == 3) {
                ep->ContextRecord->Rip += ModRmInstructionLength(call_ip, ci, false);
                ep->ContextRecord->Rax = 0;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        // Other instructions: fall through to the decoder.
    }

null_page_handler:
    // Fault inside MSVCP140 (a wait on a destroyed sync object): end the thread.
    {
        HMODULE hMod = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)ep->ContextRecord->Rip, &hMod)) {
            char modName[MAX_PATH] = {0};
            GetModuleFileNameA(hMod, modName, MAX_PATH);
            if (strstr(modName, "MSVCP140") || strstr(modName, "msvcp140")) {
                ep->ContextRecord->Rip = (uint64_t)&ExitThread;
                ep->ContextRecord->Rcx = 0;
                ep->ContextRecord->Rsp &= ~0xF;
                ep->ContextRecord->Rsp -= 8;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
    }

    // Decode the faulting instruction: loads get their destination register
    // zeroed; every recognized ModRM memory instruction is then skipped.
    uint8_t* rip = (uint8_t*)ep->ContextRecord->Rip;
    int rex = 0;
    int i = 0;
    bool operand_size_16 = false;
    while (rip[i] == 0x66 || rip[i] == 0x67 || rip[i] == 0xF0 || rip[i] == 0xF2 || rip[i] == 0xF3 ||
           rip[i] == 0x2E || rip[i] == 0x3E || rip[i] == 0x26 || rip[i] == 0x36 ||
           rip[i] == 0x64 || rip[i] == 0x65) {
        if (rip[i] == 0x66) operand_size_16 = true;
        i++;
        if (i > 4) break;
    }
    if ((rip[i] & 0xF0) == 0x40) {
        rex = rip[i++];
    }

    bool has_modrm = false;
    int oplen = 1;
    const uint8_t op = rip[i];
    if (op == 0x0F && (rip[i+1] == 0x38 || rip[i+1] == 0x3A)) {
        has_modrm = true; oplen = 3;  // 0F 38 xx / 0F 3A xx
    } else if (op == 0x0F && (rip[i+1] == 0xB6 || rip[i+1] == 0xB7 || rip[i+1] == 0xBE || rip[i+1] == 0xBF ||
                              rip[i+1] == 0xB0 || rip[i+1] == 0xB1 ||  // CMPXCHG
                              rip[i+1] == 0xC1 || rip[i+1] == 0xC0 ||  // XADD
                              rip[i+1] == 0xAF ||                      // IMUL
                              rip[i+1] == 0x7F || rip[i+1] == 0x11 || rip[i+1] == 0x29 ||  // SIMD stores
                              rip[i+1] == 0x6F || rip[i+1] == 0x10 || rip[i+1] == 0x28 ||  // SIMD loads
                              rip[i+1] == 0xA3 || rip[i+1] == 0xAB || rip[i+1] == 0xB3 || rip[i+1] == 0xBB)) {  // BT*
        has_modrm = true; oplen = 2;
    } else if (op == 0x8B || op == 0x89 || op == 0x8A || op == 0x88 ||  // MOV
               op == 0x3B || op == 0x39 || op == 0x3A || op == 0x38 ||  // CMP
               op == 0x85 || op == 0x84 ||                              // TEST
               op == 0x63 ||                                            // MOVSXD
               op == 0x03 || op == 0x01 || op == 0x2B || op == 0x29 ||  // ADD/SUB
               op == 0x23 || op == 0x21 || op == 0x0B || op == 0x09 ||  // AND/OR
               op == 0x33 || op == 0x31 ||                              // XOR
               op == 0x80 || op == 0x81 || op == 0x83 ||                // ALU r/m, imm
               op == 0xC6 || op == 0xC7 ||                              // MOV r/m, imm
               op == 0xF6 || op == 0xF7 ||                              // TEST/NOT/NEG/MUL/DIV
               op == 0xFE || op == 0xFF ||                              // INC/DEC/CALL/JMP
               op == 0x86 || op == 0x87) {                              // XCHG
        has_modrm = true; oplen = 1;
    }
    if (has_modrm) {
        const uint8_t modrm = rip[i + oplen];
        int reg_idx = (modrm >> 3) & 7;
        if (rex & 0x04) reg_idx += 8;  // REX.R

        DWORD64* ctx_regs[] = {
            &ep->ContextRecord->Rax, &ep->ContextRecord->Rcx,
            &ep->ContextRecord->Rdx, &ep->ContextRecord->Rbx,
            &ep->ContextRecord->Rsp, &ep->ContextRecord->Rbp,
            &ep->ContextRecord->Rsi, &ep->ContextRecord->Rdi,
            &ep->ContextRecord->R8,  &ep->ContextRecord->R9,
            &ep->ContextRecord->R10, &ep->ContextRecord->R11,
            &ep->ContextRecord->R12, &ep->ContextRecord->R13,
            &ep->ContextRecord->R14, &ep->ContextRecord->R15,
        };
        // Only loads write the ModRM reg field; for stores and immediate
        // groups it is a source/opcode extension and must be left alone.
        const bool register_load = op == 0x8B || op == 0x8A || op == 0x63 ||
            (op == 0x0F && (rip[i+1] == 0xB6 || rip[i+1] == 0xB7 ||
                            rip[i+1] == 0xBE || rip[i+1] == 0xBF));
        if (register_load && reg_idx != 4) {
            *ctx_regs[reg_idx] = 0;
        }
        if (op == 0x0F && (rip[i+1] == 0x6F || rip[i+1] == 0x10 || rip[i+1] == 0x28)) {
            (&ep->ContextRecord->Xmm0)[reg_idx] = {};
        }

        const int mod = modrm >> 6;
        const int rm = modrm & 7;
        int insn_len = i + oplen + 1;  // prefixes + opcode + ModRM
        const bool has_sib = (rm == 4 && mod != 3);
        if (has_sib) insn_len += 1;
        if (mod == 0 && rm == 5) insn_len += 4;  // RIP-relative
        else if (mod == 0 && has_sib) {
            if ((rip[i + oplen + 1] & 7) == 5) insn_len += 4;  // SIB base=5: disp32
        }
        if (mod == 1) insn_len += 1;
        else if (mod == 2) insn_len += 4;

        // Immediate operands.
        if (op == 0x80 || op == 0x83 || op == 0xC6) insn_len += 1;
        else if (op == 0x81 || op == 0xC7) insn_len += (operand_size_16 && !(rex & 8)) ? 2 : 4;
        else if (op == 0xF6) insn_len += ((modrm >> 3) & 7) < 2 ? 1 : 0;
        else if (op == 0xF7) insn_len += ((modrm >> 3) & 7) < 2 ? ((operand_size_16 && !(rex & 8)) ? 2 : 4) : 0;
        else if (op == 0x0F && rip[i + 1] == 0x3A) insn_len += 1;

        ep->ContextRecord->Rip += insn_len;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // Unrecognized instruction: on a worker thread, end that thread instead
    // of letting the fault take down the process.
    if (g_main_thread_id != 0 && GetCurrentThreadId() != g_main_thread_id) {
        ep->ContextRecord->Rip = (uint64_t)&ExitThread;
        ep->ContextRecord->Rcx = 0;
        ep->ContextRecord->Rsp &= ~0xF;
        ep->ContextRecord->Rsp -= 8;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif  // _WIN32

namespace {

bool FileExists(const char* path) {
    if (FILE* f = std::fopen(path, "rb")) {
        std::fclose(f);
        return true;
    }
    return false;
}

// Game language (#53): "language.txt" next to the exe holds en, de, fr, es or
// it (or the Xbox language number 1, 3, 4, 5 or 6). The game asks the console
// for its language (ExGetXConfigSetting(3, 9), the SDK's setting
// kernel.user_language) and loads misc\<US/DE/FR/ES/IT>_strings.txt to match;
// anything else is English. Without the file the setting is left alone (the
// config file, --kernel.user_language=N or REX_KERNEL_USER_LANGUAGE still set
// it; they also win over the file).
struct Language {
    const char* code;
    const char* name;
    const char* native;
    const char* number;
    const char* prefix;  // the game's string file prefix
};
constexpr Language kLanguages[] = {
    {"en", "english", "us", "1", "US"},        {"de", "german", "deutsch", "3", "DE"},
    {"fr", "french", "francais", "4", "FR"},   {"es", "spanish", "espanol", "5", "ES"},
    {"it", "italian", "italiano", "6", "IT"},
};

// The language number language.txt picks ("1" for anything it doesn't know,
// `known` false), or "" without the file. `text` gets the file's word (lower
// case, no spaces).
std::string LanguageFromFile(std::string& text, bool& known) {
    known = false;
    FILE* lf = std::fopen("language.txt", "rb");
    if (!lf) return {};
    char buf[32] = {};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, lf);
    std::fclose(lf);
    // Notepad may start the file with a UTF-8 byte order mark.
    size_t i = (n >= 3 && std::memcmp(buf, "\xEF\xBB\xBF", 3) == 0) ? 3 : 0;
    text.clear();
    for (; i < n && buf[i] != '\r' && buf[i] != '\n'; ++i) {
        const unsigned char c = static_cast<unsigned char>(buf[i]);
        if (c != ' ' && c != '\t') text += char(std::tolower(c));
    }
    for (const auto& l : kLanguages) {
        if (text == l.code || text == l.name || text == l.native || text == l.number) {
            known = true;
            return l.number;
        }
    }
    return "1";
}

// The string file prefix for a language number ("" when the game has none).
const char* LanguagePrefix(const std::string& number) {
    for (const auto& l : kLanguages)
        if (number == l.number) return l.prefix;
    return "";
}

// Why the game could not start, in the player's words, from the SDK's report
// of the step that failed ("<step> failed: <error>"). `game_files` is set
// when the game folder is the likely cause.
std::string StartFailureReason(std::string_view message, bool& game_files) {
    game_files = false;
    if (message.starts_with("modules failed")) {
        return "The graphics, sound or input could not be set up. The game needs a graphics card and driver with "
               "Direct3D 12 (feature level 11_0); updating the graphics driver often helps. If a file next to "
               "saintsrow.exe is missing, reinstall the game, or check that antivirus software did not remove it.";
    }
    if (message.starts_with("title failed")) {
        game_files = true;
        if (message.find("does not exist") != std::string_view::npos)
            return "The game files were not found: the \"game\" folder next to saintsrow.exe must hold the Saints "
                   "Row files.";
        return "The game (game\\default.xex) could not be loaded or started. Check that the \"game\" folder holds "
               "a complete copy of Saints Row.";
    }
    return "A part of the game could not be set up.";
}

}  // namespace

class SaintsRowApp final : public rex::app::TitleApp, public rex::ui::IUIEventListener {
public:
    SaintsRowApp() : TitleApp("saintsrow", GetRecompiledModule()) {}

protected:
    // The port's defaults, at the title layer (sr_settings.h): the config
    // file (saintsrow.toml) and the command line still override each of them.
    rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
        // The online layer (src/online): its settings (online.*), log
        // category and the title's socket hooks.
        REX_TRY_VOID(sr::online::Configure(settings));
#ifdef SR_PGO_GEN
        StartPgoWriter();
#endif
        const auto exe_dir = rex::platform::GetExecutableFolder();

        // Game data: the command-line argument if given, otherwise a "game"
        // folder next to the exe, falling back to "extracted" two or one
        // levels above the exe. title.game_root (config file or command
        // line) wins over all of them.
        std::filesystem::path game_dir;
        if (const auto args = GetArgs(); !args.empty()) {
            game_dir = rex::string::to_path(args.front());
        } else {
            auto next_to_exe = exe_dir / "game";
            auto two_up = exe_dir / ".." / ".." / "extracted";
            auto one_up = exe_dir / ".." / "extracted";
            if (std::filesystem::exists(next_to_exe)) {
                game_dir = next_to_exe;
            } else {
                game_dir = std::filesystem::exists(two_up) ? two_up : one_up;
            }
        }
        sr::SetSetting("title.game_root", rex::string::PathToUTF8(game_dir));

        // Logs in logs\saintsrow_sdk_<run>.log under app.root, the newest
        // 256 MB of them kept. The GPU emulation warns about the same
        // harmless things on every frame; logging (and flushing) them costs
        // frame time.
        sr::SetSetting("log.file_name", "saintsrow_sdk");
        sr::SetSetting("log.folder_budget", "268435456");
        sr::SetSetting("log.categories.gpu", "error");

        if (FileExists("fma_crt")) sr_fma_use_crt = true;
        // Test aid: the C runtime's fma without FMA3, as on CPUs from 2012 and
        // earlier (only matters for saintsrow_compat.exe).
        if (FileExists("crt_fma_soft")) _set_FMA3_enable(0);

        // Near-null reads and writes are part of the game's normal running
        // (see NullPageHandler): the first 64 KB of guest memory stay usable.
        sr::SetSetting("runtime.protect_zero", "false");
        // No title memory cap below the console's 512 MB: the port's own
        // pools (render_fixes.cpp) and the core parts' bigger clothing and
        // body data need the console's whole memory, as on the v0.10 SDK,
        // which had no cap.
        sr::SetSetting("runtime.title_memory_mb", "0");
        // The second 512 MB physical block (runtime.physical_ext): 0 off (the
        // console's layout), 1 only an allocation that asks for it gets it
        // (the co-op mod's clothing and bodies), 2 also what does not fit
        // below, 3 everything first (a test). 1 by default; physical_ext.txt
        // in app.root (next to the exe in an install) sets another, 0 turns
        // it off. A graphics driver that cannot read the block (Vulkan, and
        // Direct3D 12 on GPUs other than AMD's) turns it off for the run.
        // The memory is set up before OnInit with the value settled here, but
        // an app.root from the command line or the config file applies after
        // OnConfigure: the file is read again whenever app.root changes.
        // --runtime.physical_ext wins over the file.
        physical_ext_watch_ = root.Bind([this, exe_dir](const std::filesystem::path& dir) {
            physical_ext_file_ = (dir.empty() ? exe_dir : dir) / "physical_ext.txt";
            physical_ext_read_ = -1;
            if (std::ifstream f(physical_ext_file_); f) {
                int v = -1;
                physical_ext_read_ = (f >> v) && v >= 0 && v <= 3 ? v : -2;
            }
            sr::SetSetting("runtime.physical_ext", std::to_string(physical_ext_read_ >= 0 ? physical_ext_read_ : 1));
        });
        // Every content license bit granted (XamContentGetLicenseMask).
        sr::SetSetting("kernel.license_mask", "4294967295");
        // Map packs (online map downloads) next to the exe, as before.
        sr::SetSetting("kernel.marketplace_content_root", "{app.root}/maps");

        // The window: fullscreen unless a file named "start_windowed" exists.
        // The World Studio editor host is shown inside the Studio window (it
        // becomes a child window there), so it stays windowed: a fullscreen
        // window keeps snapping back over the monitor.
        const bool studio_host = sr::world_studio::EditorHostEnabled();
        sr::SetSetting("ui.title", "Saints Reborn");
        sr::SetSetting("ui.fullscreen", FileExists("start_windowed") || studio_host ? "false" : "true");
        // The game's vertical blanks always come at the video mode's rate (or
        // the frame rate cap's, perf_monitor.cpp): gpu.vsync stays on, as the
        // game's timing expects. V-Sync from the options menu (a file named
        // "vsync" next to the exe) only decides whether each present waits for
        // the display: gpu.xenos.sr_present_vsync (the port's GPU patches to
        // the SDK). Without it, presents wait for the display too.
        sr::SetSetting("gpu.vsync", "true");
        sr::SetSetting("gpu.xenos.sr_present_vsync", FileExists("vsync") ? "true" : "false");
        // Persistent shader / pipeline cache: file "shader_cache.off" = off.
        if (FileExists("shader_cache.off")) sr::SetSetting("gpu.xenos.store_shaders", "false");

        // What this PC has (weak laptops get lighter defaults, see hw_profile.h).
        const sr::HwProfile& hw = sr::GetHwProfile();
        {
            // Two GPUs (hybrid laptop): render on the one with the most VRAM,
            // not simply the first one DXGI lists (usually the integrated one).
            // "gpu_adapter.txt" next to the exe (a DXGI adapter index) overrides.
            int adapter = hw.adapter_count > 1 ? hw.adapter_index : -1;
            if (FILE* af = std::fopen("gpu_adapter.txt", "rb")) {
                int v = -1;
                if (std::fscanf(af, "%d", &v) == 1 && v >= -1 && v < 16) adapter = v;
                std::fclose(af);
            }
            if (adapter >= 0) {
                sr::SetSetting("gpu.d3d12.adapter", std::to_string(adapter));
                gpu_adapter_ = adapter;
            }
        }

        // Keyboard and mouse are handled in kbm.cpp (on top of the controller
        // state of user 0), so the SDK's own key bindings and mouse look are
        // turned off; its keyboard pad stays connected for kbm.cpp to fill.
        // Mouse speed from "mouse_sensitivity.txt" next to the exe (1.0 =
        // default).
        sr::SetSetting("hid.mnk_mode", "true");
        sr::SetSetting("hid.mnk_mouse", "false");
        for (const char* bind : {"a", "b", "x", "y", "left_trigger", "right_trigger",
                                 "left_shoulder", "right_shoulder", "lstick_up",
                                 "lstick_down", "lstick_left", "lstick_right",
                                 "lstick_press", "rstick_up", "rstick_down", "rstick_left",
                                 "rstick_right", "rstick_press", "dpad_up", "dpad_down",
                                 "dpad_left", "dpad_right", "back", "start", "guide"}) {
            sr::SetSetting(std::string("hid.keybind_") + bind, "");
        }
        {
            double sensitivity = 1.0;
            if (FILE* mf = std::fopen("mouse_sensitivity.txt", "rb")) {
                double v = 0;
                if (std::fscanf(mf, "%lf", &v) == 1 && v >= 0.05 && v <= 20.0) sensitivity = v;
                std::fclose(mf);
            }
            sr::SetMouseSensitivity(sensitivity);
        }

        // Xbox Live sign-in: the game's Xbox Live menus (Quick / Custom Match,
        // party, leaderboards) run over Epic Online Services, so the profile
        // counts as signed in whenever online play is installed: the online
        // pack's SaintsRebornOnline.dll (the Epic part of the online layer,
        // fitting this build) and the Epic DLL. The Epic DLL alone is not
        // enough: co-op uses it too, and without the online layer behind them
        // the Live menus would find nothing. A file named "xbox_live" forces
        // it on, "xbox_live.off" forces it off.
        if (FileExists("xbox_live.off")) {
            live_reason_ = nullptr;
        } else if (FileExists("xbox_live")) {
            live_reason_ = "xbox_live";
        } else if (sr::online::OnlinePlayInstalled() &&
                   FileExists("core/WhompaysCoop/eos/EOSSDK-Win64-Shipping.dll")) {
            live_reason_ = "online play installed";
        }
        sr::SetSignedInToLive(live_reason_ != nullptr);
        // Player name (CO-OP tab > Player Name): player_name.txt next to the exe.
        if (FILE* nf = std::fopen("player_name.txt", "rb")) {
            char nb[64] = {};
            const size_t n = std::fread(nb, 1, sizeof(nb) - 1, nf);
            std::fclose(nf);
            std::string name(nb, n);
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' ')) name.pop_back();
            if (!name.empty()) sr::SetSetting("online.player_name", name.substr(0, 15));
        }
        // Game language: language.txt next to the exe (LanguageFromFile).
        language_number_ = LanguageFromFile(language_text_, language_known_);
        if (!language_number_.empty()) sr::SetSetting("kernel.user_language", language_number_);

        {
            // Internal resolution scale (1-3, default 2), read from
            // "res_scale.txt" next to the exe.
            // Without the file: 1x on weak GPUs (less than 3 GB VRAM or
            // integrated), 2x otherwise.
            // 1x on Apple silicon too: measured on an M2 Pro, 2x is GPU-bound at ~40 fps.
            int scale = hw.weak_gpu() || hw.unified_memory ? 1 : 2;
            bool scale_from_file = false;
            if (FILE* rf = std::fopen("res_scale.txt", "rb")) {
                int v = 0;
                if (std::fscanf(rf, "%d", &v) == 1 && v >= 1 && v <= 3) {
                    scale = v;
                    scale_from_file = true;
                }
                std::fclose(rf);
            }
            if (!scale_from_file) sr::SetDefaultResScale(scale);
            sr::SetSetting("gpu.resolution_scale_x", std::to_string(scale));
            sr::SetSetting("gpu.resolution_scale_y", std::to_string(scale));
            res_scale_ = scale;
        }
        // The port hands the GPU every command buffer separately; ending a
        // host GPU submission after each one costs far more than it saves.
        // Submit once per frame instead.
        sr::SetSetting("gpu.d3d12.submit_on_primary_buffer_end", "false");
        // Streaming while driving: keep far more textures resident than the
        // defaults (384/768 MB) instead of deleting and re-creating them,
        // and allocate the GPU copy of guest memory up front rather than
        // mapping it piece by piece (each mapping waits for the GPU).
        // Scaled to the GPU's memory: on a 1-2 GB laptop GPU these limits
        // would push textures out into system RAM over the PCIe bus. The tops
        // are the most the SDK takes, reached with 12-14 GB of video memory.
        {
            const uint64_t budget = hw.gpu_budget_mb();
            texture_soft_mb_ = 2048;
            texture_hard_mb_ = 4096;
            if (budget > 0) {
                texture_soft_mb_ = std::clamp<uint64_t>(budget * 35 / 100, 384, 4096);
                texture_hard_mb_ = std::clamp<uint64_t>(budget * 60 / 100, 768, 8192);
            }
            // Windows backs video memory with the PC's own: on an 8 GB PC with
            // a big card these limits would use up what the PC has.
            if (hw.total_ram_mb > 0 && hw.total_ram_mb <= 9000) {
                texture_soft_mb_ = std::min<uint64_t>(texture_soft_mb_, 768);
                texture_hard_mb_ = std::min<uint64_t>(texture_hard_mb_, 1536);
            }
            sr::SetSetting("gpu.xenos.texture_cache_memory_limit_soft", std::to_string(texture_soft_mb_));
            sr::SetSetting("gpu.xenos.texture_cache_memory_limit_hard", std::to_string(texture_hard_mb_));
        }
        sr::SetSetting("gpu.d3d12.tiled_shared_memory", "false");
        // Anti-aliasing of the finished frame. The 2x draw resolution smooths
        // edges on PCs; on Apple silicon the game draws at 1x (see above), so
        // the GPU's FXAA pass is on there instead. "aa.txt" next to the exe:
        // none, fxaa or fxaa_extreme.
        {
            std::string aa = hw.unified_memory ? "fxaa" : "";
            if (FILE* af = std::fopen("aa.txt", "rb")) {
                char buf[32] = {};
                if (std::fscanf(af, "%31s", buf) == 1) aa = buf;
                std::fclose(af);
            }
            if (aa == "none" || aa == "fxaa" || aa == "fxaa_extreme") {
                sr::SetSetting("gpu.xenos.swap_post_effect", aa);
                anti_aliasing_ = aa;
            }
        }
        // Output volume from "audio_gain.txt" next to the exe (1.0 = as the
        // game mixes it). The stereo fold clamps at full scale, so a mix that
        // runs hot distorts; a gain below 1 leaves headroom.
        if (FILE* gf = std::fopen("audio_gain.txt", "rb")) {
            double v = 0;
            if (std::fscanf(gf, "%lf", &v) == 1 && v >= 0.05 && v <= 2.0) {
                char text[32];
                std::snprintf(text, sizeof(text), "%g", v);  // as the setting writes it back
                sr::SetSetting("apu.gain", text);
                audio_gain_ = v;
            }
            std::fclose(gf);
        }
        // Let the game prepare the next command buffers while the GPU thread
        // executes earlier ones (queue depth 16, 4 on CPUs with fewer than 4
        // cores; each queued buffer carries copies of the command memory it
        // uses). With 4 the game's main thread waited 1.4 ms a frame for a
        // free place (Ryzen 5 2600X, ten districts); 16 gave 13 % more FPS
        // there, 11 % with only 4 of its cores and 9 % on an M2 Pro (a Mac
        // always gets 16: Wine's core count is wrong there).
        // The GPU thread may also run at most 4 ms behind: before that limit,
        // on PCs where it couldn't keep up, it fell a frame or more behind
        // with 8 queued, and the game reused memory the queued work still
        // needed (garbled graphics, then a crash).
        // "gpu_queue.txt" next to the exe sets another depth,
        // "gpu_max_lag.txt" another lag in microseconds (0 = no limit); a file
        // named "sync_gpu" turns queueing off (wait for every buffer).
        {
            int max_lag_us = 4000;
            if (FILE* lf = std::fopen("gpu_max_lag.txt", "rb")) {
                int v = 0;
                if (std::fscanf(lf, "%d", &v) == 1 && v >= 0 && v <= 1000000) max_lag_us = v;
                std::fclose(lf);
            }
            int depth = sr::WineOnMac() || sr::GetHwProfile().physical_cores >= 4 ? 16 : 4;
            if (FILE* qf = std::fopen("gpu_queue.txt", "rb")) {
                int v = 0;
                if (std::fscanf(qf, "%d", &v) == 1 && v >= 0 && v <= 64) depth = v;
                std::fclose(qf);
            }
            if (FileExists("sync_gpu")) depth = 0;
            sr::SetSetting("gpu.xenos.sr_async_max_lag_us", std::to_string(max_lag_us));
            sr::SetSetting("gpu.xenos.sr_async_depth", std::to_string(depth));
            gpu_queue_depth_ = depth;
            gpu_max_lag_us_ = max_lag_us;
        }

#ifdef _WIN32
        // Test aid: a file named "test_high_base" next to the exe takes the
        // usual guest memory address first, so the game runs with its
        // memory mapped higher, as on PCs where that range is in use.
        if (FileExists("test_high_base")) {
            high_base_taken_ = VirtualAlloc(reinterpret_cast<void*>(0x100000000ull), 0x10000, MEM_RESERVE,
                                            PAGE_NOACCESS) != nullptr;
        }
#endif
        return rex::Ok();
    }

    // The window is open and the systems run; the game is not loaded yet.
    rex::Result<void> OnInit() override {
        const auto root = sr::AppRoot();
        const std::string game_root = sr::GetSetting("title.game_root");
        const std::filesystem::path game_dir = rex::string::to_path(game_root);
        REXLOG_INFO("Saints Row starting");
        REXLOG_INFO("  Game directory: {}", game_root);
        // The frame rate cap (fps_cap.txt in app.root): read here, not in
        // OnConfigure, where an app.root from the command line or the config
        // file is not known yet.
        sr::LoadFpsCap();
        // The memory is set up: runtime.physical_ext no longer changes.
        physical_ext_watch_.Reset();
        LogPhysicalExt();
        // An updated v0.10 install: its saves, profile and achievements are in
        // the game folder; v0.15 reads them from app.user_root.
        sr::MigrateV010UserData(game_dir, REX_PATHS().user_root.Get());
        if (sr_fma_use_crt) REXLOG_INFO("fma: C runtime fma for every call (fma_crt)");
        if (FileExists("crt_fma_soft")) REXLOG_INFO("fma: C runtime FMA3 path off (crt_fma_soft)");
        {
            const sr::HwProfile& hw = sr::GetHwProfile();
            REXLOG_INFO("Hardware: CPU {} cores / {} threads, RAM {} MB | GPU '{}' (vendor {:04X}), {} MB VRAM, "
                        "{} MB shared{} | {} Direct3D 12 adapter(s)",
                        hw.physical_cores, hw.logical_cpus, hw.total_ram_mb, hw.adapter_name, hw.vendor_id,
                        hw.dedicated_vram_mb, hw.shared_mem_mb,
                        hw.integrated ? " (integrated)" : hw.unified_memory ? " (unified)" : "",
                        hw.adapter_count);
            if (gpu_adapter_ >= 0) REXLOG_INFO("GPU adapter {} chosen", gpu_adapter_);
        }
        REXLOG_INFO("Xbox Live sign-in: {}", live_reason_ ? std::string("on (") + live_reason_ + ")"
                                                          : std::string("off (no online play files, or xbox_live.off)"));
        if (!sr::PlayerName().empty()) REXLOG_INFO("Player name: {}", sr::PlayerName());
        {
            const std::string language = sr::GetSetting("kernel.user_language");
            // 0 = the PC's language; a number the game has no strings for is English.
            std::string prefix = LanguagePrefix(language);
            if (language == "0") prefix = "the PC's language";
            else if (prefix.empty()) prefix = "US";
            if (language_number_.empty()) {
                REXLOG_INFO("Language: {} (kernel.user_language {}, no language.txt)", prefix, language);
            } else if (language != language_number_) {
                REXLOG_INFO("Language: {} (kernel.user_language {} from the config file or command line; language.txt "
                            "\"{}\" not used)", prefix, language, language_text_);
            } else if (language_known_) {
                REXLOG_INFO("Language: {} (language.txt \"{}\")", prefix, language_text_);
            } else {
                REXLOG_INFO("Language: US (language.txt \"{}\" is not en, de, fr, es or it)", language_text_);
            }
        }
        REXLOG_INFO("Texture cache limits: {} / {} MB", texture_soft_mb_, texture_hard_mb_);
        REXLOG_INFO("Draw resolution scale: {}x", res_scale_);
#if SR_GPU_DIRECT_SUBMIT
        REXLOG_INFO("GPU command queue depth: {}, max lag {} us", gpu_queue_depth_, gpu_max_lag_us_);
#else
        REXLOG_INFO("GPU: the SDK executes the game's ring buffer (SR_GPU_DIRECT_SUBMIT off)");
#endif
        if (!anti_aliasing_.empty()) REXLOG_INFO("Anti-aliasing: {}", anti_aliasing_);
        if (audio_gain_ > 0) REXLOG_INFO("Audio output gain: {:.2f} (audio_gain.txt)", audio_gain_);
        if (g_wine_directsound) {
            if (g_wine_sdl_loaded_early) REXLOG_WARN("Audio: SDL3.dll was loaded before main(); DirectSound may not apply");
            else REXLOG_INFO("Audio: running under Wine on macOS, using DirectSound output");
        }
        if (FileExists("test_high_base"))
            REXLOG_INFO("test_high_base: usual guest memory address {}", high_base_taken_ ? "taken" : "was already in use");
#ifdef _WIN32
        // 1 ms Windows timer resolution: the SDK sets it at startup. File
        // "timer_resolution_default" = the Windows default again.
        if (FileExists("timer_resolution_default")) {
            timeEndPeriod(1);
            REXLOG_INFO("Timer resolution: Windows default (timer_resolution_default)");
        }
#endif
        sr::StartPerfMonitor();
        sr::StartProfiler();

        // Whompay's Mod Loader: file replacements must be in place before the
        // game opens anything; they go over game: when the game is loaded.
        {
            const std::vector<std::filesystem::path> folders = wml::Initialize(root, game_dir);
            std::vector<rex::filesystem::MountSource> overlays;
            for (const auto& folder : folders) overlays.push_back({folder, nullptr});
            // What is laid over the game files, top first, for the keyboard
            // prompts (glyphs.cpp follows textures a mod changed): a
            // title.game_vfs_overlay folder sits above the mods' folders.
            std::vector<std::filesystem::path> mounted;
            std::error_code ec;
            if (const auto top = GetTitleRuntime().GetTitlePaths().game_vfs_overlay.Get();
                !top.empty() && std::filesystem::is_directory(top, ec))
                mounted.push_back(top);
            if (!overlays.empty()) {
                if (auto set = GetTitleRuntime().SetVFSOverlays(std::move(overlays)); !set) {
                    REXLOG_ERROR("Mod files could not be laid over the game files: {}", set.error().GetDescription());
                } else {
                    mounted.insert(mounted.end(), folders.begin(), folders.end());
                }
            }
            wml::SetGameFileOverlays(std::move(mounted));
        }

        // The hidden arrow: the mouse moves the camera (kbm.cpp). The World
        // Studio editor host keeps it.
        if (!sr::world_studio::EditorHostEnabled()) GetInput().SetPointerMode(rex::PointerMode::kHidden);
        // Windowed mode: the arrow shows while kbm.cpp has let it go.
        sr::SetCursorReleaseListener([this](bool released) {
            GetUI().PostTask([this, released]() {
                GetInput().SetPointerMode(released || !GetUI().IsFocused() ? rex::PointerMode::kFree
                                                                           : rex::PointerMode::kHidden);
            });
        });

        ui_listener_ = GetUI().AddEventListener(*this);
        if (!fps_overlay_.Initialize(GetUI())) {
            REXLOG_WARN("Frame rate counter unavailable");
        } else {
            // Text from native mods is drawn by the same overlay. The
            // listeners are called on game threads.
            wml::SetOverlayTextListener([this](bool shown) {
                GetUI().PostTask([this, shown]() { fps_overlay_.SetModTextVisible(shown); });
            });
            // Photo mode's panel is drawn in the mod text window: up while photo mode is on.
            sr::photo::SetPanelListener([this](bool on) {
                GetUI().PostTask([this, on]() { fps_overlay_.SetModTextVisible(on || !wml::OverlayText().empty()); });
            });
            wml::SetOverlayBeamsListener([this](bool shown) {
                GetUI().PostTask([this, shown]() { fps_overlay_.SetBeamsVisible(shown); });
            });
            // FPS counter from the options menu: a file named "show_fps".
            if (FileExists("show_fps") && !fps_overlay_.IsVisible()) fps_overlay_.Toggle();
            fps_shown_ = fps_overlay_.IsVisible();
            if (sr::world_studio::EditorHostEnabled()) fps_overlay_.SetStudioGizmoVisible(true);
        }
        // PC settings rows in the game's options menu (options_menu.cpp).
        sr::OptionsHost host;
        host.is_fullscreen = [] { return sr::GetSetting("ui.fullscreen") == "true"; };
        host.set_fullscreen = [](bool fs) { sr::SetSetting("ui.fullscreen", fs ? "true" : "false"); };
        host.fps_counter_shown = [this]() { return fps_shown_.load(); };
        host.set_fps_counter = [this](bool on) {
            GetUI().PostTask([this, on]() {
                if (fps_overlay_.IsVisible() != on) fps_overlay_.Toggle();
                fps_shown_ = fps_overlay_.IsVisible();
            });
        };
        // Main menu QUIT GAME (sr::RequestQuit): the same path as the
        // window's X button (the shutdown in OnStop).
        host.close_window = [this]() { RequestShutdown(); };
        sr::SetOptionsHost(std::move(host));
        sr::ReportPortSettings();
        return rex::Ok();
    }

    // The game is loaded (guest memory mapped, executable in place) and its
    // threads have not started yet.
    rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
        uint8_t* membase = title.GetMembase().GetBase();

        // Render without the Xbox 360's 2x MSAA. With MSAA the frame doesn't
        // fit the console's 10 MB of EDRAM, so the game draws everything twice
        // (predicated tiling: one pass per screen tile), which doubles the
        // graphics work here. The game's own "no_aa" tiling scenario draws the
        // frame once; the PC build's higher internal resolution smooths edges
        // instead. [0x827D7834] is the scenario index (r_set_tiling_scenario:
        // 0 = no_aa, 1 = 2x_aa, the default). A file named "keep_msaa" next to
        // the exe keeps the original.
        if (FileExists("keep_msaa")) {
            REXLOG_INFO("Tiling scenario: 2x_aa (keep_msaa)");
        } else {
            const uint32_t zero = 0;
            std::memcpy(membase + 0x827D7834u, &zero, 4);
            REXLOG_INFO("Tiling scenario: no_aa");
        }
        sr::ApplyStartupGraphics(sr::GetHwProfile().weak_gpu());

#ifdef _WIN32
        // Commit the zero region before installing the handler, so near-null
        // reads never fault in the first place. Installed last, after the
        // SDK's handler.
        g_guest_base = reinterpret_cast<uint64_t>(membase);
        InitNullZeroRegion(membase);
        InitNullObjectPage(membase);
        g_main_thread_id = GetCurrentThreadId();
        if (!null_page_handler_) null_page_handler_ = AddVectoredExceptionHandler(0, NullPageHandler);
#endif
        // Code and script mods start once the executable is in memory.
        wml::Start(membase);
        // Picture (the GPU's Modern Look pass, as mods use with set_look). On
        // Apple silicon the game draws at 1x with FXAA, so a little sharpening
        // and contrast are on by default there. "look.txt" next to the exe sets
        // the 14 values (see wml.h set_look), "off" = none.
        {
            std::vector<float> look;
            if (sr::GetHwProfile().unified_memory) {
                look = {0.5f, 0.0f, 0.7f, 0.0f, 1.04f, 1.0f, 0.12f, 0.15f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 8.0f};
            }
            if (FILE* lf = std::fopen("look.txt", "rb")) {
                char word[16] = {};
                if (std::fscanf(lf, "%15s", word) == 1 && std::strcmp(word, "off") == 0) {
                    look.clear();
                } else {
                    std::rewind(lf);
                    std::vector<float> values;
                    float v = 0.0f;
                    while (values.size() < 14 && std::fscanf(lf, "%f", &v) == 1) values.push_back(v);
                    if (values.size() >= 13) look = values;
                }
                std::fclose(lf);
            }
            if (!look.empty()) {
                wml::SetLook(look.data(), int(look.size()));
                REXLOG_INFO("Picture: sharpen {:.2f} contrast {:.2f} vibrance {:.2f}", look[0], look[4], look[6]);
            }
        }
        // Online fair play: modded or not, cheat-tool watch, online notices.
        sr::StartOnlineIntegrity(sr::AppRoot());
        // Discord status ("Playing Saints Reborn", what and how long).
        sr::StartDiscordPresence(sr::AppRoot(), membase);
        return rex::Ok();
    }

    // A start step failed (the window, the graphics driver, the game files,
    // default.xex, the game's main thread), and the SDK closes the game. It
    // used to close without a word, the reason only in the log (#91, #95).
    // Logs "Start failed: <reason>" (the mod loader looks for it) and tells
    // the player what failed, the game folder where it matters and where the
    // log is.
    void ReportError(std::string_view message) override {
        bool game_files = false;
        const std::string reason = StartFailureReason(message, game_files);
        REXLOG_ERROR("Start failed: {} ({})", reason, message);
        // Folders as Windows shows them (C:\Games\...\game, not .../x/../game).
        const auto shown = [](std::filesystem::path path) {
            return rex::string::PathToUTF8(path.lexically_normal().make_preferred());
        };
        std::string text = reason + "\n\n(" + std::string(message) + ")";
        if (game_files) text += "\n\nGame folder: " + shown(rex::string::to_path(sr::GetSetting("title.game_root")));
        const std::filesystem::path logs = log_root.Get();
        text += "\n\nThe log has the details (the newest saintsrow_sdk file):\n" +
                (logs.empty() ? std::string("the logs folder next to saintsrow.exe") : shown(logs));
        if (rex::ui::IUISystem* ui = FindUI(); ui && ui->HasWindow()) {
            ui->ShowMessage(rex::MessageType::kError, "Saints Reborn could not start", text);
        } else if (!IsHeadlessRequested()) {
#ifdef _WIN32
            // No window yet: a native box headed with the game's name (the
            // SDK's own is headed "ReXGlue").
            std::wstring wide(text.size(), L'\0');
            wide.resize(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), wide.data(), int(wide.size())));
            MessageBoxW(nullptr, wide.c_str(), L"Saints Reborn could not start",
                        MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
#else
            rex::ShowMessageBox(rex::MessageType::kError, "Saints Reborn could not start.\n\n" + text);
#endif
        }
    }

    // The game ended on its own: close, as the console would go back to the
    // dashboard (no restart prompt).
    void OnTitleExit(rex::kernel::TitleExitReason reason) override {
        REXLOG_INFO("Execution complete ({})", rex::kernel::GetTitleExitReasonName(reason));
        RequestShutdown();
    }

    void OnStop() override {
        REXLOG_INFO("Shutting down...");
#ifdef SR_PGO_GEN
        __llvm_profile_write_file();
        REXLOG_INFO("PGO: profile written");
#endif
        // Shutdown watchdog: closing waits for the game's threads to end;
        // when a game or mod thread is stuck in a wait it never does, and the
        // process lived on in the background without a window. After 5 s the
        // process is ended for good.
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            REXLOG_WARN("Shutdown still not finished after 5 s - ending the process");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            TerminateProcess(GetCurrentProcess(), 0);
        }).detach();
        // These two threads read guest memory, which TitleApp::OnStop frees.
        // One more read after that was a crash report in the log on quitting.
        sr::StopGlyphs();
        sr::StopDiscordPresence();
        // Guest threads stop first; mod threads may still call the listeners,
        // which are cleared under their locks (a call in progress finishes
        // first) before the UI goes away.
        TitleApp::OnStop();
        wml::SetOverlayTextListener(nullptr);
        wml::SetOverlayBeamsListener(nullptr);
        sr::photo::SetPanelListener(nullptr);
        sr::SetCursorReleaseListener(nullptr);
#ifdef _WIN32
        if (null_page_handler_) {
            RemoveVectoredExceptionHandler(null_page_handler_);
            null_page_handler_ = nullptr;
        }
#endif
    }

    void OnShutdown() override {
        sr::StopPerfMonitor();
        sr::StopProfiler();
        fps_overlay_.Shutdown();
        ui_listener_.Reset();
    }

    // UI events (the window) and input events (keys, mouse) on the UI thread.
    void OnUIEvent(const rex::ui::UIEvent& event) override {
        // The arrow is hidden while the game has focus (the mouse moves the
        // camera), unless it was let go in windowed mode (kbm.cpp), and shows
        // again when the window loses it.
        if (event.GetType() == rex::ui::UIEvent::Type::kFocus && !sr::world_studio::EditorHostEnabled()) {
            GetInput().SetPointerMode(GetUI().IsFocused() && !sr::CursorReleased() ? rex::PointerMode::kHidden
                                                                                    : rex::PointerMode::kFree);
        }
    }

    // F11 toggles between fullscreen and windowed, F1 shows the frame rate,
    // F10 cycles the frame rate cap (30/60/90/120/144/off). On a Mac keyboard the
    // function keys need fn, so under Wine there the same things are also on
    // Option+Return, ` and P (not while typing in the chat or a co-op box).
    void OnInputEvent(rex::InputEvent& event) override {
        if (event.type == rex::InputEvent::Type::kWheel) {
            sr::AddMouseWheel(event.scroll_y > 0 ? 1 : event.scroll_y < 0 ? -1 : 0);
            sr::world_studio::AddMouseWheel(event.scroll_y);
            return;
        }
        if (event.type != rex::InputEvent::Type::kKeyDown || event.repeat) return;
        const bool mac = sr::WineOnMac();
        const bool mac_letters = mac && !sr::ChatTyping() && !sr::CoopDialogOpen();
        if (event.key == rex::VirtualKey::kF11 ||
            (mac && event.key == rex::VirtualKey::kReturn &&
             rex::HasFlags(event.modifiers, rex::KeyModifiers::kAlt))) {
            const bool fullscreen = sr::GetSetting("ui.fullscreen") == "true";
            sr::SetSetting("ui.fullscreen", fullscreen ? "false" : "true");
            event.handled = true;
        } else if (event.key == rex::VirtualKey::kF1 || (mac_letters && event.key == rex::VirtualKey::kOem3)) {
            fps_overlay_.Toggle();
            fps_shown_ = fps_overlay_.IsVisible();
            event.handled = true;
        } else if (event.key == rex::VirtualKey::kF10 || (mac_letters && event.key == rex::VirtualKey::kP)) {
            fps_overlay_.ShowNotice(sr::CycleFpsCap());
            event.handled = true;
        }
    }

private:
    // The mode the memory was set up with, and where it came from.
    void LogPhysicalExt() const {
        const std::string mode = sr::GetSetting("runtime.physical_ext");
        const std::string file = rex::string::PathToUTF8(physical_ext_file_);
        std::string from;
        auto setting = REX_SETTINGS().Find("runtime.physical_ext");
        const rex::SettingLayer layer = setting ? (*setting)->GetLayer() : rex::SettingLayer::kTitle;
        if (layer == rex::SettingLayer::kCommandLine) from = "the command line";
        else if (layer == rex::SettingLayer::kFile) from = "the config file";
        else if (layer == rex::SettingLayer::kEnvironment) from = "the environment";
        else if (physical_ext_read_ >= 0) from = file;
        else if (physical_ext_read_ == -2) from = "the default; " + file + " does not hold 0-3";
        else from = "the default, no " + file;
        REXLOG_INFO("Second physical block (runtime.physical_ext): mode {}, from {}", mode, from);
    }

    rex::ScopeGuard ui_listener_;
    rex::ScopeGuard physical_ext_watch_;
    std::filesystem::path physical_ext_file_;
    int physical_ext_read_ = -1;  // the file's mode, -1 no file, -2 not 0-3
    sr::FpsOverlay fps_overlay_;
    std::atomic<bool> fps_shown_{false};
    // Startup values logged once the log file is open (OnInit).
    int gpu_adapter_ = -1;
    const char* live_reason_ = nullptr;
    std::string language_number_, language_text_;  // from language.txt ("" = no file)
    bool language_known_ = false;
    int res_scale_ = 1;
    int gpu_queue_depth_ = 0, gpu_max_lag_us_ = 0;
    std::string anti_aliasing_;  // empty = the SDK's default (none)
    double audio_gain_ = 0;      // 0 = no audio_gain.txt
    uint64_t texture_soft_mb_ = 0, texture_hard_mb_ = 0;
    bool high_base_taken_ = false;
#ifdef _WIN32
    void* null_page_handler_ = nullptr;
#endif
};

REX_TITLE_APP(SaintsRowApp)
