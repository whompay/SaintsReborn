// Saints Reborn online layer: Xbox Live sessions over Epic Online Services
// (XGI messages, app 0xFB; only active with online.signed_in_to_live). On
// v0.10 this was the SDK patch's xgi_live.inc and xgi_app.cpp; the messages
// it did not change are left to the SDK.
//
// Hosting (XSessionCreate with HOST + presence/matchmaking): the XSESSION_INFO
// is filled by xam_net_online.cpp (id, this PC's EOS LAN address, key) and an advert
// with it, the slot counts and the host's contexts / properties goes into the
// host's member attributes of the shared EOS LAN lobby (eos_lan.cpp).
// XSessionSearch* returns every other player's advert whose contexts match the
// search's contexts (a context only counts when both sides have it) and that is
// a Gang Match lobby exactly when the search is for one. Joining then runs over
// the EOS LAN like System Link.
//
// Advert (hex text): version 2 | XSESSION_INFO 60 | open public, open private,
// filled public, filled private (u8 each) | u8 contexts, (u32 id, u32 value)*
// | u8 properties, (u32 id, u8 size, size bytes)* | u8 name length, name
// | u8 flags (1 modded host, 2 ranked, 4 matchmaking, 8 private party).
// Version 1 (older games) counts as modded.
//
// Fair play (online_identity.cpp): mods, trainers and cheat tools only work
// in a Private Party (a session whose slots are all invite-only). Public
// matches (Player and Ranked) and System Link are for unmodded games: a
// modded game is not advertised and finds no public sessions, and game
// packets outside a Private Party only flow between unmodded games
// (eos_lan.cpp SetPrivateSession). Story co-op by join code has no such rule.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/kernel/types/status.h>
#include <rex/memory/endian.h>

#include "online_internal.h"

namespace sr::online {

using namespace rex::kernel;
namespace memory = rex::memory;

namespace {

// Guest memory as the v0.10 code reads it (memory_->TranslateVirtual).
struct GuestMemory {
  template <typename T = uint8_t*>
  T TranslateVirtual(uint32_t address) const {
    return reinterpret_cast<T>(Guest(address));
  }
};
GuestMemory g_guest_memory;
GuestMemory* const memory_ = &g_guest_memory;

}  // namespace

namespace {

struct LiveState {
  std::mutex mutex;
  std::map<uint32_t, uint32_t> contexts;                  // XUserSetContext (user 0)
  std::map<uint32_t, std::vector<uint8_t>> properties;    // XUserSetProperty (user 0), big-endian bytes
  // Created sessions (party, matchmaking, match ...), told apart by the nonce
  // XSessionCreate hands out and XSessionDelete passes back; the game deletes
  // them in any order. The newest hosted one is the one advertised.
  struct Session {
    uint64_t nonce = 0;
    uint32_t obj = 0;   // the game's session object (XSessionCreate / Join / Leave pass it)
    int remote = 0;     // players joined with XSessionJoinRemote (minus leaves)
    bool host = false;
    uint8_t info[60] = {};
    uint32_t flags = 0, public_slots = 0, private_slots = 0;
  };
  std::vector<Session> sessions;
  uint64_t next_nonce = 0;
  bool hosting = false;
  uint32_t flags = 0;  // XSessionCreate flags of the hosted session
  uint8_t info[60] = {};
  uint32_t public_slots = 0, private_slots = 0;
  uint32_t obj = 0;  // session object of the advertised session
  int remote = 0;    // its other players (the advert's filled slots = 1 + remote)
} g_live;
std::atomic<int> g_session_depth{0};  // sessions open (any kind), for the map check

std::string Hex(const std::vector<uint8_t>& v) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (uint8_t b : v) { s += d[b >> 4]; s += d[b & 15]; }
  return s;
}
std::vector<uint8_t> Unhex(const std::string& s) {
  std::vector<uint8_t> v;
  auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (size_t i = 0; i + 1 < s.size(); i += 2) {
    const int a = nib(s[i]), b = nib(s[i + 1]);
    if (a < 0 || b < 0) return {};
    v.push_back(uint8_t(a << 4 | b));
  }
  return v;
}
void Put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 3; i >= 0; --i) v.push_back(uint8_t(x >> (i * 8)));
}

constexpr uint32_t kContextGameType = 0x800A;  // X_CONTEXT_GAME_TYPE: 0 ranked, 1 standard
constexpr uint32_t kFlagMatchmaking = 0x8, kFlagArbitration = 0x10;

// Gang Matches (MULTIPLAYER > GANGS): the game hosts and searches with this
// property on 1 (sub_82363FB0, sub_8235F070), everything else with 0.
constexpr uint32_t kPropGangMatch = 0x10000036;
// Ours, in the advert of a gang's own lobby while its leader searches for
// another gang (SrGangSearch): mode and kind of match looked for.
constexpr uint32_t kPropGangSearching = 0x1000FFF0;
uint32_t g_gang_searching = 0;  // needs g_live.mutex; 0 = not searching

// Needs g_live.mutex.
bool HostingRankedLocked() {
  auto it = g_live.contexts.find(kContextGameType);
  return (g_live.flags & kFlagArbitration) || (it != g_live.contexts.end() && it->second == 0);
}

// Needs g_live.mutex.
void PublishAdvertLocked() {
  const bool modded = Modded();
  if (!g_live.hosting) {
    eoslan::SetLiveAdvert("");
    if (g_live.sessions.empty()) SetValue("online_session", "");
    return;
  }
  const bool ranked = HostingRankedLocked();
  const bool priv = !ranked && g_live.public_slots == 0 && g_live.private_slots > 0;
  eoslan::SetPrivateSession(priv);
  if (modded && !priv) {
    static std::string told;
    const std::string reason = ModdedReason();
    if (told != reason) {
      told = reason;
      Notice("Public matches need an unmodded game, so nobody can find this one. Turn off: " +
                                  reason + ". Mods work in a Private Party with invited friends.");
    }
    ONLINE_INFO("LIVE: not advertised ({} public / {} private slots; modded games only host Private Parties)",
                g_live.public_slots, g_live.private_slots);
    eoslan::SetLiveAdvert("");
    return;
  }
  SetValue("online_session", priv     ? "Hosting a Private Party"
                                             : ranked ? "Hosting a Ranked Match"
                                                      : "Hosting a Player Match");
  std::vector<uint8_t> v;
  v.push_back(2);
  v.insert(v.end(), g_live.info, g_live.info + 60);
  const uint32_t filled = 1 + uint32_t(std::max(0, g_live.remote));
  v.push_back(uint8_t(std::min<uint32_t>(g_live.public_slots > filled ? g_live.public_slots - filled : 0, 255)));
  v.push_back(uint8_t(std::min<uint32_t>(g_live.private_slots, 255)));
  v.push_back(uint8_t(filled));
  v.push_back(0);
  v.push_back(uint8_t(std::min<size_t>(g_live.contexts.size(), 16)));
  size_t n = 0;
  for (auto& [id, value] : g_live.contexts) {
    if (n++ >= 16) break;
    Put32(v, id);
    Put32(v, value);
  }
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> props;
  for (auto& [id, bytes] : g_live.properties)
    if (bytes.size() <= 8 && props.size() < 15) props.push_back({id, bytes});
  if (g_gang_searching) {
    std::vector<uint8_t> what;
    Put32(what, g_gang_searching);
    props.push_back({kPropGangSearching, what});
  }
  v.push_back(uint8_t(props.size()));
  for (auto& [id, bytes] : props) {
    Put32(v, id);
    v.push_back(uint8_t(bytes.size()));
    v.insert(v.end(), bytes.begin(), bytes.end());
  }
  const std::string name = PlayerName();
  v.push_back(uint8_t(name.size()));
  v.insert(v.end(), name.begin(), name.end());
  v.push_back(uint8_t((modded ? 1 : 0) | (ranked ? 2 : 0) | ((g_live.flags & kFlagMatchmaking) ? 4 : 0) |
                     (priv ? 8 : 0)));
  eoslan::SetLiveAdvert(Hex(v));
}

