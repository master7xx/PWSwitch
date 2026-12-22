#pragma once
// Advanced-settings window (PWSwitchEditor) and its minutes prompt.
// Split out of main.cpp; see docs/alert-fixes-plan.md (step 8).
#include <windows.h>

namespace editor_ui {
// Window procedures (registered by wWinMain).
LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK prompt_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
// Create and show the settings window; throws on failure.
void show();
// Re-apply localized texts after a language change.
void refresh_language();
// Ask about unapplied edits; true when the caller may proceed.
bool discard_pending(HWND owner);
// True when the inputs hold values not yet applied.
bool has_pending();
// Refresh the AC/DC inputs and description for the selected setting.
void update_inputs();
// Scroll the editor so the focused child control is visible.
void reveal_focus(HWND parent);
// Minutes prompt used by the tray menu; true when the user accepted.
bool ask_minutes(DWORD& result, bool has_current, DWORD current_seconds);
}
