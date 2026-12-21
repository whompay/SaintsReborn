/**
 * EOS virtual LAN (Saints Reborn): the game's System Link traffic carried over
 * Epic Online Services P2P, so System Link works over the internet with no VPN.
 *
 * - Every player logs in anonymously (device ID) and joins one shared EOS
 *   lobby, "saintsreborn-lan1" (created by whoever comes first; host migration
 *   on). Its members form the "LAN".
 * - Each game gets a virtual IP 10.77.x.y (random per run). It is what
 *   XNetGetTitleXnAddr reports, so the game's own session info carries it.
 * - A UDP packet the game sends to 255.255.255.255 goes to every LAN member;
 *   one sent to a 10.77.x.y address goes to that player (learned from the
 *   packets they send). Header: source / destination virtual IP and port,
 *   fragment info (EOS packets are at most 1170 bytes).
 * - Received packets are handed to the game's socket by sending them over
 *   loopback UDP (127.0.0.1:port) from a helper socket with a small header;
 *   the SDK socket asks rex::xam::INetHooks::Receive (lan.cpp), which strips
 *   it and reports the real sender (virtual IP and port). Blocking receives and select() keep working that way.
 *
 * Off when the EOS DLL / eos.ini aren't found, or with dist\lan_mode.txt = "lan"
 * (then the real LAN address is used as before).
 */

#include <ctime>
#include <format>
#include <filesystem>
#include <fstream>
#include <set>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <algorithm>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <windows.h>

#include "online_internal.h"

#include "eos_sdk.h"
#include "eos_logging.h"
#include "eos_connect.h"
#include "eos_lobby.h"
#include "eos_p2p.h"


