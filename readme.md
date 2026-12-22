<h1 align="center">
  <img src="assets/Torden.svg" width="80" alt=""><br>
  Torden
</h1>

<p align="center">The fastest, no-BS terminal for Windows, Linux, and macOS.</p>

![](assets/terminal.png)

<p align="center">If you don't see recent commits it isn't abandoned, it likely just works.</p>

## Features

✅ Fast as s\*\*\* (see [benchmarks](#benchmarks)).\
✅ Light on RAM: about 3–7 MiB.\
✅ Native C17 with [libghostty-vt](https://github.com/ghostty-org/ghostty).\
✅ Your choice of shell.\
✅ Up to 10,000 lines of scrollback (the first error is up there somewhere).\
✅ True color and 217 built-in themes (yours is probably in there).\
✅ Any system font, optional ligatures and customizable caret styles.\
✅ Built-in Nerd Font icons (no font patching required).\
✅ Kitty graphics (inline images) and keyboard protocols.

## Anti-features

❌ AI integrations.\
❌ Telemetry (how often you type `ls` is your business).\
❌ Tabs (you already have 42 open).\
❌ Built-in multiplexing (that's what tmux is for).\
❌ Embedded browsers or web frameworks (this README has more HTML than Torden).\
❌ Mandatory GPU acceleration (it's a f\*\*\*\*\*\* terminal).\
❌ Custom configuration languages (the gear is right there).

## Configuration

Click the gear, change what you want, and Torden remembers.

- Ctrl -/+ changes size.
- Tap RAlt to show or hide the titlebar.

You just read the entire configuration manual.

![](assets/settings.png)

(the settings are in `~/.config/Torden`, `%APPDATA%/Torden` or `~/Library/Application Support/Torden` if you insist)

## Install

[Download Torden](https://github.com/FiercestT/Torden/releases/latest)

- **Windows x64:** run `Torden-Setup.exe`.
- **macOS 13+ (Intel and Apple Silicon):** unzip and drag `Torden.app` to `~/Applications`.
- **Linux x64 (musl):** Same as below just use `Torden-x86_64-musl.AppImage`.
- **Linux x64 (glibc 2.28+):** `chmod +x Torden-x86_64.AppImage`, then choose:

```sh
./Torden-x86_64.AppImage              # Run without installing
./Torden-x86_64.AppImage --install    # Install or update for this user
./Torden-x86_64.AppImage --uninstall  # Remove Torden, keep settings
```

After installing, launch from the application menu or `~/.local/bin/torden`. You can uninstall with `~/.local/bin/torden --uninstall`.

## Build from source

Requires Git, Python 3.9+, CMake 3.21+ and a C17 compiler (MSVC on Windows, Xcode on macOS).

Linux builds need pkg-config, Fontconfig, FreeType, HarfBuzz, XCB (SHM and XKB), xkbcommon (including X11), Wayland client and cursor libraries, `wayland-scanner` and wayland-protocols 1.31+. Musl builds also need Zig 0.17.x. AppImage packaging needs squashfs-tools.

```sh
python3 tools/build.py              # Build for this OS
python3 tools/build.py --install    # Install or update for this user
python3 tools/build.py --uninstall  # Keep settings
python3 tools/build.py --help       # All options
```

## Benchmarks

JetBrains Mono 12 pt, 120 × 30 cells. Torden 1.0.1 (Torden now uses [Fjord](https://github.com/FiercestT/Fjord), a native lightweight windowing library).

Measurements are based on when it appears on screen, not synthetic throughput, which Torden also wins across the board.

### Windows 11

| Terminal | First Frame (ms) | Idle RAM (MiB) | RAM After Print (MiB) | Input Latency (ms) | Print 10k Colored Lines (ms) | Full Screen Rewrite (ms) |
|:--|--:|--:|--:|--:|--:|--:|
| Torden 1.0.1 (Software) | **117.6** | **7.1** | **8.5** | **1.43** | **17.39** | **2.01** |
| Windows Terminal (GPU) | 294.1 | 48.0 | 57.5 | 2.43 | 23.42 | 6.27 |
| WezTerm (GPU) | 330.5 | 102.0 | 149.4 | 29.76 | 86.53 | 33.56 |
| Alacritty (GPU) | 332.8 | 117.7 | 148.9 | 15.09 | 142.52 | 16.94 |

### Fedora 44 (Wayland)

| Terminal | First Frame (ms) | Idle RAM (MiB) | RAM After Print (MiB) | Input Latency (ms) | Print 10k Colored Lines (ms) | Full Screen Rewrite (ms) |
|:--|--:|--:|--:|--:|--:|--:|
| Torden 1.0.1 (Software) | **151.7** | **4.2** | **5.3** | **10.22** | **23.82** | **9.73** |
| Ghostty (GPU) | 296.8 | 53.5 | 64.6 | 11.53 | 49.48 | 11.37 |
| kitty (GPU) | 231.4 | 71.4 | 107.9 | 15.60 | 61.89 | 15.75 |
| WezTerm (GPU) | 229.0 | 68.8 | 82.7 | 31.77 | 78.02 | 14.35 |
| Alacritty (GPU) | 215.3 | 31.5 | 59.7 | 12.52 | 48.00 | 11.86 |

### Fedora 44 (X11 via XWayland)

| Terminal | First Frame (ms) | Idle RAM (MiB) | RAM After Print (MiB) | Input Latency (ms) | Print 10k Colored Lines (ms) | Full Screen Rewrite (ms) |
|:--|--:|--:|--:|--:|--:|--:|
| Torden 1.0.1 (Software) | **151.2** | **3.9** | **5.1** | **11.74** | **26.26** | 12.18 |
| Ghostty (GPU) | 288.9 | 54.3 | 65.3 | **11.74** | 46.60 | **11.97** |
| kitty (GPU) | 247.9 | 71.2 | 107.8 | 15.98 | 59.35 | 16.33 |
| WezTerm (GPU) | 163.2 | 65.4 | 80.0 | 45.78 | 78.05 | 16.70 |
| Alacritty (GPU) | 231.0 | 30.8 | 59.1 | 12.52 | 58.80 | 12.12 |
| xterm (Software) | 161.9 | 6.1 | 38.8 | 12.75 | 59.60 | 13.15 |
