// The game's side of SaintsRebornOnline.dll (online_dll.h), the Epic part of
// the online layer (eos_lan.cpp). The DLL is built only with the Epic Online
// Services SDK and comes with the online pack; a player's own exe is built
// without the Epic SDK. When the DLL is next to the exe and has this
// interface version, sr::eoslan and the exports below go to it. Without it
// online play over Epic (Live lobbies, PLAYERS list, invites, chat) is off,
// these do nothing, and System Link still works on a real LAN / VPN
// (lan.cpp).
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "online_dll.h"
#include "online_internal.h"

namespace sr::online {

namespace {

// What the DLL uses in the game (SrOnlineHost).
void Put(const std::string& s, SrOnlinePut put, void* to) { put(to, s.data(), s.size()); }
void HostLog(int level, const char* text) {
  switch (level) {
    case 1:
      ONLINE_WARN("{}", text);
      break;
    case 2:
      ONLINE_ERROR("{}", text);
      break;
    case 3:
      ONLINE_DEBUG("{}", text);
      break;
    default:
      ONLINE_INFO("{}", text);
      break;
  }
}
void HostNotice(const char* text) { Notice(text); }
void HostGetValue(const char* name, SrOnlinePut put, void* to) { Put(GetValue(name), put, to); }
void HostSetValue(const char* name, const char* value) { SetValue(name, value); }
void HostTakeValue(const char* name, const char* cleared, SrOnlinePut put, void* to) {
  Put(TakeValue(name, cleared), put, to);
}
void HostPlayerName(SrOnlinePut put, void* to) { Put(PlayerName(), put, to); }
int HostModded() { return Modded() ? 1 : 0; }
void HostModdedReason(SrOnlinePut put, void* to) { Put(ModdedReason(), put, to); }
void HostSafeName(const char* wanted, SrOnlinePut put, void* to) { Put(SafeName(wanted), put, to); }
int HostIsReservedName(const char* name) { return IsReservedName(name) ? 1 : 0; }
void HostOwnerProof(const char* puid, SrOnlinePut put, void* to) { Put(OwnerProof(puid), put, to); }
int HostVerifyOwnerProof(const char* puid, const char* hex) { return VerifyOwnerProof(puid, hex) ? 1 : 0; }

const SrOnlineHost host = {
    .version = SR_ONLINE_VERSION,
    .log = HostLog,
    .notice = HostNotice,
    .get_value = HostGetValue,
    .set_value = HostSetValue,
    .take_value = HostTakeValue,
    .player_name = HostPlayerName,
    .modded = HostModded,
    .modded_reason = HostModdedReason,
    .safe_name = HostSafeName,
    .is_reserved_name = HostIsReservedName,
    .broadcast_notification = BroadcastNotification,
    .owner_proof = HostOwnerProof,
    .verify_owner_proof = HostVerifyOwnerProof,
    .host_port = HostPort,
};

const SrOnlineFuncs* Load() {
  wchar_t exe[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring path(exe, n);
  path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"" SR_ONLINE_DLL;
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    ONLINE_INFO("Online: no {} (online pack) next to the exe: online play over Epic is off", SR_ONLINE_DLL);
    return nullptr;
  }
  HMODULE dll = LoadLibraryW(path.c_str());
  if (!dll) {
    ONLINE_WARN("Online: {} could not be loaded (error {}): online play over Epic is off", SR_ONLINE_DLL,
                GetLastError());
    return nullptr;
  }
  const auto open = reinterpret_cast<SrOnlineOpenFn>(GetProcAddress(dll, SR_ONLINE_OPEN));
  const SrOnlineFuncs* funcs = open ? open(SR_ONLINE_VERSION, &host) : nullptr;
  if (!funcs || funcs->version != SR_ONLINE_VERSION) {
    ONLINE_WARN("Online: {} is for another version of the game: online play over Epic is off until the "
                "matching online pack is installed", SR_ONLINE_DLL);
    FreeLibrary(dll);
    return nullptr;
  }
  ONLINE_INFO("Online: {} loaded (online play over Epic)", SR_ONLINE_DLL);
  return funcs;
}

}  // namespace

// Loaded the first time the game asks (main.cpp, for the Xbox Live sign-in).
const SrOnlineFuncs* OnlineDll() {
  static const SrOnlineFuncs* funcs = Load();
  return funcs;
}

bool OnlinePlayInstalled() { return OnlineDll() != nullptr; }

}  // namespace sr::online

