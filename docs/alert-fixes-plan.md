# Alert Fixes Plan — PWSwitch

**Date:** 2026-12-22
**Scope requested by user:** fix everything in `reportq4iq2.md` (red = High priority, yellow = Medium), plus anything else found.
**Hard constraint:** no behavior changes and no registry format changes, beyond the fixes themselves. Build must stay warning-free under the project's `/W4` flags. All tests must stay green.

**Status — COMPLETE (all 9 steps done & verified):** main app + `-Candidate` + all 13 console test suites build clean under `/W4` (0 warnings); every test executable passes. `main.cpp` split 1063 → 537 lines (new `editor.cpp` 529, `app.h`, `editor.h`); the three `#include`-based test apps still compile and `option_input_tests` passes. `/Wall` shows no new categories vs. the pre-split baseline. User-facing limitation documented in `docs/known-limitations.md`.

---

## 1. Analysis findings (what the "yellow/red alerts" actually are)

| Check | Result |
|---|---|
| `build.ps1` main app, `/W4 /O2 /MT /utf-8` | 0 warnings, 0 errors |
| All 10 test targets (`-Tests`, `-UndoTests`, …) | 0 warnings, 0 errors |
| Aggressive `/Wall /permissive-` pass over all 13 src files | only C4710/C4711/C4820/C4623/C5045 — inlining/padding noise MSVC disables by default; no real defects |
| All 10 test executables | pass |

Conclusion: there are no compiler "yellow/red alerts". The alerts to fix are the report's
High/Medium/Low items plus defects found during this review.

### Defects confirmed during review (beyond the report)

- `focus_rules.cpp` load(): fixed 2048-byte buffer silently skipped rules (`ERROR_MORE_DATA → continue`)
  even though save() writes up to `kMaxRuleBytes` (16 KiB). Rules between 2 KiB and 16 KiB were
  saved but never loaded back. **Fixed** (see step 2).
- `focus_ui.cpp` add_rule(): no cap check; with >256 rules, save() silently dropped the extras.
- `main.cpp` `evaluate_focus()`: swallows all exceptions silently — auto-switch can be broken with
  zero user feedback.
- `main.cpp`: magic numbers (790/540 editor size, 5000 ms timer, 900 menu plan cap, 256 rule cap).
- `autostart.cpp`: 260-char path limit is user-facing but undocumented outside the error message.

### Report items evaluated and intentionally NOT changed (conflict with "no behavior changes")

