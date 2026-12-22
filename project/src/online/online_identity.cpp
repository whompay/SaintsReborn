/**
 * Saints Reborn online identity and fair play (used by eos_lan.cpp, the
 * Xbox Live session layer and the user profile).
 *
 * Reserved names: "Whompay" and look-alikes (sr_reserved_names.h) belong to
 * one person. That person's game has owner.key next to the exe (an ECDSA P-256
 * private key, never shared or published). After the Epic login it signs
 * "SaintsReborn owner v1|<its Epic ProductUserId>" and publishes the signature
 * with its lobby membership (SROWN). Every other game checks the signature
 * against the public key below, for that member's own Epic ID, so a copied
 * signature is useless to anyone else. A reserved name without a valid
 * signature is refused locally (shown as "Player") and ignored by others.
 *
 * Fair play: the game (online_integrity.cpp) sets the values
 * online_modded / online_modded_reason when mods, custom maps, cheat tools or
 * a debugger are in use. Public Xbox Live matches keep modded and unmodded
 * players apart and ranked is unmodded only (xgi_live.cpp, eos_lan.cpp).
 */

#include <atomic>
#include <cstdio>
#include <format>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

#include <chrono>
#include <condition_variable>
#include <deque>
#include <thread>

#include "online_internal.h"
#include "sr_reserved_names.h"

// The online_* values (v0.10: cvars of the SDK) are in online_settings.cpp.

namespace sr::online {

namespace {

// BCRYPT_ECCPUBLIC_BLOB (ECDSA P-256) of the owner key.
const uint8_t kOwnerPublic[72] = {
    0x45, 0x43, 0x53, 0x31, 0x20, 0x00, 0x00, 0x00, 0x18, 0xEF, 0x0C, 0x74,
    0x54, 0x4C, 0x58, 0xC5, 0x45, 0x87, 0x7E, 0xFB, 0x05, 0xFD, 0xC9, 0x6E,
    0x75, 0xFE, 0x8D, 0x86, 0x25, 0xD9, 0xF0, 0xD9, 0x16, 0x68, 0x59, 0xBA,
    0x07, 0x1E, 0x2B, 0x24, 0x1C, 0xDE, 0x52, 0x9B, 0xFD, 0xE3, 0x6E, 0x31,
    0x8B, 0x5D, 0xA6, 0x12, 0x97, 0x34, 0xA8, 0xD7, 0xE3, 0x25, 0x30, 0x14,
    0x46, 0x3F, 0xA1, 0x17, 0x08, 0xC1, 0x98, 0xFF, 0x4E, 0xFC, 0x24, 0x8D
};
constexpr char kProofPrefix[] = "SaintsReborn owner v1|";

std::string ExeDir() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  std::string s(path);
  return s.substr(0, s.find_last_of("\\/") + 1);
}

bool Sha256(const std::string& text, uint8_t out[32]) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
  const bool ok = BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
                             ULONG(text.size()), out, 32) == 0;
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

BCRYPT_KEY_HANDLE ImportKey(BCRYPT_ALG_HANDLE alg, const wchar_t* type, const uint8_t* blob, ULONG size) {
  BCRYPT_KEY_HANDLE key = nullptr;
  if (BCryptImportKeyPair(alg, nullptr, type, &key, const_cast<PUCHAR>(blob), size, 0) != 0) return nullptr;
  return key;
}

