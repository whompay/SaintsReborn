// sr_settings.h - reading and writing settings by name (the SDK's and others').
//
// SDK settings are members of the SDK's settings classes; the port reaches
// them by their full dotted name (gpu.vsync, hid.mnk_mode, ...). A write from
// the project goes to the title layer until the game launches (so the config
// file and the command line still win over the port's defaults) and to the
// runtime layer after that (the options menu changes them live).
#pragma once

#include <string>
#include <string_view>

namespace sr {

// Value of a setting as text; empty when no module registers the name.
std::string GetSetting(std::string_view name);
// Writes a setting from text. Returns false (and logs it once per name) when
// the name is not registered or the value is refused, e.g. an init-only
// setting after startup or a value outside its range.
bool SetSetting(std::string_view name, std::string_view value);
// From here on writes go to the runtime layer (called when the game launches).
void SetSettingsRuntimeLayer(bool runtime);

// Settings of the port's own layers (online play, XAM users), which are not
// part of the stock SDK. While the module that declares one is not built in,
// reads return "" and writes do nothing.
namespace setting {
inline constexpr std::string_view kPlayerName = "xam.sr_player_name";
inline constexpr std::string_view kSignedInToLive = "xam.sr_signed_in_to_live";
inline constexpr std::string_view kOnlineActivity = "online.activity";
inline constexpr std::string_view kOnlineFriendAdd = "online.friend_add";
inline constexpr std::string_view kOnlineFriendCode = "online.friend_code";
inline constexpr std::string_view kOnlineInviteAccept = "online.invite_accept";
inline constexpr std::string_view kOnlineInviteFrom = "online.invite_from";
inline constexpr std::string_view kOnlineModded = "online.modded";
inline constexpr std::string_view kOnlineModdedReason = "online.modded_reason";
inline constexpr std::string_view kOnlineNotice = "online.notice";
inline constexpr std::string_view kOnlinePlayers = "online.players";
inline constexpr std::string_view kOnlineSession = "online.session";
inline constexpr std::string_view kOnlineWanted = "online.wanted";
}  // namespace setting

}  // namespace sr