namespace sr::eoslan {

namespace {

#define EOSLAN_FUNCS(X)                                                                                        \
  X(EOS_Initialize) X(EOS_Platform_Create) X(EOS_Platform_Tick) X(EOS_Platform_GetConnectInterface)          \
  X(EOS_Platform_GetLobbyInterface) X(EOS_Platform_GetP2PInterface) X(EOS_EResult_ToString)                  \
  X(EOS_Connect_CreateDeviceId) X(EOS_Connect_Login) X(EOS_Connect_CreateUser) X(EOS_Lobby_CreateLobby)       \
  X(EOS_Lobby_JoinLobbyById) X(EOS_Lobby_LeaveLobby) X(EOS_Lobby_CopyLobbyDetailsHandle)                      \
  X(EOS_LobbyDetails_GetMemberCount) X(EOS_LobbyDetails_GetMemberByIndex) X(EOS_LobbyDetails_Release)        \
  X(EOS_P2P_SendPacket) X(EOS_P2P_ReceivePacket) X(EOS_P2P_AcceptConnection) X(EOS_P2P_SetRelayControl)     \
  X(EOS_P2P_AddNotifyPeerConnectionRequest) X(EOS_P2P_AddNotifyPeerConnectionEstablished)                  \
  X(EOS_P2P_AddNotifyPeerConnectionClosed)                                                                  \
  X(EOS_ProductUserId_ToString)                                                                             \
  X(EOS_Lobby_UpdateLobbyModification) X(EOS_LobbyModification_AddMemberAttribute)                          \
  X(EOS_LobbyModification_RemoveMemberAttribute) X(EOS_LobbyModification_Release) X(EOS_Lobby_UpdateLobby)   \
  X(EOS_LobbyDetails_CopyMemberAttributeByKey) X(EOS_Lobby_Attribute_Release) X(EOS_Platform_Release)
#define EOSLAN_PTR(name) decltype(&::name) p_##name = nullptr;
EOSLAN_FUNCS(EOSLAN_PTR)
#undef EOSLAN_PTR

constexpr char kLobbyId[] = "saintsreborn-lan1";
constexpr uint32_t kMaxPacket = 1170;
struct Header {
  char magic[4];  // "SRL1"
  uint32_t src_ip, dst_ip;
  uint16_t src_port, dst_port;
  uint32_t msg_id;
  uint8_t frag, count;
  uint16_t reserved;
};
static_assert(sizeof(Header) == 24, "header");
constexpr uint32_t kFragData = kMaxPacket - sizeof(Header);

// Lent: the co-op mod plays online and has Epic (SrEosLend / SrEosReturn below).
enum class State { Off, Idle, Starting, LoggingIn, Joining, Ready, Failed, Lent };
std::atomic<State> state{State::Off};
// Worker thread: when to try the Epic login / LAN lobby join again after it
// failed (a moment of no internet, Epic busy, the lobby full). Before
// 2026-10-17 one failure left this game off the virtual LAN for the whole run:
// no players, no lobbies, no invites in or out.
std::chrono::steady_clock::time_point rejoin_at{};
int lobby_details_failed = 0;  // refreshes in a row without the lobby's details (dropped from it)
std::mutex activate_mutex;                // Activate / SrEosLend / SrEosReturn
std::atomic<bool> worker_running{false};  // the worker thread owns an EOS platform
std::atomic<bool> release_wanted{false};  // the worker leaves the lobby, releases its platform and ends
std::atomic<bool> lent_out{false};        // the co-op mod has Epic now
bool ever_lent = false;                   // a co-op mod that knows SrEosLend is present
bool sdk_loaded_here = false;
std::atomic<bool> started{false};
uint32_t my_ip = 0;  // host order
std::thread worker;

EOS_HPlatform platform = nullptr;
EOS_HConnect connect_if = nullptr;
EOS_HLobby lobby_if = nullptr;
EOS_HP2P p2p_if = nullptr;
EOS_ProductUserId me = nullptr;
EOS_P2P_SocketId socket_id{};
bool in_lobby = false;
bool creating = false;

std::vector<EOS_ProductUserId> members;              // other lobby members
std::unordered_map<uint32_t, EOS_ProductUserId> by_ip;  // virtual IP -> player

struct Out {
  uint32_t dst_ip;
  uint16_t src_port, dst_port;
  std::vector<uint8_t> data;
};
std::mutex out_mutex;
std::deque<Out> out_queue;
uint32_t next_msg = 1;
uint64_t next_global_broadcast_ms = 0;  // worker thread only (session-filter discovery)
uint32_t filtered_broadcasts = 0;      // worker thread only, reported with 10 s stats
uint32_t filtered_member_sends = 0;

struct Partial {
  uint8_t count = 0, got = 0;
  std::vector<std::vector<uint8_t>> parts;
  std::chrono::steady_clock::time_point since;
};
std::map<std::pair<uintptr_t, uint32_t>, Partial> partials;

SOCKET helper = INVALID_SOCKET;
std::atomic<uint16_t> helper_port{0};

std::atomic<uint32_t> sent_packets{0}, received_packets{0};

// Xbox Live session adverts (xgi_live.cpp XSessionCreate / XSessionSearch):
// each hosting game puts its advert (hex text) into its own member attributes
// SRLIVE0..3 of the LAN lobby (an attribute value is kept short), everyone
// reads the others' adverts when refreshing the member list.
constexpr int kAdvertParts = 4;
constexpr size_t kAdvertPart = 240;
std::mutex advert_mutex;
std::string my_advert;             // wanted
std::string applied_advert;        // last sent to Epic
bool advert_busy = false;
std::vector<LiveAdvertEntry> others_adverts;
std::atomic<uint32_t> refresh_count{0};

// Every member also publishes (member attributes of the LAN lobby):
//   SRNAME  its player name
//   SROWN   owner proof for a reserved name (online_identity.cpp), else absent
//   SRMOD   "clean 1" or "modded 1 <reason>" (missing = older game = modded)
// Packets from a member using a reserved name without a valid proof are
// dropped everywhere. While this game hosts an unmodded public Live match,
// packets from modded members are dropped too, so they can't join it.
struct PeerInfo {
  std::string puid, name, mod_text;
  bool owner = false;      // valid owner proof
  bool imposter = false;   // reserved name (in SRNAME or seen in its packets) without a proof
  bool modded = false;     // only true once the member publishes "modded ..."
  bool logged_drop = false;
  std::string where;       // SRWHERE: what they are doing
  std::string freq;        // SRFREQ: friend requests it sends
  std::map<uint16_t, uint32_t> maps;  // SRMAPS: multiplayer map id -> content hash of its map pack
};
std::string last_players;  // last value of the online_players cvar
std::unordered_map<EOS_ProductUserId, PeerInfo> peers;  // worker thread only
std::map<std::string, std::string> applied_attrs;       // last sent to Epic
bool attrs_busy = false;
std::string my_puid, my_proof;
std::mutex my_puid_mutex;
std::string my_puid_shared;  // my_puid for other threads (SrMyPuid), under my_puid_mutex
// Mods only in private play: outside a Private Party (a Live session whose
// slots are all invite-only) game packets only flow between unmodded games.
std::atomic<bool> private_session{false};
bool owner_online = false;  // the verified owner is on the virtual LAN (or is this game)

// Invites (lobby > INVITE tab). The sender publishes the member attributes
//   SRINV   "<unix time>|<puid>,<puid>..."  (who is invited)
//   SRINVS  its Live session info (XSESSION_INFO, 60 bytes, hex)
// and the invited game sees its own PUID there on the next member refresh.
// The player accepts with F10 (exe, cvar online_invite_accept); then the game
// gets XN_LIVE_INVITE_ACCEPTED and asks for XInviteGetAcceptedInfo, which
// hands it the host's session info, and joins like after a search.
constexpr int64_t kInviteSeconds = 120;
struct Invite {
  std::string puid, name, session_hex;
  uint64_t xuid = 0;
  int64_t at = 0;  // local time it arrived
};
std::mutex invite_mutex;
std::string my_session_hex;      // SetInviteSession (the lobby this game is in)
std::string my_invite, my_invite_session;  // SRINV / SRINVS wanted
bool has_pending = false, has_accepted = false;
Invite pending_invite, accepted_invite;
std::map<std::string, std::string> invite_seen;  // puid -> last SRINV value seen
// 2026-10-17: SRINV / SRFREQ carry the SENDER's clock. An invite was only
// taken when it was at most 120 s (friend request 600 s) old by the
// RECEIVER's clock, so a PC whose clock (or time zone setting) is a few
// minutes off never saw invites or friend requests - and without friends
// nobody shows in the INVITE list. Now a value that changes while this game
// already watches that player is new by definition and is taken whatever the
// clocks say; only the first look at a player (it may still publish an old
// invite) uses the time. The sender withdraws its invite after 120 s by its
// own clock (my_invite_at).
int64_t my_invite_at = 0;                        // local time SRINV was set (sender)
std::map<std::string, std::string> activity_by_puid;  // SRACT (what the game does), under invite_mutex
std::vector<OnlinePlayer> players_snapshot;      // RefreshMembers, under invite_mutex

// Friends (friends.txt next to the exe, one per line:
// "<puid>\t<name>\t<flags>\t<added unix time>\t<last seen unix time>",
// flags a = this player added them, m = friends both ways, r = played
// together recently). "code:XXXX-XXXX" as puid = an added friend code whose
// player hasn't been online since. A friend request is SRFREQ
// "<unix time>|<puid>,..." (the players this game added, not yet mutual, or
// added in the last 10 minutes). All under invite_mutex.
struct Friend {
  std::string puid, name;
  bool added = false, mutual = false, recent = false;
  int64_t added_at = 0, seen_at = 0;
};
std::vector<Friend> friends;
bool friends_loaded = false;
std::string pending_add;                        // Add Friend code (watcher -> worker)
bool has_pending_friend = false;
Invite pending_friend;                          // someone who wants to be friends (F10)
std::map<std::string, std::string> freq_seen;   // puid -> last SRFREQ value handled
std::string my_freq;                            // SRFREQ wanted
std::string my_freq_list;                       // its puid list (time changes only with the list)
std::set<EOS_ProductUserId> recent_seen;        // worker: played with in this session

// Multiplayer map packs (dist\maps): SRMAPS0..3 = "<hash8>:<id>.<id>;..." (the
// content hash of each pack and the map ids it adds). When the host's lobby
// settings name a map (sub_82359950 -> sub_82373788, exe), SrMapCheck compares
// it: missing here or a different version -> the host's packets are ignored,
// the game loses the host and goes back to the menu instead of loading the
// wrong map. session_host_ip / blocked_host_ip: virtual IPs (0 = none).
std::map<uint16_t, uint32_t> my_maps;                          // under invite_mutex
std::map<uint16_t, std::string> my_map_pack;                   // map id -> pack folder
std::string my_maps_text;
bool maps_ready = false;
std::map<uint32_t, std::map<uint16_t, uint32_t>> maps_by_ip;   // under invite_mutex
std::map<uint32_t, std::string> name_by_ip;                    // under invite_mutex
std::atomic<uint32_t> session_host_ip{0}, blocked_host_ip{0};
std::atomic<bool> session_active{false};
std::atomic<uint64_t> session_started_ms{0};

// QoS data (XNetQosListen on the host: a few bytes the joiner's XNetQosLookup
// must get back - Saints Row gives up the join when there are none). Member
// attribute SRQOS = "<session id hex16>:<data hex>". Under invite_mutex.
std::string my_qos;                                          // wanted SRQOS

// Chat (T in the game, project/src/chat.cpp): messages go over the virtual LAN
// like game packets, to a port the game never uses, to everyone this game
// exchanged game packets with in its session (and the host); each receiver
// passes a message on once, so everyone in the lobby / match gets it. The
// name shown is the sender's published SRNAME, never the one in the message.
// Payload: "SRC1" + origin IP (BE) + message id (BE) + name + '\0' + text.
constexpr uint16_t kChatPort = 0xC4A7;
std::mutex chat_mutex;
std::map<uint32_t, std::chrono::steady_clock::time_point> session_peer_seen;  // virtual IP -> last game packet
std::deque<std::string> chat_in;                                               // "name\ttext"
std::set<std::pair<uint32_t, uint32_t>> chat_seen;                             // (origin IP, id)
uint32_t chat_next_id = 1;

// Mod data channel (SrModSend / SrModPoll below): small messages between the
// games in a lobby / match for built-in modes (Zombies), to a port the game
// never uses. Same fair-play rule as game packets. Payload: "SRM1" + channel
// (LE u32) + data; single packets only (<= kFragData - 8 bytes).
constexpr uint16_t kModPort = 0xC4A8;
struct ModIn { uint32_t from_ip; std::vector<uint8_t> data; };
std::map<uint32_t, std::deque<ModIn>> mod_in;  // by channel, under chat_mutex
std::map<std::string, std::vector<uint8_t>> qos_by_kid;      // others', by session id hex

std::string PuidString(EOS_ProductUserId id) {
  char buf[EOS_PRODUCTUSERID_MAX_LENGTH + 1] = {};
  int32_t n = sizeof(buf);
  if (!id || p_EOS_ProductUserId_ToString(id, buf, &n) != EOS_EResult::EOS_Success) return {};
  return buf;
}

const char* R(EOS_EResult r) { return p_EOS_EResult_ToString ? p_EOS_EResult_ToString(r) : "?"; }

uint64_t XuidFromPuid(const std::string& puid) {
  uint64_t h = 1469598103934665603ull;
  for (char c : puid) { h ^= uint8_t(c); h *= 1099511628211ull; }
  return 0x0009000000000000ull | (h & 0x0000FFFFFFFFFFFFull);
}
std::vector<uint8_t> UnhexBytes(const std::string& s) {
  std::vector<uint8_t> v;
  auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (size_t i = 0; i + 1 < s.size(); i += 2) {
    const int a = nib(s[i]), b = nib(s[i + 1]);
    if (a < 0 || b < 0) return {};
    v.push_back(uint8_t(a << 4 | b));
  }
  return v;
}

std::string ExeDir() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  std::string s(path);
  return s.substr(0, s.find_last_of("\\/") + 1);
}
std::string Ini(const std::string& file, const char* key) {
  char v[256] = {};
  GetPrivateProfileStringA("eos", key, "", v, sizeof(v), file.c_str());
  std::string s(v);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\r')) s.pop_back();
  return s;
}

// Opt-in until multiplayer A/B testing confirms that every title-level
// broadcast needed for discovery still arrives. Outside an active Xbox Live
// session, broadcasts retain the original virtual-LAN-wide behavior.
bool SessionBroadcastFilterEnabled() {
  static const bool enabled = [] {
    const std::string dir = ExeDir();
    if (FILE* f = std::fopen((dir + "mp_session_filter.off").c_str(), "rb")) {
      std::fclose(f);
      return false;
    }
    if (FILE* f = std::fopen((dir + "mp_session_filter.on").c_str(), "rb")) {
      std::fclose(f);
      return true;
    }
    return false;
  }();
  return enabled;
}

// Finds the EOS DLL and eos.ini (nothing is loaded yet).
std::string g_dll_path, g_ini_path;
bool FindSdk() {
  const std::string dir = ExeDir();
  if (FILE* f = std::fopen((dir + "lan_mode.txt").c_str(), "rb")) {
    char m[16] = {};
    std::fread(m, 1, sizeof(m) - 1, f);
    std::fclose(f);
    if (_strnicmp(m, "lan", 3) == 0) { ONLINE_INFO("EOS LAN: off (lan_mode.txt = lan)"); return false; }
  }
  // Co-op's copy is shared when present (one EOS in the process); mods\ is
  // where co-op lived before it was built in.
  const std::string candidates[][2] = {
      {dir + "core\\WhompaysCoop\\eos\\EOSSDK-Win64-Shipping.dll", dir + "core\\WhompaysCoop\\eos.ini"},
      {dir + "mods\\WhompaysCoop\\eos\\EOSSDK-Win64-Shipping.dll", dir + "mods\\WhompaysCoop\\eos.ini"},
      {dir + "eos\\EOSSDK-Win64-Shipping.dll", dir + "eos.ini"}};
  for (const auto& c : candidates) {
    if (GetFileAttributesA(c[0].c_str()) == INVALID_FILE_ATTRIBUTES) continue;
    g_dll_path = c[0];
    g_ini_path = c[1];
    return true;
  }
  ONLINE_INFO("EOS LAN: no EOS SDK DLL found, System Link uses the real LAN");
  return false;
}

bool LoadSdk(std::string& ini) {
  HMODULE dll = LoadLibraryA(g_dll_path.c_str());
  if (!dll) { ONLINE_WARN("EOS LAN: could not load {}", g_dll_path); return false; }
  ini = g_ini_path;
#define EOSLAN_LOAD(name)                                                              \
  p_##name = reinterpret_cast<decltype(p_##name)>(GetProcAddress(dll, #name));        \
  if (!p_##name) { ONLINE_WARN("EOS LAN: DLL has no " #name); return false; }
  EOSLAN_FUNCS(EOSLAN_LOAD)
#undef EOSLAN_LOAD
  sdk_loaded_here = true;
  return true;
}

void AcceptFrom(EOS_ProductUserId remote) {
  EOS_P2P_AcceptConnectionOptions a{};
  a.ApiVersion = EOS_P2P_ACCEPTCONNECTION_API_LATEST;
  a.LocalUserId = me;
  a.RemoteUserId = remote;
  a.SocketId = &socket_id;
  p_EOS_P2P_AcceptConnection(p2p_if, &a);
}

void JoinOrCreate();
void OnJoined() {
  in_lobby = true;
  state = State::Ready;
  ONLINE_INFO("EOS LAN: ready, this game is {}.{}.{}.{} on the virtual LAN", my_ip >> 24, (my_ip >> 16) & 255,
              (my_ip >> 8) & 255, my_ip & 255);
}
void CreateLobby() {
  creating = true;
  EOS_Lobby_CreateLobbyOptions c{};
  c.ApiVersion = EOS_LOBBY_CREATELOBBY_API_LATEST;
  c.LocalUserId = me;
  c.MaxLobbyMembers = 64;
  c.PermissionLevel = EOS_ELobbyPermissionLevel::EOS_LPL_PUBLICADVERTISED;
  c.bPresenceEnabled = EOS_FALSE;
  c.bAllowInvites = EOS_TRUE;
  c.BucketId = "saintsreborn:lan";
  c.bDisableHostMigration = EOS_FALSE;
  c.LobbyId = kLobbyId;
  c.bEnableJoinById = EOS_TRUE;
  p_EOS_Lobby_CreateLobby(lobby_if, &c, nullptr, [](const EOS_Lobby_CreateLobbyCallbackInfo* d) {
    creating = false;
    if (d->ResultCode == EOS_EResult::EOS_Success) { OnJoined(); return; }
    ONLINE_INFO("EOS LAN: creating the LAN lobby: {} - joining instead", R(d->ResultCode));
    JoinOrCreate();
  });
}
void JoinOrCreate() {
  state = State::Joining;
  EOS_Lobby_JoinLobbyByIdOptions j{};
  j.ApiVersion = EOS_LOBBY_JOINLOBBYBYID_API_LATEST;
  j.LobbyId = kLobbyId;
  j.LocalUserId = me;
  j.bPresenceEnabled = EOS_FALSE;
  p_EOS_Lobby_JoinLobbyById(lobby_if, &j, nullptr, [](const EOS_Lobby_JoinLobbyByIdCallbackInfo* d) {
    if (d->ResultCode == EOS_EResult::EOS_Success) { OnJoined(); return; }
    if (d->ResultCode == EOS_EResult::EOS_NotFound) { CreateLobby(); return; }
    ONLINE_WARN("EOS LAN: joining the LAN lobby failed: {} - trying again in 10 s", R(d->ResultCode));
    state = State::Failed;
    rejoin_at = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  });
}
void Online() {
  // Direct player-to-player connections first; Epic's relay only for a
  // player a direct connection can't be made to (Epic's default,
  // AllowRelays: it falls back to the relay by itself when NAT traversal
  // fails, e.g. the Steam Deck networks where direct P2P never connects).
  // 2026-10-23 every connection was forced through the relay instead: the
  // extra hop and the relay's packet loss put other players' positions far
  // behind in matches (shot by players nowhere near on screen).
  // mp_force_relay.on next to the exe still forces the relay.
  const bool force_relay = [] {
    if (FILE* f = std::fopen((ExeDir() + "mp_force_relay.on").c_str(), "rb")) {
      std::fclose(f);
      return true;
    }
    return false;
  }();
  EOS_P2P_SetRelayControlOptions relay{};
  relay.ApiVersion = EOS_P2P_SETRELAYCONTROL_API_LATEST;
  relay.RelayControl = force_relay ? EOS_ERelayControl::EOS_RC_ForceRelays : EOS_ERelayControl::EOS_RC_AllowRelays;
  ONLINE_INFO("EOS LAN: Epic relay {}: {}", force_relay ? "forced (mp_force_relay.on)" : "only when a direct connection fails",
              R(p_EOS_P2P_SetRelayControl(p2p_if, &relay)));
  EOS_P2P_AddNotifyPeerConnectionRequestOptions n{};
  n.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONREQUEST_API_LATEST;
  n.LocalUserId = me;
  n.SocketId = &socket_id;
  p_EOS_P2P_AddNotifyPeerConnectionRequest(p2p_if, &n, nullptr,
                                           [](const EOS_P2P_OnIncomingConnectionRequestInfo* i) { AcceptFrom(i->RemoteUserId); });
  EOS_P2P_AddNotifyPeerConnectionEstablishedOptions en{};
  en.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONESTABLISHED_API_LATEST;
  en.LocalUserId = me;
  en.SocketId = &socket_id;
  p_EOS_P2P_AddNotifyPeerConnectionEstablished(
      p2p_if, &en, nullptr, [](const EOS_P2P_OnPeerConnectionEstablishedInfo* i) {
        auto pit = peers.find(i->RemoteUserId);
        const std::string who = pit != peers.end() ? pit->second.name + " " + pit->second.puid : PuidString(i->RemoteUserId);
        ONLINE_INFO("EOS LAN: connection to {} established ({})", who,
                    i->NetworkType == EOS_ENetworkConnectionType::EOS_NCT_RelayedConnection ? "Epic relay" : "direct");
      });
  // Why Epic dropped a player-to-player connection (players losing the host
  // mid-match: was it a timeout, the other side closing, ...). Sending to that
  // player again opens a new one.
  EOS_P2P_AddNotifyPeerConnectionClosedOptions cn{};
  cn.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONCLOSED_API_LATEST;
  cn.LocalUserId = me;
  cn.SocketId = &socket_id;
  p_EOS_P2P_AddNotifyPeerConnectionClosed(p2p_if, &cn, nullptr, [](const EOS_P2P_OnRemoteConnectionClosedInfo* i) {
    auto pit = peers.find(i->RemoteUserId);
    const std::string who = pit != peers.end() ? pit->second.name + " " + pit->second.puid : PuidString(i->RemoteUserId);
    ONLINE_WARN("EOS LAN: connection to {} closed by Epic (reason {})", who, int(i->Reason));
  });
  JoinOrCreate();
}
void OnLogin(const EOS_Connect_LoginCallbackInfo* d) {
  if (d->ResultCode == EOS_EResult::EOS_Success) { me = d->LocalUserId; Online(); return; }
  if (d->ResultCode == EOS_EResult::EOS_InvalidUser && d->ContinuanceToken) {
    EOS_Connect_CreateUserOptions c{};
    c.ApiVersion = EOS_CONNECT_CREATEUSER_API_LATEST;
    c.ContinuanceToken = d->ContinuanceToken;
    p_EOS_Connect_CreateUser(connect_if, &c, nullptr, [](const EOS_Connect_CreateUserCallbackInfo* u) {
      if (u->ResultCode != EOS_EResult::EOS_Success) {
        ONLINE_WARN("EOS LAN: creating the player: {} - trying again in 15 s", R(u->ResultCode));
        state = State::Failed;
        rejoin_at = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        return;
      }
      me = u->LocalUserId;
      Online();
    });
    return;
  }
  ONLINE_WARN("EOS LAN: login failed: {} - trying again in 15 s", R(d->ResultCode));
  state = State::Failed;
  rejoin_at = std::chrono::steady_clock::now() + std::chrono::seconds(15);
}
void Login() {
  state = State::LoggingIn;
  EOS_Connect_CreateDeviceIdOptions c{};
  c.ApiVersion = EOS_CONNECT_CREATEDEVICEID_API_LATEST;
  c.DeviceModel = "PC";
  p_EOS_Connect_CreateDeviceId(connect_if, &c, nullptr, [](const EOS_Connect_CreateDeviceIdCallbackInfo* d) {
    if (d->ResultCode != EOS_EResult::EOS_Success && d->ResultCode != EOS_EResult::EOS_DuplicateNotAllowed) {
      ONLINE_WARN("EOS LAN: device ID: {}", R(d->ResultCode));
      state = State::Failed;
      return;
    }
    static EOS_Connect_Credentials cred{};
    cred.ApiVersion = EOS_CONNECT_CREDENTIALS_API_LATEST;
    cred.Token = nullptr;
    cred.Type = EOS_EExternalCredentialType::EOS_ECT_DEVICEID_ACCESS_TOKEN;
    static EOS_Connect_UserLoginInfo info{};
    info.ApiVersion = EOS_CONNECT_USERLOGININFO_API_LATEST;
    static std::string name;
    char user[64] = {};
    DWORD n = sizeof(user);
    name = sr::online::PlayerNameSetting();
    if (name.empty()) name = GetUserNameA(user, &n) ? std::string(user).substr(0, 30) : "Player";
    name = sr::online::SafeName(name);
    if (name.empty()) name = "Player";
    info.DisplayName = name.c_str();
    EOS_Connect_LoginOptions l{};
    l.ApiVersion = EOS_CONNECT_LOGIN_API_LATEST;
    l.Credentials = &cred;
    l.UserLoginInfo = &info;
    p_EOS_Connect_Login(connect_if, &l, nullptr, [](const EOS_Connect_LoginCallbackInfo* r) { OnLogin(r); });
  });
}

// The online_players cvar (MULTIPLAYER > PLAYERS): this game first, then
// everyone else on the virtual LAN (imposters left out).
void PublishPlayers() {
  auto line = [](const std::string& flags, const std::string& name, const std::string& where) {
    std::string n, w;
    for (char c : name) n += (c == '|' || c == '\n') ? ' ' : c;
    for (char c : where) w += (c == '|' || c == '\n') ? ' ' : c;
    return flags + "|" + n + "|" + w + "\n";
  };
  std::string text = "#ready\n";
  std::string my_name = sr::online::PlayerNameSetting();
  if (my_name.empty()) {
    const char* env = std::getenv("USERNAME");
    my_name = env && *env ? env : "Player";
  }
  std::string my_where = sr::online::GetValue("online_session");
  if (my_where.empty()) my_where = sr::online::GetValue("online_activity");
  text += line(std::string("s") + (sr::online::Modded() ? "m" : "") + (my_proof.empty() ? "" : "o"),
               sr::online::SafeName(my_name), my_where);
  std::vector<std::string> others;
  for (EOS_ProductUserId m : members) {
    auto it = peers.find(m);
    if (it == peers.end() || it->second.imposter || it->second.name.empty()) continue;
    const PeerInfo& pi = it->second;
    others.push_back(line(std::string(pi.modded ? "m" : "") + (pi.owner ? "o" : ""), pi.name, pi.where));
  }
  std::sort(others.begin(), others.end(), [](const std::string& a, const std::string& b) {
    return _stricmp(a.substr(a.find('|')).c_str(), b.substr(b.find('|')).c_str()) < 0;
  });
  for (const auto& o : others) text += o;
  if (text != last_players) {
    last_players = text;
    sr::online::SetValue("online_players", text);
  }
}

uint64_t Fnv64(const void* data, size_t n, uint64_t h = 1469598103934665603ull) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
  return h;
}
std::string FriendCodeOf(const std::string& puid) {
  const std::string key = "saintsreborn-friend|" + puid;
  uint64_t h = Fnv64(key.data(), key.size());
  static const char* k = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  std::string c;
  for (int i = 0; i < 8; ++i) {
    if (i == 4) c += '-';
    c += k[h & 31];
    h >>= 5;
  }
  return c;
}
std::string NormalizeCode(const std::string& in) {
  std::string c;
  for (char ch : in) {
    if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
    if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) c += ch;
  }
  if (c.size() == 8) c.insert(4, "-");
  return c;
}
std::string FriendsPath() { return ExeDir() + "friends.txt"; }
// Needs invite_mutex.
void LoadFriendsLocked() {
  if (friends_loaded) return;
  friends_loaded = true;
  std::ifstream in(FriendsPath());
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::vector<std::string> f;
    size_t a = 0;
    while (true) {
      const size_t b = line.find('\t', a);
      f.push_back(line.substr(a, b == std::string::npos ? std::string::npos : b - a));
      if (b == std::string::npos) break;
      a = b + 1;
    }
    if (f.size() < 3 || f[0].empty()) continue;
    Friend fr;
    fr.puid = f[0];
    fr.name = f[1];
    fr.added = f[2].find('a') != std::string::npos;
    fr.mutual = f[2].find('m') != std::string::npos;
    fr.recent = f[2].find('r') != std::string::npos;
    if (f.size() > 3) fr.added_at = std::atoll(f[3].c_str());
    if (f.size() > 4) fr.seen_at = std::atoll(f[4].c_str());
    friends.push_back(fr);
  }
  ONLINE_INFO("EOS LAN: {} friend / recent player entries loaded", friends.size());
}
// Needs invite_mutex.
void SaveFriendsLocked() {
  std::ofstream out(FriendsPath(), std::ios::trunc);
  out << "# Saints Reborn friends: puid, name, flags (a added, m friends, r played together), added, last seen\n";
  for (const auto& f : friends) {
    std::string flags = std::string(f.added ? "a" : "") + (f.mutual ? "m" : "") + (f.recent ? "r" : "");
    out << f.puid << '\t' << f.name << '\t' << flags << '\t' << f.added_at << '\t' << f.seen_at << '\n';
  }
}
Friend* FindFriendLocked(const std::string& puid) {
  for (auto& f : friends)
    if (f.puid == puid) return &f;
  return nullptr;
}
Friend& FriendEntryLocked(const std::string& puid, const std::string& name) {
  if (Friend* f = FindFriendLocked(puid)) {
    if (!name.empty()) f->name = name;
    return *f;
  }
  friends.push_back(Friend{puid, name});
  return friends.back();
}

