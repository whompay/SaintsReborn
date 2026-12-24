// MULTIPLAYER > GANGS > "Invite New Gang Member" on PC.
//
// On the 360 the gang manager (sub_82356998) adds a custom action to the
// Guide's player card with XCustomSetAction(0, "Invite to Gang") while the
// player may invite (owner / admin; "Invites disabled" otherwise). "Invite
// New Gang Member" (sub_82333C70) opens the Guide friends list
// (XamShowFriendsUI via sub_827172F8); picking a friend's "Invite to Gang"
// makes XCustomGetLastActionPress return (user, action 0, friend XUID), which
// sub_8235DEB8 turns into the DemonWare gang invite.
//
// Here the friends list is a picker (chat.cpp PickerBegin, drawn by
// fps_overlay.cpp) with the Saints Reborn friends from the runtime
// (SrFriendsSnapshot: the same XUIDs the game's friends enumerator uses);
// Enter on a friend presses action 0 for them.
#include "saintsrow_config.h"
#include "exports.h"
#include "sr_runtime.h"
#include "saintsrow_init.h"

#include "chat.h"

#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include <rex/kernel/object/notification_broadcaster.h>
#include <rex/logging/log_category.h>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

uint8_t* Host(uint8_t* base, uint32_t a) { return base + a + SrHostOffset(a); }
void W32(uint8_t* base, uint32_t a, uint32_t v) {
  const uint32_t be = __builtin_bswap32(v);
  std::memcpy(Host(base, a), &be, 4);
}
void W64(uint8_t* base, uint32_t a, uint64_t v) {
  const uint64_t be = __builtin_bswap64(v);
  std::memcpy(Host(base, a), &be, 8);
}

std::string ReadWide(uint8_t* base, uint32_t a, size_t max = 256) {
  std::string s;
  if (!a) return s;
  std::wstring w;
  for (size_t i = 0; i < max; ++i) {
    const uint8_t* p = Host(base, a + uint32_t(i * 2));
    const wchar_t c = wchar_t(p[0] << 8 | p[1]);
    if (!c) break;
    w.push_back(c);
  }
#ifdef _WIN32
  if (!w.empty()) {
    char out[1024];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out, sizeof(out), nullptr, nullptr);
    if (n > 0) s.assign(out, size_t(n));
  }
#endif
  return s;
}

struct Friend {
  uint64_t xuid = 0;
  std::string name;
  bool online = false, mutual = false;
};
std::vector<Friend> Friends() {
  std::vector<Friend> out;
#ifdef _WIN32
  using Fn = int (*)(char*, int);
  HMODULE m = GetModuleHandleW(nullptr);
  const Fn fn = m ? reinterpret_cast<Fn>(GetProcAddress(m, "SrFriendsSnapshot")) : nullptr;
  if (!fn) return out;
  std::vector<char> buf(64 * 1024);
  if (fn(buf.data(), int(buf.size())) <= 0) return out;
  std::istringstream in(buf.data());
  std::string line;
  while (std::getline(in, line)) {
    std::vector<std::string> f;
    size_t a = 0;
    for (;;) {
      const size_t b = line.find('\t', a);
      f.push_back(line.substr(a, b == std::string::npos ? std::string::npos : b - a));
      if (b == std::string::npos) break;
      a = b + 1;
    }
    if (f.size() < 4) continue;
    Friend fr;
    fr.xuid = std::strtoull(f[0].c_str(), nullptr, 16);
    fr.name = f[1];
    fr.online = f[2] == "1";
    fr.mutual = f[3] == "1";
    if (fr.xuid) out.push_back(fr);
  }
#endif
  return out;
}

std::mutex g_mutex;
std::string g_action[4];  // XCustomSetAction texts by index ("" = none)
bool g_pressed = false;
uint32_t g_press_user = 0, g_press_action = 0;
uint64_t g_press_xuid = 0;

constexpr uint32_t kUserIndex = 0x827ADEC2u;  // signed byte: the signed-in player's controller

}  // namespace

namespace {

// XCustomSetAction(index, text, flags): an action on the Guide's player card.
u32 CustomSetAction(u32 index, u32 text_address, u32 flags) {
  (void)flags;
  uint8_t* base = sr::GuestBase();
  const std::string text = ReadWide(base, text_address);
  if (index < 4) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_action[index] != text) REXLOG_INFO("Friends UI: player card action {} = \"{}\"", index, text);
    g_action[index] = text;
  }
  return 0;
}

// XCustomGetLastActionPress(&user, &action, &xuid) -> TRUE once per press.
u32 CustomGetLastActionPress(u32 user_out, u32 action_out, u32 xuid_out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_pressed) return 0;
  g_pressed = false;
  uint8_t* base = sr::GuestBase();
  if (user_out) W32(base, user_out, g_press_user);
  if (action_out) W32(base, action_out, g_press_action);
  if (xuid_out) W64(base, xuid_out, g_press_xuid);
  REXLOG_INFO("Friends UI: action {} pressed for {:016X}", g_press_action, g_press_xuid);
  return 1;
}

}  // namespace

REX_EXPORT(__imp__XCustomSetAction, CustomSetAction)
REX_EXPORT(__imp__XCustomGetLastActionPress, CustomGetLastActionPress)

// XamShowFriendsUI(user) wrapper -> the friends picker.
PPC_FUNC(sub_827172F8) {
  std::string action;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    action = g_action[0];
  }
  const auto friends = Friends();
  std::vector<sr::PickerItem> items;
  for (const auto& f : friends)
    items.push_back({f.name, f.online ? std::string("Online") : std::string("Offline"), !f.online});
  const bool can_invite = !action.empty() && action.find("isabled") == std::string::npos;
  std::string note;
  if (friends.empty()) note = "No friends yet - add them in MULTIPLAYER > PLAYERS";
  else if (!can_invite) note = action.empty() ? "Only the gang's owner and admins can invite" : action;
  else note = "Pick a friend to invite to your gang";
  const int8_t user = int8_t(*Host(base, kUserIndex));
  sr::PickerBegin(can_invite ? "INVITE TO GANG" : "FRIENDS", note, items, [friends, can_invite, user](int i) {
    if (i < 0 || size_t(i) >= friends.size() || !can_invite) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_press_user = uint32_t(int32_t(user));
    g_press_action = 0;
    g_press_xuid = friends[size_t(i)].xuid;
    g_pressed = true;
    REXLOG_INFO("Friends UI: invite {} ({:016X})", friends[size_t(i)].name, g_press_xuid);
    // The game reads the press only when the Guide says one happened: its
    // notification loop (sub_8235DEB8) calls XCustomGetLastActionPress on
    // XN_CUSTOM_ACTIONPRESSED (0x06000003). Without it the choice was never
    // picked up and no gang invite was ever sent.
    if (auto* runtime = REX_RUNTIME()) runtime->GetNotificationBroadcaster().BroadcastNotification(0x06000003u, 0);
  });
  ctx.r3.u64 = 0;
}