namespace sr::eoslan {

using online::OnlineDll;

namespace {
void PutString(void* to, const char* data, size_t size) { static_cast<std::string*>(to)->assign(data, size); }
void PutPlayer(void* to, const SrOnlinePlayer* p) {
  OnlinePlayer o;
  o.xuid = p->xuid;
  o.puid = p->puid ? p->puid : "";
  o.name = p->name ? p->name : "";
  o.where = p->where ? p->where : "";
  o.modded = p->modded != 0;
  o.in_session = p->in_session != 0;
  std::memcpy(o.session_id, p->session_id, sizeof(o.session_id));
  o.online = p->online != 0;
  o.mutual = p->mutual != 0;
  static_cast<std::vector<OnlinePlayer>*>(to)->push_back(std::move(o));
}
}  // namespace

bool Start() { return OnlineDll() && OnlineDll()->start(); }
void Activate(const char* why) {
  if (OnlineDll()) OnlineDll()->activate(why);
}
bool Enabled() { return OnlineDll() && OnlineDll()->enabled(); }
uint32_t VirtualIp() { return OnlineDll() ? OnlineDll()->virtual_ip() : 0; }
bool IsVirtual(uint32_t ip) {
  if (OnlineDll()) return OnlineDll()->is_virtual(ip) != 0;
  return (ip >> 16) == ((10u << 8) | 77u) || ip == 0xFFFFFFFFu;
}
uint16_t HelperPort() { return OnlineDll() ? OnlineDll()->helper_port() : 0; }
void Send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, const uint8_t* data, size_t len) {
  if (OnlineDll()) OnlineDll()->send(dst_ip, dst_port, src_port, data, len);
}
void SetLiveAdvert(const std::string& text) {
  if (OnlineDll()) OnlineDll()->set_live_advert(text.c_str());
}
std::vector<LiveAdvertEntry> LiveAdverts(uint32_t wait_ms) {
  std::vector<LiveAdvertEntry> out;
  if (OnlineDll()) {
    OnlineDll()->live_adverts(
        wait_ms,
        [](void* to, const char* text, int modded, const char* name) {
          static_cast<std::vector<LiveAdvertEntry>*>(to)->push_back(
              LiveAdvertEntry{text ? text : "", modded != 0, name ? name : ""});
        },
        &out);
  }
  return out;
}
bool LiveReady() { return OnlineDll() && OnlineDll()->live_ready(); }
std::string SessionHostWhere(const uint8_t kid[8], std::string& host_puid) {
  host_puid.clear();
  std::string where;
  if (OnlineDll()) OnlineDll()->session_host_where(kid, PutString, &where, PutString, &host_puid);
  return where;
}
bool JoinAdvertisedSession(const std::string& session_hex, const std::string& name) {
  return OnlineDll() && OnlineDll()->join_advertised_session(session_hex.c_str(), name.c_str());
}
uint64_t XuidForPuid(const std::string& puid) { return OnlineDll() ? OnlineDll()->xuid_for_puid(puid.c_str()) : 0; }
void SetQosData(const uint8_t kid[8], const uint8_t* data, size_t n) {
  if (OnlineDll()) OnlineDll()->set_qos_data(kid, data, n);
}
bool QosData(const uint8_t kid[8], std::vector<uint8_t>& out) {
  if (!OnlineDll()) return false;
  std::string data;
  if (!OnlineDll()->qos_data(kid, PutString, &data)) return false;
  out.assign(data.begin(), data.end());
  return true;
}
std::vector<OnlinePlayer> FriendsList() {
  std::vector<OnlinePlayer> out;
  if (OnlineDll()) OnlineDll()->friends_list(PutPlayer, &out);
  return out;
}
std::vector<OnlinePlayer> OnlinePlayers() {
  std::vector<OnlinePlayer> out;
  if (OnlineDll()) OnlineDll()->online_players(PutPlayer, &out);
  return out;
}
void SetSessionHost(const uint8_t* info, bool is_host) {
  if (OnlineDll()) OnlineDll()->set_session_host(info, is_host ? 1 : 0);
}
bool CheckHostMap(uint16_t id, bool found) {
  return OnlineDll() ? OnlineDll()->check_host_map(id, found ? 1 : 0) != 0 : found;
}
void SetInviteSession(const uint8_t* info) {
  if (OnlineDll()) OnlineDll()->set_invite_session(info);
}
int SendInvites(const std::vector<uint64_t>& xuids) {
  return OnlineDll() ? OnlineDll()->send_invites(xuids.data(), xuids.size()) : -1;
}
bool AcceptPendingInvite() { return OnlineDll() && OnlineDll()->accept_pending_invite(); }
bool AcceptedInvite(uint64_t& inviter_xuid, uint8_t info[60]) {
  return OnlineDll() && OnlineDll()->accepted_invite(&inviter_xuid, info);
}
void SetPrivateSession(bool on) {
  if (OnlineDll()) OnlineDll()->set_private_session(on ? 1 : 0);
}

}  // namespace sr::eoslan

