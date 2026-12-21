// Saints Reborn online layer: XLiveBase messages (app 0xFC) for friends,
// invites, presence and title storage, over the EOS virtual LAN. On v0.10 this
// was the SDK patch's xlivebase_app.cpp; the messages it did not change are
// left to the SDK. Also the game's XInviteSend / XStorage wrappers
// (project/src/online_players.cpp replaces them and calls the exports below).

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <rex/kernel/thread_registry.h>
#include <rex/kernel/types/status.h>
#include <rex/module.h>
#include <rex/xam/content_manager.h>

#include "online_internal.h"

namespace sr::online {

using namespace rex::kernel;

namespace {

bool LiveTraceOnce(uint32_t message) {
  static std::mutex m;
  static std::unordered_map<uint32_t, int> seen;
  std::lock_guard<std::mutex> lock(m);
  return seen[message]++ < 20;
}

std::u16string Utf16(const std::string& text) {
  if (text.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
  std::u16string out(size_t(std::max(n, 0)), u'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), reinterpret_cast<wchar_t*>(out.data()), n);
  return out;
}

std::string Utf8(const std::u16string& text) {
  if (text.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(text.data()), int(text.size()),
                                    nullptr, 0, nullptr, nullptr);
  std::string out(size_t(std::max(n, 0)), '\0');
  if (n > 0)
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(text.data()), int(text.size()), out.data(), n,
                        nullptr, nullptr);
  return out;
}

std::string PathText(const std::filesystem::path& path) {
  const auto u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

// The game's XOnline wrappers (sub_8265B900) pack their arguments as 16-byte
// records {u32 type, u32 pad, s64 value}, the count at +512; the pack is the
// second XMsgInProcessCall parameter. Scalars are passed as pointers to them.
bool PackValue(uint32_t pack, uint32_t index, uint32_t& value) {
  if (!pack) return false;
  const uint8_t* p = Guest(pack);
  if (Load32(p + 512) <= index) return false;
  value = uint32_t(Load64(p + index * 16 + 8));
  return true;
}

// A list made at once (friends, presence): all items in one XamEnumerate.
class ItemList final : public LiveEnumerator {
 public:
  ItemList(uint32_t max_items, uint32_t item_size) : max_items_(max_items), item_size_(item_size) {}
  uint32_t ItemSize() const override { return item_size_; }
  uint8_t* Append() {
    data_.resize(data_.size() + item_size_, 0);
    return data_.data() + data_.size() - item_size_;
  }
  uint32_t Count() const { return uint32_t(data_.size() / item_size_); }
  bool Full() const { return Count() >= max_items_; }
  uint32_t Fill(uint32_t buffer_ptr, uint32_t buffer_size, uint32_t& written) override {
    if (done_) return X_ERROR_NO_MORE_FILES;
    done_ = true;
    const uint32_t n = std::min(Count(), buffer_size / item_size_);
    std::memcpy(Guest(buffer_ptr), data_.data(), size_t(n) * item_size_);
    written = n;
    return n ? X_ERROR_SUCCESS : X_ERROR_NO_MORE_FILES;
  }

 private:
  uint32_t max_items_, item_size_;
  std::vector<uint8_t> data_;
  bool done_ = false;
};

std::optional<uint32_t> XLiveBaseMessage(uint32_t message, uint32_t buffer_ptr, uint32_t buffer_length) {
  const uint8_t* buffer = buffer_ptr ? Guest(buffer_ptr) : nullptr;
  if (SignedInToLive() && LiveTraceOnce(message)) {
    std::string words;
    for (uint32_t i = 0; buffer && i + 4 <= (buffer_length ? buffer_length : 48u) && i < 48; i += 4)
      words += std::format(" {:08X}", Load32(buffer + i));
    ONLINE_INFO("LIVE XLIVEBASE msg {:08X} buf {:08X} len {}:{}", message, buffer_ptr, buffer_length, words);
  }
  switch (message) {
    case 0x00058020: {
      // XFriendsCreateEnumerator(user, start, count, pcbBuffer, phEnum), packed
      // (sub_8265B930). Saints Reborn: friends added by friend code (both
      // ways, online or not) and players met in a match recently who are
      // online (eos_lan.cpp FriendsList). XONLINE_FRIEND is 196 bytes.
      if (!SignedInToLive()) return std::nullopt;
      uint32_t user_ptr = 0, start_ptr = 0, count_ptr = 0, pcb_ptr = 0, handle_ptr = 0;
      if (!PackValue(buffer_length, 0, user_ptr) || !PackValue(buffer_length, 1, start_ptr) ||
          !PackValue(buffer_length, 2, count_ptr) || !PackValue(buffer_length, 3, pcb_ptr) ||
          !PackValue(buffer_length, 4, handle_ptr) || !user_ptr || !count_ptr || !handle_ptr) {
        return X_E_FAIL;
      }
      const uint32_t start = start_ptr ? Read32(start_ptr) : 0;
      const uint32_t count = std::clamp<uint32_t>(Read32(count_ptr), 1, 100);
      // XONLINE_FRIEND is 196 bytes in this game (sub_82399620 / sub_8238F8C8 step
      // 196): 200 shifted every friend after the first (names cut, wrong XUIDs).
      constexpr uint32_t kFriendSize = 196;
      const auto players = eoslan::FriendsList();
      auto list = std::make_unique<ItemList>(count, kFriendSize);
      const uint32_t title = REX_RUNTIME()->GetTitleID();
      for (size_t i = start; i < players.size() && !list->Full(); ++i) {
        const auto& pl = players[i];
        uint8_t* f = list->Append();
        Store64(f + 0, pl.xuid);
        std::memcpy(f + 8, pl.name.data(), std::min<size_t>(pl.name.size(), 15));
        // XONLINE_FRIENDSTATE_FLAG_ONLINE | PLAYING, + JOINABLE in a lobby.
        Store32(f + 24, pl.online ? (0x1 | 0x2 | (pl.in_session ? 0x10 : 0)) : 0);
        std::memcpy(f + 28, pl.session_id, 8);
        Store32(f + 36, title);
        std::u16string rp = Utf16(!pl.online           ? std::string("Offline")
                                  : !pl.where.empty() ? pl.where
                                  : pl.mutual         ? std::string("Online")
                                                      : std::string("Played with you recently"))
                                .substr(0, 63);
        Store32(f + 64, uint32_t(rp.size() + 1));
        for (size_t c = 0; c < rp.size(); ++c) Store16(f + 68 + c * 2, uint16_t(rp[c]));
      }
      const uint32_t found = list->Count();
      const uint32_t handle = AddEnumerator(std::move(list));
      if (!handle) return X_E_FAIL;
      if (pcb_ptr) Write32(pcb_ptr, count * kFriendSize);
      Write32(handle_ptr, handle);
      ONLINE_INFO("LIVE XFriendsCreateEnumerator: {} friend(s) / recent player(s)", found);
      return X_E_SUCCESS;
    }
    case 0x00058023: {
      // XInviteGetAcceptedInfo(user, XINVITE_INFO*), packed (sub_8265BA90):
      // +0 xuidInvitee, +8 xuidInviter, +16 dwTitleID, +20 XSESSION_INFO
      // hostInfo (60), +80 fFromGameInvite (88 bytes). The game's handler
      // (sub_8235DEB8, XN_LIVE_INVITE_ACCEPTED) ignores it unless the title
      // id is its own, then keeps hostInfo and marks the invite pending.
      uint32_t info_ptr = 0;
      if (!PackValue(buffer_length, 1, info_ptr) || !info_ptr) return X_E_FAIL;
      uint64_t inviter = 0;
      uint8_t session[60];
      if (!eoslan::AcceptedInvite(inviter, session)) {
        ONLINE_INFO("LIVE XInviteGetAcceptedInfo: no accepted invite");
        return X_E_FAIL;
      }
      uint8_t* out = Guest(info_ptr);
      std::memset(out, 0, 88);
      // Invitee = the XUID the game gets from XamUserGetXUID(mask 7):
      // sub_8236C8F0 looks for the local user with that XUID.
      Store64(out + 0, SignedInToLive() ? OnlineXuid() : ProfileXuid());
      Store64(out + 8, inviter);
      Store32(out + 16, REX_RUNTIME()->GetTitleID());
      std::memcpy(out + 20, session, 60);
      Store32(out + 80, 1);
      ONLINE_INFO("LIVE XInviteGetAcceptedInfo: inviter {:016X}, host session info handed to the game", inviter);
      return X_E_SUCCESS;
    }
    case 0x00058035: {
      // XStorageBuildServerPath(user, facility, info, info size, item name,
      // server path, *path length), packed by the game (sub_8265D0C8):
      // +0 user, +16 facility, +20 info, +24 info size, +28 item name
      // (UTF-16BE), +32 server path out, +36 path length in/out (chars).
      // Saints Reborn keeps the files locally for now; the path just has to
      // be unique per facility + name.
      if (!buffer) return X_E_INVALIDARG;
      const uint32_t facility = Load32(buffer + 16);
      const uint32_t name_ptr = Load32(buffer + 28);
      const uint32_t path_ptr = Load32(buffer + 32);
      const uint32_t len_ptr = Load32(buffer + 36);
      std::u16string name;
      if (name_ptr) {
        const uint8_t* n = Guest(name_ptr);
        for (uint32_t i = 0; i < 128; ++i) {
          const char16_t c = char16_t(n[i * 2] << 8 | n[i * 2 + 1]);
          if (!c) break;
          name.push_back(c);
        }
      }
      std::u16string path = u"XSTORAGE:/" + Utf16(std::format("{}", facility)) + u"/" + name;
      const uint32_t cap = len_ptr ? Read32(len_ptr) : 0;
      if (!path_ptr || !len_ptr || cap < path.size() + 1) {
        if (len_ptr) Write32(len_ptr, uint32_t(path.size() + 1));
        ONLINE_INFO("LIVE XStorageBuildServerPath: buffer too small ({} < {})", cap, path.size() + 1);
        return X_E_FAIL;
      }
      uint8_t* out = Guest(path_ptr);
      for (size_t i = 0; i <= path.size(); ++i) Store16(out + i * 2, i < path.size() ? uint16_t(path[i]) : 0);
      Write32(len_ptr, uint32_t(path.size() + 1));
      ONLINE_INFO("LIVE XStorageBuildServerPath(facility {}, '{}') -> '{}'", facility, Utf8(name), Utf8(path));
      return X_E_SUCCESS;
    }
    case 0x00050008: {
      // XStorageDelete: nothing stored online yet, so deleting always works.
      ONLINE_INFO("LIVE XStorageDelete -> ok");
      return X_E_SUCCESS;
    }
    case 0x0005801E:    // XPresenceSubscribe(user, count, xuids)
    case 0x0005801F: {  // XPresenceUnsubscribe(user, count, xuids)
      // Presence comes from the friends list (FriendsList / 0x58019); nothing to keep.
      return X_E_SUCCESS;
    }
    case 0x00058019: {
      // XPresenceCreateEnumerator(user, count, xuids, start, max, pcb, phEnum),
      // packed. XONLINE_PRESENCE: +0 xuid, +8 state, +12 session id, +20 title
      // id, +24 state change time, +32 rich presence chars, +36 rich presence
      // (UTF-16). Online state from FriendsList.
      uint32_t user_ptr = 0, count_ptr = 0, xuids_ptr = 0, max_ptr = 0, pcb_ptr = 0, handle_ptr = 0, start_ptr = 0;
      if (!PackValue(buffer_length, 0, user_ptr) || !PackValue(buffer_length, 1, count_ptr) ||
          !PackValue(buffer_length, 2, xuids_ptr) || !PackValue(buffer_length, 3, start_ptr) ||
          !PackValue(buffer_length, 4, max_ptr) || !PackValue(buffer_length, 5, pcb_ptr) ||
          !PackValue(buffer_length, 6, handle_ptr) || !user_ptr || !count_ptr || !handle_ptr) {
        return X_E_FAIL;
      }
      const uint32_t count = std::min<uint32_t>(Read32(count_ptr), 100);
      const uint32_t max_items = std::clamp<uint32_t>(max_ptr ? Read32(max_ptr) : count, 1, 100);
      // XONLINE_PRESENCE is 164 bytes (sub_8235F530 steps 164), not 168.
      constexpr uint32_t kPresenceSize = 164;
      const auto friends = eoslan::FriendsList();
      auto list = std::make_unique<ItemList>(max_items, kPresenceSize);
      const uint32_t title = REX_RUNTIME()->GetTitleID();
      for (uint32_t i = 0; xuids_ptr && i < count && !list->Full(); ++i) {
        const uint64_t xuid = Read64(xuids_ptr + i * 8);
        uint8_t* p = list->Append();
        Store64(p + 0, xuid);
        for (const auto& f : friends) {
          if (f.xuid != xuid || !f.online) continue;
          Store32(p + 8, 0x1 | 0x2 | (f.in_session ? 0x10 : 0));
          std::memcpy(p + 12, f.session_id, 8);
          Store32(p + 20, title);
          std::u16string rp = Utf16(f.where.empty() ? std::string("Online") : f.where).substr(0, 63);
          Store32(p + 32, uint32_t(rp.size() + 1));
          for (size_t c = 0; c < rp.size(); ++c) Store16(p + 36 + c * 2, uint16_t(rp[c]));
        }
      }
      const uint32_t handle = AddEnumerator(std::move(list));
      if (!handle) return X_E_FAIL;
      if (pcb_ptr) Write32(pcb_ptr, max_items * kPresenceSize);
      Write32(handle_ptr, handle);
      return X_E_SUCCESS;
    }
  }
  return std::nullopt;
}

}  // namespace

bool XgiLiveMessage(uint32_t message, uint32_t buffer_ptr, uint32_t buffer_length, uint32_t& result);

bool LiveMessage(uint32_t app, uint32_t message, uint32_t buffer_ptr, uint32_t buffer_length, uint32_t& result) {
  if (app == 0xFB) return XgiLiveMessage(message, buffer_ptr, buffer_length, result);
  if (app != 0xFC) return false;
  const auto answer = XLiveBaseMessage(message, buffer_ptr, buffer_length);
  if (!answer) return false;
  result = *answer;
  return true;
}

// XStorage files: Xbox Live kept these (the multiplayer character,
// XSTORAGE:/3/MPStorage) on its servers; Saints Reborn keeps them next to the
// profile settings: <content>/<title>/profile/<player name>/storage/<facility>_<name>.
namespace {

std::filesystem::path StorageFile(uint32_t path_ptr) {
  std::string name;
  if (path_ptr) {
    const uint8_t* p = Guest(path_ptr);
    for (uint32_t i = 0; i < 260; ++i) {
      const char16_t c = char16_t(p[i * 2] << 8 | p[i * 2 + 1]);
      if (!c) break;
      name.push_back(c < 0x80 && (std::isalnum(int(c)) || c == '-' || c == '.') ? char(c) : '_');
    }
  }
  const std::string prefix = "XSTORAGE__";  // "XSTORAGE:/" after the replacement above
  if (name.rfind(prefix, 0) == 0) name = name.substr(prefix.size());
  if (name.empty()) name = "unnamed";
  return REX_RUNTIME()->GetContentManager().ResolveGameUserContentPath() / "storage" / name;
}

uint32_t StorageFinish(uint32_t overlapped_ptr, uint32_t result, uint32_t length) {
  if (!overlapped_ptr) return result;
  if (auto* dispatcher = REX_INTERFACE(IOverlappedDispatcher))
    dispatcher->Complete(overlapped_ptr, {.result = result, .extended_error = result, .length = length});
  return X_ERROR_IO_PENDING;  // like the console
}

}  // namespace

}  // namespace sr::online

// XInviteSend for the game (its wrapper sub_8265BBC0 is replaced in
// project/src/online_players.cpp): user, invitee count, XUID array (guest),
// XOVERLAPPED (guest, may be 0). Returns what XInviteSend returns.
extern "C" __declspec(dllexport) uint32_t SrLiveInviteSend(uint32_t user, uint32_t count, uint32_t xuids_ptr,
                                                           uint32_t overlapped_ptr) {
  using namespace sr::online;
  if (!REX_RUNTIME()) return 1627;  // ERROR_FUNCTION_FAILED
  std::vector<uint64_t> xuids;
  for (uint32_t i = 0; xuids_ptr && i < count && i < 16; ++i) xuids.push_back(Read64(xuids_ptr + i * 8));
  const int sent = sr::eoslan::SendInvites(xuids);
  ONLINE_INFO("LIVE XInviteSend(user {}, {} invitee(s)): {}", user, count,
              sent < 0 ? std::string("not in a lobby") : std::format("{} delivered over Epic", sent));
  const uint32_t result = sent > 0 ? 0 : 1627;
  if (overlapped_ptr) {
    if (auto* dispatcher = REX_INTERFACE(rex::kernel::IOverlappedDispatcher))
      dispatcher->Complete(overlapped_ptr, {.result = result});
    return rex::kernel::X_ERROR_IO_PENDING;  // like the console
  }
  return result;
}

// XStorageUploadFromMemory(user, server path, size, buffer, XOVERLAPPED)
extern "C" __declspec(dllexport) uint32_t SrStorageUpload(uint32_t user, uint32_t path_ptr, uint32_t size,
                                                          uint32_t buffer_ptr, uint32_t overlapped_ptr) {
  using namespace sr::online;
  if (!REX_RUNTIME() || !buffer_ptr || size > (16u << 20)) return 1627;
  const auto file = StorageFile(path_ptr);
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  auto tmp = file;
  tmp += ".tmp";
  bool ok = false;
  if (FILE* f = _wfopen(tmp.c_str(), L"wb")) {
    ok = std::fwrite(Guest(buffer_ptr), 1, size, f) == size;
    ok = std::fclose(f) == 0 && ok;
  }
  if (ok) {
    std::filesystem::rename(tmp, file, ec);
    ok = !ec;
  }
  ONLINE_INFO("LIVE XStorageUpload(user {}, {} bytes) -> {}{}", user, size, PathText(file), ok ? "" : " FAILED");
  return StorageFinish(overlapped_ptr, ok ? 0 : 1627, ok ? size : 0);
}

// XStorageDownloadToMemory(user, server path, buffer size, buffer, results
// size, XSTORAGE_DOWNLOAD_TO_MEMORY_RESULTS {u32 bytes, u64 owner xuid,
// u64 created filetime}, XOVERLAPPED). Nothing stored yet: fails at once
// (1627), which the game treats as "no saved character" (defaults).
extern "C" __declspec(dllexport) uint32_t SrStorageDownload(uint32_t user, uint32_t path_ptr, uint32_t size,
                                                            uint32_t buffer_ptr, uint32_t results_size,
                                                            uint32_t results_ptr, uint32_t overlapped_ptr) {
  using namespace sr::online;
  if (!REX_RUNTIME() || !buffer_ptr) return 1627;
  const auto file = StorageFile(path_ptr);
  std::vector<uint8_t> data;
  if (FILE* f = _wfopen(file.c_str(), L"rb")) {
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n > 0 && n <= long(16u << 20)) {
      data.resize(size_t(n));
      if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
    }
    std::fclose(f);
  }
  if (data.empty()) {
    ONLINE_INFO("LIVE XStorageDownload(user {}): {} not saved yet", user, PathText(file));
    return 1627;
  }
  const uint32_t n = uint32_t(std::min<size_t>(data.size(), size));
  std::memcpy(Guest(buffer_ptr), data.data(), n);
  if (results_ptr && results_size >= 20) {
    uint8_t* r = Guest(results_ptr);
    std::memset(r, 0, results_size);
    Store32(r + 0, n);
    Store64(r + 4, ProfileXuid());
  }
  ONLINE_INFO("LIVE XStorageDownload(user {}, {} of {} bytes) <- {}", user, n, data.size(), PathText(file));
  return StorageFinish(overlapped_ptr, 0, n);
}
