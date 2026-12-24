// user_data_migration.h - brings a v0.10 install's saves, profile and
// achievements to where the game keeps them now.
#pragma once

#include <filesystem>

namespace sr {

// Once per user folder (marker file "v010_user_data.txt" in user_root): copies
// what a v0.10 build kept in the game folder into user_root, never overwriting
// a file that is already there, and leaves the old files where they are.
//   game/B13EBABEBABEBABE/...         -> user/B13EBABEBABEBABE/...   (saves)
//   game/545107D1/profile/<name>/...  -> user/545107D1/profile/User/ (options, MP character)
//   game/achievements/...             -> user/achievements/...
// Call before the title starts (App::OnInit).
void MigrateV010UserData(const std::filesystem::path& game_dir, const std::filesystem::path& user_root);

}  // namespace sr
