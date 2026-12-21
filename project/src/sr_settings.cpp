// sr_settings.cpp - see sr_settings.h.

#include "sr_settings.h"

#include <atomic>
#include <map>
#include <mutex>
#include <set>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace sr {

namespace {

std::atomic<bool> g_runtime_layer{false};
// What the port wrote at the title layer, by name (ReportPortSettings).
std::mutex g_written_mutex;
std::map<std::string, std::string, std::less<>> g_written;

// Logs a failed write once per name, so a setting the build does not have
// (or a rename this table missed) shows in the log without flooding it.
void LogFailure(std::string_view name, std::string_view value, std::string_view why) {
    static std::mutex mutex;
    static std::set<std::string, std::less<>> logged;
    std::lock_guard lock(mutex);
    if (!logged.emplace(name).second) return;
    REXLOG_WARN("Setting {} = '{}' not applied: {}", name, value, why);
}

}  // namespace

std::string GetSetting(std::string_view name) {
    auto setting = REX_SETTINGS().Find(name);
    if (!setting) return {};
    return (*setting)->GetText();
}

// A name no module has registered yet (the GPU driver's settings before the
// drivers load) waits in the registry and applies when it is registered; a
// name no module ever registers is reported by the app at the end of its Init.
bool SetSetting(std::string_view name, std::string_view value) {
    const rex::SettingLayer layer =
        g_runtime_layer.load(std::memory_order_relaxed) ? rex::SettingLayer::kRuntime : rex::SettingLayer::kTitle;
    if (auto result = REX_SETTINGS().SetText(layer, name, value); !result) {
        LogFailure(name, value, result.error().GetDescription());
        return false;
    }
    if (layer == rex::SettingLayer::kTitle) {
        std::lock_guard lock(g_written_mutex);
        g_written.insert_or_assign(std::string(name), std::string(value));
    }
    return true;
}

void ReportPortSettings() {
    std::lock_guard lock(g_written_mutex);
    for (const auto& [name, value] : g_written) {
        auto setting = REX_SETTINGS().Find(name);
        if (!setting) {
            REXLOG_WARN("Setting {} = '{}' not applied: no module of this build has it", name, value);
        } else if (const std::string now = (*setting)->GetText(); now != value) {
            REXLOG_INFO("Setting {} = '{}' (the port's default '{}' was overridden)", name, now, value);
        }
    }
}

void SetSettingsRuntimeLayer(bool runtime) { g_runtime_layer.store(runtime, std::memory_order_relaxed); }

std::filesystem::path AppRoot() {
    const std::string root = GetSetting("app.root");
    return root.empty() ? rex::platform::GetExecutableFolder() : std::filesystem::path(root);
}

}  // namespace sr