bool Verify(const std::string& message, const uint8_t sig[64]) {
  uint8_t hash[32];
  if (!Sha256(message, hash)) return false;
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != 0) return false;
  bool ok = false;
  if (BCRYPT_KEY_HANDLE key = ImportKey(alg, BCRYPT_ECCPUBLIC_BLOB, kOwnerPublic, sizeof(kOwnerPublic))) {
    ok = BCryptVerifySignature(key, nullptr, hash, 32, const_cast<PUCHAR>(sig), 64, 0) == 0;
    BCryptDestroyKey(key);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

bool Sign(const std::vector<uint8_t>& priv, const std::string& message, uint8_t sig[64]) {
  uint8_t hash[32];
  if (!Sha256(message, hash)) return false;
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != 0) return false;
  bool ok = false;
  if (BCRYPT_KEY_HANDLE key = ImportKey(alg, BCRYPT_ECCPRIVATE_BLOB, priv.data(), ULONG(priv.size()))) {
    ULONG n = 0;
    ok = BCryptSignHash(key, nullptr, hash, 32, sig, 64, &n, 0) == 0 && n == 64;
    BCryptDestroyKey(key);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

std::once_flag g_key_once;
std::vector<uint8_t> g_private;  // BCRYPT_ECCPRIVATE_BLOB, only on the owner's PC
bool g_owner = false;

void LoadOwnerKey() {
  const std::string path = ExeDir() + "owner.key";
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return;
  std::vector<uint8_t> blob(104);
  const size_t n = std::fread(blob.data(), 1, blob.size(), f);
  std::fclose(f);
  // Same curve point as the built-in public key, and it really signs.
  if (n != 104 || std::memcmp(blob.data() + 8, kOwnerPublic + 8, 64) != 0 || blob[0] != 0x45 || blob[2] != 0x53 ||
      blob[3] != 0x32) {
    ONLINE_WARN("Online: owner.key is not the owner key; ignored");
    return;
  }
  uint8_t sig[64];
  if (!Sign(blob, "self test", sig) || !Verify("self test", sig)) {
    ONLINE_WARN("Online: owner.key failed its self test; ignored");
    return;
  }
  g_private = std::move(blob);
  g_owner = true;
  ONLINE_INFO("Online: owner key loaded (reserved names allowed for this game)");
}

std::string Hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
  return s;
}

}  // namespace

bool IsReservedName(const std::string& name) { return sr_names::IsReserved(name); }
bool PacketHasReservedName(const uint8_t* data, size_t len) { return sr_names::PacketHasReservedName(data, len); }

bool IsOwner() {
  std::call_once(g_key_once, LoadOwnerKey);
  return g_owner;
}

// The name this game may use: printable ASCII, up to 15 characters, and a
// reserved name only with the owner key.
std::string SafeName(const std::string& wanted) {
  std::string s;
  for (unsigned char c : wanted)
    if (c >= 0x20 && c < 0x7F) s.push_back(char(c));
  while (!s.empty() && s.back() == ' ') s.pop_back();
  while (!s.empty() && s.front() == ' ') s.erase(s.begin());
  s = s.substr(0, 15);
  if (!s.empty() && IsReservedName(s) && !IsOwner()) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) ONLINE_WARN("Online: the name '{}' is reserved; using 'Player' instead", s);
    return "Player";
  }
  return s;
}

// Signature for this game's Epic ID (hex), or "" without the owner key.
std::string OwnerProof(const std::string& puid) {
  if (!IsOwner() || puid.empty()) return {};
  uint8_t sig[64];
  if (!Sign(g_private, kProofPrefix + puid, sig)) return {};
  return Hex(sig, 64);
}

bool VerifyOwnerProof(const std::string& puid, const std::string& hex) {
  if (puid.empty() || hex.size() != 128) return false;
  uint8_t sig[64];
  for (int i = 0; i < 64; ++i) {
    auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    const int a = nib(hex[i * 2]), b = nib(hex[i * 2 + 1]);
    if (a < 0 || b < 0) return false;
    sig[i] = uint8_t(a << 4 | b);
  }
  return Verify(kProofPrefix + puid, sig);
}

bool Modded() { return sr::online::GetValue("online_modded") == "true"; }
std::string ModdedReason() {
  std::string r = sr::online::GetValue("online_modded_reason");
  return r.empty() ? std::string("modded") : r;
}

// Message for the player; the game shows it for a few seconds.
void Notice(const std::string& text) {
  sr::online::SetValue("online_notice", text);
  ONLINE_INFO("Online notice: {}", text);
}

