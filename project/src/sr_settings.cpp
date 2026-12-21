// sr_settings.cpp - see sr_settings.h.

#include "sr_settings.h"

#include <atomic>
#include <mutex>
#include <set>

#include <rex/logging/log_category.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace sr {

namespace {

std::atomic<bool> g_runtime_layer{false};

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

bool SetSetting(std::string_view name, std::string_view value) {
    auto setting = REX_SETTINGS().Find(name);
    if (!setting) {
        LogFailure(name, value, "no such setting in this build");
        return false;
    }
    const rex::SettingLayer layer =
        g_runtime_layer.load(std::memory_order_relaxed) ? rex::SettingLayer::kRuntime : rex::SettingLayer::kTitle;
    if (auto result = (*setting)->SetText(layer, value); !result) {
        LogFailure(name, value, result.error().GetDescription());
        return false;
    }
    return true;
}

void SetSettingsRuntimeLayer(bool runtime) { g_runtime_layer.store(runtime, std::memory_order_relaxed); }

}  // namespace sr