struct Advert {
  uint8_t info[60];
  uint8_t open_pub, open_priv, filled_pub, filled_priv;
  std::vector<std::pair<uint32_t, uint32_t>> contexts;
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> properties;
  std::string name;
  bool modded = true, ranked = false, priv = false, mm = false;
  int rank = 1;  // search order: 0 a host waiting in matchmaking, 1 anything else
};
bool ParseAdvert(const std::string& text, Advert& a) {
  const auto v = Unhex(text);
  size_t p = 0;
  auto need = [&](size_t n) { return p + n <= v.size(); };
  auto get32 = [&]() { uint32_t x = uint32_t(v[p]) << 24 | uint32_t(v[p + 1]) << 16 | uint32_t(v[p + 2]) << 8 | v[p + 3]; p += 4; return x; };
  if (!need(1 + 60 + 4 + 1) || (v[0] != 1 && v[0] != 2)) return false;
  p = 1;
  std::memcpy(a.info, &v[p], 60);
  p += 60;
  a.open_pub = v[p++]; a.open_priv = v[p++]; a.filled_pub = v[p++]; a.filled_priv = v[p++];
  const uint8_t nc = v[p++];
  if (!need(nc * 8u + 1)) return false;
  for (uint8_t i = 0; i < nc; ++i) { const uint32_t id = get32(); a.contexts.push_back({id, get32()}); }
  const uint8_t np = v[p++];
  for (uint8_t i = 0; i < np; ++i) {
    if (!need(5)) return false;
    const uint32_t id = get32();
    const uint8_t size = v[p++];
    if (size > 8 || !need(size)) return false;
    a.properties.push_back({id, std::vector<uint8_t>(v.begin() + p, v.begin() + p + size)});
    p += size;
  }
  if (need(1)) {
    const uint8_t nn = v[p++];
    if (need(nn)) { a.name.assign(reinterpret_cast<const char*>(&v[p]), nn); p += nn; }
  }
  a.modded = false;  // version 1: an older game (no fair-play flag): allowed, else updated players never find it
  if (v[0] == 2 && need(1)) {
    const uint8_t f = v[p++];
    a.modded = f & 1;
    a.ranked = f & 2;
    a.priv = f & 8;
    a.mm = f & 4;
  }
  return true;
}

// A 32-bit property of an advert, 0 when it has none.
uint32_t AdvertProperty(const Advert& a, uint32_t id) {
  for (const auto& [pid, b] : a.properties)
    if (pid == id && b.size() == 4) return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3];
  return 0;
}
// Only a matchmaking session: the property stays set after a Gang Match, until
// the next matchmaking, also while the player hosts ordinary lobbies.
bool AdvertIsGangMatch(const Advert& a) { return a.mm && AdvertProperty(a, kPropGangMatch) != 0; }

// What the advert's host is doing (its SRACT, see online_players.cpp), empty
// when unknown (an older game, or its details not in yet).
std::string HostActivity(const Advert& a) {
  std::string puid;
  return eoslan::SessionHostWhere(a.info, puid);
}

// Fills XSESSION_SEARCHRESULT_HEADER + results (92 bytes each: XSESSION_INFO
// 60, open/filled public/private slots, property / context counts and
// pointers) + their XUSER_PROPERTY (24 bytes, value at +8) and XUSER_CONTEXT
// (8 bytes) arrays at the end of the buffer. Returns the number written.
// Matchmaking level filter (game sub_823630B0, loop at 0x82363440, for each
// search result): the host's level id (property 0x10000035, low 16 bits) must
// be a level of the search's mode [0x827AD2F0] in this game's level table
// (sub_82373788: counts [[0x83074B1C] + slot * 4], records [[0x83074B20] +
// slot * 4], 60 bytes, id at +36; slot = (mode + 243) & 0xFF) and, when this
// game's own level setting [0x83A20830] is above 1, in this game's playlist
// for the mode with its flag set (sub_82373930: 0x8307B0C8 + slot * 4 count,
// + (slot + 7) * 4 id array, + (slot + 14) * 4 flag array). A result that
// fails is skipped without a word and the game hosts its own lobby instead:
// with map packs (public lobbies switch their levels off), Zombies, or a level
// left over from a custom lobby, players found each other's lobby over and
// over and all kept hosting - "Finding matches" forever (2026-10-28).
template <class Mem>
bool LevelPassesFilter(Mem* memory, int32_t id) {
  auto r32 = [&](uint32_t a) { return rex::memory::load_and_swap<uint32_t>(memory->template TranslateVirtual<uint8_t*>(a)); };
  auto r16 = [&](uint32_t a) { return rex::memory::load_and_swap<uint16_t>(memory->template TranslateVirtual<uint8_t*>(a)); };
  auto r8 = [&](uint32_t a) { return *memory->template TranslateVirtual<uint8_t*>(a); };
  const uint32_t mode = r32(0x827AD2F0u);
  if (mode < 13 || mode >= 20 || int16_t(id) == -1) return false;
  const uint32_t slot = (mode + 243) & 0xFF;
  const uint32_t counts = r32(0x83074B1Cu), records = r32(0x83074B20u);
  if (counts < 0x40000000u || records < 0x40000000u) return false;
  const uint32_t n = r32(counts + slot * 4), recs = r32(records + slot * 4);
  if (recs < 0x40000000u) return false;
  bool found = false;
  for (uint32_t i = 0; i < n && i < 256 && !found; ++i) found = int16_t(r16(recs + i * 60 + 36)) == int16_t(id);
  if (!found) return false;
  if (int32_t(r32(0x83A20830u)) <= 1) return true;
  const uint32_t pl = 0x8307B0C8u;
  const uint32_t pn = r32(pl + slot * 4), ids = r32(pl + (slot + 7) * 4), flags = r32(pl + (slot + 14) * 4);
  if (ids < 0x40000000u || flags < 0x40000000u) return false;
  for (uint32_t i = 0; i < pn && i < 256; ++i)
    if (int16_t(r16(ids + i * 2)) == int16_t(id)) return r8(flags + i) != 0;
  return false;
}
// A level id this game's filter takes for the lobby of a host on a disc map
// (ids below 1000: every game has them): its own level setting if that
// passes, else the first level of the mode that does. -1 = none.
template <class Mem>
int32_t LevelForFilter(Mem* memory) {
  auto r32 = [&](uint32_t a) { return rex::memory::load_and_swap<uint32_t>(memory->template TranslateVirtual<uint8_t*>(a)); };
  auto r16 = [&](uint32_t a) { return rex::memory::load_and_swap<uint16_t>(memory->template TranslateVirtual<uint8_t*>(a)); };
  const int32_t own = int32_t(r32(0x83A20830u));
  if (own > 1 && LevelPassesFilter(memory, own)) return own;
  const uint32_t mode = r32(0x827AD2F0u);
  if (mode < 13 || mode >= 20) return -1;
  const uint32_t slot = (mode + 243) & 0xFF;
  const uint32_t counts = r32(0x83074B1Cu), records = r32(0x83074B20u);
  if (counts < 0x40000000u || records < 0x40000000u) return -1;
  const uint32_t n = r32(counts + slot * 4), recs = r32(records + slot * 4);
  if (recs < 0x40000000u) return -1;
  for (uint32_t i = 0; i < n && i < 256; ++i) {
    const int32_t id = int16_t(r16(recs + i * 60 + 36));
    if (id >= 0 && id < 1000 && LevelPassesFilter(memory, id)) return id;
  }
  return -1;
}

