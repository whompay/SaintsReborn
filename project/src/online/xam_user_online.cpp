// Saints Reborn online layer: the profile as the game sees it online (signed
// in to Xbox Live, the player's name, a multiplayer XUID per player, every
// privilege) and leaderboards over the Saints Reborn server.
//
// Users 1-3 stay as the SDK has them (not signed in), as on v0.10. The SDK's
// own bodies answer first; this layer only changes what online play needs.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/kernel/heap.h>
#include <rex/kernel/types/status.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "online_internal.h"

namespace sr::online {

using namespace rex::kernel;

// The SDK profile's own XUID (user 0, offline mask).
uint64_t ProfileXuid() {
  static const uint64_t xuid = [] {
    static const ExportFn sdk = SdkExport("__imp__XamUserGetXUID");
    auto& heap = REX_RUNTIME()->GetGuestHeap();
    const uint32_t out = heap.SystemHeapAlloc(8);
    if (!out) return uint64_t(0);
    Write64(out, 0);
    CallSdkExport(sdk, {0, 1, out});
    const uint64_t value = Read64(out);
    heap.SystemHeapFree(out);
    return value;
  }();
  return xuid;
}

namespace {

constexpr uint32_t kSignedInToLive = 2;  // XUserGetSigninState: 1 locally, 2 Xbox Live

u32 XamUserGetXUID(u32 user_index, u32 type_mask, u32 xuid_ptr) {
  static const ExportFn sdk = SdkExport("__imp__XamUserGetXUID");
  const u32 result = u32(CallSdkExport(sdk, {user_index, type_mask, xuid_ptr}));
  // Multiplayer asks with mask 7 (sub_82716BD0): each player needs their own
  // XUID there (teams, "is this me" checks). Mask 3 (profile settings) and
  // everything else keep the profile XUID.
  if (result == X_E_SUCCESS && user_index == 0 && (type_mask & 4) && xuid_ptr && SignedInToLive())
    Write64(xuid_ptr, OnlineXuid());
  return result;
}

u32 XamUserGetSigninState(u32 user_index) {
  static const ExportFn sdk = SdkExport("__imp__XamUserGetSigninState");
  const u32 state = u32(CallSdkExport(sdk, {user_index}));
  const u32 answer = state && SignedInToLive() ? kSignedInToLive : state;
  static std::atomic<int> told{0};
  if (told++ < 8) ONLINE_INFO("LIVE XamUserGetSigninState(user {}) -> {}", user_index, answer);
  return answer;
}

// X_USER_SIGNIN_INFO: xuid, unk, signin_state @12, unk, unk, name[16] @24.
u32 XamUserGetSigninInfo(u32 user_index, u32 flags, u32 info_ptr) {
  static const ExportFn sdk = SdkExport("__imp__XamUserGetSigninInfo");
  const u32 result = u32(CallSdkExport(sdk, {user_index, flags, info_ptr}));
  if (result == X_E_SUCCESS && info_ptr && Read32(info_ptr + 12)) {
    if (SignedInToLive()) Write32(info_ptr + 12, kSignedInToLive);
    const std::string name = PlayerName();
    uint8_t* out = Guest(info_ptr + 24);
    std::memset(out, 0, 16);
    std::memcpy(out, name.data(), std::min<size_t>(name.size(), 15));
  }
  return result;
}

u32 XamUserGetName(u32 user_index, u32 buffer, u32 buffer_len) {
  static const ExportFn sdk = SdkExport("__imp__XamUserGetName");
  const u32 result = u32(CallSdkExport(sdk, {user_index, buffer, buffer_len}));
  if (result == X_E_SUCCESS && buffer && buffer_len) {
    const std::string name = PlayerName();
    const uint32_t room = std::min<uint32_t>(buffer_len, 16);
    uint8_t* out = Guest(buffer);
    std::memset(out, 0, room);
    std::memcpy(out, name.data(), std::min<size_t>(name.size(), room - 1));
  }
  return result;
}

u32 XamUserGetGamerTag(u32 user_index, u32 buffer, u32 buffer_len) {
  static const ExportFn sdk = SdkExport("__imp__XamUserGetGamerTag");
  const u32 result = u32(CallSdkExport(sdk, {user_index, buffer, buffer_len}));
  if (result == X_E_SUCCESS && buffer && buffer_len) {
    const std::string name = PlayerName();
    const uint32_t room = std::min<uint32_t>(buffer_len, 16);
    uint8_t* out = Guest(buffer);
    std::memset(out, 0, room * 2);
    for (uint32_t i = 0; i < name.size() && i + 1 < room; ++i) Store16(out + i * 2, uint8_t(name[i]));
  }
  return result;
}

u32 XamUserCheckPrivilege(u32 user_index, u32 mask, u32 out_value) {
  static const ExportFn sdk = SdkExport("__imp__XamUserCheckPrivilege");
  const u32 result = u32(CallSdkExport(sdk, {user_index, mask, out_value}));
  // Signed in to "Live" (Saints Reborn online layer): everything allowed.
  if (result == X_ERROR_SUCCESS && out_value && SignedInToLive()) {
    Write32(out_value, 1);
    static std::atomic<int> n{0};
    if (n++ < 40) ONLINE_INFO("LIVE XamUserCheckPrivilege(user {}, privilege {}) -> allowed", user_index, mask);
  }
  return result;
}

}  // namespace

// Leaderboards over the Saints Reborn server (server/gangs/leaderboards.js;
// HTTP in online_identity.cpp LiveStatsPost*). Only with online.signed_in_to_live.
//
// Reading: XUserCreateStatsEnumeratorByRank / ByXuid (game: sub_82716A88 /
// sub_82716AE8 -> XamUserCreateStatsEnumerator(title, type 1 rank / 0 xuid,
// rank or pivot xuid, rows, spec count, specs, *buffer size, *handle)) and
// XUserReadStats (xgi_live.cpp, message 0xB0021: friends / own rows).
// Results: XUSER_STATS_READ_RESULTS {num_views, views*} -> XUSER_STATS_VIEW
// {view_id, total_rows, num_rows, rows*} -> XUSER_STATS_ROW (48 B: xuid, rank
// @8, rating i64 @16, gamertag[16] @24, num_columns @40, columns* @44) ->
// XUSER_STATS_COLUMN (24 B: column id u16, XUSER_DATA @8: type u8 @8, value @16).
// The title library sizes buffers as 8 + views * (16 + rows * 52) + rows *
// columns * 28 (sub_827169A0), so the 48 / 24 byte records always fit.
//
// Writing: XSessionWriteStats (xgi_live.cpp, message 0xB0025) ->
// LiveStatsWrite: XSESSION_VIEW_PROPERTIES {view, num props, props*} ->
// XUSER_PROPERTY (24 B: id, XUSER_DATA @8). Sent in the background.
struct X_USER_STATS_SPEC {
  be_u32 view_id;
  be_u32 num_column_ids;
  be_u16 column_ids[64];
};
static_assert(sizeof(X_USER_STATS_SPEC) == 136, "XUSER_STATS_SPEC");

namespace {

constexpr uint16_t kColRank = 0xFFFF, kColRating = 0xFFFE, kColGamertag = 0xFFFD;
constexpr uint8_t kDataInt32 = 1, kDataInt64 = 2, kDataDouble = 3, kDataUnicode = 4;

struct StatsSpec {
  uint32_t view = 0;
  std::vector<uint16_t> columns;
};
struct StatsRow {
  uint64_t xuid = 0;
  uint32_t rank = 0;
  int64_t rating = 0;
  std::string name;
  std::map<uint16_t, std::pair<int64_t, uint8_t>> columns;  // attribute -> value (a double as its bits), XUSER_DATA type
};
struct StatsView {
  uint32_t view = 0, total = 0;
  std::vector<StatsRow> rows;
};

std::vector<StatsSpec> CopySpecs(uint32_t count, const X_USER_STATS_SPEC* specs) {
  std::vector<StatsSpec> out;
  for (uint32_t i = 0; i < count; ++i) {
    StatsSpec s;
    s.view = specs[i].view_id;
    for (uint32_t c = 0; c < std::min<uint32_t>(specs[i].num_column_ids, 64); ++c)
      s.columns.push_back(specs[i].column_ids[c]);
    out.push_back(std::move(s));
  }
  return out;
}

std::string SpecViews(const std::vector<StatsSpec>& specs, char sep) {
  std::string s;
  for (const auto& sp : specs) {
    if (!s.empty()) s += sep;
    s += std::to_string(sp.view);
  }
  return s;
}

// Server answer: "V <view> <total> <rows>" then rows
// "r <xuid> <rank> <rating> <attr hex>=<value>/<type> ... <name>".
std::vector<StatsView> ParseStats(const std::string& text) {
  std::vector<StatsView> views;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(at, end - at);
    at = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::vector<std::string> t;
    size_t p = 0;
    while (p < line.size()) {
      const size_t q = line.find(' ', p);
      t.push_back(line.substr(p, q == std::string::npos ? std::string::npos : q - p));
      if (q == std::string::npos) break;
      p = q + 1;
    }
    if (t.size() >= 4 && t[0] == "V") {
      StatsView v;
      v.view = uint32_t(std::strtoul(t[1].c_str(), nullptr, 10));
      v.total = uint32_t(std::strtoul(t[2].c_str(), nullptr, 10));
      views.push_back(std::move(v));
    } else if (t.size() >= 4 && t[0] == "r" && !views.empty()) {
      StatsRow r;
      r.xuid = std::strtoull(t[1].c_str(), nullptr, 16);
      r.rank = uint32_t(std::strtoul(t[2].c_str(), nullptr, 10));
      r.rating = std::strtoll(t[3].c_str(), nullptr, 10);
      size_t i = 4;
      for (; i < t.size(); ++i) {
        const size_t eq = t[i].find('=');
        if (eq == std::string::npos) break;
        const size_t slash = t[i].find('/', eq);
        const uint16_t attr = uint16_t(std::strtoul(t[i].substr(0, eq).c_str(), nullptr, 16));
        int64_t value = std::strtoll(t[i].c_str() + eq + 1, nullptr, 10);
        const uint8_t type = slash == std::string::npos ? kDataInt64 : uint8_t(std::strtoul(t[i].c_str() + slash + 1, nullptr, 10));
        if (type == kDataDouble) {  // TrueSkill MU / SIGMA
          const double d = std::strtod(t[i].c_str() + eq + 1, nullptr);
          std::memcpy(&value, &d, 8);
        }
        r.columns[attr] = {value, type == kDataInt32 || type == kDataDouble ? type : kDataInt64};
      }
      for (; i < t.size(); ++i) {
        if (!r.name.empty()) r.name += ' ';
        r.name += t[i];
      }
      views.back().rows.push_back(std::move(r));
    }
  }
  return views;
}

// Asks the server (blocking, short timeout). Empty views when it can't be reached.
std::vector<StatsView> QueryStats(const std::string& request) {
  std::string reply;
  if (!SignedInToLive() ||
      !LiveStatsPost("/lb/read", PlayerName(), request + "\n", reply, 4000)) {
    static std::atomic<int> told{0};
    if (SignedInToLive() && told++ < 10)
      ONLINE_WARN("LIVE leaderboards: server not reachable for '{}'", request);
    return {};
  }
  return ParseStats(reply);
}

uint32_t StatsBufferSize(const std::vector<StatsSpec>& specs, uint32_t rows) {
  uint64_t size = 8;
  for (const auto& s : specs) {
    size += 16 + uint64_t(rows) * (52 + 28 * s.columns.size());
    for (uint16_t c : s.columns)
      if (c == kColGamertag) size += uint64_t(rows) * 32;  // the name as UTF-16
  }
  return uint32_t(std::min<uint64_t>(size, 0x00FFFFFF));
}

// Writes XUSER_STATS_READ_RESULTS for specs at guest address base (host data,
// size bytes). Views come back in spec order; rows that don't fit are dropped.
// Returns false (and writes nothing) when the buffer cannot hold the headers.
bool FillStats(uint32_t base, uint8_t* data, uint32_t size, const std::vector<StatsSpec>& specs,
               const std::vector<StatsView>& answer, uint32_t max_rows) {
  const uint32_t nviews = uint32_t(specs.size());
  if (!data || size < 8 + 16 * nviews) return false;
  std::memset(data, 0, size);
  Store32(data + 0, nviews);
  Store32(data + 4, nviews ? base + 8 : 0);
  uint32_t free_at = 8 + 16 * nviews;
  for (uint32_t i = 0; i < nviews; ++i) {
    const StatsSpec& spec = specs[i];
    uint8_t* v = data + 8 + i * 16;
    Store32(v + 0, spec.view);
    const StatsView* found = nullptr;
    for (const auto& a : answer)
      if (a.view == spec.view) { found = &a; break; }
    if (!found) continue;
    Store32(v + 4, found->total);
    const uint32_t ncols = uint32_t(spec.columns.size());
    const bool has_name = std::find(spec.columns.begin(), spec.columns.end(), kColGamertag) != spec.columns.end();
    const uint32_t per_row = 48 + 24 * ncols + (has_name ? 32 : 0);
    uint32_t n = std::min<uint32_t>(uint32_t(found->rows.size()), max_rows);
    if (free_at + uint64_t(n) * per_row > size) n = (size - free_at) / per_row;
    const uint32_t rows_at = free_at;
    uint32_t cols_at = rows_at + 48 * n;
    uint32_t text_at = cols_at + 24 * ncols * n;
    Store32(v + 8, n);
    Store32(v + 12, n ? base + rows_at : 0);
    for (uint32_t r = 0; r < n; ++r) {
      const StatsRow& src = found->rows[r];
      uint8_t* row = data + rows_at + r * 48;
      Store64(row + 0, src.xuid);
      Store32(row + 8, src.rank);
      Store64(row + 16, uint64_t(src.rating));
      std::memcpy(row + 24, src.name.data(), std::min<size_t>(src.name.size(), 15));
      Store32(row + 40, ncols);
      Store32(row + 44, ncols ? base + cols_at : 0);
      for (uint32_t c = 0; c < ncols; ++c) {
        uint8_t* col = data + cols_at + c * 24;
        const uint16_t id = spec.columns[c];
        Store16(col + 0, id);
        if (id == kColGamertag) {
          const std::string& nm = src.name;
          const uint32_t chars = uint32_t(std::min<size_t>(nm.size(), 15));
          for (uint32_t k = 0; k < chars; ++k)
            Store16(data + text_at + k * 2, uint16_t(uint8_t(nm[k])));
          col[8] = kDataUnicode;
          Store32(col + 16, (chars + 1) * 2);
          Store32(col + 20, base + text_at);
          continue;
        }
        int64_t value = 0;
        uint8_t type = kDataInt32;
        if (id == kColRank) {
          value = src.rank;
        } else if (id == kColRating) {
          value = src.rating;
          type = kDataInt64;
        }
        auto it = src.columns.find(id);
        if (it != src.columns.end()) {
          value = it->second.first;
          type = it->second.second;
        }
        col[8] = type;
        if (type == kDataInt64 || type == kDataDouble) Store64(col + 16, uint64_t(value));
        else Store32(col + 16, uint32_t(int32_t(value)));
      }
      cols_at += 24 * ncols;
      if (has_name) text_at += 32;
    }
    free_at = text_at;
  }
  return true;
}

std::string DescribeAnswer(const std::vector<StatsView>& answer) {
  std::string s;
  for (const auto& v : answer) s += std::format(" [view {} {} of {}]", v.view, v.rows.size(), v.total);
  return s.empty() ? std::string(" (nothing)") : s;
}

// The game reads the next page (page down, sub_8233B9E8) from the same handle,
// so each read goes on at the rank after the last row of the one before.
class StatsEnumerator final : public LiveEnumerator {
 public:
  StatsEnumerator(std::vector<StatsSpec> specs, std::string request, uint32_t rows)
      : specs_(std::move(specs)), request_(std::move(request)), rows_(rows) {}
  uint32_t ItemSize() const override { return StatsBufferSize(specs_, rows_); }
  uint32_t Fill(uint32_t buffer_ptr, uint32_t buffer_size, uint32_t& written) override {
    if (done_) return X_ERROR_NO_MORE_FILES;
    done_ = true;  // until this answer says there is more
    const auto answer = QueryStats(request_);
    const StatsView* page = nullptr;
    for (const auto& v : answer)
      if (!v.rows.empty() && !page) page = &v;
    if (!page && !first_) return X_ERROR_NO_MORE_FILES;
    if (!FillStats(buffer_ptr, Guest(buffer_ptr), std::min(buffer_size, ItemSize()), specs_, answer, rows_)) {
      ONLINE_WARN("LIVE leaderboards '{}': buffer of {} bytes too small", request_, buffer_size);
      written = 0;
      return X_ERROR_INSUFFICIENT_BUFFER;
    }
    ONLINE_INFO("LIVE leaderboards '{}':{}", request_, DescribeAnswer(answer));
    first_ = false;
    if (page && page->rows.back().rank && page->rows.back().rank < page->total) {
      request_ = std::format("rank {} {} ", page->rows.back().rank + 1, rows_) + SpecViews(specs_, ' ');
      done_ = false;
    }
    written = 1;
    return X_ERROR_SUCCESS;
  }

