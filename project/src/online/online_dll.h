// The interface between saintsrow.exe and SaintsRebornOnline.dll, the Epic
// part of the online layer (eos_lan.cpp: the EOS virtual LAN, Live lobbies,
// invites, friends, chat, the mod channel).
//
// The DLL is built only with the Epic Online Services SDK (SR_EOS) and comes
// with the online pack, next to saintsrow.exe. A player's own exe is built
// without the Epic SDK (it can't be in the repository) and loads the DLL at
// run time (eos_lan_loader.cpp); without it online play over Epic is off.
//
// The two are built on different PCs, so only plain C types cross: strings in
// are NUL-terminated, strings and bytes out go to a callback (SrOnlinePut).
// Change SR_ONLINE_VERSION whenever a table or the meaning of an entry
// changes: an exe and a DLL of different versions don't use each other (the
// online pack's stamp covers this folder too, so Setup only installs a DLL
// built from the same source).
#pragma once

#include <stddef.h>
#include <stdint.h>

#define SR_ONLINE_VERSION 1
// The DLL's file name (next to saintsrow.exe) and its one export.
#define SR_ONLINE_DLL "SaintsRebornOnline.dll"
#define SR_ONLINE_OPEN "SrOnlineOpen"

#ifdef __cplusplus
extern "C" {
#endif

// Receives a string or bytes (size bytes, not NUL-terminated) for `to`, the
// caller's own pointer. Called at most once per call that takes it.
typedef void (*SrOnlinePut)(void* to, const char* data, size_t size);

// A player on the virtual LAN or in the friends list (sr::eoslan::OnlinePlayer).
typedef struct SrOnlinePlayer {
  uint64_t xuid;
  const char* puid;
  const char* name;
  const char* where;
  int modded;
  int in_session;
  uint8_t session_id[8];
  int online;
  int mutual;
} SrOnlinePlayer;
typedef void (*SrOnlinePutPlayer)(void* to, const SrOnlinePlayer* player);
// A Live session advert (sr::eoslan::LiveAdvertEntry).
typedef void (*SrOnlinePutAdvert)(void* to, const char* text, int modded, const char* name);

// What the DLL uses in the game (online.h). Log levels: 0 info, 1 warning,
// 2 error, 3 debug.
typedef struct SrOnlineHost {
  uint32_t version;
  void (*log)(int level, const char* text);
  void (*notice)(const char* text);
  void (*get_value)(const char* name, SrOnlinePut put, void* to);
  void (*set_value)(const char* name, const char* value);
  void (*take_value)(const char* name, const char* cleared, SrOnlinePut put, void* to);
  void (*player_name)(SrOnlinePut put, void* to);
  int (*modded)(void);
  void (*modded_reason)(SrOnlinePut put, void* to);
  void (*safe_name)(const char* wanted, SrOnlinePut put, void* to);
  int (*is_reserved_name)(const char* name);
  void (*broadcast_notification)(uint32_t id, uint32_t data);
  void (*owner_proof)(const char* puid, SrOnlinePut put, void* to);
  int (*verify_owner_proof)(const char* puid, const char* hex);
  uint16_t (*host_port)(uint16_t title_port);
} SrOnlineHost;

// What the game uses in the DLL: sr::eoslan (eos_lan.h), then the C functions
// the exe exports under its own name for the co-op DLL, the built-in mods and
// the exe's UI (SrEosLend, SrEosReturn, SrChat*, SrMod*, SrMyPuid,
// SrFriendsSnapshot; SrMapCheck is check_host_map).
typedef struct SrOnlineFuncs {
  uint32_t version;
  int (*start)(void);
  void (*activate)(const char* why);
  int (*enabled)(void);
  uint32_t (*virtual_ip)(void);
  int (*is_virtual)(uint32_t ip);
  uint16_t (*helper_port)(void);
  void (*send)(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, const uint8_t* data, size_t size);
  void (*set_live_advert)(const char* text);
  void (*live_adverts)(uint32_t wait_ms, SrOnlinePutAdvert put, void* to);
  int (*live_ready)(void);
  void (*session_host_where)(const uint8_t* kid, SrOnlinePut put_where, void* where, SrOnlinePut put_puid,
                             void* host_puid);
  int (*join_advertised_session)(const char* session_hex, const char* name);
  uint64_t (*xuid_for_puid)(const char* puid);
  void (*set_qos_data)(const uint8_t* kid, const uint8_t* data, size_t size);
  int (*qos_data)(const uint8_t* kid, SrOnlinePut put, void* to);
  void (*friends_list)(SrOnlinePutPlayer put, void* to);
  void (*online_players)(SrOnlinePutPlayer put, void* to);
  void (*set_session_host)(const uint8_t* info, int is_host);
  int (*check_host_map)(uint16_t id, int found);
  void (*set_invite_session)(const uint8_t* info);
  int (*send_invites)(const uint64_t* xuids, size_t count);
  int (*accept_pending_invite)(void);
  int (*accepted_invite)(uint64_t* inviter_xuid, uint8_t* info);
  void (*set_private_session)(int on);

  int (*eos_lend)(int timeout_ms);
  void (*eos_return)(void);
  int (*chat_available)(void);
  int (*chat_in_session)(void);
  int (*chat_send)(const char* text);
  int (*chat_poll)(char* out, int size);
  int (*mod_send)(uint32_t channel, const void* data, int size, uint32_t to_ip);
  int (*mod_poll)(uint32_t channel, void* out, int size, uint32_t* from_ip);
  uint32_t (*mod_my_ip)(void);
  uint32_t (*mod_host_ip)(void);
  int (*my_puid)(char* out, int size);
  int (*friends_snapshot)(char* out, int size);
} SrOnlineFuncs;

// SrOnlineOpen: the DLL's table, or null when `version` is not its
// SR_ONLINE_VERSION. `host` stays valid for the whole run. Called once.
typedef const SrOnlineFuncs* (*SrOnlineOpenFn)(uint32_t version, const SrOnlineHost* host);

#ifdef __cplusplus
}
#endif