// The map packs in dist\maps: content hash per pack, the map ids it adds.
void ComputeMapsLocked() {
  if (maps_ready) return;
  maps_ready = true;
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root = fs::path(ExeDir()) / "maps";
  std::vector<fs::path> packs;
  for (const auto& e : fs::directory_iterator(root, ec))
    if (e.is_directory(ec)) packs.push_back(e.path());
  std::sort(packs.begin(), packs.end());
  for (const auto& pack : packs) {
    std::vector<std::pair<std::string, fs::path>> files;
    for (const auto& e : fs::recursive_directory_iterator(pack, ec)) {
      if (!e.is_regular_file(ec)) continue;
      std::string rel = fs::relative(e.path(), pack, ec).generic_string();
      for (char& c : rel) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
      files.push_back({rel, e.path()});
    }
    std::sort(files.begin(), files.end());
    uint64_t h = 1469598103934665603ull;
    std::vector<uint16_t> ids;
    std::vector<char> buf(1 << 16);
    for (const auto& [rel, path] : files) {
      h = Fnv64(rel.data(), rel.size() + 1, h);
      std::ifstream in(path, std::ios::binary);
      std::string whole;
      while (in) {
        in.read(buf.data(), std::streamsize(buf.size()));
        const size_t got = size_t(in.gcount());
        h = Fnv64(buf.data(), got, h);
        if (rel.size() > 5 && rel.compare(rel.size() - 5, 5, ".xtbl") == 0) whole.append(buf.data(), got);
      }
      for (size_t at = whole.find("<ID>"); at != std::string::npos; at = whole.find("<ID>", at + 4)) {
        const long id = std::strtol(whole.c_str() + at + 4, nullptr, 10);
        if (id > 0 && id < 65535) ids.push_back(uint16_t(id));
      }
    }
    if (ids.empty()) continue;
    const uint32_t hash = uint32_t(h ^ (h >> 32));
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%08x", hash);
    std::string entry = std::string(hex) + ":";
    for (size_t i = 0; i < ids.size(); ++i) {
      my_maps[ids[i]] = hash;
      my_map_pack[ids[i]] = pack.filename().string();
      entry += (i ? "." : "") + std::to_string(ids[i]);
    }
    if (my_maps_text.size() + entry.size() + 1 > kAdvertParts * kAdvertPart) {
      ONLINE_WARN("EOS LAN: too many map packs to publish, '{}' and later ones left out", pack.filename().string());
      break;
    }
    my_maps_text += entry + ";";
  }
  ONLINE_INFO("EOS LAN: {} multiplayer map id(s) from {} map pack(s) published for the map check", my_maps.size(),
              packs.size());
}
std::map<uint16_t, uint32_t> ParseMaps(const std::string& text) {
  std::map<uint16_t, uint32_t> out;
  size_t a = 0;
  while (a < text.size()) {
    size_t b = text.find(';', a);
    if (b == std::string::npos) b = text.size();
    const std::string e = text.substr(a, b - a);
    const size_t colon = e.find(':');
    if (colon == 8) {
      const uint32_t hash = uint32_t(std::strtoul(e.substr(0, 8).c_str(), nullptr, 16));
      size_t i = colon + 1;
      while (i < e.size()) {
        size_t j = e.find('.', i);
        if (j == std::string::npos) j = e.size();
        const long id = std::strtol(e.substr(i, j - i).c_str(), nullptr, 10);
        if (id > 0 && id < 65535) out[uint16_t(id)] = hash;
        i = j + 1;
      }
    }
    a = b + 1;
  }
  return out;
}

