#pragma once
// Shared application state and helpers, split out of main.cpp when the
// advanced-settings window moved to editor.cpp. See docs/alert-fixes-plan.md.
#include "power.h"
#include "i18n.h"
#include "undo.h"
#include <windows.h>
#include <stdexcept>
#include <system_error>
#include <string>
#include <vector>

// Describes the last applied change for the tray undo entry.
struct UndoCaption {
    enum class Kind { none, scheme, ac, dc, display, sleep } kind = Kind::none;
    std::vector<power::Item> plans;
    GUID first{}, second{};
    std::wstring detail;
};

// Shared application state (C++17 inline variables: one instance program-wide).
inline HINSTANCE instance = nullptr;
inline HWND main_window = nullptr;
inline HFONT ui_font = nullptr;
inline HWND editor = nullptr;
inline bool editor_modal = false;
inline undo::Journal undo_history;
inline UndoCaption undo_caption_state;

// Shared helpers.
inline std::wstring exception_text(const std::exception& ex) {
    auto system = dynamic_cast<const std::system_error*>(&ex);
    if (system) return power::error_text(static_cast<DWORD>(system->code().value()));
    int n = MultiByteToWideChar(CP_UTF8, 0, ex.what(), -1, nullptr, 0);
    if (!n) return i18n::text(L"Неизвестная ошибка");
    std::vector<wchar_t> buffer(n);
    MultiByteToWideChar(CP_UTF8, 0, ex.what(), -1, buffer.data(), n);
    return i18n::translate(buffer.data());
}
inline std::vector<power::Item> localized_plans(const std::vector<power::Item>& plans) {
    auto result = plans;
    for (auto& plan : result) plan.name = i18n::scheme_name(plan.id, plan.name);
    return result;
}
inline void apply_if_active(const GUID& scheme) {
    if (IsEqualGUID(power::active_scheme(), scheme)) power::activate(scheme);
}
