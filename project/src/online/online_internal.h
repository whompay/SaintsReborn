// Saints Reborn online layer: what its files share (not for the rest of the
// project; see online.h).
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include <rex/kernel/title_runtime.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/ppc/context.h>
#include <rex/types.h>

#include "eos_lan.h"
#include "online.h"

namespace sr::online {

// Guest memory (big-endian values).
inline uint8_t* Guest(uint32_t address) {
  return REX_RUNTIME()->GetMembase().TranslateVirtual<uint8_t*>(address);
}
inline uint16_t Load16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
inline uint32_t Load32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
inline uint64_t Load64(const uint8_t* p) { return uint64_t(Load32(p)) << 32 | Load32(p + 4); }
inline void Store16(uint8_t* p, uint16_t v) {
  p[0] = uint8_t(v >> 8);
  p[1] = uint8_t(v);
}
inline void Store32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}
inline void Store64(uint8_t* p, uint64_t v) {
  Store32(p, uint32_t(v >> 32));
  Store32(p + 4, uint32_t(v));
}
inline uint32_t Read32(uint32_t address) { return Load32(Guest(address)); }
inline uint64_t Read64(uint32_t address) { return Load64(Guest(address)); }
inline void Write32(uint32_t address, uint32_t v) { Store32(Guest(address), v); }
inline void Write64(uint32_t address, uint64_t v) { Store64(Guest(address), v); }

// The SDK's own body of an XAM export that this layer replaces (the forwarder
// rexkernel exports under the same name), for exports that only add to it.
using ExportFn = void (*)(PPCContext& ctx, uint8_t* base);
ExportFn SdkExport(const char* name);

// Calls an SDK export with the given arguments in r3.. on a copy of the
// calling title thread's context; returns r3.
uint64_t CallSdkExport(ExportFn fn, std::initializer_list<uint64_t> args);

// Sets the calling title thread's last error.
void SetLastError(uint32_t error);

// Completes an overlapped XAM request the way the SDK does (result, event).
// Returns X_ERROR_IO_PENDING.
uint32_t CompleteOverlapped(uint32_t overlapped_ptr, uint32_t result);

// Live layer (xgi_live.cpp, xlivebase_live.cpp): answers XGI (0xFB) and
// XLiveBase (0xFC) messages. Returns false to leave a message to the SDK.
bool LiveMessage(uint32_t app, uint32_t message, uint32_t buffer_ptr, uint32_t buffer_length, uint32_t& result);
int LiveSessionPublic(const uint8_t kid[8]);  // 1 public, 0 Private Party, -1 no advert
void LiveFillSessionInfo(uint8_t* info);       // xam_net_online.cpp

// The SDK profile's own XUID (xam_user_online.cpp).
uint64_t ProfileXuid();

// Leaderboards (xam_user_online.cpp).
uint32_t LiveStatsRead(uint32_t num_xuids, uint32_t xuids_ptr, uint32_t num_specs, uint32_t specs_ptr,
                       uint32_t results_size, uint32_t results_ptr);
void LiveSkillRefresh(int delay_ms);  // this player's TrueSkill, in the background
void LiveStatsWrite(uint32_t session_obj, uint64_t xuid, uint32_t num_views, uint32_t views_ptr,
                    uint32_t session_flags, int others, bool ranked, int skill_board,
                    uint64_t session_id);

// Enumerators served by this layer (stats, friends): a handle XamEnumerate
// fills from Fill (returns X_ERROR_NO_MORE_FILES when done).
class LiveEnumerator {
 public:
  virtual ~LiveEnumerator() = default;
  virtual uint32_t ItemSize() const = 0;
  virtual uint32_t Fill(uint32_t buffer_ptr, uint32_t buffer_size, uint32_t& written) = 0;
};
// Returns the handle, 0 on failure.
uint32_t AddEnumerator(std::unique_ptr<LiveEnumerator> enumerator);

// Network (lan.cpp).
std::vector<uint32_t> LocalIPv4s();
std::vector<uint32_t> LanBroadcasts();
void InstallNetHooks();

}  // namespace sr::online