template <class Mem>
uint32_t FillSearchResults(Mem* memory, uint32_t results_ptr, uint32_t buffer_size,
                           uint32_t max_results, uint32_t num_ctx, uint32_t ctx_ptr, uint32_t num_props,
                           uint32_t props_ptr, const char* what, const uint8_t* session_id = nullptr) {
  const auto texts = eoslan::LiveAdverts(3000);
  std::vector<Advert> found;
  std::vector<std::pair<uint32_t, uint32_t>> wanted;
  for (uint32_t i = 0; ctx_ptr && i < num_ctx && i < 32; ++i) {
    auto* c = memory->template TranslateVirtual<uint8_t*>(ctx_ptr + i * 8);
    wanted.push_back({rex::memory::load_and_swap<uint32_t>(c), rex::memory::load_and_swap<uint32_t>(c + 4)});
  }
  // Search properties (24 bytes each: id, XUSER_DATA type at +8, value at +16).
  bool gang_match = false;
  for (uint32_t i = 0; props_ptr && i < num_props && i < 32; ++i) {
    auto* p = memory->template TranslateVirtual<uint8_t*>(props_ptr + i * 24);
    if (rex::memory::load_and_swap<uint32_t>(p) == kPropGangMatch)
      gang_match = rex::memory::load_and_swap<uint32_t>(p + 16) != 0;
  }
  const bool me_modded = Modded();
  if (me_modded && !session_id) {
    static std::string told;
    const std::string reason = ModdedReason();
    if (told != reason) {
      told = reason;
      Notice("Public matches need an unmodded game. Turn off: " + reason +
                                  ". Mods work in a Private Party with invited friends.");
    }
  }
  uint32_t other_kind = 0, busy = 0;
  for (const auto& t : texts) {
    Advert a;
    if (!ParseAdvert(t.text, a)) continue;
    a.modded = a.modded || t.modded;  // the host's own published state counts too
    if (session_id) {
      // XSessionSearchByID: exactly that session (the match an invited / party
      // player follows the host into); no lobby filters.
      if (std::memcmp(a.info, session_id, 8) == 0) found.push_back(std::move(a));
      continue;
    }
    bool ok = true;
    for (auto& [id, value] : wanted)
      for (auto& [aid, avalue] : a.contexts)
        if (aid == id && avalue != value) ok = false;
    // Gangs only meet gangs (until 2027-01 this was ignored: a gang ended up
    // in an ordinary match, and single players in a gang's lobby).
    if (!ok || AdvertIsGangMatch(a) != gang_match) continue;
    // Public matches are unmodded games only; Private Parties are joined by
    // invite (XSessionSearchByID above), never found by a search.
    if (me_modded || a.modded || a.priv) {
      ++other_kind;
      continue;
    }
    // Full lobbies and matches already running can't take a matchmaking
    // join: the game tried them anyway (results came in lobby-member order),
    // the join failed and the player ended up hosting alone on "Finding
    // matches". Hosts waiting in matchmaking come first, the fullest first.
    const std::string act = HostActivity(a);
    if (a.open_pub == 0 || act == "In a multiplayer match") {
      ++busy;
      continue;
    }
    a.rank = act == "Searching for players" ? 0 : 1;
    found.push_back(std::move(a));
  }
  if (!session_id)
    std::stable_sort(found.begin(), found.end(), [](const Advert& x, const Advert& y) {
      if (x.rank != y.rank) return x.rank < y.rank;
      return x.filled_pub + x.filled_priv > y.filled_pub + y.filled_priv;
    });
  if (busy) ONLINE_INFO("LIVE {}: {} full or already playing, left out", what, busy);
  if (other_kind)
    ONLINE_INFO("LIVE {}: {} session(s) hidden (this game is {}; public matches are unmodded games only, private "
                "parties are joined by invite)", what, other_kind, me_modded ? "modded" : "unmodded");
  std::string wanted_text;
  for (auto& [id, value] : wanted) wanted_text += std::format(" {:X}={}", id, value);
  if (gang_match) wanted_text += " Gang Match";
  ONLINE_INFO("LIVE {}: {} advert(s) online, {} match (search contexts:{}; this game {})", what, texts.size(),
              found.size(), wanted_text, me_modded ? "modded" : "unmodded");
  if (!results_ptr || buffer_size < 8) return 0;
  uint8_t* base = memory->template TranslateVirtual<uint8_t*>(results_ptr);
  std::memset(base, 0, buffer_size);
  uint32_t count = 0;
  uint32_t tail = buffer_size;  // extra arrays grow down from the end
  for (const auto& a : found) {
    if (count >= max_results) break;
    const uint32_t at = 8 + count * 92;
    const uint32_t extra = uint32_t(a.properties.size() * 24 + a.contexts.size() * 8);
    const uint32_t extra_at = (tail >= extra ? tail - extra : 0) & ~7u;
    if (at + 92 > extra_at) break;
    uint8_t* r = base + at;
    std::memcpy(r, a.info, 60);
    rex::memory::store_and_swap<uint32_t>(r + 60, a.open_pub);
    rex::memory::store_and_swap<uint32_t>(r + 64, a.open_priv);
    rex::memory::store_and_swap<uint32_t>(r + 68, a.filled_pub);
    rex::memory::store_and_swap<uint32_t>(r + 72, a.filled_priv);
    rex::memory::store_and_swap<uint32_t>(r + 76, uint32_t(a.properties.size()));
    rex::memory::store_and_swap<uint32_t>(r + 80, uint32_t(a.contexts.size()));
    uint32_t cursor = extra_at;
    rex::memory::store_and_swap<uint32_t>(r + 84, a.properties.empty() ? 0 : results_ptr + cursor);
    for (auto& [id, bytes] : a.properties) {
      uint8_t* pr = base + cursor;
      rex::memory::store_and_swap<uint32_t>(pr, id);
      pr[8] = uint8_t(id >> 28);  // XUSER_DATA type is the property id's top nibble
      std::vector<uint8_t> value = bytes;
      // The host's level for the game's lobby filter (see LevelPassesFilter):
      // a lobby on a disc map is always joinable - the match itself is played
      // on the host's level, the filter only decides whether to try.
      if (!session_id && id == 0x10000035u && value.size() == 4) {
        const int32_t theirs = int32_t(uint32_t(value[0]) << 24 | uint32_t(value[1]) << 16 | uint32_t(value[2]) << 8 | value[3]);
        const int32_t level = int16_t(theirs);
        if (false && level < 1000 && !LevelPassesFilter(memory, level)) {  // OFF: ids < 1000 are not always disc maps (map packs use them too) - a player joined a map he did not have and got a black void
          const int32_t use = LevelForFilter(memory);
          if (use >= 0) {
            for (int k = 0; k < 4; ++k) value[k] = uint8_t(uint32_t(use) >> (24 - 8 * k));
            ONLINE_INFO("LIVE {}: {}'s lobby is on level {}, which this game's lobby filter skips - shown as level {} so "
                        "it can be joined", what, a.name, level, use);
          }
        }
      }
      std::memcpy(pr + 16, value.data(), value.size());  // XUSER_DATA value (big endian) at +8 of XUSER_DATA
      cursor += 24;
    }
    rex::memory::store_and_swap<uint32_t>(r + 88, a.contexts.empty() ? 0 : results_ptr + cursor);
    for (auto& [id, value] : a.contexts) {
      rex::memory::store_and_swap<uint32_t>(base + cursor, id);
      rex::memory::store_and_swap<uint32_t>(base + cursor + 4, value);
      cursor += 8;
    }
    tail = extra_at;
    ONLINE_INFO("LIVE {}: result {} = {} ({}.{}.{}.{}), {} open slot(s)", what, count, a.name, a.info[8], a.info[9],
                a.info[10], a.info[11], a.open_pub);
    ++count;
  }
  rex::memory::store_and_swap<uint32_t>(base + 0, count);
  rex::memory::store_and_swap<uint32_t>(base + 4, count ? results_ptr + 8 : 0);
  return count;
}

