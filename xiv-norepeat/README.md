# xiv-norepeat

> [!WARNING]
> - **LLM-generated code:** This script was generated with an LLM.
> - **Not well-tested across setups:** It has only been tested on a single setup (CachyOS Linux, KDE Plasma 6 / KWin Wayland, AMD RX 9070 XT, 480 Hz VRR monitor, `proton-cachyos-native` in Native Wayland mode with `fcitx5`) and has **not** been tested across other compositors, desktop environments, KDE versions, or distributions.
> - **Very specific hack:** This is a narrow workaround written for a specific input issue on KDE Plasma 6 Wayland, provided as-is with no warranty or guarantees.

Disables KDE Plasma 6 keyboard key repeat (`kcminputrc` `Keyboard.KeyRepeat=nothing`) **only while FINAL FANTASY XIV (`ffxiv_dx11.exe`) is the active focused window**, and automatically restores your previous `KeyRepeat` setting when you alt-tab away or exit.

## Problem

Holding down movement or skill keys in FFXIV under KDE Wayland can trigger unwanted OS-level key repeat events, while disabling key repeat globally in System Settings breaks typing everywhere else on the desktop. In addition, input methods such as `fcitx5` can hold onto stale `repeat_info` after `KeyRepeat` is toggled unless KWin's virtual keyboard grab is refreshed.

## How It Works

1. Reads the current `[Keyboard] KeyRepeat` value from `kcminputrc` via `kreadconfig6` (and recovers it back to `"repeat"` on startup if a previous crash left it stuck on `"nothing"`).
2. Acquires a per-user lock (`/tmp/xiv-norepeat-<uid>.lock`) so multiple invocations don't stack duplicate watchers.
3. Loads a temporary KWin script over D-Bus (`org.kde.KWin` `/Scripting`) that hooks `workspace.windowActivated` and sends active window metadata (`pid`, `resourceClass`, `resourceName`, `caption`) back to the script's temporary D-Bus object.
4. When the active window matches `ffxiv_dx11.exe` / `ffxiv_dx11` / `FINAL FANTASY XIV`, writes `KeyRepeat=nothing` via `kwriteconfig6 --notify`; otherwise restores the original `KeyRepeat` value.
5. Whenever `KeyRepeat` changes, briefly toggles `org.kde.kwin.VirtualKeyboard.active` (`True -> False` after 40 ms, then back to `True` after 20 ms) so KWin re-installs the keyboard grab and `fcitx5` receives updated repeat info.
6. If the KWin scripting D-Bus hook fails, falls back to polling `/proc` every 2 seconds for `ffxiv_dx11.exe` while the launched process is alive.
7. Restores `KeyRepeat`, bounces `VirtualKeyboard` if needed, and unloads the temporary KWin script on exit.

## Requirements

- **KDE Plasma 6** with KWin (`kreadconfig6`, `kwriteconfig6`, D-Bus `/Scripting` and `/VirtualKeyboard`)
- **Python 3**
- `dbus-python` (`dbus`, `dbus.service`, `dbus.mainloop.glib`)
- PyGObject (`gi.repository.GLib`)

## Installation

```bash
install -Dm755 xiv-norepeat ~/.local/bin/xiv-norepeat
```

## Usage

Wrap your game / launcher command (for example in Steam or XIVLauncher):

```bash
xiv-norepeat %command%
```

Or run standalone while playing:

```bash
xiv-norepeat
```

### Options & Debugging

- `--debug` or `XIV_NOREPEAT_DEBUG=1`: prints window focus transitions, `KeyRepeat` changes, and `VirtualKeyboard.active` bounce logs to `stderr`.

```bash
XIV_NOREPEAT_DEBUG=1 xiv-norepeat %command%
```

## Caveats & Limitations

- **KDE Plasma 6 specific:** relies on `kreadconfig6`, `kwriteconfig6`, and KWin's D-Bus scripting API.
- **Modifies `kcminputrc`:** while FFXIV is focused, your user `kcminputrc` literally contains `KeyRepeat=nothing`. If `xiv-norepeat` is `SIGKILL`ed (`kill -9`) while FFXIV is focused, key repeat stays off until you run `xiv-norepeat` again or re-enable it in System Settings.
- **`VirtualKeyboard` bounce:** assumes KWin's virtual keyboard / input-method behavior (written for `fcitx5` on KWin Wayland).
- **Hardcoded FFXIV identifiers:** matches `ffxiv_dx11.exe`, `ffxiv_dx11`, or exact window caption `FINAL FANTASY XIV`.
