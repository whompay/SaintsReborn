// SaintsRebornOnline.dll: its export SrOnlineOpen (online_dll.h), the table
// that hands eos_lan.cpp to the game, and what eos_lan.cpp uses from the game
// (eos_lan_dll.h) through the game's SrOnlineHost table.
#include <cstring>
#include <string>
#include <vector>

#include "eos_lan_dll.h"
#include "online_dll.h"

namespace {

const SrOnlineHost* host = nullptr;

void PutString(void* to, const char* data, size_t size) { static_cast<std::string*>(to)->assign(data, size); }

std::string HostString(void (*fn)(SrOnlinePut, void*)) {
  std::string s;
  fn(PutString, &s);
  return s;
}

// sr::eoslan in C types.
int Start() { return sr::eoslan::Start() ? 1 : 0; }
int Enabled() { return sr::eoslan::Enabled() ? 1 : 0; }
int IsVirtual(uint32_t ip) { return sr::eoslan::IsVirtual(ip) ? 1 : 0; }
void Send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, const uint8_t* data, size_t size) {
  sr::eoslan::Send(dst_ip, dst_port, src_port, data, size);
}
void SetLiveAdvert(const char* text) { sr::eoslan::SetLiveAdvert(text ? text : ""); }
void LiveAdverts(uint32_t wait_ms, SrOnlinePutAdvert put, void* to) {
  for (const auto& a : sr::eoslan::LiveAdverts(wait_ms)) put(to, a.text.c_str(), a.modded ? 1 : 0, a.name.c_str());
}
int LiveReady() { return sr::eoslan::LiveReady() ? 1 : 0; }
void SessionHostWhere(const uint8_t* kid, SrOnlinePut put_where, void* where, SrOnlinePut put_puid, void* host_puid) {
  std::string puid;
  const std::string w = sr::eoslan::SessionHostWhere(kid, puid);
  put_where(where, w.data(), w.size());
  put_puid(host_puid, puid.data(), puid.size());
}
int JoinAdvertisedSession(const char* session_hex, const char* name) {
  return sr::eoslan::JoinAdvertisedSession(session_hex ? session_hex : "", name ? name : "") ? 1 : 0;
}
uint64_t XuidForPuid(const char* puid) { return sr::eoslan::XuidForPuid(puid ? puid : ""); }
int QosData(const uint8_t* kid, SrOnlinePut put, void* to) {
  std::vector<uint8_t> data;
  if (!sr::eoslan::QosData(kid, data)) return 0;
  put(to, reinterpret_cast<const char*>(data.data()), data.size());
  return 1;
}
void PutPlayers(const std::vector<sr::eoslan::OnlinePlayer>& players, SrOnlinePutPlayer put, void* to) {
  for (const auto& p : players) {
    SrOnlinePlayer c{};
    c.xuid = p.xuid;
    c.puid = p.puid.c_str();
    c.name = p.name.c_str();
    c.where = p.where.c_str();
    c.modded = p.modded ? 1 : 0;
    c.in_session = p.in_session ? 1 : 0;
    std::memcpy(c.session_id, p.session_id, sizeof(c.session_id));
    c.online = p.online ? 1 : 0;
    c.mutual = p.mutual ? 1 : 0;
    put(to, &c);
  }
}
void FriendsList(SrOnlinePutPlayer put, void* to) { PutPlayers(sr::eoslan::FriendsList(), put, to); }
void OnlinePlayers(SrOnlinePutPlayer put, void* to) { PutPlayers(sr::eoslan::OnlinePlayers(), put, to); }
void SetSessionHost(const uint8_t* info, int is_host) { sr::eoslan::SetSessionHost(info, is_host != 0); }
int CheckHostMap(uint16_t id, int found) { return sr::eoslan::CheckHostMap(id, found != 0) ? 1 : 0; }
int SendInvites(const uint64_t* xuids, size_t count) {
  return sr::eoslan::SendInvites(std::vector<uint64_t>(xuids, xuids + count));
}
int AcceptPendingInvite() { return sr::eoslan::AcceptPendingInvite() ? 1 : 0; }
int AcceptedInvite(uint64_t* inviter_xuid, uint8_t* info) {
  return sr::eoslan::AcceptedInvite(*inviter_xuid, info) ? 1 : 0;
}
void SetPrivateSession(int on) { sr::eoslan::SetPrivateSession(on != 0); }