// XSessionJoinRemote / XSessionLeaveRemote: players in a session this game
// created. For the hosted (advertised) one the advert's player count follows.
void LiveCountRemote(uint32_t obj, int delta) {
  std::lock_guard<std::mutex> l(g_live.mutex);
  for (auto& e : g_live.sessions) {
    if (e.obj != obj) continue;
    e.remote = std::clamp(e.remote + delta, 0, 64);
    if (g_live.hosting && g_live.obj == obj && g_live.remote != e.remote) {
      g_live.remote = e.remote;
      PublishAdvertLocked();
      ONLINE_INFO("LIVE: hosted session now has {} player(s)", 1 + g_live.remote);
    }
    return;
  }
}

// The host's advert for this session id says it is a Private Party (joining).
bool AdvertIsPrivate(const uint8_t* info) {
  for (const auto& t : eoslan::LiveAdverts(0)) {
    Advert a;
    if (ParseAdvert(t.text, a) && std::memcmp(a.info, info, 8) == 0) return a.priv;
  }
  return false;
}

}  // namespace

// For XNetQosLookup (xam_net.cpp) when the host's QoS data (SRQOS) hasn't
// arrived: does that session take public joins? 1 yes, 0 a Private Party
// (invite-only slots), -1 no advert for it.
int LiveSessionPublic(const uint8_t kid[8]) {
  for (const auto& t : eoslan::LiveAdverts(0)) {
    Advert a;
    if (!ParseAdvert(t.text, a) || std::memcmp(a.info, kid, 8) != 0) continue;
    if (a.priv) return 0;
    return (a.open_pub + a.filled_pub) > 0 ? 1 : (a.open_priv + a.filled_priv) > 0 ? 0 : 1;
  }
  return -1;
}

// Matchmaking merge (game: coop_menu.cpp, every 2 s while this game hosts a
// matchmaking session on the matchmaking screen). The game searches once,
// then hosts and waits. Two players who search within a few seconds of each
// other don't see each other's advert yet (1-3 s to show up), so both host
// and both sit on "Finding matches" alone for good. A host still alone moves
// into another host waiting in matchmaking for the same match type and mode:
// to the one with more players, and between two lone hosts only the one with
// the higher session id moves, so exactly one of them does. It joins the way
// an accepted invite does. 1 = a join was started.
extern "C" __declspec(dllexport) int SrMatchmakingMerge() {
  uint8_t mine[60];
  std::map<uint32_t, uint32_t> ctx;
  bool alone = false;
  {
    std::lock_guard<std::mutex> l(g_live.mutex);
    // A gang is never alone and must stay together: coop_menu.cpp GangSearchStep.
    auto gang = g_live.properties.find(kPropGangMatch);
    const bool gang_match = gang != g_live.properties.end() && gang->second.size() == 4 && gang->second[3] != 0;
    alone = !gang_match && g_live.hosting && (g_live.flags & kFlagMatchmaking) && g_live.remote == 0 && g_live.public_slots > 0;
    std::memcpy(mine, g_live.info, 60);
    ctx = g_live.contexts;
  }
  static std::string session, target;
  static std::chrono::steady_clock::time_point since, next_try;
  static int tries = 0, seen = 0;
  if (!alone) {
    session.clear();
    return 0;
  }
  const std::string my_hex = Hex(std::vector<uint8_t>(mine, mine + 60));
  const auto now = std::chrono::steady_clock::now();
  if (my_hex != session) {
    session = my_hex;
    since = now;
    next_try = {};
    tries = 0;
    seen = 0;
    target.clear();
  }
  // Our own advert needs a moment to reach the others too, and a failed move
  // isn't repeated at once.
  if (now - since < std::chrono::seconds(5) || now < next_try || tries >= 3) return 0;
  if (Modded()) return 0;
  const std::string my_id = my_hex.substr(0, 16);
  std::string best_hex, best_name;
  uint32_t best_filled = 0;
  for (const auto& t : eoslan::LiveAdverts(0)) {
    Advert a;
    if (!ParseAdvert(t.text, a)) continue;
    if (a.modded || t.modded || a.priv || !a.mm || a.open_pub == 0 || AdvertIsGangMatch(a)) continue;
    if (std::memcmp(a.info, mine, 8) == 0) continue;
    bool same = true;
    for (uint32_t id : {0x800Au, 0x800Bu}) {
      auto mi = ctx.find(id);
      bool has = false;
      for (auto& [aid, av] : a.contexts)
        if (aid == id) {
          has = true;
          same = same && mi != ctx.end() && av == mi->second;
        }
      same = same && has && mi != ctx.end();
    }
    if (!same || HostActivity(a) != "Searching for players") continue;
    const uint32_t filled = std::max<uint32_t>(1, a.filled_pub + a.filled_priv);
    const std::string hex = Hex(std::vector<uint8_t>(a.info, a.info + 60));
    if (filled <= 1 && hex.substr(0, 16) > my_id) continue;  // the other lone host moves to us
    if (best_hex.empty() || filled > best_filled || (filled == best_filled && hex < best_hex)) {
      best_hex = hex;
      best_filled = filled;
      best_name = a.name.empty() ? t.name : a.name;
    }
  }
  if (best_hex.empty()) {
    seen = 0;
    target.clear();
    return 0;
  }
  // Seen on two polls in a row (2 s apart): not a host that is just leaving.
  if (best_hex != target) {
    target = best_hex;
    seen = 1;
    return 0;
  }
  if (++seen < 2) return 0;
  ++tries;
  next_try = now + std::chrono::seconds(20);
  ONLINE_INFO("LIVE matchmaking: alone as host; {} waits for the same match with {} player(s) - joining them (try {})",
              best_name, best_filled, tries);
  return eoslan::JoinAdvertisedSession(best_hex, best_name) ? 1 : 0;
}

