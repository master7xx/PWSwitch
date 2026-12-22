# Known limitations

Short English-only note. `README.ru` / `README.es` are intentionally left untouched to avoid
translation-parity churn for a limitation that is already surfaced to the user at runtime.

## Autostart command length (260 characters)

When *Start with Windows* is enabled, PWSwitch writes the quoted executable path
(`"C:\...\PWSwitch.exe"`) to the Run key
`HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run`, value `PWSwitch`.

The Run-key command, **including the quotes**, is capped at **260 characters** — the traditional
`MAX_PATH` budget for autostart entries. If the path is longer, the entry is **rejected with a clear
error** instead of being written and silently truncated, so an app installed on a very deep path
cannot be added to startup. Extended-length (`\\?\`) prefixes are deliberately not used. This is a
Windows shell constraint, not a PWSwitch one. See `make_entry()` in `src/autostart.cpp`.

## Focus-rules cap (256)

The focus-window rules editor stores at most **256** rules (`Rule0`…`Rule255`, REG_SZ,
tab-separated fields under `HKCU\Software\PWSwitch\Rules`). Adding a rule beyond the cap is refused
with a warning popup (enforced since the alert-fixes pass); the on-disk registry format is unchanged.
The cap is the shared constant `focus_rules::kMaxRules`.