 private:
  std::vector<StatsSpec> specs_;
  std::string request_;
  uint32_t rows_;
  bool first_ = true, done_ = false;
};

// TrueSkill (views 0xFFFF0000 + mode, server/gangs/skill.js): this player's
// rows, fetched ahead so that the read while a match is set up never waits.
constexpr uint32_t kSkillViews = 0xFFFF0000u, kSkillBoards = 8;
constexpr uint16_t kColSkill = 0x3D;
std::mutex g_skill_mutex;
std::map<uint32_t, StatsRow> g_skill_rows;  // by view

}  // namespace

void LiveSkillRefresh(int delay_ms) {
  static std::atomic<bool> busy{false};
  if (!SignedInToLive() || busy.exchange(true)) return;
  std::thread([delay_ms] {
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
    std::string request = "list ";
    for (uint32_t i = 0; i < kSkillBoards; ++i) request += (i ? "," : "") + std::to_string(kSkillViews + i);
    const auto answer = QueryStats(request + std::format(" {:016x}", OnlineXuid()));
    std::string levels;
    {
      std::lock_guard<std::mutex> l(g_skill_mutex);
      for (const auto& v : answer)
        if (!v.rows.empty()) {
          g_skill_rows[v.view] = v.rows[0];
          auto it = v.rows[0].columns.find(kColSkill);
          levels += std::format(" {}", it == v.rows[0].columns.end() ? 0 : it->second.first);
        }
    }
    if (!levels.empty()) ONLINE_INFO("LIVE TrueSkill levels by mode:{}", levels);
    busy = false;
  }).detach();
}