const SrOnlineFuncs funcs = {
    .version = SR_ONLINE_VERSION,
    .start = Start,
    .activate = sr::eoslan::Activate,
    .enabled = Enabled,
    .virtual_ip = sr::eoslan::VirtualIp,
    .is_virtual = IsVirtual,
    .helper_port = sr::eoslan::HelperPort,
    .send = Send,
    .set_live_advert = SetLiveAdvert,
    .live_adverts = LiveAdverts,
    .live_ready = LiveReady,
    .session_host_where = SessionHostWhere,
    .join_advertised_session = JoinAdvertisedSession,
    .xuid_for_puid = XuidForPuid,
    .set_qos_data = sr::eoslan::SetQosData,
    .qos_data = QosData,
    .friends_list = FriendsList,
    .online_players = OnlinePlayers,
    .set_session_host = SetSessionHost,
    .check_host_map = CheckHostMap,
    .set_invite_session = sr::eoslan::SetInviteSession,
    .send_invites = SendInvites,
    .accept_pending_invite = AcceptPendingInvite,
    .accepted_invite = AcceptedInvite,
    .set_private_session = SetPrivateSession,
    .eos_lend = SrEosLend,
    .eos_return = SrEosReturn,
    .chat_available = SrChatAvailable,
    .chat_in_session = SrChatInSession,
    .chat_send = SrChatSend,
    .chat_poll = SrChatPoll,
    .mod_send = SrModSend,
    .mod_poll = SrModPoll,
    .mod_my_ip = SrModMyIp,
    .mod_host_ip = SrModHostIp,
    .my_puid = SrMyPuid,
    .friends_snapshot = SrFriendsSnapshot,
};

}  // namespace

extern "C" __declspec(dllexport) const SrOnlineFuncs* SrOnlineOpen(uint32_t version, const SrOnlineHost* game) {
  if (version != SR_ONLINE_VERSION || !game || game->version != SR_ONLINE_VERSION) return nullptr;
  host = game;
  return &funcs;
}

namespace sr::online {

void Log(int level, const std::string& text) { host->log(level, text.c_str()); }

std::string GetValue(std::string_view name) {
  std::string value;
  host->get_value(std::string(name).c_str(), PutString, &value);
  return value;
}
void SetValue(std::string_view name, std::string value) { host->set_value(std::string(name).c_str(), value.c_str()); }
std::string TakeValue(std::string_view name, std::string_view cleared) {
  std::string value;
  host->take_value(std::string(name).c_str(), std::string(cleared).c_str(), PutString, &value);
  return value;
}
std::string SafeName(const std::string& wanted) {
  std::string name;
  host->safe_name(wanted.c_str(), PutString, &name);
  return name;
}
std::string PlayerName() { return HostString(host->player_name); }
bool Modded() { return host->modded() != 0; }
std::string ModdedReason() { return HostString(host->modded_reason); }
void Notice(const std::string& text) { host->notice(text.c_str()); }
bool IsReservedName(const std::string& name) { return host->is_reserved_name(name.c_str()) != 0; }
std::string OwnerProof(const std::string& puid) {
  std::string proof;
  host->owner_proof(puid.c_str(), PutString, &proof);
  return proof;
}
bool VerifyOwnerProof(const std::string& puid, const std::string& hex) {
  return host->verify_owner_proof(puid.c_str(), hex.c_str()) != 0;
}
uint16_t HostPort(uint16_t title_port) { return host->host_port(title_port); }
void BroadcastNotification(uint32_t id, uint32_t data) { host->broadcast_notification(id, data); }

}  // namespace sr::online