void RefreshMembers() {
  if (!in_lobby) return;
  EOS_Lobby_CopyLobbyDetailsHandleOptions c{};
  c.ApiVersion = EOS_LOBBY_COPYLOBBYDETAILSHANDLE_API_LATEST;
  c.LobbyId = kLobbyId;
  c.LocalUserId = me;
  EOS_HLobbyDetails details = nullptr;
  const EOS_EResult copied = p_EOS_Lobby_CopyLobbyDetailsHandle(lobby_if, &c, &details);
  if (copied != EOS_EResult::EOS_Success || !details) {
    ONLINE_INFO("EOS LAN: LAN lobby details not available ({}, {} in a row)", R(copied), lobby_details_failed + 1);
    // Epic no longer has this game in the LAN lobby (connection lost a while,
    // removed after a timeout): join it again instead of staying deaf.
    if (++lobby_details_failed >= 5 && !creating) {
      ONLINE_WARN("EOS LAN: not in the LAN lobby any more - joining it again");
      lobby_details_failed = 0;
      in_lobby = false;
      JoinOrCreate();
    }
    return;
  }
  lobby_details_failed = 0;
  EOS_LobbyDetails_GetMemberCountOptions mc{};
  mc.ApiVersion = EOS_LOBBYDETAILS_GETMEMBERCOUNT_API_LATEST;
  const uint32_t count = p_EOS_LobbyDetails_GetMemberCount(details, &mc);
  std::vector<EOS_ProductUserId> now;
  for (uint32_t i = 0; i < count; ++i) {
    EOS_LobbyDetails_GetMemberByIndexOptions mi{};
    mi.ApiVersion = EOS_LOBBYDETAILS_GETMEMBERBYINDEX_API_LATEST;
    mi.MemberIndex = i;
    EOS_ProductUserId m = p_EOS_LobbyDetails_GetMemberByIndex(details, &mi);
    if (m && m != me) now.push_back(m);
  }
  auto attr = [&](EOS_ProductUserId m, const char* key, bool& found) {
    std::string text;
    found = false;
    EOS_LobbyDetails_CopyMemberAttributeByKeyOptions o{};
    o.ApiVersion = EOS_LOBBYDETAILS_COPYMEMBERATTRIBUTEBYKEY_API_LATEST;
    o.TargetUserId = m;
    o.AttrKey = key;
    EOS_Lobby_Attribute* a = nullptr;
    if (p_EOS_LobbyDetails_CopyMemberAttributeByKey(details, &o, &a) != EOS_EResult::EOS_Success || !a) return text;
    if (a->Data && a->Data->ValueType == EOS_ELobbyAttributeType::EOS_AT_STRING && a->Data->Value.AsUtf8) {
      text = a->Data->Value.AsUtf8;
      found = true;
    }
    p_EOS_Lobby_Attribute_Release(a);
    return text;
  };
  std::vector<LiveAdvertEntry> adverts;
  std::vector<OnlinePlayer> snapshot;
  const int64_t now_s = int64_t(std::time(nullptr));
  for (EOS_ProductUserId m : now) {
    PeerInfo& pi = peers[m];
    if (pi.puid.empty()) pi.puid = PuidString(m);
    bool found = false;
    const std::string name = attr(m, "SRNAME", found);
    const std::string proof = attr(m, "SROWN", found);
    bool where_found = false;
    pi.where = attr(m, "SRWHERE", where_found);
    const std::string mod = attr(m, "SRMOD", found);
    const bool owner = !proof.empty() && sr::online::VerifyOwnerProof(pi.puid, proof);
    const bool reserved = sr::online::IsReservedName(name);
    if (owner != pi.owner || name != pi.name) {
      if (owner) ONLINE_INFO("EOS LAN: {} ('{}') is the verified owner of the reserved name", pi.puid, name);
      else if (reserved) ONLINE_WARN("EOS LAN: {} uses the reserved name '{}' without owner proof: ignored", pi.puid, name);
    }
    pi.owner = owner;
    pi.name = name;
    if (reserved && !owner) pi.imposter = true;
    if (owner) pi.imposter = false;
    // Only a game that says it is modded counts as modded. A missing SRMOD (an older version of the game, or its
    // attributes not read yet) used to count as modded too: after the fair play update, updated players then
    // dropped everyone still on the old version and loaded into public matches alone (2026-10-02).
    const bool modded = found && !mod.empty() && mod.rfind("clean", 0) != 0;
    if (modded != pi.modded || mod != pi.mod_text)
      ONLINE_INFO("EOS LAN: {} ('{}') is {}", pi.puid, name, modded ? mod : (mod.empty() ? std::string("an older game (allowed)") : std::string("unmodded")));
    pi.modded = modded;
    pi.mod_text = mod;
    std::string text;
    for (int part = 0; part < kAdvertParts; ++part) {
      char key[16];
      std::snprintf(key, sizeof(key), "SRLIVE%d", part);
      bool got = false;
      const std::string piece = attr(m, key, got);
      if (!got) break;
      text += piece;
    }
    if (!text.empty() && !pi.imposter) adverts.push_back(LiveAdvertEntry{text, modded, name});
    {
      // Its virtual IP (SRIP, hex): known before any packet from it.
      bool ip_found = false;
      const std::string ip_text = attr(m, "SRIP", ip_found);
      if (ip_found && ip_text.size() == 8) {
        const uint32_t ip = uint32_t(std::strtoul(ip_text.c_str(), nullptr, 16));
        if (IsVirtual(ip) && ip != 0xFFFFFFFFu) by_ip[ip] = m;
      }
    }
    bool freq_found = false;
    pi.freq = attr(m, "SRFREQ", freq_found);
    {
      std::string maps_text;
      for (int part = 0; part < kAdvertParts; ++part) {
        char key[16];
        std::snprintf(key, sizeof(key), "SRMAPS%d", part);
        bool got = false;
        const std::string piece = attr(m, key, got);
        if (!got) break;
        maps_text += piece;
      }
      pi.maps = ParseMaps(maps_text);
    }
    {
      bool qos_found = false;
      const std::string qos = attr(m, "SRQOS", qos_found);
      // "<kid>:<data>" entries separated by ';' (a host can have its party
      // lobby and a match session at the same time).
      size_t start = 0;
      while (start < qos.size()) {
        size_t end = qos.find(';', start);
        if (end == std::string::npos) end = qos.size();
        const std::string entry = qos.substr(start, end - start);
        if (entry.size() > 17 && entry[16] == ':') {
          std::lock_guard<std::mutex> il(invite_mutex);
          qos_by_kid[entry.substr(0, 16)] = UnhexBytes(entry.substr(17));
        }
        start = end + 1;
      }
    }
    bool inv_found = false;
    const std::string inv = attr(m, "SRINV", inv_found);
    const std::string inv_session = attr(m, "SRINVS", inv_found);
    if (!pi.imposter && !name.empty()) {
      OnlinePlayer op;
      op.puid = pi.puid;
      op.xuid = XuidFromPuid(pi.puid);
      op.name = name;
      op.where = pi.where;
      op.modded = modded;
      // Advert byte 0 = version, then XSESSION_INFO (session id first).
      const std::vector<uint8_t> adv = UnhexBytes(text.substr(0, 2 + 16));
      op.in_session = !text.empty() || !inv_session.empty();
      if (adv.size() >= 9) std::memcpy(op.session_id, adv.data() + 1, 8);
      snapshot.push_back(op);
    }
    // An invite for this game?
    std::lock_guard<std::mutex> il(invite_mutex);
    {
      bool act_found = false;
      const std::string act = attr(m, "SRACT", act_found);
      if (act_found) activity_by_puid[pi.puid] = act;
      else activity_by_puid.erase(pi.puid);
    }
    const bool watched = invite_seen.count(pi.puid) != 0;  // seen in an earlier refresh
    std::string& seen = invite_seen[pi.puid];
    if (inv != seen) {
      seen = inv;
      const size_t bar = inv.find('|');
      const int64_t sent_at = bar == std::string::npos ? 0 : std::atoll(inv.substr(0, bar).c_str());
      const bool for_me = bar != std::string::npos && !my_puid.empty() && inv.find(my_puid, bar) != std::string::npos;
      const bool fresh = watched || std::llabs(now_s - sent_at) <= kInviteSeconds;
      if (for_me && !watched && !fresh)
        ONLINE_INFO("EOS LAN: old invite from '{}' ignored ({} s by the two clocks)", name, now_s - sent_at);
      if (for_me && !pi.imposter && inv_session.size() == 120 && fresh) {
        pending_invite = Invite{pi.puid, name.empty() ? std::string("Player") : name, inv_session,
                                XuidFromPuid(pi.puid), now_s};
        has_pending = true;
        ONLINE_INFO("EOS LAN: invite from {} ('{}')", pi.puid, pending_invite.name);
        sr::online::SetValue("online_invite_from", pending_invite.name);
        sr::online::Notice(pending_invite.name + " invited you to their lobby. Press F10 to join.");
      }
    }
  }
  {
    std::lock_guard<std::mutex> il(invite_mutex);
    players_snapshot = std::move(snapshot);
    // Map check data by virtual IP (by_ip: learned from packets).
    maps_by_ip.clear();
    name_by_ip.clear();
    for (const auto& [ip, id] : by_ip) {
      auto it = peers.find(id);
      if (it == peers.end()) continue;
      maps_by_ip[ip] = it->second.maps;
      name_by_ip[ip] = it->second.name;
    }
    // Friends.
    LoadFriendsLocked();
    bool dirty = false;
    // Add Friend (a code typed in MULTIPLAYER > OPTIONS).
    if (!pending_add.empty()) {
      const std::string code = NormalizeCode(pending_add);
      pending_add.clear();
      if (code.size() != 9) {
        sr::online::Notice("A friend code has 8 letters and digits, like ABCD-EF23.");
      } else if (code == FriendCodeOf(my_puid)) {
        sr::online::Notice("That is your own friend code.");
      } else {
        const PeerInfo* found = nullptr;
        for (const auto& [id, pi] : peers)
          if (!pi.imposter && FriendCodeOf(pi.puid) == code) found = &pi;
        if (found) {
          Friend& f = FriendEntryLocked(found->puid, found->name);
          if (!f.added) { f.added = true; f.added_at = now_s; }
          sr::online::Notice(f.mutual ? found->name + " is already your friend."
                                               : "Friend request sent to " + found->name + ".");
        } else if (!FindFriendLocked("code:" + code)) {
          Friend f;
          f.puid = "code:" + code;
          f.added = true;
          f.added_at = now_s;
          friends.push_back(f);
          sr::online::Notice("Nobody with that code is online right now. The friend request goes out when they are.");
        }
        dirty = true;
      }
    }
    for (const auto& [id, pi] : peers) {
      if (pi.imposter || pi.name.empty()) continue;
      // A friend code added earlier: this is the player.
      if (Friend* byc = FindFriendLocked("code:" + FriendCodeOf(pi.puid))) {
        const int64_t at = byc->added_at;
        friends.erase(friends.begin() + (byc - friends.data()));
        Friend& f = FriendEntryLocked(pi.puid, pi.name);
        f.added = true;
        f.added_at = at;
        dirty = true;
      }
      if (Friend* f = FindFriendLocked(pi.puid)) {
        if (f->name != pi.name) { f->name = pi.name; dirty = true; }
        f->seen_at = now_s;
      }
      // Played together (game packets while in a session).
      if (recent_seen.count(id)) {
        Friend& f = FriendEntryLocked(pi.puid, pi.name);
        if (!f.recent) { f.recent = true; dirty = true; }
        f.seen_at = now_s;
      }
      // A friend request for this game? (A change while watching this player
      // is new whatever the two clocks say, see invite_seen.)
      const bool watched = freq_seen.count(pi.puid) != 0;
      std::string& seen = freq_seen[pi.puid];
      if (pi.freq != seen) {
        seen = pi.freq;
        const size_t bar = pi.freq.find('|');
        const int64_t sent_at = bar == std::string::npos ? 0 : std::atoll(pi.freq.substr(0, bar).c_str());
        const bool for_me = bar != std::string::npos && !my_puid.empty() &&
                            pi.freq.find(my_puid, bar) != std::string::npos;
        if (for_me && (watched || std::llabs(now_s - sent_at) <= 600)) {
          Friend* f = FindFriendLocked(pi.puid);
          if (f && f->added) {
            if (!f->mutual) {
              f->mutual = true;
              dirty = true;
              ONLINE_INFO("EOS LAN: {} ('{}') and this player are friends now", pi.puid, pi.name);
              sr::online::Notice(pi.name + " is now your friend.");
            }
          } else if (!(f && f->mutual)) {
            pending_friend = Invite{pi.puid, pi.name, "", XuidFromPuid(pi.puid), now_s};
            has_pending_friend = true;
            sr::online::SetValue("online_invite_from", pi.name);
            ONLINE_INFO("EOS LAN: friend request from {} ('{}')", pi.puid, pi.name);
            sr::online::Notice(pi.name + " wants to be your friend. Press F10 to accept.");
          }
        }
      }
    }
    recent_seen.clear();
    // Our own friend requests: added, not friends yet (or just now), online.
    std::string list;
    for (const auto& f : friends) {
      if (!f.added || f.puid.rfind("code:", 0) == 0) continue;
      if (f.mutual && now_s - f.added_at > 600) continue;
      bool online = false;
      for (const auto& [id, pi] : peers) online |= pi.puid == f.puid;
      if (!online || list.size() + f.puid.size() + 1 > 220) continue;
      list += (list.empty() ? "" : ",") + f.puid;
    }
    if (list != my_freq_list) {
      my_freq_list = list;
      my_freq = list.empty() ? std::string() : std::to_string(now_s) + "|" + list;
    }
    if (dirty) SaveFriendsLocked();
  }
  {
    std::lock_guard<std::mutex> l(advert_mutex);
    others_adverts = std::move(adverts);
  }
  ++refresh_count;
  p_EOS_LobbyDetails_Release(details);
  for (auto it = peers.begin(); it != peers.end();) {
    bool still = false;
    for (EOS_ProductUserId m : now) still |= m == it->first;
    it = still ? std::next(it) : peers.erase(it);
  }
  owner_online = !my_proof.empty();
  for (auto& [id, pi] : peers) owner_online |= pi.owner;
  if (now.size() != members.size()) ONLINE_INFO("EOS LAN: {} other player(s) on the virtual LAN", now.size());
  for (EOS_ProductUserId m : now) {
    bool known = false;
    for (EOS_ProductUserId o : members) known |= o == m;
    if (!known) AcceptFrom(m);
  }
  members = now;
  PublishPlayers();
}

void SendTo(EOS_ProductUserId to, const void* data, uint32_t len) {
  EOS_P2P_SendPacketOptions s{};
  s.ApiVersion = EOS_P2P_SENDPACKET_API_LATEST;
  s.LocalUserId = me;
  s.RemoteUserId = to;
  s.SocketId = &socket_id;
  s.Channel = 0;
  s.DataLengthBytes = len;
  s.Data = data;
  s.bAllowDelayedDelivery = EOS_TRUE;
  s.Reliability = EOS_EPacketReliability::EOS_PR_UnreliableUnordered;
  s.bDisableAutoAcceptConnection = EOS_FALSE;
  const EOS_EResult result = p_EOS_P2P_SendPacket(p2p_if, &s);
  if (result != EOS_EResult::EOS_Success) {
    static std::atomic<int> failures{0};
    if (failures++ < 40) ONLINE_WARN("EOS LAN: EOS_P2P_SendPacket failed: {}", R(result));
  }
}