// XUserReadStats (xgi_live.cpp 0xB0021): rows of these players (friends board,
// the player's own stats). The title library checked results_size already.
uint32_t LiveStatsRead(uint32_t num_xuids, uint32_t xuids_ptr, uint32_t num_specs, uint32_t specs_ptr,
                       uint32_t results_size, uint32_t results_ptr) {
  if (!results_ptr || !specs_ptr || !num_specs || num_specs > 64) return X_E_INVALIDARG;
  const auto specs = CopySpecs(num_specs, reinterpret_cast<const X_USER_STATS_SPEC*>(Guest(specs_ptr)));
  std::string request = "list " + SpecViews(specs, ',');
  const uint32_t nx = std::min<uint32_t>(num_xuids, 100);
  for (uint32_t i = 0; i < nx && xuids_ptr; ++i)
    request += std::format(" {:016x}", Read64(xuids_ptr + i * 8));
  // A read of a skill view (0xFFFFxxxx, TrueSkill) together with another view is
  // the one made when a Ranked match is set up (sub_8235FB40). It is answered
  // here at once: the level from the rows fetched ahead (LiveSkillRefresh), and
  // a zero row per player for the other view - what the server answered before
  // anyone had stats. 2026-10-28: once real stats came back (after a 1 s
  // wait on the game thread) the host ended every Ranked match right after it
  // started ("You lost").
  bool skill = false;
  for (const auto& s : specs) skill = skill || ((s.view >> 16) == 0xFFFFu && specs.size() > 1);
  std::vector<StatsView> answer;
  if (skill) {
    for (const auto& s : specs) {
      const bool is_skill = (s.view >> 16) == 0xFFFFu;
      StatsView v;
      v.view = s.view;
      for (uint32_t i = 0; i < nx && xuids_ptr; ++i) {
        StatsRow r;
        const uint64_t xuid = Read64(xuids_ptr + i * 8);
        if (is_skill) {
          std::lock_guard<std::mutex> l(g_skill_mutex);
          auto it = g_skill_rows.find(s.view);
          if (xuid == OnlineXuid() && it != g_skill_rows.end()) r = it->second;
          r.columns.try_emplace(kColSkill, int64_t(0), kDataInt64);
        }
        r.xuid = xuid;
        v.rows.push_back(std::move(r));
      }
      answer.push_back(std::move(v));
    }
    LiveSkillRefresh(0);  // for the next one
  } else {
    answer = QueryStats(request);
  }
  FillStats(results_ptr, Guest(results_ptr), results_size, specs, answer, nx);
  static std::atomic<int> told{0};
  if (told++ < 40) ONLINE_INFO("LIVE XUserReadStats '{}':{}", request, DescribeAnswer(answer));
  return X_E_SUCCESS;
}

