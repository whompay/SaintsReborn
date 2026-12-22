// EOS virtual LAN: the Epic part of the online layer. eos_lan.cpp in
// SaintsRebornOnline.dll (built with the Epic SDK, shipped in the online
// pack); in the exe these forward to that DLL, or do nothing without it
// (eos_lan_loader.cpp). Standard C++ only: the DLL is built without the SDK.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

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
