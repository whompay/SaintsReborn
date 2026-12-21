// sr_online.cpp - see sr_online.h. The online layer (src/online) keeps the
// values: the player name and Live sign-in are its settings (online.*), the
// online_* values its runtime table.

#include "sr_online.h"

#include <string>

#include <rex/settings_registry.h>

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
    // The player's own choice (CO-OP tab): the runtime layer, so it also wins
    // over a name in saintsrow.toml or on the command line. online.player_name
    // is never saved to the config file (kNoSave).
    const std::string text(name.substr(0, 15));
    if (auto result = REX_SETTINGS().SetText(rex::SettingLayer::kRuntime, "online.player_name", text); !result) {
        SetSetting("online.player_name", text);
    }
}

void SetSignedInToLive(bool signed_in) {
    SetSetting("online.signed_in_to_live", signed_in ? "true" : "false");
}

}  // namespace sr