void Flush() {
  std::deque<Out> q;
  {
    std::lock_guard<std::mutex> l(out_mutex);
    q.swap(out_queue);
  }
  for (Out& o : q) {
    std::vector<EOS_ProductUserId> targets;
    if (o.dst_ip == 0xFFFFFFFFu || o.dst_ip == 0x0A4DFFFFu) {
      bool filtered = false;
      const uint64_t now_ms = GetTickCount64();
      const uint64_t started_ms = session_started_ms.load(std::memory_order_relaxed);
      // Leave a five-second discovery window at each session transition. Once
      // established, one broadcast per second still reaches the whole shared
      // LAN so a late/new peer can introduce itself; other broadcasts go only
      // to the host and peers exchanging packets with this session recently.
      if (SessionBroadcastFilterEnabled() && session_active.load(std::memory_order_relaxed) &&
          started_ms && now_ms - started_ms >= 5000 && now_ms < next_global_broadcast_ms) {
        const auto now = std::chrono::steady_clock::now();
        std::vector<uint32_t> ips;
        {
          std::lock_guard<std::mutex> cl(chat_mutex);
          for (const auto& [ip, seen] : session_peer_seen)
            if (now - seen < std::chrono::seconds(60)) ips.push_back(ip);
        }
        const uint32_t host = session_host_ip.load(std::memory_order_relaxed);
        if (host && host != my_ip && std::find(ips.begin(), ips.end(), host) == ips.end()) ips.push_back(host);
        for (uint32_t ip : ips) {
          auto it = by_ip.find(ip);
          if (it != by_ip.end() && std::find(targets.begin(), targets.end(), it->second) == targets.end())
            targets.push_back(it->second);
        }
        // Never turn a broadcast into a drop. If nobody is known yet, use the
        // full LAN and let their replies seed session_peer_seen / by_ip.
        filtered = !targets.empty();
      }
      if (!filtered) {
        targets = members;
        if (SessionBroadcastFilterEnabled() && session_active.load(std::memory_order_relaxed))
          next_global_broadcast_ms = now_ms + 1000;
      } else {
        ++filtered_broadcasts;
        filtered_member_sends += uint32_t(members.size() - std::min(members.size(), targets.size()));
      }
    } else {
      auto it = by_ip.find(o.dst_ip);
      if (it != by_ip.end()) targets.push_back(it->second);
      // Not learned yet (Live search / invite joins send to the host without a
      // broadcast first): everyone gets it, only the owner of the IP keeps it.
      else targets = members;
    }
    if (targets.empty()) continue;
    const uint32_t id = next_msg++;
    const uint32_t count = std::max<uint32_t>(1, uint32_t((o.data.size() + kFragData - 1) / kFragData));
    if (count > 255) continue;
    for (uint32_t f = 0; f < count; ++f) {
      const size_t off = size_t(f) * kFragData;
      const size_t n = std::min<size_t>(kFragData, o.data.size() - std::min(off, o.data.size()));
      uint8_t pkt[kMaxPacket];
      Header h{};
      std::memcpy(h.magic, "SRL1", 4);
      h.src_ip = my_ip;
      h.dst_ip = o.dst_ip;
      h.src_port = o.src_port;
      h.dst_port = o.dst_port;
      h.msg_id = id;
      h.frag = uint8_t(f);
      h.count = uint8_t(count);
      std::memcpy(pkt, &h, sizeof(h));
      if (n) std::memcpy(pkt + sizeof(h), o.data.data() + off, n);
      for (EOS_ProductUserId t : targets) SendTo(t, pkt, uint32_t(sizeof(h) + n));
    }
    sent_packets += 1;
  }
}

void Inject(uint32_t src_ip, uint16_t src_port, uint16_t dst_port, const uint8_t* data, size_t len) {
  if (helper == INVALID_SOCKET) return;
  std::vector<uint8_t> buf(12 + len);
  std::memcpy(buf.data(), "SRLI", 4);
  std::memcpy(buf.data() + 4, &src_ip, 4);
  std::memcpy(buf.data() + 8, &src_port, 2);
  if (len) std::memcpy(buf.data() + 12, data, len);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(sr::online::HostPort(dst_port));  // where the game's socket is bound on this PC
  to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const int r =
      sendto(helper, reinterpret_cast<const char*>(buf.data()), int(buf.size()), 0, (sockaddr*)&to, sizeof(to));
  static std::atomic<int> logged{0};
  if (logged < (r < 0 ? 40 : 12)) {
    logged += 1;
    ONLINE_INFO("EOS LAN: packet from {}.{}.{}.{}:{} to game port {}, {} bytes -> {}", src_ip >> 24,
                (src_ip >> 16) & 255, (src_ip >> 8) & 255, src_ip & 255, src_port, dst_port, len,
                r < 0 ? WSAGetLastError() : r);
  }
}

void QueueOut(uint32_t dst_ip, uint16_t port, const std::vector<uint8_t>& data) {
  std::lock_guard<std::mutex> l(out_mutex);
  out_queue.push_back(Out{dst_ip, port, port, data});
}
// Worker thread.
void HandleChat(EOS_ProductUserId from, uint32_t from_ip, const uint8_t* p, size_t n) {
  if (n < 13 || std::memcmp(p, "SRC1", 4) != 0) return;
  const uint32_t origin = uint32_t(p[4]) << 24 | uint32_t(p[5]) << 16 | uint32_t(p[6]) << 8 | p[7];
  const uint32_t id = uint32_t(p[8]) << 24 | uint32_t(p[9]) << 16 | uint32_t(p[10]) << 8 | p[11];
  if (origin == my_ip) return;
  std::string payload_name, text;
  size_t i = 12;
  while (i < n && p[i]) payload_name += char(p[i++]);
  ++i;
  while (i < n && p[i] && text.size() < 200) text += char(p[i++]);
  for (char& c : text) if (uint8_t(c) < 32) c = ' ';
  if (text.empty()) return;
  {
    std::lock_guard<std::mutex> cl(chat_mutex);
    if (!chat_seen.insert({origin, id}).second) return;
  }
  // Name: the origin's published one (relayed messages: look the origin up).
  std::string name;
  auto bit = by_ip.find(origin);
  EOS_ProductUserId who = bit != by_ip.end() ? bit->second : (origin == from_ip ? from : nullptr);
  if (who) {
    auto pit = peers.find(who);
    if (pit != peers.end()) {
      if (pit->second.imposter) return;
      name = pit->second.name;
    }
  }
  if (name.empty()) name = sr::online::SafeName(payload_name.substr(0, 15));
  if (name.empty()) name = "Player";
  std::vector<std::pair<uint32_t, std::chrono::steady_clock::time_point>> relay;
  {
    std::lock_guard<std::mutex> cl(chat_mutex);
    chat_in.push_back(name + "\t" + text);
    while (chat_in.size() > 50) chat_in.pop_front();
    for (auto& kv : session_peer_seen) relay.push_back(kv);
  }
  // Pass it on once to the others in the session.
  const auto now = std::chrono::steady_clock::now();
  const std::vector<uint8_t> data(p, p + n);
  for (auto& [ip, seen] : relay)
    if (ip != from_ip && ip != origin && now - seen < std::chrono::seconds(60)) QueueOut(ip, kChatPort, data);
}

void Receive() {
  bool me_modded = false, me_checked = false;
  for (int i = 0; i < 256; ++i) {
    EOS_P2P_ReceivePacketOptions r{};
    r.ApiVersion = EOS_P2P_RECEIVEPACKET_API_LATEST;
    r.LocalUserId = me;
    r.MaxDataSizeBytes = kMaxPacket;
    r.RequestedChannel = nullptr;
    EOS_ProductUserId peer = nullptr;
    EOS_P2P_SocketId sid{};
    uint8_t channel = 0;
    uint32_t written = 0;
    uint8_t pkt[kMaxPacket];
    if (p_EOS_P2P_ReceivePacket(p2p_if, &r, &peer, &sid, &channel, pkt, &written) != EOS_EResult::EOS_Success) return;
    if (!peer || written < sizeof(Header)) continue;
    Header h;
    std::memcpy(&h, pkt, sizeof(h));
    if (std::memcmp(h.magic, "SRL1", 4) != 0) continue;
    {
      auto pit = peers.find(peer);
      PeerInfo* pi = pit == peers.end() ? nullptr : &pit->second;
      const char* why = nullptr;
      // Only the published name (SRNAME without a valid SROWN, RefreshMembers)
      // makes a player an imposter. Game packets are not scanned for the name:
      // hosts relay every player's name (rosters, kill feed) and anyone can type
      // it in chat, and Epic's member list briefly loses the owner every minute
      // or so (owner_online false). Until 2026-10-25 a reserved name seen in
      // that moment marked the sender an imposter for good: its packets were
      // dropped (host gone - everyone in the match kicked) and it vanished
      // from friends lists until its game restarted.
      if (pi && pi->imposter) why = "reserved name without owner proof";
      // Mods, trainers and cheat tools only in a Private Party: public Live
      // matches and System Link are unmodded games only (chat always passes).
      if (!why && !private_session && h.dst_port != kChatPort) {
        if (!me_checked) { me_modded = sr::online::Modded(); me_checked = true; }
        if (me_modded) {
          why = "this game is modded (mods only work in a Private Party)";
          static auto told = std::chrono::steady_clock::time_point{};
          const auto now = std::chrono::steady_clock::now();
          if (told == std::chrono::steady_clock::time_point{} || now - told > std::chrono::seconds(60)) {
            told = now;
            sr::online::Notice("Public matches and System Link need an unmodded game. Turn off: " +
                                        sr::online::ModdedReason() +
                                        ". Mods work in a Private Party with invited friends.");
          }
        } else if (pi && pi->modded) {
          why = "modded game (mods only work in a Private Party)";
        }
      }
      if (why) {
        if (pi && !pi->logged_drop) {
          pi->logged_drop = true;
          ONLINE_WARN("EOS LAN: ignoring {} ('{}'): {}", pi->puid, pi->name, why);
        }
        continue;
      }
      if (pi) pi->logged_drop = false;
    }
    by_ip[h.src_ip] = peer;  // learn who has this virtual IP
    if (h.dst_ip != my_ip && h.dst_ip != 0xFFFFFFFFu && h.dst_ip != 0x0A4DFFFFu) continue;
    if (blocked_host_ip != 0 && h.src_ip == blocked_host_ip) continue;  // host's map isn't here (SrMapCheck)
    if (h.dst_ip == my_ip) {
      // Game packets addressed to this game: the other player is in the same
      // lobby / match (System Link lobbies have no session until a match).
      if (session_active) recent_seen.insert(peer);   // played together
      std::lock_guard<std::mutex> cl(chat_mutex);
      session_peer_seen[h.src_ip] = std::chrono::steady_clock::now();
    }
    if (h.dst_port == kChatPort) {
      if (h.count <= 1) HandleChat(peer, h.src_ip, pkt + sizeof(h), written - sizeof(h));
      continue;
    }
    if (h.dst_port == kModPort) {
      const uint8_t* m = pkt + sizeof(h);
      const size_t mn = written - sizeof(h);
      if (h.count <= 1 && h.src_ip != my_ip && mn >= 8 && std::memcmp(m, "SRM1", 4) == 0) {
        uint32_t ch;
        std::memcpy(&ch, m + 4, 4);
        std::lock_guard<std::mutex> cl(chat_mutex);
        auto& q = mod_in[ch];
        q.push_back(ModIn{h.src_ip, std::vector<uint8_t>(m + 8, m + mn)});
        while (q.size() > 512) q.pop_front();
      }
      continue;
    }
    const uint8_t* data = pkt + sizeof(h);
    const size_t n = written - sizeof(h);
    if (h.count <= 1) {
      Inject(h.src_ip, h.src_port, h.dst_port, data, n);
      received_packets += 1;
      continue;
    }
    auto key = std::make_pair(reinterpret_cast<uintptr_t>(peer), h.msg_id);
    Partial& p = partials[key];
    if (!p.count) { p.count = h.count; p.parts.resize(h.count); p.since = std::chrono::steady_clock::now(); }
    if (h.frag < p.count && p.parts[h.frag].empty()) {
      p.parts[h.frag].assign(data, data + n);
      if (p.parts[h.frag].empty()) p.parts[h.frag].push_back(0);  // (never empty for real fragments)
      ++p.got;
    }
    if (p.got == p.count) {
      std::vector<uint8_t> whole;
      for (auto& part : p.parts) whole.insert(whole.end(), part.begin(), part.end());
      Inject(h.src_ip, h.src_port, h.dst_port, whole.data(), whole.size());
      received_packets += 1;
      partials.erase(key);
    }
  }
}

