#include "power.h"
#include "icon_style.h"
#include "icon_art.h"
#include "menu_art.h"
#include "undo.h"
#include "labels.h"
#include "system_commands.h"
#include "autostart.h"
#include "i18n.h"
#include "focus_rules.h"
#include "focus_tracking.h"
#include "focus_ui.h"
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <dbt.h>
#include <algorithm>
#include <map>
#include <limits>
#include <system_error>
#include <vector>

#include "app.h"
#include "editor.h"
namespace {
constexpr UINT tray_message = WM_APP + 1;
constexpr UINT focus_changed_message = WM_APP + 3;
constexpr UINT MENU_PLAN = 1000, MENU_DISPLAY = 2000, MENU_SLEEP = 2100, MENU_ADVANCED = 3000,
    MENU_WINDOWS = 3001, MENU_EXIT = 3002, MENU_UNDO = 3003, MENU_AUTOSTART = 3004, MENU_AUTOSTART_REMOVE = 3005, MENU_ABOUT = 3006,
    MENU_LANGUAGE = 3100, MENU_RULES = 3200;
// Timer that re-registers the tray icon after Explorer restarts and polls the
// foreground window as a fallback for the WinEvent hook.
constexpr UINT maintenance_timer_id = 1;
constexpr int maintenance_timer_interval_ms = 5000;
// Tray menu shows at most this many plans; menu command IDs would overflow beyond it.
constexpr size_t max_menu_plans = 900;
const DWORD intervals[] = {0, 60, 300, 600, 900, 1800, 3600, 7200};
const wchar_t* interval_labels[] = {L"Никогда", L"1 минута", L"5 минут", L"10 минут", L"15 минут", L"30 минут", L"1 час", L"2 часа"};
const GUID VIDEO = {0x7516b95f,0xf776,0x4464,{0x8c,0x53,0x06,0x16,0x7f,0x40,0xcc,0x99}};
const GUID DISPLAY = {0x3c0bc021,0xc8a8,0x4e07,{0xa9,0x73,0x6b,0x14,0xcb,0xcb,0x2b,0x7e}};
const GUID SLEEP = {0x238c9fa8,0x0aad,0x41ed,{0x83,0xf4,0x97,0xbe,0x24,0x2c,0x8f,0x20}};
const GUID STANDBY = {0x29f6c1db,0x86da,0x48c5,{0x9f,0xdb,0xf2,0xb6,0x7b,0x1f,0x44,0xda}};
const GUID ACTIVE_SCHEME_EVENT = {0x31f9f286,0x5084,0x42fe,{0xb7,0x20,0x2b,0x02,0x64,0x99,0x37,0x63}};
NOTIFYICONDATAW icon{};
UINT taskbar_created;
UINT show_settings_message;
HICON custom_icon;
HPOWERNOTIFY scheme_notification;
GUID icon_scheme{};
std::wstring icon_scheme_name;
bool icon_has_scheme = false;
bool icon_registered = false;
bool icon_unavailable = false;
std::vector<power::Item> menu_plans;
bool tray_interaction = false;
bool show_settings_pending = false;
// Auto-switch by foreground window.
struct FocusBackend : focus_tracking::Backend {
    focus_tracking::WindowInfo foreground() override { return focus_tracking::current_foreground(); }
    GUID active() override { return power::active_scheme(); }
    void activate(const GUID& scheme) override { power::activate(scheme); }
};
// Global backend used by the engine; constructed when main_window exists.
// Declared before evaluate_focus so the engine object is visible there.
FocusBackend g_focus_backend;
focus_tracking::Engine g_focus_engine{g_focus_backend};

focus_rules::Ruleset g_focus_rules;
// Last foreground window we evaluated, so the periodic fallback poll does not
// repeat work when nothing changed.
HWND g_last_focus_window = nullptr;
// Consecutive auto-switch evaluation failures. A persistent failure is surfaced
// to the user instead of being swallowed silently.
int focus_failures = 0;
bool focus_failure_reported = false;
constexpr int focus_failure_limit = 3;

void evaluate_focus() {
    if (!g_focus_rules.enabled) return;
    try { g_focus_engine.evaluate(g_focus_rules); }
    catch (const std::exception& ex) {
        /* ignore transient foreground/power errors, but report a persistent failure */
        if (++focus_failures >= focus_failure_limit && !focus_failure_reported && icon_registered) {
            focus_failure_reported = true;
            NOTIFYICONDATAW info{};
            info.cbSize = sizeof(info);
            info.hWnd = main_window;
            info.uID = 1;
            info.uFlags = NIF_INFO;
            wcsncpy_s(info.szInfoTitle, L"PWSwitch", _TRUNCATE);
            std::wstring message = i18n::text(L"Авто-переключение по фокусу окна не работает: ") + exception_text(ex);
            wcsncpy_s(info.szInfo, message.c_str(), _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY, &info);
        }
        return;
    }
    focus_failures = 0;
    focus_failure_reported = false;
}

// Polling fallback: the WinEvent hook can be missed in some cases (e.g. focus
// changes while a menu is open, or on some full-screen transitions), so the
// timer re-checks the foreground window and evaluates only when it changed.
void poll_focus() {
    if (!g_focus_rules.enabled) return;
    HWND current = GetForegroundWindow();
    if (current == g_last_focus_window) return;
    g_last_focus_window = current;
    evaluate_focus();
}

// Called by the out-of-context WinEvent hook on the hook thread. It must be
// tiny and only forward the request to the UI thread via a posted message.
void CALLBACK focus_event_proc(HWINEVENTHOOK, DWORD event, HWND, LONG, LONG, DWORD, DWORD) {
    if (event != EVENT_SYSTEM_FOREGROUND) return;
    if (main_window && IsWindow(main_window)) PostMessageW(main_window, focus_changed_message, 0, 0);
}
std::wstring undo_caption_text() {
    auto plans = localized_plans(undo_caption_state.plans);
    auto plan = [&]() { return labels::scheme(plans, undo_caption_state.first, true); };
    switch (undo_caption_state.kind) {
    case UndoCaption::Kind::scheme: return i18n::text(L"схема · ") + plan() + L" ← " + labels::scheme(plans, undo_caption_state.second, true);
    case UndoCaption::Kind::ac: return i18n::text(L"сеть · ") + plan() + undo_caption_state.detail;
    case UndoCaption::Kind::dc: return i18n::text(L"батарея · ") + plan() + undo_caption_state.detail;
    case UndoCaption::Kind::display: return std::wstring(i18n::text(L"экран")) + i18n::text(L", сеть и батарея · ") + plan();
    case UndoCaption::Kind::sleep: return std::wstring(i18n::text(L"сон")) + i18n::text(L", сеть и батарея · ") + plan();
    default: return undo_history.description();
    }
}
struct WindowsUndoBackend : undo::Backend {
    GUID active() override { return power::active_scheme(); }
    DWORD read(const GUID& scheme, const GUID& group, const GUID& setting, bool ac) override { return power::read_value(scheme, group, setting, ac); }
    void write(const GUID& scheme, const GUID& group, const GUID& setting, bool ac, DWORD value) override { power::write_value(scheme, group, setting, ac, value); }
    void activate(const GUID& scheme) override { power::activate(scheme); }
};

void refresh_icon(bool force = false) {
    GUID active = power::active_scheme();
    std::wstring name;
    for (const auto& scheme : power::schemes()) if (IsEqualGUID(scheme.id, active)) { name = scheme.name; break; }
    if (name.empty()) name = i18n::text(L"Неизвестная схема");
    if (!force && icon_has_scheme && IsEqualGUID(icon_scheme, active) && icon_scheme_name == name) return;
    auto selected_style = icon_style::style(icon_style::classify(active, name));
    HICON replacement = icon_art::make_icon(selected_style);
    if (!replacement) return;
    NOTIFYICONDATAW update = icon;
    update.hIcon = replacement;
    std::wstring tooltip = L"PWSwitch: " + selected_style.label + L" — " + name;
    wcsncpy_s(update.szTip, tooltip.c_str(), _TRUNCATE);
    update.uFlags = NIF_ICON | NIF_TIP;
    if (!Shell_NotifyIconW(NIM_MODIFY, &update)) { icon_registered = false; DestroyIcon(replacement); return; }
    HICON previous = custom_icon;
    custom_icon = replacement;
    icon.hIcon = replacement;
    wcsncpy_s(icon.szTip, update.szTip, _TRUNCATE);
    icon_scheme = active;
    icon_scheme_name = name;
    icon_has_scheme = true;
    icon_unavailable = false;
    if (previous) DestroyIcon(previous);
}
void refresh_icon_safely() {
    try { refresh_icon(); }
    catch (const std::exception&) {
        icon_has_scheme = false;
        if (icon_unavailable || !icon_registered) return;
        HICON replacement = icon_art::make_icon(icon_style::style(icon_style::Level::unknown));
        if (!replacement) return;
        NOTIFYICONDATAW update = icon;
        update.hIcon = replacement; update.uFlags = NIF_ICON | NIF_TIP;
        wcscpy_s(update.szTip, i18n::text(L"PWSwitch: не удалось определить активную схему"));
        if (!Shell_NotifyIconW(NIM_MODIFY, &update)) { icon_registered = false; DestroyIcon(replacement); return; }
        HICON previous = custom_icon; custom_icon = replacement; icon.hIcon = replacement;
        wcsncpy_s(icon.szTip, update.szTip, _TRUNCATE);
        icon_unavailable = true;
        if (previous) DestroyIcon(previous);
    }
}

void report(HWND owner, const std::exception& ex) {
    auto message = exception_text(ex);
    MessageBoxW(owner, message.c_str(), L"PWSwitch", MB_OK | MB_ICONERROR);
}
void show_about() {
    std::wstring message = L"PWSwitch 1.2.2\r\n\r\n";
    message += i18n::text(L"Переключение схем питания Windows из системного трея.");
    message += L"\r\n\r\nMIT License\r\nhttps://github.com/master7xx/PWSwitch";
    MessageBoxW(main_window, message.c_str(), i18n::text(L"PWSwitch — о программе"), MB_OK | MB_ICONINFORMATION);
}
std::wstring seconds_text(DWORD value) {
    if (!value) return i18n::text(L"Никогда");
    if (value % 60 == 0) return std::to_wstring(value / 60) + i18n::text(L" мин.");
    return std::to_wstring(value) + i18n::text(L" сек.");
}
void set_both(const GUID& scheme, const GUID& group, const GUID& id, DWORD value, DWORD old_ac, DWORD old_dc, const std::wstring& action_label, const UndoCaption& caption) {
    try { power::write_both_checked(scheme, group, id, value, old_ac, old_dc); }
    catch (const power::partial_write_error&) { undo_history.clear(); throw; }
    undo::ValueChange change{};
    change.scheme = scheme; change.group = group; change.setting = id; change.ac = change.dc = true;
    change.before_ac = old_ac; change.before_dc = old_dc; change.after_ac = change.after_dc = value;
    undo_history.record_value(change, action_label);
    undo_caption_state = caption;
    try { apply_if_active(scheme); }
    catch (const std::exception& ex) {
        std::wstring message = i18n::text(L"Значения записаны, но применить схему не удалось. Проверьте параметры Windows.\r\n\r\n") + exception_text(ex);
        MessageBoxW(main_window, message.c_str(), L"PWSwitch", MB_OK | MB_ICONWARNING);
    }
}


void select_language(i18n::Language language) {
    if (language == i18n::preference()) return;
    if (editor && IsWindow(editor) && !editor_ui::discard_pending(editor)) return;
    i18n::select(language);
    icon_has_scheme = false; icon_unavailable = false;
    refresh_icon_safely();
    editor_ui::refresh_language();
}
struct TimeoutSnapshot { bool valid = false; DWORD ac = 0, dc = 0; };
class MenuImages {
    std::map<unsigned long long, HBITMAP> images_;
public:
    ~MenuImages() { for (const auto& item : images_) if (item.second) DeleteObject(item.second); }
    void attach(HMENU menu, UINT item, bool by_position, menu_art::Kind kind, const icon_style::Style& style = icon_style::style(icon_style::Level::unknown)) {
        auto key = (static_cast<unsigned long long>(kind) << 32) | (kind == menu_art::Kind::scheme ? style.argb : 0);
        auto found = images_.find(key);
        if (found == images_.end()) {
            HBITMAP bitmap = menu_art::make_bitmap(kind, style);
            try { found = images_.emplace(key, bitmap).first; }
            catch (...) { if (bitmap) DeleteObject(bitmap); throw; }
        }
        if (!found->second) return;
        MENUITEMINFOW info{}; info.cbSize = sizeof(info); info.fMask = MIIM_BITMAP; info.hbmpItem = found->second;
        SetMenuItemInfoW(menu, item, by_position, &info);
    }
};
TimeoutSnapshot append_timeout_menu(HMENU menu, MenuImages& images, menu_art::Kind kind, const wchar_t* label, const GUID& group, const GUID& id, UINT base, const GUID& active) {
    DWORD ac, dc;
    try { ac = power::read_value(active, group, id, true); dc = power::read_value(active, group, id, false); }
    catch (const std::exception&) {
        std::wstring unavailable = std::wstring(label) + i18n::text(L": недоступно");
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, unavailable.c_str());
        images.attach(menu, static_cast<UINT>(GetMenuItemCount(menu) - 1), true, kind);
        return {};
    }
    HMENU sub = CreatePopupMenu();
    if (!sub) throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
    std::wstring title = std::wstring(label) + L": " + (ac == dc ? seconds_text(ac) : i18n::text(L"сеть ") + seconds_text(ac) + i18n::text(L", батарея ") + seconds_text(dc));
    AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, i18n::text(L"Применяется для сети и батареи"));
    for (UINT i = 0; i < _countof(intervals); ++i) {
        bool checked = ac == dc && ac == intervals[i];
        std::wstring caption = i18n::text(interval_labels[i]);
        if (checked) caption += L"\t✓";
        AppendMenuW(sub, MF_STRING | (checked ? MF_CHECKED : 0), base + i, caption.c_str());
        images.attach(sub, base + i, false, i == 0 ? menu_art::Kind::never : menu_art::Kind::clock);
    }
    AppendMenuW(sub, MF_SEPARATOR, 0, nullptr); AppendMenuW(sub, MF_STRING, base + 99, i18n::text(L"Своё время…"));
    images.attach(sub, base + 99, false, menu_art::Kind::custom);
    if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), title.c_str())) {
        DWORD code = GetLastError(); DestroyMenu(sub); throw std::system_error(static_cast<int>(code), std::system_category());
    }
    images.attach(menu, static_cast<UINT>(GetMenuItemCount(menu) - 1), true, kind);
    return {true, ac, dc};
}
void tray_menu() {
    MenuImages images;
    HMENU menu = CreatePopupMenu();
    try {
        GUID active = power::active_scheme(); menu_plans = power::schemes();
        auto plan_labels = labels::all(localized_plans(menu_plans), false);
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, i18n::text(L"Схемы питания"));
        for (size_t i = 0; i < menu_plans.size() && i < max_menu_plans; ++i) {
            bool checked = IsEqualGUID(menu_plans[i].id, active);
            std::wstring caption = plan_labels[i];
            if (checked) caption += L"\t✓";
            AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), MENU_PLAN + static_cast<UINT>(i), caption.c_str());
            images.attach(menu, MENU_PLAN + static_cast<UINT>(i), false, menu_art::Kind::scheme,
                icon_style::style(icon_style::classify(menu_plans[i].id, menu_plans[i].name)));
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        auto display_snapshot = append_timeout_menu(menu, images, menu_art::Kind::display, i18n::text(L"Экран"), VIDEO, DISPLAY, MENU_DISPLAY, active);
        auto sleep_snapshot = append_timeout_menu(menu, images, menu_art::Kind::sleep, i18n::text(L"Сон"), SLEEP, STANDBY, MENU_SLEEP, active);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, MENU_ADVANCED, i18n::text(L"Расширенные настройки…"));
        images.attach(menu, MENU_ADVANCED, false, menu_art::Kind::settings);
        AppendMenuW(menu, MF_STRING, MENU_RULES, i18n::text(L"Авто-переключение по фокусу окна…"));
        images.attach(menu, MENU_RULES, false, menu_art::Kind::settings);
        AppendMenuW(menu, MF_STRING, MENU_WINDOWS, i18n::text(L"Электропитание Windows…"));
        images.attach(menu, MENU_WINDOWS, false, menu_art::Kind::windows);
        autostart::RegistryStorage autostart_storage;
        autostart::Snapshot autostart_snapshot{autostart::State::foreign, {}, {}};
        std::wstring autostart_executable, autostart_error;
        try {
            autostart_executable = autostart::executable_path();
            autostart_snapshot = autostart::inspect(autostart_storage, autostart_executable);
        } catch (const std::exception& ex) { autostart_error = exception_text(ex); }
        if (!autostart_error.empty()) AppendMenuW(menu, MF_STRING, MENU_AUTOSTART, i18n::text(L"Автозапуск: не удалось прочитать…"));
        else if (autostart_snapshot.state == autostart::State::foreign) AppendMenuW(menu, MF_STRING, MENU_AUTOSTART, i18n::text(L"Автозапуск: запись занята…"));
        else if (autostart_snapshot.state == autostart::State::moved) {
            AppendMenuW(menu, MF_STRING, MENU_AUTOSTART, i18n::text(L"Обновить путь в записи автозапуска…"));
            AppendMenuW(menu, MF_STRING, MENU_AUTOSTART_REMOVE, i18n::text(L"Удалить запись автозапуска с другим путём…"));
        } else if (autostart_snapshot.state == autostart::State::enabled)
            AppendMenuW(menu, MF_STRING, MENU_AUTOSTART, i18n::text(L"Выключить автозапуск"));
        else AppendMenuW(menu, MF_STRING, MENU_AUTOSTART, i18n::text(L"Включить автозапуск"));
        images.attach(menu, MENU_AUTOSTART, false, menu_art::Kind::settings);
        if (autostart_snapshot.state == autostart::State::moved && autostart_error.empty())
            images.attach(menu, MENU_AUTOSTART_REMOVE, false, menu_art::Kind::settings);
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, i18n::text(L"Windows может отключить автозапуск в настройках"));
        HMENU languages = CreatePopupMenu();
        if (!languages) throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
        const i18n::Language language_values[] = {i18n::Language::system, i18n::Language::english, i18n::Language::russian, i18n::Language::spanish};
        const wchar_t* language_labels[] = {i18n::text(L"Язык Windows"), L"English", L"Русский", L"Español"};
        for (UINT i = 0; i < _countof(language_values); ++i)
            AppendMenuW(languages, MF_STRING | (language_values[i] == i18n::preference() ? MF_CHECKED : 0), MENU_LANGUAGE + i, language_labels[i]);
        if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(languages), i18n::text(L"Язык"))) {
            DWORD code = GetLastError(); DestroyMenu(languages); throw std::system_error(static_cast<int>(code), std::system_category());
        }
        images.attach(menu, static_cast<UINT>(GetMenuItemCount(menu) - 1), true, menu_art::Kind::settings);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        std::wstring undo_caption = i18n::text(L"Отменить последнее изменение");
        if (undo_history.available()) {
            std::wstring action_label = undo_caption_text();
            undo_caption = i18n::text(L"Отменить: ") + action_label;
        }
        AppendMenuW(menu, MF_STRING | (undo_history.available() ? 0 : MF_GRAYED), MENU_UNDO, undo_caption.c_str());
        images.attach(menu, MENU_UNDO, false, menu_art::Kind::undo);
        AppendMenuW(menu, MF_STRING, MENU_ABOUT, i18n::text(L"О программе…"));
        images.attach(menu, MENU_ABOUT, false, menu_art::Kind::about);
        AppendMenuW(menu, MF_STRING, MENU_EXIT, i18n::text(L"Выход"));
        images.attach(menu, MENU_EXIT, false, menu_art::Kind::exit);
        POINT point; GetCursorPos(&point); SetForegroundWindow(main_window);
        UINT chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, main_window, nullptr);
        PostMessageW(main_window, WM_NULL, 0, 0);
        DestroyMenu(menu); menu = nullptr;
        if (chosen >= MENU_PLAN && chosen < MENU_PLAN + std::min<size_t>(menu_plans.size(), max_menu_plans)) {
            GUID target = menu_plans[chosen - MENU_PLAN].id;
            GUID before = power::active_scheme();
            if (!IsEqualGUID(before, target)) {
                power::activate(target);
                undo_history.record_scheme(before, target, i18n::text(L"схема · ") + labels::scheme(localized_plans(menu_plans), before, true) + L" ← " + labels::scheme(localized_plans(menu_plans), target, true));
                undo_caption_state = {UndoCaption::Kind::scheme, menu_plans, before, target, {}};
                refresh_icon_safely();
                // Also make the auto-switch fallback plan follow the chosen plan.
                // The enabled flag and rule list are left unchanged.
                try { g_focus_rules = focus_rules::set_fallback(target); }
                catch (const std::exception&) { /* rules may be absent; keep current state */ }
            }
        }
        else if ((chosen >= MENU_DISPLAY && chosen <= MENU_DISPLAY + 99) || (chosen >= MENU_SLEEP && chosen <= MENU_SLEEP + 99)) {
            bool display = chosen < MENU_SLEEP; UINT offset = chosen - (display ? MENU_DISPLAY : MENU_SLEEP);
            const auto& snapshot = display ? display_snapshot : sleep_snapshot;
            DWORD seconds = 0;
            if (offset == 99) { if (!editor_ui::ask_minutes(seconds, snapshot.valid && snapshot.ac == snapshot.dc, snapshot.ac)) return; }
            else if (offset < _countof(intervals)) seconds = intervals[offset]; else return;
            if (!IsEqualGUID(active, power::active_scheme())) { MessageBoxW(main_window, i18n::text(L"Активная схема изменилась. Откройте меню ещё раз."), L"PWSwitch", MB_OK | MB_ICONWARNING); return; }
            if (!snapshot.valid || power::read_value(active, display ? VIDEO : SLEEP, display ? DISPLAY : STANDBY, true) != snapshot.ac ||
                power::read_value(active, display ? VIDEO : SLEEP, display ? DISPLAY : STANDBY, false) != snapshot.dc) {
                MessageBoxW(main_window, i18n::text(L"Значения изменились вне приложения. Откройте меню ещё раз."), L"PWSwitch", MB_OK | MB_ICONWARNING); return;
            }
            if (snapshot.ac == seconds && snapshot.dc == seconds) return;
            std::wstring action_label = std::wstring(display ? i18n::text(L"экран") : i18n::text(L"сон")) + i18n::text(L", сеть и батарея · ") + labels::scheme(localized_plans(menu_plans), active, true);
            set_both(active, display ? VIDEO : SLEEP, display ? DISPLAY : STANDBY, seconds,
                snapshot.ac, snapshot.dc, action_label,
                {display ? UndoCaption::Kind::display : UndoCaption::Kind::sleep, menu_plans, active, {}, {}});
        } else if (chosen == MENU_ADVANCED) editor_ui::show();
        else if (chosen == MENU_RULES) {
            if (focus_ui::show_rules(main_window, localized_plans(power::schemes()))) {
                g_focus_rules = focus_rules::load();
                // Rules changed: re-evaluate even if the focused window is the same.
                g_last_focus_window = GetForegroundWindow();
                evaluate_focus();
            }
        }
        else if (chosen == MENU_WINDOWS) {
            auto command = system_commands::power_options();
            auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(main_window, L"open", command.executable.c_str(), command.arguments.c_str(), nullptr, SW_SHOWNORMAL));
            if (result <= 32) {
                std::wstring message = i18n::text(L"Не удалось открыть электропитание Windows (код ") + std::to_wstring(result) + L").";
                MessageBoxW(main_window, message.c_str(), L"PWSwitch", MB_OK | MB_ICONERROR);
            }
        }
        else if (chosen == MENU_AUTOSTART || chosen == MENU_AUTOSTART_REMOVE) {
            if (!autostart_error.empty()) MessageBoxW(main_window, autostart_error.c_str(), i18n::text(L"PWSwitch — автозапуск"), MB_OK | MB_ICONERROR);
            else if (autostart_snapshot.state == autostart::State::foreign)
                MessageBoxW(main_window, i18n::text(L"Запись PWSwitch занята другой программой или имеет неизвестный формат. Она оставлена без изменений."), i18n::text(L"PWSwitch — автозапуск"), MB_OK | MB_ICONWARNING);
            else {
                bool enable = chosen != MENU_AUTOSTART_REMOVE && autostart_snapshot.state != autostart::State::enabled;
                if (autostart_snapshot.state == autostart::State::moved) {
                    std::wstring question = i18n::text(L"Запись указывает на другой файл:\r\n") + autostart_snapshot.target +
                        (enable ? i18n::text(L"\r\n\r\nЗаменить её путём к текущей программе? Это может быть другая копия.") : i18n::text(L"\r\n\r\nУдалить эту запись? Это может быть другая копия."));
                    if (MessageBoxW(main_window, question.c_str(), i18n::text(L"PWSwitch — автозапуск"), MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES) return;
                }
                autostart::change(autostart_storage, autostart_snapshot, autostart_executable, enable);
                if (enable) MessageBoxW(main_window, i18n::text(L"Запись добавлена. Windows может отключить её в настройках автозапуска."), i18n::text(L"PWSwitch — автозапуск"), MB_OK | MB_ICONINFORMATION);
            }
        }
        else if (chosen >= MENU_LANGUAGE && chosen < MENU_LANGUAGE + _countof(language_values))
            select_language(language_values[chosen - MENU_LANGUAGE]);
        else if (chosen == MENU_UNDO && undo_history.available()) {
            WindowsUndoBackend backend;
            undo::Result result = undo_history.restore(backend);
            if (result == undo::Result::conflict) {
                MessageBoxW(main_window, i18n::text(L"Схема или параметр изменились вне приложения. Отмена не выполнена, чтобы сохранить новые настройки."), L"PWSwitch", MB_OK | MB_ICONWARNING);
            } else if (result == undo::Result::restored_not_applied) {
                MessageBoxW(main_window, i18n::text(L"Предыдущие значения восстановлены, но применить схему не удалось. Проверьте параметры Windows."), L"PWSwitch", MB_OK | MB_ICONWARNING);
            }
            refresh_icon_safely();
            if (editor && IsWindow(editor) && !editor_ui::has_pending()) editor_ui::update_inputs();
        }
        else if (chosen == MENU_ABOUT) show_about();
        else if (chosen == MENU_EXIT && (!editor || !IsWindow(editor) || editor_ui::discard_pending(editor))) DestroyWindow(main_window);
    } catch (...) { if (menu) DestroyMenu(menu); throw; }
}
LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    try {
        if (show_settings_message && msg == show_settings_message) {
            if (editor_modal) { if (editor) SetForegroundWindow(GetLastActivePopup(editor)); }
            else if (HWND modal = focus_ui::current_modal()) { SetForegroundWindow(modal); }
            else if (tray_interaction) { show_settings_pending = true; EndMenu(); }
            else editor_ui::show();
            return 0;
        }
        if (taskbar_created && msg == taskbar_created) {
            icon_registered = Shell_NotifyIconW(NIM_ADD, &icon) != FALSE;
            if (!icon_registered) icon_registered = Shell_NotifyIconW(NIM_MODIFY, &icon) != FALSE;
            if (icon_registered) refresh_icon_safely();
            return 0;
        }
        if (msg == focus_changed_message) { g_last_focus_window = GetForegroundWindow(); evaluate_focus(); return 0; }
        if (msg == WM_TIMER && wp == maintenance_timer_id) {
            if (!icon_registered) {
                icon_registered = Shell_NotifyIconW(NIM_MODIFY, &icon) != FALSE;
                if (!icon_registered) icon_registered = Shell_NotifyIconW(NIM_ADD, &icon) != FALSE;
            }
            if (icon_registered) refresh_icon_safely();
            poll_focus();
            return 0;
        }
        if (msg == WM_POWERBROADCAST && wp == PBT_POWERSETTINGCHANGE && lp) {
            auto setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
            if (IsEqualGUID(setting->PowerSetting, ACTIVE_SCHEME_EVENT)) {
                refresh_icon_safely();
            }
            return TRUE;
        }
        if (msg == tray_message && (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU)) {
            if (editor_modal) { if (editor) SetForegroundWindow(GetLastActivePopup(editor)); return 0; }
            if (HWND modal = focus_ui::current_modal()) { SetForegroundWindow(modal); return 0; }
            if (tray_interaction) return 0;
            struct InteractionGuard { InteractionGuard() { tray_interaction = true; } ~InteractionGuard() { tray_interaction = false; } };
            { InteractionGuard guard; tray_menu(); }
            if (show_settings_pending && IsWindow(hwnd)) { show_settings_pending = false; editor_ui::show(); }
            return 0;
        }
        if (msg == WM_DESTROY) { KillTimer(hwnd, maintenance_timer_id); if (scheme_notification) UnregisterPowerSettingNotification(scheme_notification); Shell_NotifyIconW(NIM_DELETE, &icon); if (custom_icon) { DestroyIcon(custom_icon); custom_icon = nullptr; } if (editor) DestroyWindow(editor); PostQuitMessage(0); return 0; }
    } catch (const std::exception& ex) { report(hwnd, ex); }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
}
int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int) {
    instance = hinst;
    try { i18n::initialize(); } catch (const std::exception& ex) { report(nullptr, ex); }
    show_settings_message = RegisterWindowMessageW(L"PWSwitch.ShowSettings");
    if (!show_settings_message) { MessageBoxW(nullptr, i18n::text(L"Не удалось подготовить запуск PWSwitch."), L"PWSwitch", MB_OK | MB_ICONERROR); return 1; }
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\PWSwitch.SingleInstance");
    if (!mutex) { MessageBoxW(nullptr, i18n::text(L"Не удалось проверить, запущен ли PWSwitch."), L"PWSwitch", MB_OK | MB_ICONERROR); return 1; }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = nullptr;
        for (int attempt = 0; attempt < 40 && !existing; ++attempt) {
            existing = FindWindowW(L"PWSwitchMain", nullptr);
            if (!existing) Sleep(50);
        }
        bool sent = existing && PostMessageW(existing, show_settings_message, 0, 0);
        CloseHandle(mutex);
        if (!sent) { MessageBoxW(nullptr, i18n::text(L"PWSwitch уже запущен, но открыть его окно не удалось."), L"PWSwitch", MB_OK | MB_ICONWARNING); return 1; }
        return 0;
    }
    ui_font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    focus_ui::init(instance, ui_font);
    WNDCLASSW wc{}; wc.hInstance = instance; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpfnWndProc = main_proc; wc.lpszClassName = L"PWSwitchMain"; RegisterClassW(&wc);
    wc.lpfnWndProc = editor_ui::proc; wc.lpszClassName = L"PWSwitchEditor"; RegisterClassW(&wc);
    wc.lpfnWndProc = editor_ui::prompt_proc; wc.lpszClassName = L"PWSwitchPrompt"; RegisterClassW(&wc);
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    main_window = CreateWindowW(L"PWSwitchMain", L"PWSwitch", 0, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!main_window) { CloseHandle(mutex); return 1; }
    icon.cbSize = sizeof(icon); icon.hWnd = main_window; icon.uID = 1; icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    custom_icon = icon_art::make_icon(icon_style::style(icon_style::Level::unknown));
    icon.uCallbackMessage = tray_message; icon.hIcon = custom_icon ? custom_icon : LoadIconW(nullptr, IDI_APPLICATION); wcscpy_s(icon.szTip, i18n::text(L"PWSwitch — схемы питания"));
    if (!Shell_NotifyIconW(NIM_ADD, &icon)) { MessageBoxW(nullptr, i18n::text(L"Не удалось создать значок в трее."), L"PWSwitch", MB_OK | MB_ICONERROR); DestroyWindow(main_window); CloseHandle(mutex); return 1; }
    icon_registered = true;
    refresh_icon_safely();
    scheme_notification = RegisterPowerSettingNotification(main_window, &ACTIVE_SCHEME_EVENT, DEVICE_NOTIFY_WINDOW_HANDLE);
    // Load auto-switch rules and arm the foreground-window hook.
    try { g_focus_rules = focus_rules::load(); } catch (const std::exception&) { g_focus_rules = {}; }
    HWINEVENTHOOK focus_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        &focus_event_proc, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (focus_hook && g_focus_rules.enabled) evaluate_focus();
    UINT_PTR timer = SetTimer(main_window, maintenance_timer_id, maintenance_timer_interval_ms, nullptr);
    if (!scheme_notification && !timer) MessageBoxW(nullptr, i18n::text(L"Windows не разрешила отслеживать смену схемы. Значок обновится при переключении схемы через приложение."), L"PWSwitch", MB_OK | MB_ICONWARNING);
    else if (!timer) MessageBoxW(nullptr, i18n::text(L"Не удалось включить резервное обновление значка. Если он пропадёт после перезапуска проводника, перезапустите PWSwitch."), L"PWSwitch", MB_OK | MB_ICONWARNING);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool open_settings = false, open_rules = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--settings") open_settings = true;
            else if (arg == L"--rules") open_rules = true;
        }
        LocalFree(argv);
    }
    if (open_settings) {
        try { editor_ui::show(); } catch (const std::exception& ex) { report(main_window, ex); }
    }
    if (open_rules) {
        try {
            if (focus_ui::show_rules(main_window, localized_plans(power::schemes()))) {
                g_focus_rules = focus_rules::load();
                g_last_focus_window = GetForegroundWindow();
                evaluate_focus();
            }
        } catch (const std::exception& ex) { report(main_window, ex); }
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (editor && IsDialogMessageW(editor, &msg)) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB) editor_ui::reveal_focus(editor);
            continue;
        }
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    CloseHandle(mutex); return 0;
}
