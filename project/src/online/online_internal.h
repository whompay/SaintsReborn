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
void LiveStatsWrite(uint32_t session_obj, uint64_t xuid, uint32_t num_views, uint32_t views_ptr,
                    uint32_t session_flags, int others, bool ranked);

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

// EOS virtual LAN (eos_lan.cpp, or eos_lan_off.cpp without the Epic SDK).
namespace sr::eoslan {

struct LiveAdvertEntry {
  std::string text;
  bool modded = false;  // the member's own SRMOD (only "modded ..." counts; missing = older game = allowed)
  std::string name;
};

// Everyone else on the virtual LAN, for the game's friends list (INVITE tab).
struct OnlinePlayer {
  uint64_t xuid = 0;  // made from the Epic ProductUserId (XuidForPuid)
  std::string puid, name, where;
  bool modded = false;
  bool in_session = false;  // hosting or in a Live lobby (invites can go to them... and they can be joined)
  uint8_t session_id[8] = {};
  bool online = true;   // FriendsList: false = a friend who isn't playing now
  bool mutual = false;  // FriendsList: friends (both added each other)
};

bool Start();
void Activate(const char* why);
bool Enabled();
uint32_t VirtualIp();
bool IsVirtual(uint32_t ip);
uint16_t HelperPort();
void Send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, const uint8_t* data, size_t len);
void SetLiveAdvert(const std::string& text);
std::vector<LiveAdvertEntry> LiveAdverts(uint32_t wait_ms);
bool LiveReady();
std::string SessionHostWhere(const uint8_t kid[8], std::string& host_puid);
bool JoinAdvertisedSession(const std::string& session_hex, const std::string& name);
uint64_t XuidForPuid(const std::string& puid);
void SetQosData(const uint8_t kid[8], const uint8_t* data, size_t n);
bool QosData(const uint8_t kid[8], std::vector<uint8_t>& out);
std::vector<OnlinePlayer> FriendsList();
std::vector<OnlinePlayer> OnlinePlayers();
void SetSessionHost(const uint8_t* info, bool is_host);
bool CheckHostMap(uint16_t id, bool found);
void SetInviteSession(const uint8_t* info);
int SendInvites(const std::vector<uint64_t>& xuids);
bool AcceptPendingInvite();
bool AcceptedInvite(uint64_t& inviter_xuid, uint8_t info[60]);
void SetPrivateSession(bool on);

}  // namespace sr::eoslan
