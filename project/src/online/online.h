// Saints Reborn online layer on rexglue v0.15: Xbox Live and System Link over
// Epic Online Services (EOS virtual LAN), leaderboards, invites, friends.
//
// On v0.10 this lived in the SDK patch (rexruntime). On v0.15 it is project
// code: XAM exports are replaced with REX_EXPORT (an OBJECT library, never
// STATIC), and the title's sockets reach the virtual LAN through the SDK's
// rex::xam::INetHooks (patches/rexglue-sdk/30-online). The Epic part
// (eos_lan.cpp) is its own DLL, SaintsRebornOnline.dll, built only with the
// Epic SDK and shipped in the online pack (online_dll.h).
//
// The app calls Configure() from TitleApp::OnConfigure. Everything else starts
// by itself when the game uses it.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <rex/logging/log_category.h>
#include <rex/result.h>
#include <rex/setting.h>

REXLOG_CATEGORY(online, "Saints Reborn online layer")

#define ONLINE_DEBUG(fmt, ...) REXLOG_CAT_DEBUG(::rex::log::online, fmt __VA_OPT__(, ) __VA_ARGS__)
#define ONLINE_INFO(fmt, ...) REXLOG_CAT_INFO(::rex::log::online, fmt __VA_OPT__(, ) __VA_ARGS__)
#define ONLINE_WARN(fmt, ...) REXLOG_CAT_WARN(::rex::log::online, fmt __VA_OPT__(, ) __VA_ARGS__)
#define ONLINE_ERROR(fmt, ...) REXLOG_CAT_ERROR(::rex::log::online, fmt __VA_OPT__(, ) __VA_ARGS__)

namespace rex {
class SettingsRegistry;
}

namespace sr::online {

// online.signed_in_to_live and online.player_name (v0.10: the SDK cvars
// xam_signed_in_to_live and xam_player_name). main.cpp sets them from the
// files next to the exe (xbox_live / xbox_live.off / the online pack,
// player_name.txt); the command line can too.
class OnlineSettings : public rex::SettingOwner {
 public:
  OnlineSettings() : SettingOwner("online") {}

  REX_SETTING(bool, signed_in_to_live, false,
              "Report the profile as signed in to Xbox Live (online play over Epic)", rex::kNoSave);
  REX_SETTING(std::string, player_name, "",
              "Player name (gamertag) shown in menus and to other players", rex::kNoSave);
};

OnlineSettings& Settings();

// Registers the settings and the log category, and installs the socket hooks.
// Call from TitleApp::OnConfigure.
rex::Result<void> Configure(rex::SettingsRegistry& settings);

bool SignedInToLive();
// True when SaintsRebornOnline.dll, the Epic part of this layer from the
// online pack, is next to the exe and fits this build (eos_lan_loader.cpp).
// Loads it the first time.
bool OnlinePlayInstalled();
// The player name as set, without the reserved-name check (see SafeName).
std::string PlayerNameSetting();

// Runtime values shared with the project's UI (CO-OP tab, PLAYERS list, chat,
// friends), by their v0.10 cvar names: online_players, online_notice,
// online_wanted, online_activity, online_session, online_friend_code,
// online_friend_add, online_invite_from, online_invite_accept,
// online_modded, online_modded_reason. Booleans are "true" / "false".
std::string GetValue(std::string_view name);
void SetValue(std::string_view name, std::string value);
// Returns the value and sets it to `cleared` in one step, so a value written
// between a read and a clear is not lost (requests and notices).
std::string TakeValue(std::string_view name, std::string_view cleared = {});

// Identity (online_identity.cpp).
std::string SafeName(const std::string& wanted);
std::string PlayerName();  // SafeName of the setting, else "Player-" + 4 hex digits of OnlineXuid(); never the Windows account name
uint64_t OnlineXuid();
bool Modded();
std::string ModdedReason();
void Notice(const std::string& text);
bool IsReservedName(const std::string& name);
bool PacketHasReservedName(const uint8_t* data, size_t len);
std::string OwnerProof(const std::string& puid);
bool VerifyOwnerProof(const std::string& puid, const std::string& hex);
bool LiveStatsPost(const std::string& path, const std::string& name, const std::string& body, std::string& reply,
                   int timeout_ms);
void LiveStatsPostAsync(const std::string& path, const std::string& name, std::string body);

// Network addresses (lan.cpp). Host byte order.
uint32_t LanAddress();  // this game's address: the EOS virtual IP, lan_ip.txt, a VPN or private LAN address
uint16_t HostPort(uint16_t title_port);
uint16_t TitlePort(uint16_t host_port);

// Sends an XNotification to the game's listeners.
void BroadcastNotification(uint32_t id, uint32_t data);

}  // namespace sr::online
