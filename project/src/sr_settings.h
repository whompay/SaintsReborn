// sr_settings.h - reading and writing settings by name (the SDK's and others').
//
// SDK settings are members of the SDK's settings classes; the port reaches
// them by their full dotted name (gpu.vsync, hid.mnk_mode, ...). Every write
// from the project goes to the title layer, also while the game runs (the
// options menu, F11, the frame rate cap, mods): the config file and the
// command line still win over the port's values, and a settings save (the
// SDK's settings overlay) leaves them out of saintsrow.toml, so the port's
// own files (vsync, start_windowed, fps_cap.txt, ...) keep deciding them.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace sr {

// Value of a setting as text; empty when no module registers the name.
std::string GetSetting(std::string_view name);
// Writes a setting from text. Returns false (and logs it once per name) when
// the value is refused, e.g. an init-only setting after startup or a value
// outside its range.
bool SetSetting(std::string_view name, std::string_view value);
// Logs every setting the port wrote that no module registered
// (not in this build, or a wrong name) and every one whose value differs from
// what the port wrote (the config file or the command line won). Call once
// the modules and drivers are loaded (App::OnInit).
void ReportPortSettings();
// The program's folder (app.root, UTF-8 text in the setting): the exe's folder
// in an install, where the core parts, mods and the port's own files are.
std::filesystem::path AppRoot();

}  // namespace sr
