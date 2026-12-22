// Advanced-settings window (PWSwitchEditor) and its minutes prompt.
// Split out of main.cpp; see docs/alert-fixes-plan.md (step 8).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "editor.h"
#include "app.h"
#include "power.h"
#include "i18n.h"
#include "labels.h"
#include "undo.h"
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace editor_ui {

// Editor window controls (moved from main.cpp).
HWND scheme_box, scheme_label, refresh_button, setting_list, hidden_box, description, ac_label, dc_label, ac_input, dc_input, ac_apply, dc_apply;
std::vector<power::Item> editor_plans;

constexpr UINT commit_scheme_message = WM_APP + 2;
constexpr int ID_SCHEME = 100, ID_LIST = 101, ID_HIDDEN = 102, ID_AC = 103, ID_DC = 104,
    ID_APPLY_AC = 105, ID_APPLY_DC = 106, ID_REFRESH = 107;
// Default size of the advanced-settings window.
constexpr long editor_default_width = 790, editor_default_height = 540;
std::vector<power::Setting> editor_settings;
struct NamedSetting { std::wstring group; power::Setting setting; };
std::vector<NamedSetting> cached_settings;
GUID editor_scheme{};
DWORD displayed_ac = 0, displayed_dc = 0;
bool current_readable = false;
bool unreadable_ac_draft = false, unreadable_dc_draft = false;
bool scheme_dropdown_open = false, scheme_selection_deferred = false, scheme_dropdown_canceled = false;
int last_setting_row = -1, last_scheme_index = -1;
bool last_hidden = false;
std::wstring baseline_ac, baseline_dc;
LRESULT baseline_ac_selection = CB_ERR, baseline_dc_selection = CB_ERR;
int scroll_x = 0, scroll_y = 0;
struct EditorModalGuard {
    bool previous;
    EditorModalGuard() : previous(editor_modal) { editor_modal = true; }
    ~EditorModalGuard() { editor_modal = previous; }
};
int editor_message(HWND owner, const std::wstring& text, UINT flags) {
    EditorModalGuard guard;
    return MessageBoxW(owner, text.c_str(), L"PWSwitch", flags);
}
HWND control(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0, DWORD ex = 0) {
    HWND result = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    SendMessageW(result, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font), TRUE);
    return result;
}
std::wstring window_text(HWND window) {
    int n = GetWindowTextLengthW(window);
    std::vector<wchar_t> buffer(static_cast<size_t>(n) + 1);
    GetWindowTextW(window, buffer.data(), n + 1);
    return buffer.data();
}
bool parse_number(const std::wstring& text, DWORD& value) {
    if (text.empty() || text[0] == L'-' || text[0] == L'+') return false;
    unsigned long long number = 0;
    for (wchar_t c : text) {
        if (c < L'0' || c > L'9') return false;
        number = number * 10 + static_cast<unsigned>(c - L'0');
        if (number > MAXDWORD) return false;
    }
    value = static_cast<DWORD>(number); return true;
}
struct Prompt { HWND edit; std::wstring initial; bool accepted = false; DWORD value = 0; };
LRESULT CALLBACK prompt_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto p = reinterpret_cast<Prompt*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        p = reinterpret_cast<Prompt*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
    }
    if (msg == WM_CREATE) {
        control(hwnd, L"STATIC", i18n::text(L"Время в минутах (0 — никогда):"), 0, 18, 15, 270, 24);
        p->edit = control(hwnd, L"EDIT", p->initial.c_str(), WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 18, 43, 270, 26, 11);
        control(hwnd, L"BUTTON", i18n::text(L"Применить"), BS_DEFPUSHBUTTON | WS_TABSTOP, 99, 82, 90, 30, IDOK);
        control(hwnd, L"BUTTON", i18n::text(L"Отмена"), WS_TABSTOP, 198, 82, 90, 30, IDCANCEL);
        SetFocus(p->edit); SendMessageW(p->edit, EM_SETSEL, 0, -1); return 0;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        DWORD minutes;
        if (!parse_number(window_text(p->edit), minutes) || minutes > MAXDWORD / 60) {
            MessageBoxW(hwnd, i18n::text(L"Введите целое число минут от 0 до 71582788."), L"PWSwitch", MB_OK | MB_ICONWARNING); return 0;
        }
        p->accepted = true; p->value = minutes * 60; DestroyWindow(hwnd); return 0;
    }
    if ((msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) || msg == WM_CLOSE) { DestroyWindow(hwnd); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
// Center a top-level window on the work area. The PWSwitch main window is a
// hidden zero-size window at (0,0), so centering over it would place dialogs in
// the corner of the screen.
void center_window_on_work_area(HWND window) {
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return;
    int width = rect.right - rect.left, height = rect.bottom - rect.top;
    int x = area.left + ((area.right - area.left) - width) / 2;
    int y = area.top + ((area.bottom - area.top) - height) / 2;
    SetWindowPos(window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool ask_minutes(DWORD& result, bool has_current, DWORD current_seconds) {
    Prompt p;
    if (has_current && current_seconds % 60 == 0) p.initial = std::to_wstring(current_seconds / 60);
    HWND dialog = CreateWindowExW(WS_EX_DLGMODALFRAME, L"PWSwitchPrompt", i18n::text(L"Своё время"), WS_CAPTION | WS_SYSMENU | WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, 324, 160, main_window, nullptr, instance, &p);
    if (!dialog) return false;
    center_window_on_work_area(dialog);
    EnableWindow(main_window, FALSE); ShowWindow(dialog, SW_SHOW);
    MSG msg;
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    EnableWindow(main_window, TRUE); SetForegroundWindow(main_window);
    result = p.value; return p.accepted;
}
void update_inputs();
std::vector<NamedSetting> fetch_settings(const GUID& scheme) {
    std::vector<NamedSetting> fresh;
    for (const auto& group : power::groups(scheme))
        for (auto& setting : power::settings(scheme, group.id)) fresh.push_back({group.name, std::move(setting)});
    bool exists = false;
    for (const auto& plan : power::schemes()) if (IsEqualGUID(plan.id, scheme)) { exists = true; break; }
    if (!exists) throw std::runtime_error("Выбранная схема больше недоступна. Обновите список схем.");
    return fresh;
}
void load_settings(bool reload = true) {
    if (reload) cached_settings = fetch_settings(editor_scheme);
    current_readable = false;
    EnableWindow(ac_apply, FALSE); EnableWindow(dc_apply, FALSE);
    editor_settings.clear();
    SendMessageW(setting_list, LB_RESETCONTENT, 0, 0);
    bool show_hidden = SendMessageW(hidden_box, BM_GETCHECK, 0, 0) == BST_CHECKED;
    int horizontal_extent = 0;
    HDC dc = GetDC(setting_list);
    HGDIOBJ old_font = dc ? SelectObject(dc, ui_font) : nullptr;
    for (const auto& item : cached_settings) {
            const auto& setting = item.setting;
            if (setting.hidden && !show_hidden) continue;
            std::wstring label = item.group + L"  ›  " + setting.name;
            if (setting.hidden) label = L"◆ " + label;
            if (dc) { SIZE size{}; if (GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &size)) horizontal_extent = std::max(horizontal_extent, static_cast<int>(size.cx) + 12); }
            int row = static_cast<int>(SendMessageW(setting_list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str())));
            if (row >= 0) {
                SendMessageW(setting_list, LB_SETITEMDATA, row, static_cast<LPARAM>(editor_settings.size()));
                editor_settings.push_back(setting);
            }
    }
    if (dc) { SelectObject(dc, old_font); ReleaseDC(setting_list, dc); }
    SendMessageW(setting_list, LB_SETHORIZONTALEXTENT, horizontal_extent, 0);
    if (!editor_settings.empty()) SendMessageW(setting_list, LB_SETCURSEL, 0, 0);
    update_inputs();
}
void populate_scheme_box(const std::vector<std::wstring>& names, int selected) {
    auto fail = [&]() {
        SendMessageW(scheme_box, CB_RESETCONTENT, 0, 0);
        EnableWindow(scheme_box, FALSE); EnableWindow(setting_list, FALSE); EnableWindow(hidden_box, FALSE);
        current_readable = false;
        EnableWindow(ac_apply, FALSE); EnableWindow(dc_apply, FALSE);
        throw std::runtime_error("Не удалось заполнить список схем. Обновите окно настроек.");
    };
    SendMessageW(scheme_box, CB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < names.size(); ++i)
        if (SendMessageW(scheme_box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(names[i].c_str())) != static_cast<LRESULT>(i)) fail();
    if (SendMessageW(scheme_box, CB_SETCURSEL, selected, 0) != selected) fail();
    EnableWindow(scheme_box, TRUE); EnableWindow(setting_list, TRUE); EnableWindow(hidden_box, TRUE);
}
void load_schemes() {
    GUID previous = editor_scheme;
    bool had_previous = !IsEqualGUID(previous, GUID{});
    auto fresh_plans = power::schemes();
    GUID active = power::active_scheme();
    int selected = -1;
    for (size_t i = 0; i < fresh_plans.size(); ++i) {
        const auto& plan = fresh_plans[i];
        if (IsEqualGUID(plan.id, had_previous ? previous : active)) selected = static_cast<int>(i);
    }
    if (selected < 0) for (size_t i = 0; i < fresh_plans.size(); ++i) if (IsEqualGUID(fresh_plans[i].id, active)) selected = static_cast<int>(i);
    if (selected < 0) throw std::runtime_error("Active scheme is not available");
    GUID selected_scheme = fresh_plans[selected].id;
    auto fresh_settings = fetch_settings(selected_scheme);
    editor_plans = std::move(fresh_plans);
    editor_scheme = selected_scheme;
    cached_settings = std::move(fresh_settings);
    auto plan_labels = labels::all(localized_plans(editor_plans), false);
    populate_scheme_box(plan_labels, selected);
    last_scheme_index = selected;
    load_settings(false);
}
const power::Setting* selected_setting() {
    LRESULT item = SendMessageW(setting_list, LB_GETCURSEL, 0, 0);
    if (item == LB_ERR) return nullptr;
    LRESULT index = SendMessageW(setting_list, LB_GETITEMDATA, item, 0);
    if (index < 0 || static_cast<size_t>(index) >= editor_settings.size()) return nullptr;
    return &editor_settings[static_cast<size_t>(index)];
}
struct InputListError : std::runtime_error { using std::runtime_error::runtime_error; };
void fill_input(HWND input, const power::Setting& setting, DWORD value) {
    SendMessageW(input, CB_RESETCONTENT, 0, 0);
    if (!setting.options.empty()) {
        int selected = -1;
        for (size_t i = 0; i < setting.options.size(); ++i) {
            const auto& opt = setting.options[i];
            LRESULT row = SendMessageW(input, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(opt.name.c_str()));
            if (row != static_cast<LRESULT>(i))
                throw InputListError("Не удалось заполнить список значений. Изменение параметра недоступно; попробуйте обновить список.");
            if (opt.value == value) selected = static_cast<int>(i);
        }
        if (selected >= 0) SendMessageW(input, CB_SETCURSEL, selected, 0);
        else SetWindowTextW(input, (i18n::text(L"Текущее: ") + std::to_wstring(value)).c_str());
    } else SetWindowTextW(input, std::to_wstring(value).c_str());
}
void update_inputs() {
    current_readable = false;
    unreadable_ac_draft = unreadable_dc_draft = false;
    const auto* setting = selected_setting();
    last_setting_row = static_cast<int>(SendMessageW(setting_list, LB_GETCURSEL, 0, 0));
    baseline_ac.clear(); baseline_dc.clear();
    baseline_ac_selection = baseline_dc_selection = CB_ERR;
    SetWindowTextW(description, L"");
    SetWindowTextW(ac_input, L""); SetWindowTextW(dc_input, L"");
    if (!setting) { EnableWindow(ac_apply, FALSE); EnableWindow(dc_apply, FALSE); return; }
    std::wstring info = setting->description;
    if (setting->hidden) info = i18n::text(L"◆ Windows обычно не показывает этот параметр.\r\n") + info;
    if (setting->range) {
        info += i18n::text(L"\r\nДиапазон: ") + std::to_wstring(setting->minimum) + L"–" + std::to_wstring(setting->maximum);
        if (setting->increment) info += i18n::text(L", шаг: ") + std::to_wstring(setting->increment);
        info += L" " + setting->units;
    }
    SetWindowTextW(description, info.c_str());
    try {
        displayed_ac = power::read_value(editor_scheme, setting->group, setting->id, true);
        displayed_dc = power::read_value(editor_scheme, setting->group, setting->id, false);
        fill_input(ac_input, *setting, displayed_ac); fill_input(dc_input, *setting, displayed_dc);
        baseline_ac = window_text(ac_input); baseline_dc = window_text(dc_input);
        baseline_ac_selection = SendMessageW(ac_input, CB_GETCURSEL, 0, 0);
        baseline_dc_selection = SendMessageW(dc_input, CB_GETCURSEL, 0, 0);
        current_readable = true;
    } catch (const InputListError& ex) { SetWindowTextW(description, (info + L"\r\n" + exception_text(ex)).c_str()); }
      catch (const std::exception& ex) { SetWindowTextW(description, (info + i18n::text(L"\r\nНе удалось прочитать значения: ") + exception_text(ex)).c_str()); }
    bool named_option = std::any_of(setting->options.begin(), setting->options.end(), [](const power::Option& option) { return option.named; });
    bool editable = current_readable && (named_option || (setting->range && setting->increment != 0));
    EnableWindow(ac_apply, editable); EnableWindow(dc_apply, editable);
}
bool has_pending() {
    return unreadable_ac_draft || unreadable_dc_draft || window_text(ac_input) != baseline_ac || window_text(dc_input) != baseline_dc ||
        SendMessageW(ac_input, CB_GETCURSEL, 0, 0) != baseline_ac_selection ||
        SendMessageW(dc_input, CB_GETCURSEL, 0, 0) != baseline_dc_selection;
}
bool discard_pending(HWND owner) {
    if (!has_pending()) return true;
    return editor_message(owner, i18n::text(L"Есть неприменённые изменения. Отбросить их?"),
        MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES;
}
struct EditorDraft {
    bool ac = false, dirty = false;
    DWORD displayed = 0;
    LRESULT selection = CB_ERR, baseline_selection = CB_ERR;
    std::wstring text, baseline;
};
EditorDraft capture_draft(bool ac) {
    HWND input = ac ? ac_input : dc_input;
    EditorDraft draft{}; draft.ac = ac;
    draft.text = window_text(input);
    draft.baseline = ac ? baseline_ac : baseline_dc;
    draft.displayed = ac ? displayed_ac : displayed_dc;
    draft.selection = SendMessageW(input, CB_GETCURSEL, 0, 0);
    draft.baseline_selection = ac ? baseline_ac_selection : baseline_dc_selection;
    draft.dirty = draft.text != draft.baseline || draft.selection != draft.baseline_selection;
    return draft;
}
void restore_draft(const EditorDraft& draft, bool preserve_baseline) {
    if (!draft.dirty) return;
    HWND input = draft.ac ? ac_input : dc_input;
    if (draft.selection >= 0) SendMessageW(input, CB_SETCURSEL, draft.selection, 0);
    else SetWindowTextW(input, draft.text.c_str());
    if (!current_readable) {
        if (draft.ac) unreadable_ac_draft = true; else unreadable_dc_draft = true;
    }
    if (preserve_baseline || !current_readable) {
        if (draft.ac) { baseline_ac = draft.baseline; baseline_ac_selection = draft.baseline_selection; displayed_ac = draft.displayed; }
        else { baseline_dc = draft.baseline; baseline_dc_selection = draft.baseline_selection; displayed_dc = draft.displayed; }
    }
}
bool input_value(HWND input, const power::Setting& setting, DWORD& value) {
    if (!setting.options.empty()) {
        LRESULT index = SendMessageW(input, CB_GETCURSEL, 0, 0);
        if (index < 0 || static_cast<size_t>(index) >= setting.options.size() || !setting.options[static_cast<size_t>(index)].named) return false;
        value = setting.options[static_cast<size_t>(index)].value; return true;
    }
    if (!setting.range || !parse_number(window_text(input), value)) return false;
    return value >= setting.minimum && value <= setting.maximum && setting.increment && (value - setting.minimum) % setting.increment == 0;
}
void apply_editor(bool ac) {
    const auto* setting = selected_setting(); if (!setting || !current_readable) return;
    DWORD value;
    if (!input_value(ac ? ac_input : dc_input, *setting, value)) {
        editor_message(editor, i18n::text(L"Выберите вариант с доступным названием или введите число в указанном диапазоне с указанным шагом."), MB_OK | MB_ICONWARNING); return;
    }
    DWORD now = power::read_value(editor_scheme, setting->group, setting->id, ac);
    if (now != (ac ? displayed_ac : displayed_dc)) {
        auto ac_draft = capture_draft(true), dc_draft = capture_draft(false);
        if (ac) ac_draft.dirty = true; else dc_draft.dirty = true;
        std::wstring current = std::to_wstring(now);
        for (const auto& option : setting->options) if (option.value == now) { current = option.name; break; }
        if (setting->options.empty() && !setting->units.empty()) current += L" " + setting->units;
        update_inputs();
        restore_draft(ac_draft, !ac); restore_draft(dc_draft, ac);
        std::wstring message = i18n::text(L"Значение изменилось вне приложения. Текущее значение: ") + current +
            i18n::text(L".\r\nЧерновики сохранены. Проверьте значение и при необходимости нажмите «Применить» ещё раз.");
        editor_message(editor, message, MB_OK | MB_ICONWARNING);
        return;
    }
    if (now == value) {
        if (ac) { baseline_ac = window_text(ac_input); baseline_ac_selection = SendMessageW(ac_input, CB_GETCURSEL, 0, 0); }
        else { baseline_dc = window_text(dc_input); baseline_dc_selection = SendMessageW(dc_input, CB_GETCURSEL, 0, 0); }
        return;
    }
    auto other_draft = capture_draft(!ac);
    power::write_value(editor_scheme, setting->group, setting->id, ac, value);
    undo::ValueChange change{}; change.scheme = editor_scheme; change.group = setting->group; change.setting = setting->id;
    change.ac = ac; change.dc = !ac;
    if (ac) { change.before_ac = now; change.after_ac = value; }
    else { change.before_dc = now; change.after_dc = value; }
    std::wstring group_name;
    for (const auto& item : cached_settings) if (IsEqualGUID(item.setting.group, setting->group) && IsEqualGUID(item.setting.id, setting->id)) { group_name = item.group; break; }
    std::wstring action_label = std::wstring(ac ? i18n::text(L"сеть · ") : i18n::text(L"батарея · ")) + labels::scheme(localized_plans(editor_plans), editor_scheme, true) + L" · " + group_name + L" › " + setting->name;
    undo_history.record_value(change, action_label);
    undo_caption_state = {ac ? UndoCaption::Kind::ac : UndoCaption::Kind::dc, editor_plans, editor_scheme, {}, L" · " + group_name + L" › " + setting->name};
    std::wstring apply_error;
    try { apply_if_active(editor_scheme); }
    catch (const std::exception& ex) { apply_error = exception_text(ex); }
    update_inputs();
    restore_draft(other_draft, true);
    if (!apply_error.empty()) {
        std::wstring message = i18n::text(L"Значение записано, но применить схему не удалось. Данные обновлены.\r\n\r\n") + apply_error;
        editor_message(editor, message, MB_OK | MB_ICONWARNING);
    }
}
void update_scrollbars(HWND hwnd) {
    RECT client{}; GetClientRect(hwnd, &client);
    int old_x = scroll_x, old_y = scroll_y;
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS};
    info.nMin = 0; info.nMax = 769; info.nPage = static_cast<UINT>(std::max(0L, client.right)); info.nPos = scroll_x;
    SetScrollInfo(hwnd, SB_HORZ, &info, TRUE); info.fMask = SIF_POS; GetScrollInfo(hwnd, SB_HORZ, &info); scroll_x = info.nPos;
    info = {sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS};
    info.nMin = 0; info.nMax = 494; info.nPage = static_cast<UINT>(std::max(0L, client.bottom)); info.nPos = scroll_y;
    SetScrollInfo(hwnd, SB_VERT, &info, TRUE); info.fMask = SIF_POS; GetScrollInfo(hwnd, SB_VERT, &info); scroll_y = info.nPos;
    if (old_x != scroll_x || old_y != scroll_y) ScrollWindowEx(hwnd, old_x - scroll_x, old_y - scroll_y, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE);
}
void scroll_editor(HWND hwnd, int bar, int action) {
    SCROLLINFO info{sizeof(info), SIF_ALL};
    if (!GetScrollInfo(hwnd, bar, &info)) return;
    int previous = info.nPos;
    switch (action) {
    case SB_LINEUP: info.nPos -= 30; break;
    case SB_LINEDOWN: info.nPos += 30; break;
    case SB_PAGEUP: info.nPos -= static_cast<int>(info.nPage); break;
    case SB_PAGEDOWN: info.nPos += static_cast<int>(info.nPage); break;
    case SB_THUMBTRACK: case SB_THUMBPOSITION: info.nPos = info.nTrackPos; break;
    case SB_TOP: info.nPos = info.nMin; break;
    case SB_BOTTOM: info.nPos = info.nMax; break;
    default: return;
    }
    info.fMask = SIF_POS; SetScrollInfo(hwnd, bar, &info, TRUE); GetScrollInfo(hwnd, bar, &info);
    int delta = previous - info.nPos;
    if (bar == SB_HORZ) scroll_x = info.nPos; else scroll_y = info.nPos;
    ScrollWindowEx(hwnd, bar == SB_HORZ ? delta : 0, bar == SB_VERT ? delta : 0, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE);
}
void reveal_focus(HWND hwnd) {
    HWND focused = GetFocus();
    if (!focused || focused == hwnd) return;
    while (GetParent(focused) && GetParent(focused) != hwnd) focused = GetParent(focused);
    if (GetParent(focused) != hwnd) return;
    RECT bounds{}, client{};
    if (!GetWindowRect(focused, &bounds) || !GetClientRect(hwnd, &client)) return;
    MapWindowPoints(HWND_DESKTOP, hwnd, reinterpret_cast<POINT*>(&bounds), 2);
    auto offset = [](int start, int end, int size) {
        if (start < 0) return start;
        if (end > size && end - start <= size) return end - size;
        return 0;
    };
    int old_x = scroll_x, old_y = scroll_y;
    SCROLLINFO info{sizeof(info), SIF_POS};
    info.nPos = scroll_x + offset(bounds.left, bounds.right, client.right);
    SetScrollInfo(hwnd, SB_HORZ, &info, TRUE); GetScrollInfo(hwnd, SB_HORZ, &info); scroll_x = info.nPos;
    info.nPos = scroll_y + offset(bounds.top, bounds.bottom, client.bottom);
    SetScrollInfo(hwnd, SB_VERT, &info, TRUE); GetScrollInfo(hwnd, SB_VERT, &info); scroll_y = info.nPos;
    if (old_x != scroll_x || old_y != scroll_y)
        ScrollWindowEx(hwnd, old_x - scroll_x, old_y - scroll_y, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE);
}
void commit_scheme_selection(HWND hwnd) {
    LRESULT i = SendMessageW(scheme_box, CB_GETCURSEL, 0, 0);
    if (i < 0 || static_cast<size_t>(i) >= editor_plans.size() || i == last_scheme_index) return;
    if (!discard_pending(hwnd)) { SendMessageW(scheme_box, CB_SETCURSEL, last_scheme_index, 0); return; }
    try {
        GUID next = editor_plans[static_cast<size_t>(i)].id;
        auto fresh = fetch_settings(next);
        editor_scheme = next; cached_settings = std::move(fresh); last_scheme_index = static_cast<int>(i);
        load_settings(false);
    } catch (...) { SendMessageW(scheme_box, CB_SETCURSEL, last_scheme_index, 0); throw; }
}
LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    try {
        if (msg == WM_CREATE) {
            scroll_x = scroll_y = 0;
            last_setting_row = last_scheme_index = -1; last_hidden = false;
            scheme_dropdown_open = scheme_selection_deferred = scheme_dropdown_canceled = false;
            scheme_label = control(hwnd, L"STATIC", i18n::text(L"Схема питания:"), 0, 14, 17, 120, 22);
            scheme_box = control(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 132, 12, 520, 350, ID_SCHEME);
            refresh_button = control(hwnd, L"BUTTON", i18n::text(L"Обновить"), WS_TABSTOP, 662, 11, 95, 28, ID_REFRESH);
            hidden_box = control(hwnd, L"BUTTON", i18n::text(L"Показывать скрытые параметры Windows  (◆ — скрыт Windows)"), BS_AUTOCHECKBOX | WS_TABSTOP, 14, 48, 600, 25, ID_HIDDEN);
            setting_list = control(hwnd, L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP, 14, 80, 743, 240, ID_LIST, WS_EX_CLIENTEDGE);
            description = control(hwnd, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP, 14, 330, 743, 80, 0, WS_EX_CLIENTEDGE);
            ac_label = control(hwnd, L"STATIC", i18n::text(L"От сети:"), 0, 14, 423, 100, 24);
            ac_input = control(hwnd, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 118, 419, 480, 300, ID_AC);
            ac_apply = control(hwnd, L"BUTTON", i18n::text(L"Применить"), WS_TABSTOP, 611, 418, 146, 28, ID_APPLY_AC);
            dc_label = control(hwnd, L"STATIC", i18n::text(L"От батареи:"), 0, 14, 459, 100, 24);
            dc_input = control(hwnd, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 118, 455, 480, 300, ID_DC);
            dc_apply = control(hwnd, L"BUTTON", i18n::text(L"Применить"), WS_TABSTOP, 611, 454, 146, 28, ID_APPLY_DC);
            load_schemes(); update_scrollbars(hwnd); return 0;
        }
        if (msg == WM_SIZE) { update_scrollbars(hwnd); return 0; }
        if (msg == commit_scheme_message) {
            if (scheme_selection_deferred) {
                scheme_selection_deferred = false;
                if (scheme_dropdown_canceled || editor_modal) SendMessageW(scheme_box, CB_SETCURSEL, last_scheme_index, 0);
                else commit_scheme_selection(hwnd);
                scheme_dropdown_canceled = false;
            }
            return 0;
        }
        if (msg == WM_HSCROLL || msg == WM_VSCROLL) {
            if (!lp) scroll_editor(hwnd, msg == WM_HSCROLL ? SB_HORZ : SB_VERT, LOWORD(wp));
            return 0;
        }
        if (msg == WM_COMMAND) {
            switch (LOWORD(wp)) {
            case ID_SCHEME: {
                UINT notification = HIWORD(wp);
                if (notification == CBN_DROPDOWN) { scheme_dropdown_open = true; scheme_dropdown_canceled = false; }
                else if (notification == CBN_SELENDCANCEL && scheme_dropdown_open) scheme_dropdown_canceled = true;
                else if (notification == CBN_CLOSEUP && scheme_dropdown_open) {
                    scheme_dropdown_open = false; scheme_selection_deferred = true;
                    PostMessageW(hwnd, commit_scheme_message, 0, 0);
                } else if (notification == CBN_SELCHANGE && !scheme_dropdown_open && !scheme_selection_deferred) commit_scheme_selection(hwnd);
                return 0;
            }
            case ID_LIST:
                if (HIWORD(wp) == LBN_SELCHANGE) {
                    int next = static_cast<int>(SendMessageW(setting_list, LB_GETCURSEL, 0, 0));
                    if (next == last_setting_row) return 0;
                    if (!discard_pending(hwnd)) { SendMessageW(setting_list, LB_SETCURSEL, last_setting_row, 0); return 0; }
                    update_inputs();
                }
                return 0;
            case ID_HIDDEN: {
                bool next = SendMessageW(hidden_box, BM_GETCHECK, 0, 0) == BST_CHECKED;
                if (next == last_hidden) return 0;
                if (!discard_pending(hwnd)) { SendMessageW(hidden_box, BM_SETCHECK, last_hidden ? BST_CHECKED : BST_UNCHECKED, 0); return 0; }
                last_hidden = next; load_settings(false); return 0;
            }
            case ID_REFRESH: if (discard_pending(hwnd)) load_schemes(); return 0;
            case ID_APPLY_AC: apply_editor(true); return 0;
            case ID_APPLY_DC: apply_editor(false); return 0;
            case IDCANCEL: SendMessageW(hwnd, WM_CLOSE, 0, 0); return 0;
            }
        }
        if (msg == WM_CLOSE) { if (discard_pending(hwnd)) DestroyWindow(hwnd); return 0; }
        if (msg == WM_DESTROY) { editor = nullptr; return 0; }
    } catch (const std::exception& ex) { editor_message(hwnd, exception_text(ex), MB_OK | MB_ICONERROR); }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
void show() {
    if (editor && IsWindow(editor)) { ShowWindow(editor, SW_RESTORE); SetForegroundWindow(editor); return; }
    editor_scheme = GUID{};
    RECT area{}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int width = std::min(editor_default_width, area.right - area.left), height = std::min(editor_default_height, area.bottom - area.top);
    editor = CreateWindowExW(0, L"PWSwitchEditor", i18n::text(L"PWSwitch — расширенные настройки"), WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_VSCROLL | WS_HSCROLL,
        CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr, instance, nullptr);
    if (!editor) throw std::system_error(static_cast<int>(GetLastError()), std::system_category());
    ShowWindow(editor, SW_SHOW); UpdateWindow(editor);
}
void refresh_language() {
    if (!editor || !IsWindow(editor)) return;
    const auto* selected = selected_setting();
    GUID group{}, setting{};
    bool had_selection = selected != nullptr;
    if (selected) { group = selected->group; setting = selected->id; }
    SetWindowTextW(editor, i18n::text(L"PWSwitch — расширенные настройки"));
    SetWindowTextW(scheme_label, i18n::text(L"Схема питания:"));
    SetWindowTextW(refresh_button, i18n::text(L"Обновить"));
    SetWindowTextW(hidden_box, i18n::text(L"Показывать скрытые параметры Windows  (◆ — скрыт Windows)"));
    SetWindowTextW(ac_label, i18n::text(L"От сети:"));
    SetWindowTextW(dc_label, i18n::text(L"От батареи:"));
    SetWindowTextW(ac_apply, i18n::text(L"Применить"));
    SetWindowTextW(dc_apply, i18n::text(L"Применить"));
    try {
        auto plan_labels = labels::all(localized_plans(editor_plans), false);
        populate_scheme_box(plan_labels, last_scheme_index);
        auto fresh = fetch_settings(editor_scheme);
        cached_settings = std::move(fresh);
        load_settings(false);
        if (had_selection) {
            for (size_t i = 0; i < editor_settings.size(); ++i) {
                if (!IsEqualGUID(editor_settings[i].group, group) || !IsEqualGUID(editor_settings[i].id, setting)) continue;
                for (LRESULT row = 0, count = SendMessageW(setting_list, LB_GETCOUNT, 0, 0); row < count; ++row) {
                    if (SendMessageW(setting_list, LB_GETITEMDATA, row, 0) != static_cast<LRESULT>(i)) continue;
                    SendMessageW(setting_list, LB_SETCURSEL, row, 0); update_inputs(); break;
                }
                break;
            }
        }
    } catch (const std::exception& ex) {
        if (IsWindowEnabled(scheme_box)) update_inputs();
        editor_message(editor, exception_text(ex), MB_OK | MB_ICONERROR);
    }
}

} // namespace editor_ui