// Publishes this game's member attributes (Live advert parts, name, owner
// proof, modded state) when they changed.
void ApplyAttributes() {
  std::map<std::string, std::string> want;
  {
    std::lock_guard<std::mutex> l(advert_mutex);
    if (advert_busy) return;
    for (int part = 0; part < kAdvertParts; ++part) {
      char key[16];
      std::snprintf(key, sizeof(key), "SRLIVE%d", part);
      want[key] = my_advert.size() > part * kAdvertPart ? my_advert.substr(part * kAdvertPart, kAdvertPart) : std::string();
    }
  }
  if (my_puid.empty()) {
    my_puid = PuidString(me);
    {
      std::lock_guard<std::mutex> pl(my_puid_mutex);
      my_puid_shared = my_puid;
    }
    my_proof = sr::online::OwnerProof(my_puid);
    if (!my_proof.empty()) ONLINE_INFO("EOS LAN: owner proof published for {}", my_puid);
  }
  std::string name = sr::online::PlayerNameSetting();
  if (name.empty()) {
    const char* env = std::getenv("USERNAME");
    name = env && *env ? env : "Player";
  }
  want["SRNAME"] = sr::online::SafeName(name);
  want["SROWN"] = my_proof;
  {
    std::string where = sr::online::GetValue("online_session");
    if (where.empty()) where = sr::online::GetValue("online_activity");
    want["SRWHERE"] = where.substr(0, 60);
    // What the game itself is doing ("In a multiplayer lobby", "Searching for
    // players", "In a multiplayer match"...): the LOBBIES list tells joinable
    // lobbies by it. SRWHERE says "Hosting a Player Match" in all three cases.
    want["SRACT"] = sr::online::GetValue("online_activity").substr(0, 60);
  }
  want["SRMOD"] = sr::online::Modded() ? "modded 1 " + sr::online::ModdedReason().substr(0, 200)
                                                : std::string("clean 1");
  {
    std::lock_guard<std::mutex> il(invite_mutex);
    if (!my_invite.empty() && int64_t(std::time(nullptr)) - my_invite_at > kInviteSeconds) {
      my_invite.clear();  // withdrawn: receivers no longer need to trust the time in it
      my_invite_session.clear();
    }
    want["SRINV"] = my_invite;
    want["SRINVS"] = my_invite.empty() ? std::string() : my_invite_session;
    want["SRFREQ"] = my_freq;
    want["SRQOS"] = my_qos;
    {
      char ip_text[16];
      std::snprintf(ip_text, sizeof(ip_text), "%08x", my_ip);
      want["SRIP"] = ip_text;
    }
    ComputeMapsLocked();
    for (int part = 0; part < kAdvertParts; ++part) {
      char key[16];
      std::snprintf(key, sizeof(key), "SRMAPS%d", part);
      want[key] = my_maps_text.size() > size_t(part) * kAdvertPart ? my_maps_text.substr(part * kAdvertPart, kAdvertPart)
                                                                   : std::string();
    }
    static std::string code_shown;
    const std::string code = FriendCodeOf(my_puid);
    if (!my_puid.empty() && code != code_shown) {
      code_shown = code;
      sr::online::SetValue("online_friend_code", code);
      ONLINE_INFO("EOS LAN: friend code {}", code);
    }
  }
  bool changed = false;
  for (auto& [k, v] : want) {
    auto it = applied_attrs.find(k);
    if (v.empty() ? (it != applied_attrs.end() && !it->second.empty()) : (it == applied_attrs.end() || it->second != v))
      changed = true;
  }
  if (!changed) return;
  EOS_Lobby_UpdateLobbyModificationOptions u{};
  u.ApiVersion = EOS_LOBBY_UPDATELOBBYMODIFICATION_API_LATEST;
  u.LocalUserId = me;
  u.LobbyId = kLobbyId;
  EOS_HLobbyModification mod = nullptr;
  if (p_EOS_Lobby_UpdateLobbyModification(lobby_if, &u, &mod) != EOS_EResult::EOS_Success || !mod) return;
  static std::map<std::string, std::string> sent;
  sent = want;
  for (auto& [k, v] : sent) {
    auto it = applied_attrs.find(k);
    if (v.empty()) {
      if (it == applied_attrs.end() || it->second.empty()) continue;
      EOS_LobbyModification_RemoveMemberAttributeOptions r{};
      r.ApiVersion = EOS_LOBBYMODIFICATION_REMOVEMEMBERATTRIBUTE_API_LATEST;
      r.Key = k.c_str();
      p_EOS_LobbyModification_RemoveMemberAttribute(mod, &r);
    } else {
      if (it != applied_attrs.end() && it->second == v) continue;
      EOS_Lobby_AttributeData d{};
      d.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
      d.Key = k.c_str();
      d.Value.AsUtf8 = v.c_str();
      d.ValueType = EOS_ELobbyAttributeType::EOS_AT_STRING;
      EOS_LobbyModification_AddMemberAttributeOptions a{};
      a.ApiVersion = EOS_LOBBYMODIFICATION_ADDMEMBERATTRIBUTE_API_LATEST;
      a.Attribute = &d;
      a.Visibility = EOS_ELobbyAttributeVisibility::EOS_LAT_PUBLIC;
      p_EOS_LobbyModification_AddMemberAttribute(mod, &a);
    }
  }
  {
    std::lock_guard<std::mutex> l(advert_mutex);
    advert_busy = true;
  }
  EOS_Lobby_UpdateLobbyOptions o{};
  o.ApiVersion = EOS_LOBBY_UPDATELOBBY_API_LATEST;
  o.LobbyModificationHandle = mod;
  p_EOS_Lobby_UpdateLobby(lobby_if, &o, nullptr, [](const EOS_Lobby_UpdateLobbyCallbackInfo* d) {
    std::lock_guard<std::mutex> l(advert_mutex);
    advert_busy = false;
    if (d->ResultCode == EOS_EResult::EOS_Success) {
      std::string live;
      for (int part = 0; part < kAdvertParts; ++part) live += sent["SRLIVE" + std::to_string(part)];
      std::string before;
      for (int part = 0; part < kAdvertParts; ++part) before += applied_attrs["SRLIVE" + std::to_string(part)];
      if (live != before)
        ONLINE_INFO("EOS LAN: Live session advert {} ({} chars)", live.empty() ? "removed" : "published", live.size());
      if (sent["SRMOD"] != applied_attrs["SRMOD"]) ONLINE_INFO("EOS LAN: published '{}'", sent["SRMOD"]);
      applied_attrs = sent;
    } else {
      ONLINE_WARN("EOS LAN: member attribute update failed: {}", R(d->ResultCode));
    }
  });
  p_EOS_LobbyModification_Release(mod);
}