// Two gangs that look for a match at the same time (game: coop_menu.cpp
// GangSearchStep): neither hosts yet, so neither finds the other. While
// searching, the advert of the gang's own lobby says what it looks for, and
// the one with the lowest session id hosts first. what = mode and kind of match
// (not 0), or 0 when the search is over. Returns how many gangs looking for the
// same match go before this one, -1 when this game is not advertised.
extern "C" __declspec(dllexport) int SrGangSearch(uint32_t what) {
  uint8_t mine[8];
  {
    std::lock_guard<std::mutex> l(g_live.mutex);
    if (g_gang_searching != what) {
      g_gang_searching = what;
      if (g_live.hosting) PublishAdvertLocked();
    }
    if (!what || !g_live.hosting) return -1;
    std::memcpy(mine, g_live.info, 8);
  }
  int before = 0;
  for (const auto& t : eoslan::LiveAdverts(0)) {
    Advert a;
    if (!ParseAdvert(t.text, a) || a.modded || t.modded || AdvertProperty(a, kPropGangSearching) != what) continue;
    if (std::memcmp(a.info, mine, 8) < 0) ++before;
  }
  return before;
}

// MULTIPLAYER > LOBBIES (game: online_players.cpp). SrPublicLobbies: first line
// "#ready" / "#connecting" / "#modded" / "#off", then one line per public
// lobby another unmodded game hosts:
//   <XSESSION_INFO hex 120>|<host name>|<r = ranked, else s>|<mode (context
//   0x800B: 0 GB, 1 TGB, 2 BAC, 3 TBAC, 4 BOR, 5 PTP, 6 Co-op, -1 unknown)>|
//   <players>|<max players>|<0 = in the lobby (joinable), 1 = a match is running,
//   2 = searching for players / anything else (joins only work in the lobby)>
// Private Parties and modded games never show (fair play, as in the search),
// nor do Gang Matches (only for whole gangs).
extern "C" __declspec(dllexport) int SrPublicLobbies(char* out, int size) {
  if (!out || size <= 1) return 0;
  std::string text;
  const auto adverts = eoslan::LiveAdverts(0);  // also starts Epic
  if (Modded()) text = "#modded\n";
  else if (!eoslan::LiveReady()) text = "#connecting\n";
  else {
    text = "#ready\n";
    for (const auto& t : adverts) {
      Advert a;
      if (!ParseAdvert(t.text, a)) continue;
      if (a.modded || t.modded || a.priv || AdvertIsGangMatch(a)) continue;
      int mode = -1;
      for (auto& [id, value] : a.contexts)
        if (id == 0x800B) mode = int(value);
      std::string puid;
      const std::string where = eoslan::SessionHostWhere(a.info, puid);
      // The host's activity (SRACT; older games only have SRWHERE, which says
      // "Hosting a Player Match" whether it is in its lobby, searching or in
      // a match - those count as joinable: a try beats a row that never works).
      // Before 2026-10-17 every hosted lobby fell through to "searching", so
      // A on any row only said "searching, not joined".
      int state = 0;
      if (where.find("lobby") != std::string::npos || where.rfind("Hosting", 0) == 0) state = 0;
      else if (where.find("match") != std::string::npos) state = 1;
      else if (!where.empty()) state = 2;
      std::string name = a.name.empty() ? t.name : a.name;
      for (char& c : name)
        if (c == '|' || c == '\n' || c == '\r') c = ' ';
      const uint32_t filled = a.filled_pub + a.filled_priv;
      const uint32_t total = filled + a.open_pub + a.open_priv;
      text += Hex(std::vector<uint8_t>(a.info, a.info + 60)) + "|" + name + "|" + (a.ranked ? "r" : "s") + "|" +
              std::to_string(mode) + "|" + std::to_string(std::max<uint32_t>(filled, 1)) + "|" +
              std::to_string(std::max<uint32_t>(total, 1)) + "|" +
              std::to_string(state) + "\n";
    }
  }
  const int n = std::min<int>(int(text.size()), size - 1);
  std::memcpy(out, text.data(), size_t(n));
  out[n] = 0;
  return n;
}
// A on a lobby in MULTIPLAYER > LOBBIES: join that host's session.
extern "C" __declspec(dllexport) int SrJoinLobby(const char* session_hex) {
  if (!session_hex) return 0;
  const std::string want(session_hex);
  if (want.size() != 120) return 0;
  for (const auto& t : eoslan::LiveAdverts(0)) {
    Advert a;
    if (!ParseAdvert(t.text, a) || a.modded || t.modded || a.priv || AdvertIsGangMatch(a)) continue;
    if (Hex(std::vector<uint8_t>(a.info, a.info + 60)) != want) continue;
    return eoslan::JoinAdvertisedSession(want, a.name.empty() ? t.name : a.name) ? 1 : 0;
  }
  Notice("That lobby is gone.");
  return 0;
}


