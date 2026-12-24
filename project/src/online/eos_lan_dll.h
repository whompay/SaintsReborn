// SaintsRebornOnline.dll (eos_lan.cpp, eos_lan_dll.cpp): what eos_lan.cpp
// uses from the game. The same functions as online.h; in the DLL they call
// the game through its SrOnlineHost table (online_dll.h). The DLL is built
// without the SDK, so the log macros format the line here and the game
// writes it to its own "online" log category.
#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "eos_lan.h"

namespace sr::online {

void Log(int level, const std::string& text);  // 0 info, 1 warning, 2 error, 3 debug

std::string GetValue(std::string_view name);
void SetValue(std::string_view name, std::string value);
std::string TakeValue(std::string_view name, std::string_view cleared = {});
std::string SafeName(const std::string& wanted);
std::string PlayerName();
bool Modded();
std::string ModdedReason();
void Notice(const std::string& text);
bool IsReservedName(const std::string& name);
std::string OwnerProof(const std::string& puid);
bool VerifyOwnerProof(const std::string& puid, const std::string& hex);
uint16_t HostPort(uint16_t title_port);
void BroadcastNotification(uint32_t id, uint32_t data);

}  // namespace sr::online

#define ONLINE_DEBUG(fmt, ...) ::sr::online::Log(3, std::format(fmt __VA_OPT__(, ) __VA_ARGS__))
#define ONLINE_INFO(fmt, ...) ::sr::online::Log(0, std::format(fmt __VA_OPT__(, ) __VA_ARGS__))
#define ONLINE_WARN(fmt, ...) ::sr::online::Log(1, std::format(fmt __VA_OPT__(, ) __VA_ARGS__))
#define ONLINE_ERROR(fmt, ...) ::sr::online::Log(2, std::format(fmt __VA_OPT__(, ) __VA_ARGS__))

// The C functions eos_lan.cpp defines for the game's exports (online_dll.h).
extern "C" {
int SrEosLend(int timeout_ms);
void SrEosReturn();
int SrChatAvailable();
int SrChatInSession();
int SrChatSend(const char* text);
int SrChatPoll(char* out, int size);
int SrModSend(uint32_t channel, const void* data, int len, uint32_t to_ip);
int SrModPoll(uint32_t channel, void* out, int size, uint32_t* from_ip);
uint32_t SrModMyIp();
uint32_t SrModHostIp();
int SrMyPuid(char* out, int size);
int SrFriendsSnapshot(char* out, int size);
}
