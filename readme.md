<h1 align="center">
  <img src="assets/Torden.svg" width="80" alt=""><br>
  Torden
</h1>

<p align="center">The fastest, no-BS terminal for Windows, Linux, and macOS.</p>

![](assets/terminal.png)

<p align="center">If you don't see recent commits it isn't abandoned, it likely just works.</p>

## Features

✅ Fast as s\*\*\* (see [benchmarks](#benchmarks)).\
✅ Light on RAM: ~5 MB in a fresh window, ~12 MB in 1080p TUI.\
✅ Native C17 with [libghostty-vt](https://github.com/ghostty-org/ghostty).\
✅ Software rendering.\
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

Requires Python 3.9+, CMake 3.21+ and a C17 compiler (MSVC on Windows, Xcode on macOS). Linux builds need Fontconfig, FreeType, HarfBuzz and [SDL’s Linux build dependencies](https://wiki.libsdl.org/SDL3/README-linux#build-dependencies). Musl builds also need Zig 0.17.x. AppImage packaging needs squashfs-tools.

```sh
python3 tools/build.py              # Build for this OS
python3 tools/build.py --install    # Install or update for this user
python3 tools/build.py --uninstall  # Keep settings
python3 tools/build.py --help       # All options
```

## Benchmarks

JetBrains Mono 12 pt, 120 × 30 cells. Torden 1.0.0.

Measurements are based on when it appears on screen, not synthetic throughput, which Torden wins across the board.

### Windows 11

| Terminal | First Frame (ms) | Idle RAM (MiB) | RAM After Print (MiB) | Input Latency (ms) | Print 10k Colored Lines (ms) | Full Screen Rewrite (ms) |
|:--|--:|--:|--:|--:|--:|--:|
| Torden (Software) | **123.0** | **8.0** | **9.6** | 4.62 | **19.91** | **4.72** |
| Windows Terminal (GPU) | 283.7 | 39.8 | 49.4 | **2.14** | 23.47 | 5.45 |
| WezTerm (GPU) | 327.2 | 102.3 | 150.1 | 31.96 | 88.24 | 34.83 |
| Alacritty (GPU) | 325.8 | 118.0 | 149.5 | 13.15 | 143.06 | 16.75 |

### Fedora 44 (Wayland)

| Terminal | First Frame (ms) | Idle RAM (MiB) | RAM After Print (MiB) | Input Latency (ms) | Print 10k Colored Lines (ms) | Full Screen Rewrite (ms) |
|:--|--:|--:|--:|--:|--:|--:|
| Torden (Software) | **169.7** | **5.2** | **6.7** | **9.50** | **35.22** | **9.47** |
| Ghostty (GPU) | 296.4 | 53.8 | 64.9 | 11.64 | 50.25 | 11.19 |
| kitty (GPU) | 231.4 | 70.4 | 107.0 | 15.50 | 61.23 | 15.25 |
| WezTerm (GPU) | 232.4 | 69.0 | 81.9 | 32.00 | 78.34 | 15.26 |
| Alacritty (GPU) | 213.1 | 31.2 | 59.2 | 11.64 | 53.93 | 10.76 |

### Fedora 44 (X11 - XWayland)

| Terminal | First Frame (ms) | Idle RAM (MiB) | RAM After Print (MiB) | Input Latency (ms) | Print 10k Colored Lines (ms) | Full Screen Rewrite (ms) |
|:--|--:|--:|--:|--:|--:|--:|
| Torden (Software) | 170.8 | **5.5** | **7.0** | **10.19** | **37.96** | 13.14 |
| Ghostty (GPU) | 290.3 | 55.0 | 65.9 | 10.90 | 44.52 | **11.54** |
| kitty (GPU) | 246.5 | 70.3 | 106.8 | 13.68 | 57.66 | 14.10 |
| WezTerm (GPU) | **162.5** | 65.0 | 78.8 | 45.45 | 96.06 | 16.09 |
| Alacritty (GPU) | 237.3 | 30.4 | 58.4 | 12.86 | 56.80 | 12.44 |
| xterm (Software) | 163.3 | 6.1 | 38.8 | 12.78 | 60.40 | 13.31 |