// This player's Xbox Live XUID for multiplayer (XamUserGetXUID with the
// online bit). Everyone used to report the profile XUID 0xB13EBABEBABEBABE,
// and the game matches players by XUID: the match start message (type 83)
// hands out teams as {xuid, team} pairs, so with equal XUIDs every player got
// the last team ("all on one team"), and each game took every player for
// itself. The profile XUID stays as it is (saves use it); this one is made
// once per install (dist\online_id.txt, random) and mixed with the PC and
// Windows user names, so a copied folder still gives a different XUID.
uint64_t OnlineXuid() {
  static std::once_flag once;
  static uint64_t xuid = 0;
  std::call_once(once, [] {
    const std::string path = ExeDir() + "online_id.txt";
    std::string id;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
      char buf[64] = {};
      const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
      std::fclose(f);
      for (size_t i = 0; i < n; ++i)
        if ((buf[i] >= '0' && buf[i] <= '9') || (buf[i] >= 'a' && buf[i] <= 'f')) id += buf[i];
    }
    if (id.size() < 16) {
      uint8_t rnd[16] = {};
      if (BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        const uint64_t t = GetTickCount64() ^ (uint64_t(GetCurrentProcessId()) << 32);
        std::memcpy(rnd, &t, 8);
      }
      id = Hex(rnd, sizeof(rnd));
      if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(id.data(), 1, id.size(), f);
        std::fclose(f);
      }
    }
    char pc[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD pc_n = sizeof(pc);
    GetComputerNameA(pc, &pc_n);
    char user[256] = {};
    DWORD user_n = 0;
    if (const DWORD got = GetEnvironmentVariableA("USERNAME", user, sizeof(user)); got && got < sizeof(user)) user_n = got;
    const std::string key = "saintsreborn-xuid|" + id + "|" + std::string(pc, pc_n) + "|" + std::string(user, user_n);
    uint64_t h = 1469598103934665603ull;
    for (char c : key) { h ^= uint8_t(c); h *= 1099511628211ull; }
    // 0x0009 = online (Live) XUID range, like the friend list XUIDs.
    xuid = 0x0009000000000000ull | (h & 0x0000FFFFFFFFFFFFull);
    if (xuid == 0x0009000000000000ull) xuid |= 1;
    ONLINE_INFO("Online: multiplayer XUID {:016X} (profile XUID unchanged)", xuid);
  });
  return xuid;
}


// ------------------------------------------------------------ stats server --
// Leaderboards (xam_user_online.cpp LiveStats*, server/gangs/leaderboards.js): plain
// text POSTs to the Saints Reborn server the gangs bridge uses (gangs_server.txt
// next to the exe, default below; "off" = no leaderboards), as the gang account:
// this player's multiplayer XUID + the per-install key in gangs_key.txt (made
// here when the gangs bridge has not made it yet; same format and place).
namespace {
constexpr const char* kStatsServer = "https://saints-reborn-gangs.saintsreborn.workers.dev";

std::string ReadSmallFile(const char* name) {
  std::string s;
  if (FILE* f = std::fopen(name, "rb")) {
    char buf[1024];
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    s.assign(buf, n);
  }
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
  while (!s.empty() && (s.front() == ' ' || s.front() == '\xEF' || s.front() == '\xBB' || s.front() == '\xBF')) s.erase(0, 1);
  return s;
}

const std::string& StatsServer() {
  static const std::string url = [] {
    std::string u = ReadSmallFile("gangs_server.txt");
    if (u.empty()) u = kStatsServer;
    if (u == "off") u.clear();
    while (!u.empty() && u.back() == '/') u.pop_back();
    ONLINE_INFO("Leaderboards: server {}", u.empty() ? "off (gangs_server.txt)" : u);
    return u;
  }();
  return url;
}

const std::string& StatsKey() {
  static const std::string key = [] {
    std::string k = ReadSmallFile("gangs_key.txt");
    if (k.size() >= 32) return k;
    uint8_t rnd[20] = {};
    if (BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
      const uint64_t t = GetTickCount64() ^ (uint64_t(GetCurrentProcessId()) << 32);
      std::memcpy(rnd, &t, 8);
    }
    k = Hex(rnd, sizeof(rnd));  // 40 hex digits, like the gangs bridge
    if (FILE* f = std::fopen("gangs_key.txt", "wb")) {
      std::fwrite(k.data(), 1, k.size(), f);
      std::fclose(f);
    }
    return k;
  }();
  return key;
}

struct StatsJob {
  std::string path, name, body;
};
std::mutex g_stats_mutex;
std::condition_variable g_stats_cv;
std::deque<StatsJob> g_stats_jobs;
std::atomic<bool> g_stats_worker{false};
}  // namespace

}  // namespace sr::online

