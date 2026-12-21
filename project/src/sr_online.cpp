// sr_online.cpp - see sr_online.h. The values live here, in the process,
// until the port's online layer (project/src/online) is built in; it then
// keeps them and these calls hand them to it.

#include "sr_online.h"

#include <map>
#include <mutex>

namespace sr {

namespace {

std::mutex g_mutex;
std::map<std::string, std::string, std::less<>> g_values;
std::string g_player_name;
bool g_signed_in_to_live = false;

}  // namespace

std::string OnlineValue(std::string_view name) {
    std::lock_guard lock(g_mutex);
    const auto it = g_values.find(name);
    return it == g_values.end() ? std::string() : it->second;
}

void SetOnlineValue(std::string_view name, std::string_view value) {
    std::lock_guard lock(g_mutex);
    g_values.insert_or_assign(std::string(name), std::string(value));
}

std::string PlayerName() {
    std::lock_guard lock(g_mutex);
    return g_player_name;
}

void SetPlayerName(std::string_view name) {
    std::lock_guard lock(g_mutex);
    g_player_name = std::string(name.substr(0, 15));
}

void SetSignedInToLive(bool signed_in) {
    std::lock_guard lock(g_mutex);
    g_signed_in_to_live = signed_in;
}

}  // namespace sr