// XSessionWriteStats (xgi_live.cpp 0xB0025): one player's results for some
// views. session_flags / others / ranked: the session it was written in.
// At match end the game writes one row per player back to back (all on the
// same tick), and by then the session's remote count and the game's player
// list are often already gone (others came out 0 in a 2-player Ranked match,
// so the server refused it). So the rows of one session are collected for
// ~1.5 s and posted together; others = at least (distinct XUIDs - 1).
namespace {
struct PendingStats {
  uint32_t flags = 0;
  int others = 0;
  bool ranked = false;
  int skill_board = -1;     // the mode's TrueSkill board, 0 .. 7
  uint64_t session_id = 0;  // the same for everyone in the match
  std::vector<uint64_t> xuids;
  std::string lines;
};
std::mutex g_pending_stats_mutex;
std::map<uint32_t, PendingStats> g_pending_stats;
}  // namespace

void LiveStatsWrite(uint32_t session_obj, uint64_t xuid, uint32_t num_views, uint32_t views_ptr,
                    uint32_t session_flags, int others, bool ranked, int skill_board, uint64_t session_id) {
  if (!SignedInToLive() || !views_ptr || !num_views) return;
  std::string lines;
  for (uint32_t i = 0; i < std::min<uint32_t>(num_views, 64); ++i) {
    const uint8_t* v = Guest(views_ptr + i * 12);
    const uint32_t view = Load32(v + 0);
    const uint32_t nprops = std::min<uint32_t>(Load32(v + 4), 64);
    const uint32_t props_ptr = Load32(v + 8);
    if (!props_ptr || !nprops) continue;
    std::string line = std::format("W {:016x} {}", xuid, view);
    for (uint32_t k = 0; k < nprops; ++k) {
      const uint8_t* p = Guest(props_ptr + k * 24);
      const uint32_t id = Load32(p + 0);
      const uint8_t type = p[8];
      int64_t value = 0;
      if (type == kDataInt32) value = int32_t(Load32(p + 16));
      else if (type == kDataInt64) value = int64_t(Load64(p + 16));
      else if (type == 3) {  // double
        const uint64_t bits = Load64(p + 16);
        double d;
        std::memcpy(&d, &bits, 8);
        value = int64_t(d);
      } else if (type == 5) {  // float
        const uint32_t bits = Load32(p + 16);
        float f;
        std::memcpy(&f, &bits, 4);
        value = int64_t(f);
      } else {
        continue;
      }
      line += std::format(" {:x}={}", id, value);
    }
    lines += line + "\n";
  }
  static std::atomic<int> told{0};
  if (told++ < 200)
    ONLINE_INFO("LIVE XSessionWriteStats(session {:08X}, xuid {:016X}, {} views): {}", session_obj, xuid, num_views,
                lines.empty() ? std::string("(no rows)") : lines.substr(0, 400));
  if (lines.empty()) return;
  bool first = false;
  {
    std::lock_guard<std::mutex> l(g_pending_stats_mutex);
    auto it = g_pending_stats.find(session_obj);
    first = it == g_pending_stats.end();
    auto& b = g_pending_stats[session_obj];
    b.flags = session_flags ? session_flags : b.flags;
    b.others = std::max(b.others, others);
    b.ranked = b.ranked || ranked;
    if (skill_board >= 0) b.skill_board = skill_board;
    if (session_id) b.session_id = session_id;
    if (std::find(b.xuids.begin(), b.xuids.end(), xuid) == b.xuids.end()) b.xuids.push_back(xuid);
    b.lines += lines;
  }
  if (!first) return;
  std::thread([session_obj]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    PendingStats b;
    {
      std::lock_guard<std::mutex> l(g_pending_stats_mutex);
      auto it = g_pending_stats.find(session_obj);
      if (it == g_pending_stats.end()) return;
      b = std::move(it->second);
      g_pending_stats.erase(it);
    }
    const int others = std::max(b.others, int(b.xuids.size()) - 1);
    std::string body = std::format("S {:x} {} {} {}", b.flags, others, b.ranked ? 1 : 0, Modded() ? 1 : 0);
    if (b.skill_board >= 0) body += std::format(" {} {:016x}", b.skill_board, b.session_id);
    body += "\n" + b.lines;
    ONLINE_INFO("Leaderboards: posting {} player(s), others {}, ranked {}", b.xuids.size(), others, b.ranked ? 1 : 0);
    LiveStatsPostAsync("/lb/write", PlayerName(), std::move(body));
    if (b.ranked) LiveSkillRefresh(15000);  // once the other games reported the match too
  }).detach();
}