extern "C" int SrMyPuid(char* out, int size);  // eos_lan_loader.cpp (eos_lan.cpp in SaintsRebornOnline.dll)

namespace sr::online {

// POST body to <server><path>; false when the server could not be reached or
// did not answer 200.
bool LiveStatsPost(const std::string& path, const std::string& name, const std::string& body, std::string& reply,
                   int timeout_ms) {
  reply.clear();
  const std::string& server = StatsServer();
  if (server.empty()) return false;
  const std::wstring wurl(server.begin(), server.end());
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {}, base[1024] = {};
  uc.lpszHostName = host;
  uc.dwHostNameLength = 255;
  uc.lpszUrlPath = base;
  uc.dwUrlPathLength = 1023;
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return false;
  static HINTERNET session = WinHttpOpen(L"SaintsReborn-Stats/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return false;
  HINTERNET c = WinHttpConnect(session, host, uc.nPort, 0);
  if (!c) return false;
  std::wstring p = base;
  p += std::wstring(path.begin(), path.end());
  HINTERNET r = WinHttpOpenRequest(c, L"POST", p.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                   uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  bool ok = false;
  if (r) {
    WinHttpSetTimeouts(r, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    char xuid[32];
    std::snprintf(xuid, sizeof(xuid), "%016llx", static_cast<unsigned long long>(OnlineXuid()));
    std::string h = "Content-Type: text/plain\r\nX-SR-Xuid: " + std::string(xuid) + "\r\nX-SR-Key: " + StatsKey() +
                    "\r\nX-SR-Name: " + SafeName(name) + "\r\nX-SR-Version: 1\r\n";
    char puid[128] = {};
    if (SrMyPuid(puid, sizeof(puid)) > 0) h += std::string("X-SR-Puid: ") + puid + "\r\n";
    const std::wstring wh(h.begin(), h.end());
    if (WinHttpSendRequest(r, wh.c_str(), DWORD(-1), body.empty() ? nullptr : const_cast<char*>(body.data()),
                           DWORD(body.size()), DWORD(body.size()), 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
      DWORD code = 0, len = sizeof(code);
      WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &len, nullptr);
      for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(r, &avail) || avail == 0) break;
        const size_t at = reply.size();
        if (at + avail > (1u << 20)) break;
        reply.resize(at + avail);
        DWORD got = 0;
        if (!WinHttpReadData(r, reply.data() + at, avail, &got)) break;
        reply.resize(at + got);
      }
      ok = code == 200;
      if (!ok) ONLINE_WARN("Leaderboards: {} answered {} ({})", path, code, reply.substr(0, 80));
    }
    WinHttpCloseHandle(r);
  }
  WinHttpCloseHandle(c);
  return ok;
}

// Same, on a background thread, in order (match results: the game must not wait).
void LiveStatsPostAsync(const std::string& path, const std::string& name, std::string body) {
  if (StatsServer().empty()) return;
  {
    std::lock_guard<std::mutex> l(g_stats_mutex);
    if (g_stats_jobs.size() >= 256) g_stats_jobs.pop_front();
    g_stats_jobs.push_back({path, name, std::move(body)});
  }
  g_stats_cv.notify_one();
  if (g_stats_worker.exchange(true)) return;
  std::thread([] {
    for (;;) {
      StatsJob job;
      {
        std::unique_lock<std::mutex> l(g_stats_mutex);
        g_stats_cv.wait(l, [] { return !g_stats_jobs.empty(); });
        job = std::move(g_stats_jobs.front());
        g_stats_jobs.pop_front();
      }
      std::string reply;
      bool ok = false;
      for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::seconds(5 * attempt));
        ok = LiveStatsPost(job.path, job.name, job.body, reply, 10000);
      }
      if (ok) ONLINE_INFO("Leaderboards: {} -> {}", job.path, reply.substr(0, reply.find('\n')));
      else ONLINE_WARN("Leaderboards: {} failed (server unreachable), {} bytes dropped", job.path, job.body.size());
    }
  }).detach();
}

}  // namespace sr::online