// The online layer's C exports, looked up in the exe with GetModuleHandle(nullptr):
// the co-op DLL (eos_link.h: SrEosLend / SrEosReturn), the built-in mods
// (core\Zombies: SrMod*) and the exe's own UI (chat.cpp, online_players.cpp,
// friends_ui.cpp, gangs_bridge.cpp). What they do is described in eos_lan.cpp.
#define SR_EXPORT extern "C" __declspec(dllexport)
using sr::online::OnlineDll;

SR_EXPORT int SrEosLend(int timeout_ms) { return OnlineDll() ? OnlineDll()->eos_lend(timeout_ms) : 1; }
SR_EXPORT void SrEosReturn() {
  if (OnlineDll()) OnlineDll()->eos_return();
}
// 1 when online play over Epic is not available in this game (no
// SaintsRebornOnline.dll): the PLAYERS row then says so instead of
// "CONNECTING...".
SR_EXPORT int SrEosStub() { return OnlineDll() ? 0 : 1; }
// The host's lobby settings named multiplayer map `id`; found = this game
// has a map with that id. Returns 0 when this game must not use it
// (eos_lan.cpp CheckHostMap).
SR_EXPORT int SrMapCheck(uint32_t id, int found) {
  return sr::eoslan::CheckHostMap(uint16_t(id), found != 0) ? 1 : 0;
}
SR_EXPORT int SrChatAvailable() { return OnlineDll() ? OnlineDll()->chat_available() : 0; }
SR_EXPORT int SrChatInSession() { return OnlineDll() ? OnlineDll()->chat_in_session() : 0; }
SR_EXPORT int SrChatSend(const char* text) { return OnlineDll() ? OnlineDll()->chat_send(text) : 0; }
SR_EXPORT int SrChatPoll(char* out, int size) { return OnlineDll() ? OnlineDll()->chat_poll(out, size) : 0; }
SR_EXPORT int SrModSend(uint32_t channel, const void* data, int len, uint32_t to_ip) {
  return OnlineDll() ? OnlineDll()->mod_send(channel, data, len, to_ip) : 0;
}
SR_EXPORT int SrModPoll(uint32_t channel, void* out, int size, uint32_t* from_ip) {
  return OnlineDll() ? OnlineDll()->mod_poll(channel, out, size, from_ip) : 0;
}
SR_EXPORT uint32_t SrModMyIp() { return OnlineDll() ? OnlineDll()->mod_my_ip() : 0; }
SR_EXPORT uint32_t SrModHostIp() { return OnlineDll() ? OnlineDll()->mod_host_ip() : 0; }
SR_EXPORT int SrMyPuid(char* out, int size) {
  if (OnlineDll()) return OnlineDll()->my_puid(out, size);
  if (out && size > 0) out[0] = 0;
  return 0;
}
SR_EXPORT int SrFriendsSnapshot(char* out, int size) {
  if (OnlineDll()) return OnlineDll()->friends_snapshot(out, size);
  if (out && size > 0) out[0] = 0;
  return 0;
}
