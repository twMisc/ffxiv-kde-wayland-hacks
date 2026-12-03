# libkeepcursor

> [!WARNING]
> - **LLM-generated code:** `keepcursor.c` was generated with an LLM.
> - **Not well-tested across setups:** It has only been tested on a single setup (CachyOS Linux, KDE Plasma 6 / KWin Wayland, AMD RX 9070 XT, 480 Hz VRR monitor, `proton-cachyos-native` running FFXIV in Native Wayland mode) and has **not** been tested broadly across other GPUs, drivers, compositors, desktop environments, or Wine/Proton versions.
> - **Very specific hack:** This is a narrow `LD_PRELOAD` workaround for a specific KWin Wayland + VRR + Direct Scanout hardware cursor plane interaction, provided as-is with no warranty or guarantees.

An `LD_PRELOAD` Wayland client shim that keeps the DRM hardware cursor plane permanently enabled when Wine/Proton hides the pointer (for example, holding right-click to rotate the camera in FFXIV), avoiding VRR refresh-rate spikes and micro-stutters without disabling Atomic Mode Setting (`KWIN_DRM_NO_AMS=1`), forcing a software cursor, or using Gamescope.

## Problem

When rotating the camera in FFXIV under Wine's Native Wayland driver (`winewayland.so`), the game hides the cursor. Wine does this by destroying the active cursor `wl_surface` (`wl_surface.destroy`) and calling `wl_pointer.set_cursor(NULL)`.

On KWin Wayland with Direct Scanout and VRR enabled, hiding the cursor tears down the DRM hardware cursor plane (`FB_ID=0`) via a full atomic modeset commit instead of keeping the fast async cursor-plane path active — which can cause monitor refresh-rate spikes / frame-pacing hitches whenever the cursor is repeatedly hidden and shown.

## How It Works

1. **Zero Wayland link dependency (`RTLD_NOLOAD`):** `libkeepcursor.so` links only against `libc.so.6`. It hooks `wl_proxy_marshal_flags`, `wl_proxy_destroy`, and `wl_display_disconnect`, and resolves real `libwayland-client.so.0` symbols using `dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_NOLOAD)` (falling back to `RTLD_NEXT` / `RTLD_DEFAULT`). This avoids pulling `libwayland-client` into non-Wayland processes while still finding Wayland when Wine loads `winewayland.so` with `RTLD_LOCAL`.
2. **Per-display state isolation:** Tracks bound `wl_compositor`, `wl_shm`, `wl_seat`, `wl_pointer`, and `wp_cursor_shape_device_v1` objects per `wl_display *`, so auxiliary short-lived Wayland connections (such as Vulkan WSI) disconnecting do not clobber the main game display.
3. **Persistent `4x4` transparent `wl_shm` cursor:** Lazily creates a `4x4` `ARGB8888` all-zero (`0x00000000`) `wl_shm` cursor surface per display.
   - KWin considers a cursor blank only when width/height `<= 0` (it does not inspect pixel alpha), so a non-zero transparent surface keeps the hardware cursor plane active (`FB_ID != 0`).
   - Using `4x4` logical pixels instead of `64x64` ensures that even under HiDPI / display scaling (up to 400%), the scaled cursor stays within the DRM `64x64` hardware cursor plane limit so KWin does not fall back to compositing onto the primary layer and break Direct Scanout.
4. **Preemptive + NULL interception:**
   - Before `wl_surface.destroy` or `wl_surface.attach(NULL)` on the currently active cursor surface (unless superseded by `wp_cursor_shape_device_v1.set_shape`), preemptively calls `wl_pointer.set_cursor(blank)` so KWin never sees a reset cursor surface.
   - Replaces `wl_pointer.set_cursor(..., NULL, ...)` with `wl_pointer.set_cursor(..., blank_surface, 0, 0)`.

## Requirements

- `gcc` (and 32-bit multilib support such as `lib32-glibc` / `gcc-multilib` if building `i686`)
- Wayland client development header (`wayland-util.h`)

## Build & Install

Build both 64-bit (`x86_64`) and 32-bit (`i686`, plus `i386 -> i686` symlink) libraries:

```bash
make
make install
```

By default, `make install` installs to `~/.local/share/keepcursor/` (matching Proton's `$PLATFORM` layout: `x86_64/libkeepcursor.so`, `i686/libkeepcursor.so`, and `i386 -> i686`). You can override `PREFIX`:

```bash
make install PREFIX=/custom/path
```

If you only need the 64-bit library:

```bash
make x86_64
```

## Usage

In your Proton/Wine launch options (for example Steam or XIVLauncher with `PROTON_ENABLE_WAYLAND=1`):

In shell-evaluated launch options (such as Steam), escape `$PLATFORM` (or single-quote the value) so `/bin/sh` does not expand it before `ld.so` sees it:

```bash
LD_PRELOAD=$HOME/.local/share/keepcursor/\$PLATFORM/libkeepcursor.so %command%
```

In GUI environment-variable fields that do not pass through a shell (such as XIVLauncher), pass `$PLATFORM` unescaped (`.../$PLATFORM/libkeepcursor.so`). If `$PLATFORM` is not expanded in your setup, point directly to `.../x86_64/libkeepcursor.so` for 64-bit Wine/Proton or use `\$LIB` where multilib dynamic linker tokens are supported.

### Debugging

Enable debug logging with `KEEPCURSOR_DEBUG=1`:

```bash
KEEPCURSOR_DEBUG=1 LD_PRELOAD=$HOME/.local/share/keepcursor/\$PLATFORM/libkeepcursor.so %command%
```

Logs are appended to `/tmp/keepcursor-<uid>.log` (capped at **200 lines per process**; interception continues silently after the cap).

## Caveats & Limitations

- **Tailored for Wine/Proton Native Wayland on KWin:** built around Wine's `wl_surface.destroy` + `wl_pointer.set_cursor(NULL)` cursor-hiding sequence and KWin's cursor-plane selection heuristics.
- **`wl_surface.attach(NULL)` behavior:** preemptively switches to the blank cursor on `wl_surface.attach(NULL)` as well as `wl_surface.destroy`. That works cleanly for Wine's hide path, though a non-Wine Wayland client that detaches and later re-attaches a buffer on a reused cursor surface without calling `set_cursor` again would stay on the blank surface.
- **Compositor assumption:** relies on the compositor treating a `4x4` transparent `wl_shm` cursor surface as active on the hardware cursor plane without breaking Direct Scanout.
- **Other apps:** if preloaded into non-FFXIV Wayland apps that expect `set_cursor(NULL)` to truly leave the pointer un-surfaced, they will instead receive an invisible `4x4` cursor surface.
- **Modern `wl_proxy_marshal_flags` callers only:** hooks `wl_proxy_marshal_flags`, `wl_proxy_destroy`, and `wl_display_disconnect` (no `wl_proxy_marshal` or `wl_proxy_marshal_constructor` hooks).
