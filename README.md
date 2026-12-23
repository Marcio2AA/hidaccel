<div align="center">

<img src="packaging/icone/hidaccel.svg" width="96" alt="hidaccel icon">

# hidaccel

**RawAccel-style mouse acceleration for Linux, applied right in the kernel.**
Works on any desktop (KDE, GNOME, Hyprland, X11, Wayland) and **inside games**, including through Proton.

**English** · [Português (Brasil)](README.pt-BR.md)

[Download](https://github.com/Marcio2AA/hidaccel/releases/latest) · [How it works](#how-it-works) · [Options](#options) · [Games and anti-cheat](#games-and-anti-cheat)

<img src="docs/captura.png" width="820" alt="hidaccel interface">

</div>

---

## Why

On Windows, [RawAccel](https://github.com/RawAccelOfficial/rawaccel) lets you shape your mouse acceleration curve, and that curve applies everywhere, games included. On Linux, every option so far hits a wall:

| Approach | Problem |
|---|---|
| libinput *custom* profile | KWin (KDE) and Mutter (GNOME) don't expose it. And games read the mouse as **raw input**, which arrives **without** libinput's acceleration |
| Kernel modules (maccel, leetmouse…) | They're unsigned modules: they won't load under **Secure Boot / lockdown**, which anti-cheats such as EAC require |
| Virtual mouse (uinput) | Creates a second device and adds a userspace hop to every movement |

**hidaccel** uses **HID-BPF**, a feature already built into the kernel. A small, kernel-verified program rewrites the mouse report **as soon as it arrives over USB**, before anything else sees it. So the curve applies to the desktop, XWayland, Wine/Proton and games alike. It loads fine under `integrity` lockdown and needs no kernel module.

## How it works

```
 mouse ──USB──▶ [ HID-BPF: applies the curve ] ──▶ evdev ──▶ libinput / compositor ──▶ apps and games
                          ▲                                          (raw input included)
                          │ gain table (BPF map, updated live)
                hidaccel daemon (root) ◀── reads ── /etc/hidaccel.conf ─▶ ~/.config/hidaccel/hidaccel.conf
                          │                                                      ▲
                          └── writes ── /run/hidaccel/estado ── read by ──▶ hidaccel-gui (you)
```

1. **BPF program** (`daemon/hidaccel.bpf.c`). On every mouse report (up to 8000 per second), it:
   - measures speed: the exact distance (a hypotenuse refined by Newton's method, branch-free as the kernel verifier requires) divided by the time since the previous report;
   - smooths that speed with an exponential moving average;
   - looks up the multiplier in a 1024-entry table (0.25 counts/ms per entry, linearly interpolated);
   - multiplies X and Y, keeping each axis's fractional remainder so slow movements lose no precision.
2. **Daemon** (`hidaccel daemon`, the `hidaccel.service` unit):
   - reads each HID device's *report descriptor* and finds where X and Y live on its own;
   - attaches one program per mouse interface, including mice plugged in later;
   - builds the table from your curve;
   - re-reads the config **the moment you save it**, even with a game running.
3. **Interface** (`hidaccel-gui`):
   - writes `~/.config/hidaccel/hidaccel.conf` and shows the curve, the service state and which mice the curve is applied to;
   - is built with [Slint](https://slint.dev) using software rendering: about 26 MB of memory, no Qt or GTK needed.
   - The interface is currently in Brazilian Portuguese only.

If anything goes wrong (program rejected by the kernel, invalid config, service stopped), your mouse just stays **1:1**, exactly as without hidaccel.

## Requirements

- **x86_64** Linux with **kernel 6.11 or newer** and `CONFIG_HID_BPF=y`. That's the default on Arch, CachyOS, Fedora 41+ and Debian 13. On Ubuntu, from 24.10 (or the 24.04.2 HWE kernel). To check:
  ```bash
  uname -r; zgrep -h CONFIG_HID_BPF /proc/config.gz /boot/config-$(uname -r) 2>/dev/null
  ```
- systemd and polkit (`pkexec`), present on any regular desktop.
- A mouse with 8- or 16-bit axes, which covers the vast majority. See [Limitations](#limitations).

## Installation

Download the file for your distro from the [releases page](https://github.com/Marcio2AA/hidaccel/releases/latest):

| System | File | Command |
|---|---|---|
| Arch, CachyOS, Manjaro, EndeavourOS | `hidaccel-…-x86_64.pkg.tar.zst` | `sudo pacman -U ./hidaccel-*.pkg.tar.zst` |
| Fedora, openSUSE, Nobara | `hidaccel-….x86_64.rpm` | `sudo dnf install ./hidaccel-*.rpm` |
| Debian, Ubuntu, Mint, Pop!_OS | `hidaccel_…_amd64.deb` | `sudo apt install ./hidaccel_*_amd64.deb` |
| Anything else | `hidaccel-…-x86_64.AppImage` | `chmod +x hidaccel-*.AppImage` and run it |

**First run:**
1. Open **hidaccel** from your application menu.
2. Click **Conectar** (Connect). The app asks for your password once, to link your config to the service and start it. In the AppImage the button reads **Instalar serviço** (Install service) and copies the service into `/usr/local`.
3. Turn on the **Aceleração** (Acceleration) switch and pick a preset. Done: changes apply immediately.

### Building from source

```bash
# Arch (PKGBUILD included)
cd packaging/arch && makepkg -si

# Manual: needs clang, libbpf, libelf and Rust
make -C daemon PREFIX=/usr && sudo make -C daemon install PREFIX=/usr
cd gui && cargo build --release && sudo install -Dm755 target/release/hidaccel-gui /usr/bin/hidaccel-gui
sudo install -Dm644 ../packaging/hidaccel.service /usr/lib/systemd/system/hidaccel.service
```

## Options

Everything can be set from the interface or by hand in `~/.config/hidaccel/hidaccel.conf`. A commented example lives in [`packaging/hidaccel.conf.exemplo`](packaging/hidaccel.conf.exemplo). The config keys are in Portuguese, as the daemon expects them:

| Key | What it does |
|---|---|
| `ligado` (enabled) | `sim` (yes) applies the curve; `nao` (no) detaches the program from every mouse |
| `dispositivos` (devices) | `*` for all mice, or a list of hex `vendor:product` IDs (`373b:11fe`), or a whole vendor (`373b:*`) |
| `modo` (mode) | `linear`, `classic`, `natural`, `power`, `pontos` (points) or `desligado` (off) |
| `estilo` (style) | `ganho` (gain, RawAccel's default): the curve describes the **gain**, and output speed is its integral. `legado` (legacy): the curve is the **multiplier** itself |
| `sensibilidade` (sensitivity) | overall multiplier, applied on top of the curve |
| `aceleracao` (acceleration) | linear/classic: how much the gain rises per count/ms · natural: decay rate toward the limit · power: scale |
| `expoente` (exponent) | classic: curvature (2 = linear) · power: exponent |
| `offset` | speed (counts/ms) below which there is no acceleration, keeping fine aim 1:1 |
| `cap` | linear/classic: maximum gain · natural: limit · power: floor · `0` = no cap |
| `suavizacao_ms` (smoothing) | speed averaging window in ms (0 = none). 1–3 ms is usually ideal at 1000–8000 Hz |
| `dpi` | mouse DPI: converts the curve when `unidade = pols` and gives the m/s scale in the interface |
| `pontos` (points) | points mode: list of `speed:multiplier` (up to 64), e.g. `0:1 6:1 20:1.4 45:1.7` |
| `pontos_v` | separate vertical curve in points mode; `igual` (same) = use the horizontal one |
| `cauda` (tail) | after the last point: `limite` (flat), `alinhar` (follows the spline's slope) or a number (fixed slope) |
| `unidade` (unit) | curve speed in `cms` (counts/ms) or `pols` (inches/s, DPI-independent) |
| `metrica` (metric) | `euclidiana`: the vector's speed feeds the curves · `independente`: \|x\| feeds the horizontal curve and \|y\| the vertical one |
| `sensibilidade_v` | vertical sensitivity relative to horizontal (1 = same) |
| `inverter_x`, `inverter_y` | `sim` inverts the axis |
| `rotacao` (rotation) | rotates movement in degrees (−180 to 180), to fix a tilted grip |
| `snapping` | angle snapping in degrees (0 = off): movement closer to an axis than this becomes straight |
| `snapping_modo` | `corte` (cut: zeroes the smaller axis) or `suave` (soft: compresses the angle near the axis, without losing resolution) |
| `suavizacao_modo` | `tempo` (the ms are a time constant) or `meia_vida` (half-life) |
| `suavizacao_saida_ms` | smooths the applied multiplier (0 = off): sensitivity changes gradually, without delaying movement |
| `polling_hz` | `0` measures the real time between reports; a fixed value (e.g. `1000`) ignores receiver jitter |
| `bias` | `0` = component (H curve on x, V on y) · `1` = a single sensitivity blended by angle (keeps the direction) |
| `dim_direita`, `dim_cima`, `dim_esquerda`, `dim_baixo`, `dim_diagonal` | Dimension: gain per movement direction (right, up, left, down, diagonals; 1 = no effect) |
| `dim_alvo` | `sensibilidade` (multiplies the output) or `velocidade` (multiplies the speed before the curve) |
| `mao_escala` | hand-acceleration modulation, per (unit)/ms; positive boosts, negative cuts, `0` = off |
| `mao_limite` | maximum factor (and 1/limit as minimum) |
| `mao_sobre` | `ambos` (both), `aceleracao` (only while the hand speeds up) or `desaceleracao` (only while it slows down) |
| `mao_alvo` | `sensibilidade` or `velocidade` |
| `mao_suavizacao` | `baixa`, `normal` or `alta` (2, 5 or 12 ms of detection smoothing) |

### Units

Speed is measured in **counts per millisecond** (c/ms), as in RawAccel:

```
c/ms = DPI × hand speed (m/s) ÷ 25.4
```

At 800 DPI, moving the mouse at 1 m/s gives ~31 c/ms. At 1600 DPI, the same hand gives ~63 c/ms. That's why the interface's presets adapt to the DPI you select.

### Formulas (x = max(0, v − offset))

| Mode | Gain (or multiplier, in legacy style) |
|---|---|
| linear | `1 + aceleracao·x`, capped at `cap` |
| classic | `1 + (aceleracao·x)^(expoente−1)`, capped at `cap` |
| natural | `limit − (limit−1)·e^(−aceleracao·x)` |
| power | `(aceleracao·v)^expoente`, never below the floor |
| pontos | monotone cubic spline (Fritsch–Carlson) through the points: it passes through all of them without overshooting; below the first point its value holds (offset) |

The final result is multiplied by `sensibilidade` (and, on the Y axis, also by `sensibilidade_v`).

### Features inspired by Custom Curve

The `pontos` mode and the axis options follow Custom Curve's core features (Grady Interface Solutions, Windows): a free curve from control points with a spline, flat or aligned tail, separate horizontal and vertical curves, Euclidean or independent metric, speed in in/s, axis inversion, rotation and angle snapping. Hand-acceleration modulation, Dimension (gain per direction), Bias, soft snapping, output smoothing, fixed polling rate and a **history** are also in: the service records speed in 100 ms windows to `/run/hidaccel/historico`, and the interface draws it as bars on the graph, with peak, RMS, mouse rate and jitter. Custom Curve doesn't publish its formulas for hand acceleration, Dimension and Bias; hidaccel's are in the code (`daemon/hidaccel.c`). Per-app profiles were left out.

## Games and anti-cheat

- hidaccel was tested with **Fortnite** (Easy Anti-Cheat for Linux) through Heroic + GE-Proton, on a kernel with Secure Boot and `integrity` lockdown. The game ran normally and the curve applied in-match.
- It does **not** inject movement, create a fake device or touch the game process: it only transforms your real mouse's movement, just like RawAccel does on Windows.
- **Still, there is no official guarantee from any anti-cheat.** Use at your own risk. To rule out any doubt before a ranked match, turn off the **Aceleração** switch: the program is fully detached from the mouse.
- In general, set your compositor's pointer profile to **flat** (no acceleration) so only hidaccel's curve is in effect.

## Command line

```bash
hidaccel curva        # show the current config's curve (table + text chart)
hidaccel mouses       # list mice and their detected report format
journalctl -u hidaccel -f   # service log
cat /run/hidaccel/estado    # what is attached right now
```

## Uninstalling

Remove the package with your distro's package manager (`sudo pacman -R hidaccel`, `sudo dnf remove hidaccel` or `sudo apt remove hidaccel`). The service stops and your mouse returns to normal immediately. Your config in `~/.config/hidaccel` is kept.

If you used the AppImage, run:
```bash
sudo systemctl disable --now hidaccel
sudo rm /etc/systemd/system/hidaccel.service /usr/local/bin/hidaccel /etc/hidaccel.conf
sudo rm -r /usr/local/lib/hidaccel
```

## Limitations

- Mice with **packed 12-bit axes** (common in Logitech receivers) aren't supported yet. They show up as ignored in `hidaccel mouses`.
- A single curve, applied to every selected mouse. Per-device curves, anisotropy (X ≠ Y) and rotation, as in RawAccel, are planned for future versions.
- The service reads **one** user's config: that of whoever last clicked **Conectar**.
- The interface is in Brazilian Portuguese only for now.
- Packages are x86_64 only.

## Tests

`tests/teste-uhid.py` creates a virtual mouse (uhid) with exact speeds and checks the evdev output against the curve. It covers linear, cap, directions, diagonal, independent metric, points (with tail and in/s), vertical sensitivity and curve, inversion, rotation, snapping (cut and soft), fixed polling, output smoothing, history, bias, Dimension, hand acceleration, live config changes, turning it off and running without a config. It needs root:

```bash
make -C daemon && sudo python3 -I tests/teste-uhid.py daemon/hidaccel daemon/hidaccel.bpf.o
```

## License

[GPL-3.0-or-later](LICENSE). The BPF program and the daemon are GPL-2.0-or-later, which is compatible. The interface uses [Slint](https://slint.dev) under the GPLv3.