namespace {

// Online layer trace: each XGI / XLiveBase message id is logged the first 20
// times.
bool LiveTraceOnce(uint32_t app, uint32_t message) {
  static std::mutex m;
  static std::unordered_map<uint64_t, int> seen;
  std::lock_guard<std::mutex> lock(m);
  return seen[(uint64_t(app) << 32) | message]++ < 20;
}

// The XGI messages the Live layer answers. nullopt leaves one to the SDK.
std::optional<uint32_t> XgiMessage(uint32_t message, uint32_t buffer_ptr, uint32_t buffer_length) {
  // NOTE: buffer_length may be zero or valid.
  auto buffer = memory_->TranslateVirtual(buffer_ptr);
  if (SignedInToLive() && LiveTraceOnce(0xFB, message)) {
    std::string words;
    for (uint32_t i = 0; i + 4 <= buffer_length && i < 48; i += 4)
      words += std::format(" {:08X}", memory::load_and_swap<uint32_t>(buffer + i));
    ONLINE_INFO("LIVE XGI msg {:08X} buf {:08X} len {}:{}", message, buffer_ptr, buffer_length, words);
  }
  switch (message) {
    case 0x000B0006: {
      // dword r3 user index
      // dword (unwritten?)
      // qword 0
      // dword r4 context enum
      // dword r5 value
      uint32_t user_index = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t context_id = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t context_value = memory::load_and_swap<uint32_t>(buffer + 20);
      if (SignedInToLive() && user_index == 0) {
        static std::once_flag skill;
        std::call_once(skill, [] { LiveSkillRefresh(0); });
        std::lock_guard<std::mutex> l(g_live.mutex);
        auto& slot = g_live.contexts[context_id];
        if (slot != context_value || !g_live.contexts.count(context_id)) {
          slot = context_value;
          if (g_live.hosting) PublishAdvertLocked();
        }
      }
      return std::nullopt;  // the SDK keeps the context too
    }
    case 0x000B0007: {
      uint32_t user_index = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t property_id = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t value_size = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t value_ptr = memory::load_and_swap<uint32_t>(buffer + 24);
      if (SignedInToLive() && user_index == 0 && value_ptr && value_size <= 8) {
        const uint8_t* vp = memory_->TranslateVirtual<const uint8_t*>(value_ptr);
        std::lock_guard<std::mutex> l(g_live.mutex);
        g_live.properties[property_id].assign(vp, vp + value_size);
        if (g_live.hosting) PublishAdvertLocked();
      }
      return std::nullopt;  // the SDK keeps the property too
    }
    case 0x000B0010: {
      // Sequence:
      // - XamSessionCreateHandle
      // - XamSessionRefObjByHandle
      // - [this]
      // - CloseHandle
      uint32_t session_ptr = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t flags = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t num_slots_public = memory::load_and_swap<uint32_t>(buffer + 8);
      uint32_t num_slots_private = memory::load_and_swap<uint32_t>(buffer + 12);
      uint32_t user_xuid = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t session_info_ptr = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t nonce_ptr = memory::load_and_swap<uint32_t>(buffer + 24);

      ONLINE_DEBUG(
          "XGISessionCreateImpl({:08X}, {:08X}, {}, {}, {:08X}, {:08X}, "
          "{:08X})",
          session_ptr, flags, num_slots_public, num_slots_private, user_xuid, session_info_ptr,
          nonce_ptr);
      // Map check (eos_lan.cpp CheckHostMap): who hosts the session this game is in.
      {
        static std::mutex depth_mutex;
        std::lock_guard<std::mutex> dl(depth_mutex);
        if (flags & 1) eoslan::SetSessionHost(nullptr, true);
        else if (session_info_ptr) eoslan::SetSessionHost(memory_->TranslateVirtual<uint8_t*>(session_info_ptr), false);
        ++g_session_depth;
      }
      // Live host: fill XSESSION_INFO like the console does (xam_net.cpp).
      const bool live_host = SignedInToLive() && (flags & 1) && (flags & 0xA) && session_info_ptr;
      uint64_t nonce = 0;
      {
        std::lock_guard<std::mutex> l(g_live.mutex);
        if (!g_live.next_nonce) g_live.next_nonce = (uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) << 16) | 1;
        nonce = g_live.next_nonce++;
      }
      // The console hands out a nonce per session; the game passes it back to
      // XSessionStart / End / Delete, which is how the sessions are told apart.
      if (nonce_ptr) memory::store_and_swap<uint64_t>(memory_->TranslateVirtual(nonce_ptr), nonce);
      if (live_host) {  // host + presence or matchmaking = a Live session (System Link sessions have neither)
        uint8_t* info = memory_->TranslateVirtual<uint8_t*>(session_info_ptr);
        LiveFillSessionInfo(info);
      }
      if (SignedInToLive()) {
        std::lock_guard<std::mutex> l(g_live.mutex);
        LiveState::Session entry;
        entry.nonce = nonce;
        entry.obj = session_ptr;
        entry.host = live_host;
        entry.flags = flags;
        entry.public_slots = num_slots_public;
        entry.private_slots = num_slots_private;
        if (session_info_ptr) std::memcpy(entry.info, memory_->TranslateVirtual<uint8_t*>(session_info_ptr), 60);
        g_live.sessions.push_back(entry);
      }
      if (live_host) {
        uint8_t* info = memory_->TranslateVirtual<uint8_t*>(session_info_ptr);
        {
          std::lock_guard<std::mutex> l(g_live.mutex);
          std::memcpy(g_live.info, info, 60);
          g_live.public_slots = num_slots_public;
          g_live.private_slots = num_slots_private;
          g_live.flags = flags;
          g_live.obj = session_ptr;
          g_live.remote = 0;
          g_live.hosting = true;
          PublishAdvertLocked();
        }
        eoslan::SetInviteSession(info);  // invites point at this lobby
        ONLINE_INFO("LIVE XSessionCreate (host, flags {:X}, {} public / {} private slots): session info filled",
                    flags, num_slots_public, num_slots_private);
      } else if (SignedInToLive() && !(flags & 1) && (flags & 0xA)) {
        // Joining someone's Live session: mods only in a Private Party
        // (eos_lan.cpp drops game packets between modded and unmodded games
        // everywhere else).
        const bool modded = Modded();
        const bool priv = session_info_ptr && AdvertIsPrivate(memory_->TranslateVirtual<uint8_t*>(session_info_ptr));
        eoslan::SetPrivateSession(priv);
        if (modded && !priv)
          Notice("Public matches need an unmodded game. Turn off: " +
                                      ModdedReason() +
                                      ". Mods work in a Private Party with invited friends.");
        SetValue("online_session", priv ? "In a Private Party" : "In a Live match");
        // The host's session info comes in: invites from here point at it.
        if (session_info_ptr)
          eoslan::SetInviteSession(memory_->TranslateVirtual<uint8_t*>(session_info_ptr));
        ONLINE_INFO("LIVE XSessionCreate (joining, flags {:X}, {} public / {} private slots): this game is {}, {}",
                    flags, num_slots_public, num_slots_private, modded ? "modded" : "unmodded",
                    priv ? "private party" : "public session");
      }
      return X_E_SUCCESS;
    }
    case 0x000B0011: {

      uint32_t obj_ptr = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t flags = memory::load_and_swap<uint32_t>(buffer + 4);
      uint64_t session_nonce = memory::load_and_swap<uint64_t>(buffer + 8);

      ONLINE_DEBUG("XGISessionDelete({:08X}, {:08X}, {:016X})", obj_ptr, flags, session_nonce);
      if (g_session_depth > 0 && --g_session_depth == 0) eoslan::SetSessionHost(nullptr, false);

      if (SignedInToLive()) {
        std::lock_guard<std::mutex> l(g_live.mutex);
        if (!g_live.sessions.empty()) {
          auto it = std::find_if(g_live.sessions.begin(), g_live.sessions.end(),
                                 [&](const LiveState::Session& e) { return e.nonce == session_nonce; });
          if (it == g_live.sessions.end()) it = g_live.sessions.end() - 1;  // unknown nonce: the newest
          const bool was_host = it->host;
          const uint32_t closed_flags = it->flags;
          g_live.sessions.erase(it);
          if (g_live.sessions.empty()) {
            eoslan::SetPrivateSession(false);
            SetValue("online_session", "");
            eoslan::SetInviteSession(nullptr);  // left the lobby: no invites to it
          }
          if (was_host) {
            // Still hosting another session (the party lobby after a match):
            // advertise that one again instead of nothing.
            auto host = std::find_if(g_live.sessions.rbegin(), g_live.sessions.rend(),
                                     [](const LiveState::Session& e) { return e.host; });
            if (host != g_live.sessions.rend()) {
              std::memcpy(g_live.info, host->info, 60);
              g_live.flags = host->flags;
              g_live.public_slots = host->public_slots;
              g_live.private_slots = host->private_slots;
              g_live.obj = host->obj;
              g_live.remote = host->remote;
              g_live.hosting = true;
              eoslan::SetInviteSession(host->info);
              PublishAdvertLocked();
              ONLINE_INFO("LIVE XSessionDelete: hosted session (flags {:X}) closed, still hosting the one with flags {:X}",
                          closed_flags, host->flags);
            } else {
              g_live.hosting = false;
              PublishAdvertLocked();
              ONLINE_INFO("LIVE XSessionDelete: hosted session (flags {:X}) closed, advert removed", closed_flags);
            }
          }
        }
      }
      return X_E_SUCCESS;
    }
    case 0x000B0012: {
      uint32_t session_ptr = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t user_count = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t xuid_array_ptr = memory::load_and_swap<uint32_t>(buffer + 8);
      uint32_t user_index_array = memory::load_and_swap<uint32_t>(buffer + 12);
      uint32_t private_slots_array = memory::load_and_swap<uint32_t>(buffer + 16);
      bool is_local = xuid_array_ptr == 0;

      ONLINE_DEBUG("{}({:08X}, {}, {}, {:08X}, {:08X})",
                    is_local ? "XGISessionJoinLocal" : "XGISessionJoinRemote", session_ptr,
                    user_count, xuid_array_ptr, user_index_array, private_slots_array);
      if (!is_local) LiveCountRemote(session_ptr, int(std::min<uint32_t>(user_count, 16)));
      return X_E_SUCCESS;
    }
    case 0x000B0013: {
      // XSessionLeaveLocal / XSessionLeaveRemote (same layout as the joins
      // above): the game moves players between its sessions when a match is
      // set up ("setup match failed" when this failed). Members aren't
      // tracked here, so leaving always works.
      uint32_t session_ptr = buffer ? memory::load_and_swap<uint32_t>(buffer + 0) : 0;
      uint32_t user_count = buffer ? memory::load_and_swap<uint32_t>(buffer + 4) : 0;
      uint32_t xuid_array_ptr = buffer ? memory::load_and_swap<uint32_t>(buffer + 8) : 0;
      ONLINE_INFO("LIVE {}({:08X}, {} player(s))", xuid_array_ptr ? "XSessionLeaveRemote" : "XSessionLeaveLocal",
                  session_ptr, user_count);
      if (xuid_array_ptr) LiveCountRemote(session_ptr, -int(std::min<uint32_t>(user_count, 16)));
      return X_E_SUCCESS;
    }
    case 0x000B0016: {

      uint32_t proc_index = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t user_index = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t num_results = memory::load_and_swap<uint32_t>(buffer + 8);
      uint16_t num_props = memory::load_and_swap<uint16_t>(buffer + 12);
      uint16_t num_ctx = memory::load_and_swap<uint16_t>(buffer + 14);
      uint32_t props_ptr = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t ctx_ptr = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t results_buffer_size = memory::load_and_swap<uint32_t>(buffer + 24);
      uint32_t search_results_ptr = memory::load_and_swap<uint32_t>(buffer + 28);

      ONLINE_DEBUG("XSessionSearch({}, {}, {}, {}, {}, {:08X}, {:08X}, {}, {:08X})", proc_index,
                    user_index, num_results, num_props, num_ctx, props_ptr, ctx_ptr,
                    results_buffer_size, search_results_ptr);
      if (SignedInToLive()) {
        FillSearchResults(memory_, search_results_ptr, results_buffer_size, num_results, num_ctx, ctx_ptr, num_props,
                          props_ptr, "XSessionSearch");
      }
      return X_E_SUCCESS;
    }
    case 0x000B001C: {

      // session_search
      uint32_t proc_index = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t user_index = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t num_results = memory::load_and_swap<uint32_t>(buffer + 8);
      uint16_t num_props = memory::load_and_swap<uint16_t>(buffer + 12);
      uint16_t num_ctx = memory::load_and_swap<uint16_t>(buffer + 14);
      uint32_t props_ptr = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t ctx_ptr = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t results_buffer_size = memory::load_and_swap<uint32_t>(buffer + 24);
      uint32_t search_results_ptr = memory::load_and_swap<uint32_t>(buffer + 28);
      //
      uint32_t num_users = memory::load_and_swap<uint32_t>(buffer + 32);

      ONLINE_DEBUG("XSessionSearchEx({}, {}, {}, {}, {}, {:08X}, {:08X}, {}, {:08X}, {})",
                    proc_index, user_index, num_results, num_props, num_ctx, props_ptr, ctx_ptr,
                    results_buffer_size, search_results_ptr, num_users);

      if (SignedInToLive()) {
        FillSearchResults(memory_, search_results_ptr, results_buffer_size, num_results, num_ctx, ctx_ptr, num_props,
                          props_ptr, "XSessionSearchEx");
      }
      return X_E_SUCCESS;
    }
    case 0x000B001A: {

      uint32_t obj_ptr = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t flags = memory::load_and_swap<uint32_t>(buffer + 4);
      uint64_t session_nonce = memory::load_and_swap<uint64_t>(buffer + 8);
      uint32_t session_duration_sec = memory::load_and_swap<uint32_t>(buffer + 16);  // 300
      uint32_t results_buffer_size = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t results_ptr = memory::load_and_swap<uint32_t>(buffer + 24);

      ONLINE_DEBUG("XSessionArbitrationRegister({:08X}, {:08X}, {:016X}, {:08X}, {:08X}, {:08X})",
                    obj_ptr, flags, session_nonce, session_duration_sec, results_buffer_size,
                    results_ptr);

      // Ranked matches are arbitrated: once registration completes, the host
      // (sub_82382070 at 0x823828C0) walks its player list and REMOVES every
      // player whose XUID is not among the registrants (sub_82366148 +
      // sub_8234D038). Leaving the results empty made everyone else vanish
      // right after spawning ("invisible" players in ranked only). Fill
      // XSESSION_REGISTRATION_RESULTS {DWORD count; REGISTRANT* list} with one
      // registrant per player in the game's own list: circular list from
      // [0x83061938], XUID at +0x21E68, next at +0x21EA4 (the same fields the
      // check reads). REGISTRANT = {u64 machine id, u32 trust, u32 users,
      // XUID* users} (24 bytes).
      if (results_ptr && results_buffer_size >= 8) {
        uint8_t* res = memory_->TranslateVirtual(results_ptr);
        const uint32_t max_n = std::min<uint32_t>(32, (results_buffer_size - 8) / (24 + 8));
        std::vector<uint64_t> xuids;
        const uint32_t head = memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(0x83061938u));
        uint32_t p = head;
        for (uint32_t guard = 0; p && guard < 64 && xuids.size() < max_n; ++guard) {
          const uint64_t x = memory::load_and_swap<uint64_t>(memory_->TranslateVirtual(p + 0x21E68u));
          if (x && std::find(xuids.begin(), xuids.end(), x) == xuids.end()) xuids.push_back(x);
          const uint32_t next = memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(p + 0x21EA4u));
          if (next == head || next == p) break;
          p = next;
        }
        const uint32_t n = uint32_t(xuids.size());
        const uint32_t list = results_ptr + 8, users = list + n * 24;
        memory::store_and_swap<uint32_t>(res + 0, n);
        memory::store_and_swap<uint32_t>(res + 4, n ? list : 0);
        for (uint32_t i = 0; i < n; ++i) {
          uint8_t* r = memory_->TranslateVirtual(list + i * 24);
          memory::store_and_swap<uint64_t>(r + 0, xuids[i]);  // machine id: one machine per player
          memory::store_and_swap<uint32_t>(r + 8, 1);         // trustworthiness
          memory::store_and_swap<uint32_t>(r + 12, 1);        // users on that machine
          memory::store_and_swap<uint32_t>(r + 16, users + i * 8);
          memory::store_and_swap<uint32_t>(r + 20, 0);
          memory::store_and_swap<uint64_t>(memory_->TranslateVirtual(users + i * 8), xuids[i]);
        }
        std::string list_text;
        for (uint64_t x : xuids) list_text += std::format(" {:016X}", x);
        ONLINE_INFO("LIVE XSessionArbitrationRegister: {} registrant(s):{}", n, list_text);
      }
      return X_E_SUCCESS;
    }
    case 0x000B001B: {
      // XSessionSearchByID(user, XNKID session id, *cbResults, results,
      // overlapped), packed by the game as 20 bytes: +0 user, +4 session id
      // (8 bytes), +12 results buffer size, +16 results. A party member
      // follows the host into the match with it (the match session is a new
      // one); answering "no results" left them on the loading screen.
      if (!buffer || buffer_length < 20) return X_E_INVALIDARG;
      uint8_t session_id[8];
      std::memcpy(session_id, buffer + 4, 8);
      const uint32_t results_buffer_size = memory::load_and_swap<uint32_t>(buffer + 12);
      const uint32_t search_results_ptr = memory::load_and_swap<uint32_t>(buffer + 16);
      if (SignedInToLive()) {
        const uint32_t n = FillSearchResults(memory_, search_results_ptr, results_buffer_size, 1, 0, 0, 0, 0,
                                             "XSessionSearchByID", session_id);
        if (!n) {
          static int told = 0;
          if (told++ < 20)
            ONLINE_INFO("LIVE XSessionSearchByID {:016X}: not in the online list (yet)",
                        memory::load_and_swap<uint64_t>(buffer + 4));
        }
      }
      return X_E_SUCCESS;
    }
    case 0x000B0021: {
      // XUserReadStats(title, xuid count, xuids, spec count, specs, results
      // size, results) (sub_827169A0; it checked the size already): these
      // players' rows from the Saints Reborn leaderboards (xam_user.cpp).
      if (!buffer || buffer_length < 28) return X_E_INVALIDARG;
      uint32_t xuids_count = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t xuids_ptr = memory::load_and_swap<uint32_t>(buffer + 8);
      uint32_t specs_count = memory::load_and_swap<uint32_t>(buffer + 12);
      uint32_t specs_ptr = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t results_size = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t results_ptr = memory::load_and_swap<uint32_t>(buffer + 24);
      return LiveStatsRead(xuids_count, xuids_ptr, specs_count, specs_ptr, results_size, results_ptr);
    }
    case 0x000B0025: {
      // XSessionWriteStats(session, xuid, view count, views): one player's
      // results at the end of a match (sub_82387A88 writes a row for every
      // player) -> Saints Reborn leaderboards (xam_user.cpp LiveStatsWrite),
      // with what the server needs to know about the session: its flags,
      // whether it is Ranked and how many other players were in it.
      // Buffer (24 bytes, seen in the log): +0 session, +4 pad, +8 xuid (u64,
      // 8-aligned), +16 view count, +20 XSESSION_VIEW_PROPERTIES*. Reading
      // the xuid at +4 sent every write out empty ("OK 0 0").
      if (!buffer || buffer_length < 24) return X_E_INVALIDARG;
      uint32_t obj_ptr = memory::load_and_swap<uint32_t>(buffer + 0);
      uint64_t xuid = memory::load_and_swap<uint64_t>(buffer + 8);
      uint32_t num_views = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t views_ptr = memory::load_and_swap<uint32_t>(buffer + 20);
      uint32_t session_flags = 0;
      int others = 0;
      bool ranked = false;
      uint64_t session_id = 0;  // the host's, so the same for everyone in the match
      {
        std::lock_guard<std::mutex> l(g_live.mutex);
        for (const auto& e : g_live.sessions)
          if (e.obj == obj_ptr) {
            session_flags = e.flags;
            others = e.remote;
            session_id = memory::load_and_swap<uint64_t>(e.info);
          }
        auto it = g_live.contexts.find(kContextGameType);
        ranked = (session_flags & kFlagArbitration) || (it != g_live.contexts.end() && it->second == 0);
      }
      // Players in the match: the game's own list (the one the arbitration
      // answer above walks): circular, head at [0x83061938], XUID at +0x21E68,
      // next at +0x21EA4.
      {
        std::vector<uint64_t> xuids;
        const uint32_t head = memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(0x83061938u));
        uint32_t p = head;
        for (uint32_t guard = 0; p >= 0x10000 && guard < 64; ++guard) {
          const uint64_t x = memory::load_and_swap<uint64_t>(memory_->TranslateVirtual(p + 0x21E68u));
          if (x && std::find(xuids.begin(), xuids.end(), x) == xuids.end()) xuids.push_back(x);
          const uint32_t next = memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(p + 0x21EA4u));
          if (next == head || next == p) break;
          p = next;
        }
        others = std::max(others, int(xuids.size()) - 1);
      }
      // The mode as the game picks its TrueSkill board (sub_8235FB40).
      uint32_t mode = memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(0x827D578Cu));
      if (mode == 4) mode = memory::load_and_swap<uint32_t>(memory_->TranslateVirtual(0x827AD2F0u));
      static constexpr int kSkillBoard[] = {6, 7, 0, 1, 4, 2, 3};
      const int board = mode >= 13 && mode <= 19 ? kSkillBoard[mode - 13] : -1;
      LiveStatsWrite(obj_ptr, xuid, num_views, views_ptr, session_flags, others, ranked, board, session_id);
      return X_E_SUCCESS;
    }
    case 0x000B0026: {
      if (!buffer || buffer_length < 24) return X_E_SUCCESS;
      uint32_t obj_ptr = memory::load_and_swap<uint32_t>(buffer + 0);
      uint64_t xuid = memory::load_and_swap<uint64_t>(buffer + 8);
      uint32_t num_views = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t views_ptr = memory::load_and_swap<uint32_t>(buffer + 20);

      ONLINE_DEBUG("XSessionFlushStats({:08X}, {:016X}, {:08X}, {:08X})", obj_ptr, xuid, num_views,
                    views_ptr);

      return X_E_SUCCESS;
    }
    case 0x000B0065: {

      uint32_t proc_index = memory::load_and_swap<uint32_t>(buffer + 0);
      uint32_t user_index = memory::load_and_swap<uint32_t>(buffer + 4);
      uint32_t num_results = memory::load_and_swap<uint32_t>(buffer + 8);
      uint16_t num_weighted_properties = memory::load_and_swap<uint16_t>(buffer + 12);
      uint16_t num_weighted_contexts = memory::load_and_swap<uint16_t>(buffer + 14);
      uint32_t weighted_search_properties_ptr = memory::load_and_swap<uint32_t>(buffer + 16);
      uint32_t weighted_search_contexts_ptr = memory::load_and_swap<uint32_t>(buffer + 20);
      uint16_t num_props = memory::load_and_swap<uint16_t>(buffer + 24);
      uint16_t num_ctx = memory::load_and_swap<uint16_t>(buffer + 26);
      uint32_t non_weighted_search_properties_ptr = memory::load_and_swap<uint32_t>(buffer + 28);
      uint32_t non_weighted_search_contexts_ptr = memory::load_and_swap<uint32_t>(buffer + 32);
      uint32_t results_buffer_size = memory::load_and_swap<uint32_t>(buffer + 36);
      uint32_t search_results_ptr = memory::load_and_swap<uint32_t>(buffer + 40);
      uint32_t num_users = memory::load_and_swap<uint32_t>(buffer + 44);
      uint32_t weighted_search = memory::load_and_swap<uint32_t>(buffer + 48);

      ONLINE_DEBUG(
          "XSessionSearchWeighted({:08X}, {:08X}, {:08X}, {}, {}, {:08X}, {:08X}, {}, {}, {:08X}, "
          "{:08X}, {:08X}, {:08X}, {:08X}, {:08X})",
          proc_index, user_index, num_results, num_weighted_properties, num_weighted_contexts,
          weighted_search_properties_ptr, weighted_search_contexts_ptr, num_props, num_ctx,
          non_weighted_search_properties_ptr, non_weighted_search_contexts_ptr, results_buffer_size,
          search_results_ptr, num_users, weighted_search);

      if (SignedInToLive()) {
        FillSearchResults(memory_, search_results_ptr, results_buffer_size, num_results, num_ctx,
                          non_weighted_search_contexts_ptr, num_props, non_weighted_search_properties_ptr,
                          "XSessionSearchWeighted");
      }
      return X_E_SUCCESS;
    }
  }
  return std::nullopt;
}

}  // namespace

bool XgiLiveMessage(uint32_t message, uint32_t buffer_ptr, uint32_t buffer_length, uint32_t& result) {
  const auto answer = XgiMessage(message, buffer_ptr, buffer_length);
  if (!answer) return false;
  result = *answer;
  return true;
}

}  // namespace sr::online
