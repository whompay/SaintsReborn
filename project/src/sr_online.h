// sr_online.h - the online layer's values as the rest of the host code reads
// and writes them: the player name, Xbox Live sign-in and the online_* values
// (session, notices, invites, friend codes, ...) that the online layer and
// the menus pass to each other.
#pragma once

#include <string>
#include <string_view>

namespace sr {

// An online_* value by its name ("online_notice", ...); empty when unset.
std::string OnlineValue(std::string_view name);
void SetOnlineValue(std::string_view name, std::string_view value);

// The player's name (CO-OP tab > Player Name, player_name.txt), at most 15
// characters. SetPlayerName is the player's own change and wins over the
// config file and the command line; the name read at start goes through
// SetSetting("online.player_name", ...) so those can still override it.
std::string PlayerName();
void SetPlayerName(std::string_view name);

// The profile counts as signed in to Xbox Live (the game's Live menus run on
// the online layer).
void SetSignedInToLive(bool signed_in);

}  // namespace sr
