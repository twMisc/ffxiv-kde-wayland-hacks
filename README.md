# ffxiv-kde-wayland-hacks

> [!WARNING]
> - **LLM-generated code:** Everything in this repository was generated with an LLM.
> - **Not well-tested across setups:** These tools have only been tested on a single machine and software stack (CachyOS Linux, KDE Plasma 6 / KWin Wayland, AMD Radeon RX 9070 XT, 480 Hz VRR monitor, `proton-cachyos-native` running FFXIV in Native Wayland mode) and have **not** been tested broadly across different devices, GPUs, compositors, Wine/Proton builds, or Linux distributions.
> - **Very specific hacks:** These are narrow workarounds written to address very specific FFXIV + KDE Plasma Wayland issues. They are provided as-is with no warranty or guarantees.

Personal collection of targeted workarounds for playing **FINAL FANTASY XIV** (`ffxiv_dx11.exe`) on **KDE Plasma 6 Wayland** using Wine/Proton's Native Wayland driver.

## Contents

| Tool | Purpose | Language | Docs |
| --- | --- | --- | --- |
| [`xiv-norepeat`](./xiv-norepeat/) | Disables KDE key repeat (`kcminputrc`) only while FFXIV has window focus, and nudges KWin `VirtualKeyboard` so `fcitx5` picks up the change. | Python 3 | [xiv-norepeat/README.md](./xiv-norepeat/README.md) |
| [`libkeepcursor`](./libkeepcursor/) | `LD_PRELOAD` Wayland shim that substitutes a persistent `4x4` transparent `wl_shm` cursor instead of hiding the cursor (`NULL` / `wl_surface.destroy`), keeping the DRM hardware cursor plane enabled under Direct Scanout + VRR. | C | [libkeepcursor/README.md](./libkeepcursor/README.md) |

## Tested Environment

- **OS / Kernel:** CachyOS Linux (`7.3.6-3-cachyos`)
- **Desktop / Compositor:** KDE Plasma `6.8.3` (`plasma-workspace 6.8.3-1.1`), KWin `6.8.3` (`kwin 6.8.3-3.1`) Wayland
- **GPU / Driver / Display:** AMD RX 9070 XT, Mesa `26.2.6` (`3:26.2.6-1`), 2560x1440 @ 480 Hz VRR
- **Proton / Game:** `proton-cachyos-native 1:11.0.20261015-1` (`PROTON_ENABLE_WAYLAND=1`), `ffxiv_dx11.exe`
- **Input Method (`xiv-norepeat`):** `fcitx5 5.1.24-1.1`

## License

[MIT](./LICENSE)