// Worker thread: leave the LAN lobby, release the platform and forget
// everything about this login, so the co-op mod can create its own platform
// (two platforms ticked from two threads corrupt the heap).
void ReleaseForCoop() {
  if (platform && lobby_if && me && in_lobby) {
    static std::atomic<bool> left;
    left = false;
    EOS_Lobby_LeaveLobbyOptions l{};
    l.ApiVersion = EOS_LOBBY_LEAVELOBBY_API_LATEST;
    l.LocalUserId = me;
    l.LobbyId = kLobbyId;
    p_EOS_Lobby_LeaveLobby(lobby_if, &l, nullptr, [](const EOS_Lobby_LeaveLobbyCallbackInfo*) { left = true; });
    for (int i = 0; i < 200 && !left; ++i) {
      p_EOS_Platform_Tick(platform);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  if (platform) p_EOS_Platform_Release(platform);
  platform = nullptr;
  connect_if = nullptr;
  lobby_if = nullptr;
  p2p_if = nullptr;
  me = nullptr;
  in_lobby = false;
  creating = false;
  members.clear();
  by_ip.clear();
  partials.clear();
  peers.clear();
  applied_attrs.clear();
  attrs_busy = false;
  my_puid.clear();
  my_proof.clear();
  owner_online = false;
  last_players.clear();
  {
    std::lock_guard<std::mutex> l(out_mutex);
    out_queue.clear();
  }
  {
    std::lock_guard<std::mutex> l(advert_mutex);
    applied_advert.clear();
    advert_busy = false;
    others_adverts.clear();
  }
  ONLINE_INFO("EOS LAN: Epic handed to co-op online (left the LAN lobby)");
}

void WorkerBody(std::string ini);
void Worker(std::string ini) {
  WorkerBody(std::move(ini));
  const bool released = release_wanted;
  if (released) ReleaseForCoop();
  std::lock_guard<std::mutex> lock(activate_mutex);
  release_wanted = false;
  if (lent_out) state = State::Lent;
  else if (released) state = State::Idle;  // given back already
  worker_running = false;
}

void WorkerBody(std::string ini) {
  EOS_InitializeOptions init{};
  init.ApiVersion = EOS_INITIALIZE_API_LATEST;
  init.ProductName = "Saints Reborn";
  init.ProductVersion = "1.0";
  const EOS_EResult r = p_EOS_Initialize(&init);
  if (r != EOS_EResult::EOS_Success && r != EOS_EResult::EOS_AlreadyConfigured) {
    ONLINE_WARN("EOS LAN: EOS_Initialize {}", R(r));
    state = State::Failed;
    return;
  }
  const std::string product = Ini(ini, "product"), sandbox = Ini(ini, "sandbox"), deployment = Ini(ini, "deployment"),
                    client = Ini(ini, "client_id"), secret = Ini(ini, "client_secret");
  if (product.empty() || client.empty()) {
    ONLINE_WARN("EOS LAN: {} missing or incomplete", ini);
    state = State::Failed;
    return;
  }
  EOS_Platform_Options o{};
  o.ApiVersion = EOS_PLATFORM_OPTIONS_API_LATEST;
  o.ProductId = product.c_str();
  o.SandboxId = sandbox.c_str();
  o.DeploymentId = deployment.c_str();
  o.ClientCredentials.ClientId = client.c_str();
  o.ClientCredentials.ClientSecret = secret.c_str();
  o.bIsServer = EOS_FALSE;
  o.Flags = EOS_PF_DISABLE_OVERLAY;
  platform = p_EOS_Platform_Create(&o);
  if (!platform) { ONLINE_WARN("EOS LAN: EOS_Platform_Create failed"); state = State::Failed; return; }
  connect_if = p_EOS_Platform_GetConnectInterface(platform);
  lobby_if = p_EOS_Platform_GetLobbyInterface(platform);
  p2p_if = p_EOS_Platform_GetP2PInterface(platform);
  socket_id.ApiVersion = EOS_P2P_SOCKETID_API_LATEST;
  std::snprintf(socket_id.SocketName, sizeof(socket_id.SocketName), "SRLAN");
  Login();
  auto next_refresh = std::chrono::steady_clock::now();
  auto next_stats = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (true) {
    if (release_wanted) return;
    p_EOS_Platform_Tick(platform);
    const State st = state;
    if (st == State::Ready) {
      const auto now = std::chrono::steady_clock::now();
      if (now >= next_refresh) { RefreshMembers(); next_refresh = now + std::chrono::seconds(2); }
      static auto next_attrs = now;
      if (now >= next_attrs) { ApplyAttributes(); next_attrs = now + std::chrono::milliseconds(500); }
    }
    // Game packets go player to player (Epic P2P) and don't need the LAN
    // lobby, only the login. Before 2026-10-17 (b) they were sent and received
    // only while the lobby was Ready: when Epic briefly lost the lobby and the
    // game joined it again (or that join failed and waited 10 s), every match
    // this game was in stopped dead - "Reconnecting to game session", then
    // "Host disconnected" for everyone when it was the host.
    if (me && (st == State::Ready || st == State::Joining || st == State::Failed)) {
      const auto now = std::chrono::steady_clock::now();
      Flush();
      Receive();
      for (auto it = partials.begin(); it != partials.end();)
        it = now - it->second.since > std::chrono::seconds(3) ? partials.erase(it) : std::next(it);
      if (now >= next_stats && (sent_packets || received_packets)) {
        // Players in this game's lobby / match that went quiet (the game
        // drops a player after a few seconds without packets).
        std::string quiet;
        {
          std::lock_guard<std::mutex> cl(chat_mutex);
          for (auto& [ip, seen] : session_peer_seen) {
            const auto ago = std::chrono::duration_cast<std::chrono::seconds>(now - seen).count();
            if (session_active && ago >= 3 && ago < 120)
              quiet += std::format(" 10.77.{}.{} {} s", (ip >> 8) & 255, ip & 255, ago);
          }
        }
        ONLINE_INFO("EOS LAN: {} packets sent, {} received (10 s), {} other player(s){}{}", sent_packets.exchange(0),
                    received_packets.exchange(0), members.size(), quiet.empty() ? "" : "; quiet:", quiet);
        if (filtered_broadcasts) {
          ONLINE_INFO("EOS LAN: session filter kept {} broadcast(s) in-session, avoided {} global member send(s)",
                      filtered_broadcasts, filtered_member_sends);
          filtered_broadcasts = 0;
          filtered_member_sends = 0;
        }
        next_stats = now + std::chrono::seconds(10);
      }
    }
    if (st == State::Failed) {
      if (rejoin_at != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= rejoin_at) {
        rejoin_at = {};
        if (me) {
          ONLINE_INFO("EOS LAN: joining the LAN lobby again");
          JoinOrCreate();
        } else {
          ONLINE_INFO("EOS LAN: logging in again");
          Login();
        }
      }
      if (!me) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        continue;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

}  // namespace

void Activate(const char* why);
bool AcceptPendingInvite();

// Starts the virtual LAN once (the first time the game asks for its address).
// Returns true when EOS is available (the virtual IP is then valid at once,
// even while logging in).
bool Start() {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  if (started) return state != State::Off;
  started = true;
  if (!FindSdk()) {
    // MULTIPLAYER > PLAYERS says why there is no list.
    sr::online::SetValue("online_players", "#nosdk\n");
    return false;
  }
  // Virtual IP 10.77.x.y, random per run.
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  uint32_t x = uint32_t(t.QuadPart) ^ (GetCurrentProcessId() * 2654435761u) ^ uint32_t(GetTickCount64());
  x ^= x >> 13;
  x *= 0x5bd1e995u;
  x ^= x >> 15;
  uint32_t lo = (x & 0xFFFF);
  if ((lo & 0xFF) == 0 || (lo & 0xFF) == 255) lo ^= 0x21;
  if ((lo >> 8) == 255) lo ^= 0x2100;
  my_ip = (10u << 24) | (77u << 16) | lo;
  // Loopback helper that hands received packets to the game's sockets.
  helper = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (helper != INVALID_SOCKET) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    bind(helper, (sockaddr*)&a, sizeof(a));
    int len = sizeof(a);
    getsockname(helper, (sockaddr*)&a, &len);
    helper_port = ntohs(a.sin_port);
  }
  // Epic itself starts only when System Link is used (Activate): the co-op
  // mod's online play runs its own EOS platform, and two platforms ticked
  // from two threads in one process corrupt the heap (crash on Host Co-op).
  state = State::Idle;
  // The game asks for the online player list when MULTIPLAYER opens
  // (cvar online_wanted); the state for that list goes to online_players.
  std::thread([] {
    State shown = State::Off;
    while (true) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      if (state == State::Idle && sr::online::GetValue("online_wanted") == "true") Activate("MULTIPLAYER opened");
      {
        const std::string add = sr::online::GetValue("online_friend_add");
        if (!add.empty()) {
          sr::online::SetValue("online_friend_add", "");
          std::lock_guard<std::mutex> il(invite_mutex);
          pending_add = add;
          if (state == State::Idle) sr::online::SetValue("online_wanted", "true");
        }
      }
      if (sr::online::GetValue("online_invite_accept") == "true") {
        sr::online::SetValue("online_invite_accept", "false");
        AcceptPendingInvite();
      }
      {
        std::lock_guard<std::mutex> il(invite_mutex);
        const int64_t t = int64_t(std::time(nullptr));
        if (has_pending && t - pending_invite.at > kInviteSeconds) has_pending = false;
        if (has_pending_friend && t - pending_friend.at > 600) has_pending_friend = false;
        if (!has_pending && !has_pending_friend && !sr::online::GetValue("online_invite_from").empty())
          sr::online::SetValue("online_invite_from", "");
      }
      const State now = state.load();
      if (now == shown) continue;
      shown = now;
      if (now == State::Ready) continue;  // the worker publishes the list itself
      const char* s = now == State::Failed ? "#failed"
                      : now == State::Lent   ? "#coop"
                      : now == State::Idle   ? "#off"
                                             : "#connecting";
      sr::online::SetValue("online_players", std::string(s) + "\n");
    }
  }).detach();
  ONLINE_INFO("EOS LAN: virtual IP {}.{}.{}.{} (Epic login when System Link is used)", my_ip >> 24,
              (my_ip >> 16) & 255, (my_ip >> 8) & 255, my_ip & 255);
  return true;
}

// Logs in to Epic and joins the LAN lobby, once, when System Link is first
// used. Stays off when something else in the game (the co-op mod playing
// online) already uses the EOS DLL.
void Activate(const char* why) {
  std::lock_guard<std::mutex> lock(activate_mutex);
  if (!started || state != State::Idle || worker_running) return;
  if (lent_out) { state = State::Lent; return; }
  if (!sdk_loaded_here && !ever_lent && GetModuleHandleA("EOSSDK-Win64-Shipping.dll")) {
    // An older co-op mod (without SrEosLend) already has Epic.
    ONLINE_WARN("EOS LAN: not started ({}): co-op online already uses Epic in this game run; restart the game "
                "for System Link over the internet", why);
    state = State::Failed;
    return;
  }
  std::string ini;
  if (!LoadSdk(ini)) { state = State::Failed; return; }
  state = State::Starting;
  worker_running = true;
  worker = std::thread(Worker, ini);
  worker.detach();
  ONLINE_INFO("EOS LAN: starting ({}), virtual IP {}.{}.{}.{}", why, my_ip >> 24, (my_ip >> 16) & 255,
              (my_ip >> 8) & 255, my_ip & 255);
}

bool Enabled() { return started && state != State::Off; }
uint32_t VirtualIp() { return Enabled() ? my_ip : 0; }
bool IsVirtual(uint32_t ip) { return (ip >> 16) == ((10u << 8) | 77u) || ip == 0xFFFFFFFFu; }
uint16_t HelperPort() { return helper_port; }

// Xbox Live session adverts (see ApplyAdvert). Empty = no hosted session.
void SetLiveAdvert(const std::string& text) {
  if (!text.empty()) Activate("Xbox Live session hosted");
  std::lock_guard<std::mutex> l(advert_mutex);
  my_advert = text.substr(0, kAdvertParts * kAdvertPart);
}
// The other players' adverts; waits up to wait_ms for Epic to be ready and a
// fresh member refresh (used by XSessionSearch).
std::vector<LiveAdvertEntry> LiveAdverts(uint32_t wait_ms) {
  Activate("Xbox Live session search");
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
  const uint32_t start = refresh_count.load();
  while (std::chrono::steady_clock::now() < until) {
    if (state == State::Failed || state == State::Off || state == State::Idle || state == State::Lent) break;
    if (state == State::Ready && refresh_count.load() != start) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  std::lock_guard<std::mutex> l(advert_mutex);
  return others_adverts;
}
bool LiveReady() { return state == State::Ready; }

uint64_t XuidForPuid(const std::string& puid) { return XuidFromPuid(puid); }

static std::string KidHex(const uint8_t kid[8]) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (int i = 0; i < 8; ++i) { s += d[kid[i] >> 4]; s += d[kid[i] & 15]; }
  return s;
}
// XNetQosListen(SET_DATA) on the host: publish the data for its session id.
// Up to 4 sessions (newest first): the party lobby keeps its data while a
// match session publishes its own, so a player invited back into the same
// lobby still gets the lobby's data. data == nullptr removes that session.
void SetQosData(const uint8_t kid[8], const uint8_t* data, size_t n) {
  static const char* d = "0123456789abcdef";
  static std::vector<std::pair<std::string, std::string>> entries;  // under invite_mutex
  std::string hex;
  for (size_t i = 0; data && i < n && i < 100; ++i) { hex += d[data[i] >> 4]; hex += d[data[i] & 15]; }
  std::lock_guard<std::mutex> il(invite_mutex);
  const std::string k = KidHex(kid);
  for (auto it = entries.begin(); it != entries.end();) it = it->first == k ? entries.erase(it) : it + 1;
  if (data && n) entries.insert(entries.begin(), {k, hex});
  if (entries.size() > 4) entries.resize(4);
  my_qos.clear();
  for (const auto& e : entries) {
    if (!my_qos.empty()) my_qos += ';';
    my_qos += e.first + ":" + e.second;
  }
  if (data && n) ONLINE_INFO("EOS LAN: QoS data for session {} published ({} byte(s), {} session(s))", k, n, entries.size());
  else ONLINE_INFO("EOS LAN: QoS data for session {} removed", k);
}
// XNetQosLookup on the joiner: the host's data for that session id.
bool QosData(const uint8_t kid[8], std::vector<uint8_t>& out) {
  std::lock_guard<std::mutex> il(invite_mutex);
  auto it = qos_by_kid.find(KidHex(kid));
  if (it == qos_by_kid.end()) return false;
  out = it->second;
  return true;
}

// The game's friends list (lobby > INVITE): friends (both ways) online or
// not, then players this one played with recently who are online now.
std::vector<OnlinePlayer> FriendsList() {
  std::lock_guard<std::mutex> il(invite_mutex);
  LoadFriendsLocked();
  const int64_t t = int64_t(std::time(nullptr));
  std::vector<OnlinePlayer> out;
  for (const auto& f : friends) {
    if (f.puid.rfind("code:", 0) == 0) continue;
    const OnlinePlayer* live = nullptr;
    if (state == State::Ready)
      for (const auto& p : players_snapshot) if (p.puid == f.puid) live = &p;
    const bool recent_ok = f.recent && live && t - f.seen_at < 30 * 86400;
    if (!f.mutual && !recent_ok) continue;
    OnlinePlayer op = live ? *live : OnlinePlayer{};
    op.puid = f.puid;
    op.xuid = XuidFromPuid(f.puid);
    if (op.name.empty()) op.name = f.name.empty() ? std::string("Player") : f.name;
    op.online = live != nullptr;
    op.mutual = f.mutual;
    if (!op.online) op.where.clear();
    out.push_back(op);
  }
  std::stable_sort(out.begin(), out.end(), [](const OnlinePlayer& a, const OnlinePlayer& b) {
    if (a.online != b.online) return a.online;
    if (a.mutual != b.mutual) return a.mutual;
    return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
  });
  return out;
}

// The session this game hosts (is_host) or joined (info = the host's
// XSESSION_INFO); nullptr + false when it left.
void SetSessionHost(const uint8_t* info, bool is_host) {
  uint32_t next_host = 0;
  bool next_active = false;
  if (is_host) {
    next_host = my_ip;
    next_active = true;
  } else if (info) {
    auto be32 = [&](int at) { return uint32_t(info[at]) << 24 | uint32_t(info[at + 1]) << 16 | uint32_t(info[at + 2]) << 8 | info[at + 3]; };
    const uint32_t ina = be32(8), online = be32(12);
    next_host = IsVirtual(ina) ? ina : IsVirtual(online) ? online : ina;
    next_active = true;
  } else {
    blocked_host_ip = 0;
  }
  const uint32_t old_host = session_host_ip.exchange(next_host);
  const bool old_active = session_active.exchange(next_active);
  if (old_active != next_active || old_host != next_host) {
    session_started_ms = next_active ? GetTickCount64() : 0;
    std::lock_guard<std::mutex> cl(chat_mutex);
    session_peer_seen.clear();
    chat_seen.clear();
  }
}

// The host's lobby settings name map `id` (found = this game has a map with
// that id). False: missing or another version -> this game stops listening
// to the host (the game goes back to the menu when the host is lost).
bool CheckHostMap(uint16_t id, bool found) {
  const uint32_t host = session_host_ip.load();
  if (!host || host == my_ip) return true;  // hosting, or not in a Live / System Link session over Epic
  std::string why, pack, host_name;
  {
    std::lock_guard<std::mutex> il(invite_mutex);
    ComputeMapsLocked();
    auto mine = my_maps.find(id);
    auto hit = maps_by_ip.find(host);
    auto nit = name_by_ip.find(host);
    host_name = nit != name_by_ip.end() && !nit->second.empty() ? nit->second : std::string("The host");
    if (mine != my_maps.end()) pack = my_map_pack[id];
    if (!found) {
      why = "missing";
    } else if (hit != maps_by_ip.end()) {
      auto theirs = hit->second.find(id);
      if (theirs != hit->second.end() && (mine == my_maps.end() || mine->second != theirs->second)) why = "version";
      else if (theirs == hit->second.end() && mine != my_maps.end()) why = "version";  // their base map, our pack
    }
  }
  if (why.empty()) return true;
  if (blocked_host_ip.exchange(host) != host) {
    ONLINE_WARN("EOS LAN: host picked map id {} - {} here{}; leaving that host", id,
                why == "missing" ? "not installed" : "a different version",
                pack.empty() ? std::string() : " (pack '" + pack + "')");
    sr::online::Notice(
        why == "missing"
            ? host_name + " picked a map you don't have. You left the lobby so the game doesn't break. Get the map pack from them and join again."
            : host_name + " picked a map that is a different version from yours" +
                  (pack.empty() ? std::string() : " ('" + pack + "')") +
                  ". You left the lobby so the game doesn't break. Get the same map pack and join again.");
  }
  return false;
}

std::vector<OnlinePlayer> OnlinePlayers() {
  std::lock_guard<std::mutex> il(invite_mutex);
  return state == State::Ready ? players_snapshot : std::vector<OnlinePlayer>();
}

// The Live lobby this game hosts or is in (XSESSION_INFO, 60 bytes); nullptr
// when it leaves (its invites are withdrawn).
void SetInviteSession(const uint8_t* info) {
  static const char* d = "0123456789abcdef";
  std::lock_guard<std::mutex> il(invite_mutex);
  my_session_hex.clear();
  if (info)
    for (int i = 0; i < 60; ++i) { my_session_hex += d[info[i] >> 4]; my_session_hex += d[info[i] & 15]; }
  if (!info) my_invite.clear();
}

// XInviteSend: returns how many of the xuids are Saints Reborn players online
// (-1: this game is in no lobby to invite to).
int SendInvites(const std::vector<uint64_t>& xuids) {
  std::lock_guard<std::mutex> il(invite_mutex);
  if (my_session_hex.size() != 120) return -1;
  std::string list;
  std::string names;
  int n = 0;
  for (uint64_t x : xuids) {
    for (const auto& p : players_snapshot) {
      if (p.xuid != x || list.size() + p.puid.size() + 1 > 220) continue;
      if (!list.empty()) { list += ','; names += ", "; }
      list += p.puid;
      names += p.name;
      ++n;
    }
  }
  if (!n) return 0;
  my_invite = std::to_string(int64_t(std::time(nullptr))) + "|" + list;
  my_invite_at = int64_t(std::time(nullptr));
  my_invite_session = my_session_hex;
  ONLINE_INFO("EOS LAN: invite sent to {}", names);
  sr::online::Notice("Invite sent to " + names + ".");
  return n;
}

bool AcceptPendingInvite() {
  {
    std::lock_guard<std::mutex> il(invite_mutex);
    const int64_t t = int64_t(std::time(nullptr));
    const bool invite_ok = has_pending && t - pending_invite.at <= kInviteSeconds;
    if (has_pending_friend && (!invite_ok || pending_friend.at >= pending_invite.at)) {
      // F10 on a friend request: friends both ways.
      has_pending_friend = false;
      LoadFriendsLocked();
      Friend& f = FriendEntryLocked(pending_friend.puid, pending_friend.name);
      f.added = true;
      f.mutual = true;
      f.added_at = t;
      SaveFriendsLocked();
      sr::online::SetValue("online_invite_from", has_pending ? pending_invite.name : std::string());
      ONLINE_INFO("EOS LAN: friend request from '{}' accepted", pending_friend.name);
      sr::online::Notice(pending_friend.name + " is now your friend.");
      return true;
    }
    if (!invite_ok) return false;
    accepted_invite = pending_invite;
    has_accepted = true;
    has_pending = false;
    sr::online::SetValue("online_invite_from", has_pending_friend ? pending_friend.name : std::string());
    ONLINE_INFO("EOS LAN: invite from '{}' accepted", accepted_invite.name);
    sr::online::Notice("Joining " + accepted_invite.name + "...");
  }
  // XN_LIVE_INVITE_ACCEPTED (param: user index); the game then calls
  // XInviteGetAcceptedInfo (xlivebase 0x58023).
  sr::online::BroadcastNotification(0x02000002, 0);
  return true;
}

// XInviteGetAcceptedInfo: the inviter and the host's session info.
bool AcceptedInvite(uint64_t& inviter_xuid, uint8_t info[60]) {
  std::lock_guard<std::mutex> il(invite_mutex);
  if (!has_accepted) return false;
  const std::vector<uint8_t> v = UnhexBytes(accepted_invite.session_hex);
  if (v.size() != 60) return false;
  std::memcpy(info, v.data(), 60);
  inviter_xuid = accepted_invite.xuid;
  return true;
}

// MULTIPLAYER > LOBBIES (game: online_players.cpp, export SrPublicLobbies in
// xgi_live.cpp): the host of an advertised session is the player whose own
// advert carries that session id. Its activity ("In a multiplayer match"...).
std::string SessionHostWhere(const uint8_t kid[8], std::string& host_puid) {
  std::lock_guard<std::mutex> il(invite_mutex);
  for (const auto& p : players_snapshot)
    if (p.in_session && std::memcmp(p.session_id, kid, 8) == 0) {
      host_puid = p.puid;
      auto act = activity_by_puid.find(p.puid);
      if (act != activity_by_puid.end() && !act->second.empty()) return act->second;
      return p.where;  // an older game: SRWHERE only
    }
  host_puid.clear();
  return {};
}
// A on a lobby: join it the way an accepted invite does (the game gets
// XN_LIVE_INVITE_ACCEPTED, asks XInviteGetAcceptedInfo for the host's session
// info and joins), like "Join Session In Progress" on the console.
bool JoinAdvertisedSession(const std::string& session_hex, const std::string& name) {
  if (session_hex.size() != 120) return false;
  {
    std::lock_guard<std::mutex> il(invite_mutex);
    const std::vector<uint8_t> kid = UnhexBytes(session_hex.substr(0, 16));
    std::string puid;
    for (const auto& p : players_snapshot)
      if (p.in_session && kid.size() == 8 && std::memcmp(p.session_id, kid.data(), 8) == 0) puid = p.puid;
    accepted_invite = Invite{puid, name.empty() ? std::string("Player") : name, session_hex,
                             puid.empty() ? 0 : XuidFromPuid(puid), int64_t(std::time(nullptr))};
    has_accepted = true;
    ONLINE_INFO("EOS LAN: joining {}'s public lobby from the LOBBIES list", accepted_invite.name);
    sr::online::Notice("Joining " + accepted_invite.name + "...");
  }
  sr::online::BroadcastNotification(0x02000002, 0);
  return true;
}

// In a Private Party (hosted or joined) modded and unmodded games play
// together; everywhere else game packets only flow between unmodded games.
void SetPrivateSession(bool on) {
  if (private_session.exchange(on) != on)
    ONLINE_INFO("EOS LAN: {}", on ? "Private Party - mods allowed" : "public play - unmodded games only");
}

// A packet from the game (host-order address / ports).
void Send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, const uint8_t* data, size_t len) {
  if (!Enabled() || !IsVirtual(dst_ip)) return;
  Activate("first System Link packet");
  std::lock_guard<std::mutex> l(out_mutex);
  if (out_queue.size() > 2048) return;
  out_queue.push_back(Out{dst_ip, src_port, dst_port, std::vector<uint8_t>(data, data + len)});
}

}  // namespace sr::eoslan