- **Retry logic with exponential backoff** (Medium #7): power writes are guarded by the
  transaction/conflict layer (`power_transaction.cpp`); blind retries could double-apply or
  violate conflict checks. Read paths already retry via the 5 s timer and WinEvent hook. Skipped.
- **Timer frequency reduction** (Low #9): the 5 s timer is the documented fallback for icon
  re-registration and focus polling; changing cadence changes responsiveness. Skipped.
- **Raw error-code wrapping** (Medium #8): `exception_text()` already renders `std::system_error`
  through `power::error_text()` (FormatMessage); the i18n alias table depends on the exact English
  strings thrown by `power.cpp`/`undo.cpp`/`power_transaction.cpp`. Rewording risks breaking
  translations. Skipped.
- **`menu_art.cpp` string-concat optimization** (Low #11): report claim does not match the code —
  lines 68–75 are a pixel loop, no string concatenation. Skipped as inaccurate.
- **O(n²) duplicate detection in `labels.cpp`** (Performance #2): plan count is 3–10 in practice;
  hash set would add complexity for no measurable gain. Skipped.
- **`const` correctness example in report** (Low #10): `i18n::current()` is a free function;
  `const` does not apply. No other real cases found. Skipped.
- **Stable i18n keys instead of localized strings** (High #2, third sub-item): scoped out of this
  pass. A full migration touches ~131 call sites + the catalog + 2 test files, and its failure
  mode is silent (a missed call site renders a raw ID in the UI). Step 6 delivers the functional
  parts (O(1) lookup, duplicated remapping logic removed) with zero call-site churn. Recommended
  as a separate dedicated pass with its own verification if still wanted.

---

## 2. Work steps

### Step 1 — Baseline (done)

- Built main app + all test targets: clean under `/W4`.
- Ran `/Wall /permissive-` pass: only inlining/padding noise.
- Ran all 10 test executables: all pass.

### Step 2 — focus_rules: no silent truncation + shared rule cap (done)

- `src/focus_rules.h`: added `constexpr size_t kMaxRules = 256;`.
- `src/focus_rules.cpp` load(): query stored size first (`RegQueryValueExW` with null buffer),
  then read into a `std::vector<wchar_t>` of the exact size; refuse values larger than
  `kMaxRuleBytes`; validate NUL termination. Rules up to 16 KiB now load; registry format unchanged.
- load()/save() loops use `kMaxRules` instead of literal 256.
- Verified: `build.ps1 -FocusRulesTests` clean, `focus_rules_tests.exe` passes.

### Step 3 — focus_ui: rule cap feedback (done)

- `src/focus_ui.cpp` `add_rule()`: refuse to add when `rules.size() >= focus_rules::kMaxRules`,
  show a warning popup.
- New i18n catalog entry (en/ru/es): "The maximum number of rules (256) has been reached." /
  "Достигнуто максимальное количество правил (256)." / "Se alcanzó el número máximo de reglas (256)."

### Step 4 — main.cpp: silent auto-switch errors → user feedback (done)

- `evaluate_focus()`: count consecutive failures; after 3 consecutive failures show a one-time
  tray balloon tip (NIF_INFO) with the error text; reset the counter on success. No modal spam,
  no behavior change while auto-switch is disabled or working.

### Step 5 — main.cpp: named constants (done)

- Extract: editor default size (790×540), timer interval (5000 ms), tray menu plan cap (900).
  Rule cap already centralized in step 2.

### Step 6 — i18n: O(1) lookup + catalog-owned aliases (done)

- Replace the linear catalog scan in `text()` with a lazily built `std::unordered_map`.
- Move the 5 hard-coded English→Russian remappings out of the `text()` if-chain into an alias
  table next to the catalog; look up aliases through the same map. Behavior identical:
  unknown keys still return the key unchanged.
- `i18n.h`/`i18n.cpp` only; no call-site changes.

### Step 7 — autostart: document the path limit (done)

- Comment in `src/autostart.cpp` `make_entry()` explaining the Windows Run-key 260-char limit.
- Short "Known limitations" note in `docs/` (English only; README.ru/es untouched to avoid parity churn).

### Step 8 — main.cpp split (done, largest item)

Constraint discovered: `tests/option_input_tests.cpp`, `tests/range_metadata_app.cpp` and
`tests/language_ui_app.cpp` `#include "../src/main.cpp"` directly and reach into its internals
(`input_value`, `editor_settings`, `setting_list`, `update_inputs`, `apply_editor`,
`select_language`, `tray_menu`, `undo_caption_state`, `UndoCaption`, `undo_caption_text`).
The split must keep those includes compilable.

Plan:

- `src/app.h` (new): shared declarations — `extern` globals (`instance`, `main_window`, `editor`,
  `ui_font`, `undo_history`, `undo_caption_state`), `UndoCaption` struct, prototypes for helpers
  shared between modules (`exception_text`, `localized_plans`, `apply_if_active`, `seconds_text`).
- `src/editor.h` + `src/editor.cpp` (new): the whole advanced-settings window (controls,
  `editor_proc`, `show_editor`, `refresh_editor_language`, `load_schemes`, `load_settings`,
  `update_inputs`, `apply_editor`, draft/scroll/commit helpers, prompt dialog `ask_minutes`).
  Editor-internal helpers (`control`, `window_text`, `parse_number`, …) move here; avoid
  anonymous-namespace name collisions with the remaining main.cpp when test files include both.
- `src/main.cpp` keeps: `wWinMain`, `main_proc`, tray menu (`tray_menu`, `MenuImages`,
  `append_timeout_menu`), tray icon (`refresh_icon*`), focus glue (`evaluate_focus`, `poll_focus`,
  `focus_event_proc`, engine globals), undo caption + `WindowsUndoBackend`, `select_language`.
  `g_focus_backend`/`g_focus_engine` stay together (static-init order dependency).
- Update the three test apps to include the new files alongside `main.cpp` (same `#define` fake
  harness, so fakes keep applying).
- Update `build.ps1`: add `src\editor.cpp` (+ any new file) to the default and `-Candidate`
  targets only; test targets that `#include` sources must not also compile them separately.
- Pure code movement; no logic edits beyond what steps 3–5 already changed.

**Actual implementation (deviations from the plan above):**

- Shared state uses **C++17 `inline` variables/functions** in `app.h` (not `extern` + a separate `app.cpp`), so no new `.cpp` and no test-target changes beyond adding the `editor.cpp` include. `seconds_text` stayed in `main.cpp` (only `append_timeout_menu` uses it).
- The editor namespace is **`editor_ui`**, not `editor` — the name `editor` collides with the global `HWND editor` variable inside `namespace editor` (MSVC C2882). `main.cpp` call sites use `editor_ui::` (13 sites).
- `editor.cpp` opens with an `#ifndef NOMINMAX / #define NOMINMAX` guard: it includes `editor.h` (→ `<windows.h>`) and must define `NOMINMAX` before that, or `std::min`/`std::max` clash with the Windows macros (C2589). `power.h` already defines `NOMINMAX`, but `editor.cpp` must not rely on include order.
- `app.h` needed `#include <system_error>` for `std::system_error` in `exception_text`.
- `build.ps1`: `src/editor.cpp` added to the **default** and **`-Candidate`** targets only (the two that compile `main.cpp` as its own TU). The three test-app targets `#include` the sources and must not also compile them.
- Verified: main app + Candidate + OptionInputTests + RangeMetadataUiTests + LanguageUiTests all build clean (0 warnings); `option_input_tests.exe` passes.

### Step 9 — Full verification (done)

- Rebuild main app + `-Candidate` + every test target; require 0 warnings.
- Run all test executables; require all pass.
- Re-run `/Wall` pass on touched files; compare against the step-1 baseline (no new categories).
- Grep checks: no remaining literal `256` rule loops, no remaining fixed 2048-byte rule buffer.

**Results (all green):**

- Main app + `-Candidate` + all 13 console test suites: build clean, **0 warnings** under `/W4`.
- Test executables: `power`, `icon_style`, `undo`, `labels`, `transaction`, `system_commands`, `range_metadata`, `autostart`, `i18n`, `i18n_registry`, `focus_rules`, `focus_tracking`, `option_input` — **all pass (exit 0)**. `range_metadata_app` / `language_ui_app` are GUI harnesses (built, not run headless).
- `/Wall /permissive-` over `main.cpp` + `editor.cpp`: C4710/C4711/C4820/C4623/C5045 (inlining) + C4365/C4865/C4668/C5039/C4800/C4061. A same-flag `/Wall` compile of the **pre-split** `main.cpp` backup shows the **same** category set (C4365 ×19, C4865 ×16, C4668 ×16, C5039 ×10, C4800 ×1, C4061 ×1) — **no new categories introduced**; the extra SDK-header codes (winioctl.h, wingdi.h, urlmon.h, dpa_dsa.h …) are `/Wall`-only noise from Windows Kits headers. The project standard `/W4` stays clean.
- Grep: literal `256` remains only in the `kMaxRules` definition and the user-facing i18n message; no fixed 2048-byte rule buffer remains; `kMaxRules`/`kMaxRuleBytes` used consistently.

---

## 3. Risk register

| Risk | Mitigation |
|---|---|
| Split breaks the `#include main.cpp` test harness | Step 8 updates all three test apps in the same change; step 9 builds every target |
| Static-init order across new TUs | Keep `g_focus_backend`/`g_focus_engine` in one TU; all other globals are POD/independent |
| i18n alias change alters translations | Alias table reproduces the exact current remappings; `i18n_tests` covers lookup behavior |
| focus_rules dynamic load changes parsing | Same REG_SZ/tab-separated format; validation order preserved; `focus_rules_tests` + smoke |
| Balloon tip on focus failure is new UI | One-time per failure streak, non-modal; only after 3 consecutive failures |

## 4. Out-of-band notes

- `reportq4iq2.md` / `reportq4iq2_RU.md` are NOT updated (user did not request report edits).
- No commits are made unless the user asks.