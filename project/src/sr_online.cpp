// sr_online.cpp - see sr_online.h. The online layer (src/online) keeps the
// values: the player name and Live sign-in are its settings (online.*), the
// online_* values its runtime table.

#include "sr_online.h"

#include "online/online.h"
#include "sr_settings.h"

namespace sr {

std::string OnlineValue(std::string_view name) {
    return online::GetValue(name);
}

void SetOnlineValue(std::string_view name, std::string_view value) {
    online::SetValue(name, std::string(value));
}

std::string PlayerName() {
    return online::PlayerNameSetting();
}

void SetPlayerName(std::string_view name) {
    SetSetting("online.player_name", name.substr(0, 15));
}

void SetSignedInToLive(bool signed_in) {
    SetSetting("online.signed_in_to_live", signed_in ? "true" : "false");
}

}  // namespace sr
