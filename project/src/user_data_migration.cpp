// user_data_migration.cpp - see user_data_migration.h.
//
// v0.10 kept saves, the profile and achievements inside the game folder, the
// profile under the player's name. v0.15 keeps them in app.user_root
// ({app.root}/user) and always names the profile "User". Without this an
// updated install looks reset: no saves, default options, a new multiplayer
// character.

#include "user_data_migration.h"

#include <fstream>
#include <string>
#include <system_error>

#include <rex/logging/log_category.h>
#include <rex/string/text.h>

namespace sr {

namespace {

namespace fs = std::filesystem;

constexpr const char* kMarker = "v010_user_data.txt";
constexpr const char* kTitleId = "545107D1";

// Copies every file under `from` to the same place under `to` that does not
// exist there yet. Returns the number of files copied.
int CopyMissing(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return 0;
    int copied = 0;
    for (auto it = fs::recursive_directory_iterator(from, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path rel = fs::relative(it->path(), from, ec);
        if (ec || rel.empty()) continue;
        const fs::path dst = to / rel;
        if (fs::exists(dst, ec)) continue;
        fs::create_directories(dst.parent_path(), ec);
        if (fs::copy_file(it->path(), dst, fs::copy_options::skip_existing, ec) && !ec) {
            ++copied;
        } else if (ec) {
            REXLOG_WARN("User data from v0.10: could not copy {} ({})", rex::string::PathToUTF8(it->path()),
                        ec.message());
            ec.clear();
        }
    }
    return copied;
}

// The v0.10 profile folder: game/545107D1/profile/<name>; with several, the
// one changed last.
fs::path OldProfileFolder(const fs::path& game_dir) {
    std::error_code ec;
    const fs::path profiles = game_dir / kTitleId / "profile";
    fs::path best;
    fs::file_time_type best_time{};
    for (auto it = fs::directory_iterator(profiles, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        const auto t = fs::last_write_time(it->path(), ec);
        if (best.empty() || t > best_time) {
            best = it->path();
            best_time = t;
        }
    }
    return best;
}

}  // namespace

void MigrateV010UserData(const fs::path& game_dir, const fs::path& user_root) {
    std::error_code ec;
    if (game_dir.empty() || user_root.empty() || fs::exists(user_root / kMarker, ec)) return;
    if (fs::equivalent(game_dir, user_root, ec)) return;

    const int saves = CopyMissing(game_dir / "B13EBABEBABEBABE", user_root / "B13EBABEBABEBABE");
    const fs::path old_profile = OldProfileFolder(game_dir);
    const int profile = old_profile.empty() ? 0 : CopyMissing(old_profile, user_root / kTitleId / "profile" / "User");
    const int achievements = CopyMissing(game_dir / "achievements", user_root / "achievements");

    fs::create_directories(user_root, ec);
    if (std::ofstream marker(user_root / kMarker); marker) {
        marker << "Saves, profile and achievements of a v0.10 install were copied here from the game folder\n"
               << "(the originals stay there). Delete this file to copy again; files already here are kept.\n"
               << "saves: " << saves << " file(s)\nprofile: " << profile << " file(s)"
               << (old_profile.empty() ? std::string() : " from " + rex::string::PathToUTF8(old_profile.filename()))
               << "\nachievements: " << achievements << " file(s)\n";
    }
    if (saves || profile || achievements) {
        REXLOG_INFO("User data from v0.10: copied {} save file(s), {} profile file(s){} and {} achievement file(s) "
                    "from the game folder to {}",
                    saves, profile,
                    old_profile.empty() ? std::string() : " (profile " + rex::string::PathToUTF8(old_profile.filename()) + ")",
                    achievements, rex::string::PathToUTF8(user_root));
    }
}

}  // namespace sr