u32 XamUserCreateStatsEnumerator(u32 title_id, u32 type, u64 pivot, u32 num_rows, u32 num_specs, u32 specs,
                                  u32 buffer_size_ptr, u32 handle_ptr) {
  if (!num_specs || num_specs > 64 || !specs || !handle_ptr) return X_ERROR_INVALID_PARAMETER;
  auto copied = CopySpecs(num_specs, reinterpret_cast<const X_USER_STATS_SPEC*>(Guest(specs)));
  const uint32_t rows = std::clamp<uint32_t>(num_rows, 1, 100);
  uint64_t pivot64 = uint64_t(pivot);
  // On v0.10 export arguments arrived as 32 bits, so an XUID pivot lost its
  // upper half (v0.15 passes all 64): the game asks around its own player, so
  // a pivot of only the low half is this player's multiplayer XUID (the
  // server also matches the low 32 bits when nothing else fits).
  if (!type && !(pivot64 >> 32)) {
    const uint64_t mine = OnlineXuid();
    if (uint32_t(mine) == uint32_t(pivot64) || uint32_t(ProfileXuid()) == uint32_t(pivot64)) pivot64 = mine;
  }
  std::string request = type ? std::format("rank {} {} ", pivot64 ? pivot64 : 1, rows)
                             : std::format("xuid {:016x} {} ", pivot64, rows);
  request += SpecViews(copied, ' ');
  std::string desc;
  for (const auto& s : copied) {
    desc += std::format(" [view {} cols", s.view);
    for (uint16_t c : s.columns) desc += std::format(" {:X}", c);
    desc += "]";
  }
  ONLINE_INFO("LIVE XUserCreateStatsEnumerator(title {:08X}, {} {:X}, {} rows):{}", uint32_t(title_id),
              type ? "rank" : "xuid", uint64_t(pivot), uint32_t(num_rows), desc);
  auto e = std::make_unique<StatsEnumerator>(std::move(copied), request, rows);
  if (buffer_size_ptr) Write32(buffer_size_ptr, e->ItemSize());
  const uint32_t handle = AddEnumerator(std::move(e));
  if (!handle) return X_ERROR_FUNCTION_FAILED;
  Write32(handle_ptr, handle);
  return X_ERROR_SUCCESS;
}


}  // namespace sr::online

REX_EXPORT(__imp__XamUserGetXUID, sr::online::XamUserGetXUID)
REX_EXPORT(__imp__XamUserGetSigninState, sr::online::XamUserGetSigninState)
REX_EXPORT(__imp__XamUserGetSigninInfo, sr::online::XamUserGetSigninInfo)
REX_EXPORT(__imp__XamUserGetName, sr::online::XamUserGetName)
REX_EXPORT(__imp__XamUserGetGamerTag, sr::online::XamUserGetGamerTag)
REX_EXPORT(__imp__XamUserCheckPrivilege, sr::online::XamUserCheckPrivilege)
REX_EXPORT(__imp__XamUserCreateStatsEnumerator, sr::online::XamUserCreateStatsEnumerator)
