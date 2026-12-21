// Checks the EOS setup outside the game: login, create a lobby (host) or
// join one by code, then leave. Usage: eos_test <mod folder> [code]
// (eos_test --self: the offline checks below, no Epic needed.)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "eos_link.h"
// eos_test --self: the rules that need no Epic (relay setting, which errors
// renew the device ID).
static int SelfTest() {
  int bad = 0;
  auto check = [&](bool ok, const char* what) { if (!ok) { ++bad; std::printf("FAILED: %s\n", what); } };
  check(eos::RelayFor(false) == EOS_ERelayControl::EOS_RC_ForceRelays, "online_direct = 0 forces Epic's relays");
  check(eos::RelayFor(true) == EOS_ERelayControl::EOS_RC_AllowRelays, "online_direct = 1 allows direct, relay as fallback");
  check(!eos::direct_allowed, "relay only before mod.ini is read");
  check(eos::DeviceIdUnusable(EOS_EResult::EOS_UnexpectedError), "#83's EOS_UnexpectedError renews the device ID");
  check(eos::DeviceIdUnusable(EOS_EResult::EOS_NotFound), "no saved device ID renews it");
  check(eos::DeviceIdUnusable(EOS_EResult::EOS_Connect_InvalidToken), "a bad device token renews it");
  check(!eos::DeviceIdUnusable(EOS_EResult::EOS_Success), "success is not a failure");
  check(!eos::DeviceIdUnusable(EOS_EResult::EOS_DuplicateNotAllowed), "an already saved device ID is used, not deleted");
  check(!eos::DeviceIdUnusable(EOS_EResult::EOS_NoConnection), "no internet doesn't delete the device ID");
  check(!eos::DeviceIdUnusable(EOS_EResult::EOS_TimedOut), "a timeout doesn't delete the device ID");
  check(!eos::DeviceIdUnusable(EOS_EResult::EOS_InvalidUser), "a new device ID (no player yet) isn't deleted");
  std::printf("%s\n", bad ? "self test FAILED" : "self test OK");
  return bad ? 1 : 0;
}
int main(int argc, char** argv) {
  if (argc == 2 && !std::strcmp(argv[1], "--self")) return SelfTest();
  if (argc < 2) return 2;
  eos::log_fn = [](const char* s) { std::printf("%s\n", s); std::fflush(stdout); };
  const bool host = argc < 3;
  if (!eos::Begin(argv[1], host, host ? "" : argv[2], "EosTest", 2)) { std::printf("FAILED: %s\n", eos::error.c_str()); return 1; }
  for (int i = 0; i < 3000 && eos::state != eos::State::Ready && eos::state != eos::State::Failed; ++i) { eos::Tick(); Sleep(10); }
  const bool ok = eos::state == eos::State::Ready;
  std::printf("%s: %s\n", ok ? "OK" : "FAILED", eos::Text().c_str());
  eos::End();
  return ok ? 0 : 1;
}