// The co-op mod (WhompaysCoop, eos_link.h) borrows Epic for co-op online:
// SrEosLend makes this layer leave the LAN lobby and release its platform
// (waits up to timeout_ms, 1 = done), SrEosReturn gives it back after co-op;
// the LAN / PLAYERS list then log in again when wanted.
extern "C" __declspec(dllexport) int SrEosLend(int timeout_ms) {
  using namespace sr::eoslan;
  {
    std::lock_guard<std::mutex> lock(activate_mutex);
    lent_out = true;
    ever_lent = true;
    if (!worker_running) {
      if (state != State::Off) state = State::Lent;
      return 1;
    }
    release_wanted = true;
  }
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (worker_running && std::chrono::steady_clock::now() < until)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return worker_running ? 0 : 1;
}

extern "C" __declspec(dllexport) void SrEosReturn() {
  using namespace sr::eoslan;
  std::lock_guard<std::mutex> lock(activate_mutex);
  if (!lent_out) return;
  lent_out = false;
  if (state == State::Lent && !worker_running) state = State::Idle;
  ONLINE_INFO("EOS LAN: Epic back from co-op online");
}

// Exe (project/src/online_players.cpp): the host's lobby settings named
// multiplayer map `id`; found = this game has a map with that id. Returns 0
// when this game must not use it (see CheckHostMap).
extern "C" __declspec(dllexport) int SrMapCheck(uint32_t id, int found) {
  return sr::eoslan::CheckHostMap(uint16_t(id), found != 0) ? 1 : 0;
}

// Chat for the exe (project/src/chat.cpp).
namespace {
std::vector<uint32_t> ChatTargets() {
  using namespace sr::eoslan;
  std::vector<uint32_t> out;
  if (state != State::Ready) return out;
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> cl(chat_mutex);
  for (auto& [ip, seen] : session_peer_seen)
    if (now - seen < std::chrono::seconds(60)) out.push_back(ip);
  const uint32_t host = session_host_ip.load();
  if (host && host != my_ip && std::find(out.begin(), out.end(), host) == out.end()) out.push_back(host);
  return out;
}
}  // namespace
// Number of players a message would reach now (0 = not in a lobby / match with anyone).
extern "C" __declspec(dllexport) int SrChatAvailable() { return int(ChatTargets().size()); }
// 1 while this game is in a lobby / match (hosting or joined), even alone.
extern "C" __declspec(dllexport) int SrChatInSession() { return sr::eoslan::session_active.load() ? 1 : 0; }
// Sends a line to everyone in this game's lobby / match. Returns the number of players.
extern "C" __declspec(dllexport) int SrChatSend(const char* text) {
  using namespace sr::eoslan;
  if (!text || !*text) return 0;
  const auto targets = ChatTargets();
  if (targets.empty()) return 0;
  std::string name = sr::online::PlayerNameSetting();
  if (name.empty()) {
    const char* env = std::getenv("USERNAME");
    name = env && *env ? env : "Player";
  }
  name = sr::online::SafeName(name.substr(0, 15));
  std::vector<uint8_t> d = {'S', 'R', 'C', '1'};
  uint32_t id;
  {
    std::lock_guard<std::mutex> cl(chat_mutex);
    id = chat_next_id++;
  }
  for (int i = 3; i >= 0; --i) d.push_back(uint8_t(my_ip >> (i * 8)));
  for (int i = 3; i >= 0; --i) d.push_back(uint8_t(id >> (i * 8)));
  d.insert(d.end(), name.begin(), name.end());
  d.push_back(0);
  for (const char* c = text; *c && d.size() < 900; ++c) d.push_back(uint8_t(*c));
  d.push_back(0);
  for (uint32_t ip : targets) QueueOut(ip, kChatPort, d);
  return int(targets.size());
}
// Next received line as "name\ttext" (UTF-8); 0 = none.
extern "C" __declspec(dllexport) int SrChatPoll(char* out, int size) {
  using namespace sr::eoslan;
  if (!out || size <= 1) return 0;
  std::lock_guard<std::mutex> cl(chat_mutex);
  if (chat_in.empty()) return 0;
  const std::string line = chat_in.front();
  chat_in.pop_front();
  const int n = std::min<int>(int(line.size()), size - 1);
  std::memcpy(out, line.data(), size_t(n));
  out[n] = 0;
  return n;
}

// Mod data channel for the built-in mods (core\Zombies).
// SrModSend: to_ip 0 = everyone in this game's lobby / match (as chat), else
// that virtual IP. Returns the number of players it went to.
extern "C" __declspec(dllexport) int SrModSend(uint32_t channel, const void* data, int len, uint32_t to_ip) {
  using namespace sr::eoslan;
  if (!data || len < 0 || len > int(kFragData) - 8 || state != State::Ready) return 0;
  std::vector<uint8_t> d = {'S', 'R', 'M', '1'};
  d.resize(8);
  std::memcpy(d.data() + 4, &channel, 4);
  d.insert(d.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + len);
  if (to_ip) {
    QueueOut(to_ip, kModPort, d);
    return 1;
  }
  const auto targets = ChatTargets();
  for (uint32_t ip : targets) QueueOut(ip, kModPort, d);
  return int(targets.size());
}
// Next message on `channel`: its length (0 = none), *from_ip = the sender's virtual IP.
extern "C" __declspec(dllexport) int SrModPoll(uint32_t channel, void* out, int size, uint32_t* from_ip) {
  using namespace sr::eoslan;
  if (!out || size <= 0) return 0;
  std::lock_guard<std::mutex> cl(chat_mutex);
  auto it = mod_in.find(channel);
  if (it == mod_in.end() || it->second.empty()) return 0;
  ModIn m = std::move(it->second.front());
  it->second.pop_front();
  const int n = std::min<int>(int(m.data.size()), size);
  if (n) std::memcpy(out, m.data.data(), size_t(n));
  if (from_ip) *from_ip = m.from_ip;
  return n > 0 ? n : -1;
}
// This game's virtual IP and the session host's (0 = none).
extern "C" __declspec(dllexport) uint32_t SrModMyIp() { return sr::eoslan::my_ip; }
extern "C" __declspec(dllexport) uint32_t SrModHostIp() { return sr::eoslan::session_host_ip.load(); }

// Multiplayer gangs (game: gangs_bridge.cpp / friends_ui.cpp).
// SrMyPuid: this player's Epic ProductUserId (empty until Epic is ready).
extern "C" __declspec(dllexport) int SrMyPuid(char* out, int size) {
  using namespace sr::eoslan;
  if (!out || size <= 1) return 0;
  std::lock_guard<std::mutex> pl(my_puid_mutex);
  const int n = std::min<int>(int(my_puid_shared.size()), size - 1);
  std::memcpy(out, my_puid_shared.data(), size_t(n));
  out[n] = 0;
  return n;
}
// SrFriendsSnapshot: the friends list as the game sees it (FriendsList), one
// line per player: "<xuid hex16>\t<name>\t<1 online / 0>\t<1 mutual / 0>\n".
extern "C" __declspec(dllexport) int SrFriendsSnapshot(char* out, int size) {
  using namespace sr::eoslan;
  if (!out || size <= 1) return 0;
  std::string text;
  for (const auto& p : FriendsList()) {
    char line[256];
    std::snprintf(line, sizeof(line), "%016llx\t%s\t%d\t%d\n", (unsigned long long)p.xuid, p.name.c_str(),
                  p.online ? 1 : 0, p.mutual ? 1 : 0);
    text += line;
  }
  const int n = std::min<int>(int(text.size()), size - 1);
  std::memcpy(out, text.data(), size_t(n));
  out[n] = 0;
  return n;
}
