"""Terminal profiles and key delivery for benchmark.py on Linux and macOS."""

from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
from time import perf_counter, sleep
from xml.sax.saxutils import escape

import psutil


MAC = sys.platform == "darwin"
ROOT = Path(__file__).resolve().parents[1]


def find(name):
    if name == "windows-terminal":
        return None
    if name == "torden":
        local = ROOT / "build" / ("macos/Torden.app/Contents/MacOS/Torden" if MAC else "linux-x64/Torden")
        return local if local.is_file() else None
    if MAC:
        bundle = {"alacritty": "Alacritty", "ghostty": "Ghostty",
                  "kitty": "kitty", "wezterm": "WezTerm"}.get(name)
        executable = "wezterm-gui" if name == "wezterm" else name
        for apps in (Path.home() / "Applications", Path("/Applications")):
            binary = apps / f"{bundle}.app/Contents/MacOS" / executable
            if binary.is_file():
                return binary
    path = shutil.which("wezterm-gui" if name == "wezterm" else name)
    return Path(path) if path else None


def command(name, exe, home, backend):
    shell = "/bin/bash"
    cfg = home / ".config"
    if name in ("torden", "baseline"):
        prefs = (home / "Library/Application Support" if MAC else cfg) / "Torden"
        prefs.mkdir(parents=True, exist_ok=True)
        (prefs / "font").write_text("JetBrains Mono\n12\n")
        size = "1230x722"
        if MAC:
            from AppKit import NSScreen
            if NSScreen.mainScreen().backingScaleFactor() == 2:
                size = "1167x697"  # 19x43 physical pixels per cell at 2x.
        (prefs / "window").write_text(size + " 0\n")
        (prefs / "shell").write_text("Bash")
        return [exe]
    if name == "xterm":
        return [exe, "-fa", "JetBrains Mono", "-fs", "12", "-sl", "10000", "-ut", "-b", "13",
                "-xrm", "XTerm*directColor: true", "-geometry", "120x30", "-e", shell]
    if name == "kitty":
        return [exe, "--config", "NONE", "-o", "font_family=JetBrains Mono", "-o", "font_size=12",
                "-o", "initial_window_width=120c", "-o", "initial_window_height=30c",
                "-o", "remember_window_size=no", "-o", "scrollback_lines=10000",
                "-o", "shell_integration=disabled", "-o", "update_check_interval=0",
                "-o", "linux_display_server=" + backend, shell]
    if name == "ghostty":
        return [exe, "--config-default-files=false", "--font-family=JetBrains Mono", "--font-size=12",
                "--window-width=120", "--window-height=30", "--gtk-single-instance=false",
                "--window-padding-x=0", "--window-padding-y=0", "--window-decoration=none",
                "--scrollback-limit=67108864", "--shell-integration=none", "-e", shell]
    if name == "alacritty":
        path = home / "alacritty.toml"
        path.write_text('[window]\ndimensions={columns=120,lines=30}\npadding={x=12,y=22}\n'
                        '[font]\nnormal={family="JetBrains Mono"}\nsize=12\n[scrolling]\nhistory=10000\n')
        return [exe, "--config-file", path, "-e", shell]
    if name == "wezterm":
        path = home / "wezterm.lua"
        wayland = "true" if backend == "wayland" else "false"
        path.write_text('local w=require("wezterm")\nreturn {font=w.font("JetBrains Mono"),font_size=12,'
                        'initial_cols=120,initial_rows=30,enable_tab_bar=false,scrollback_lines=10000,'
                        'check_for_updates=false,window_close_confirmation="NeverPrompt",enable_wayland='
                        + wayland + '}')
        return [exe, "--config-file", path, "start", "--always-new-process", "--no-auto-connect", "--", shell]
    raise RuntimeError(f"Unsupported terminal: {name}")


@contextmanager
def launch(name, exe, folder, prompt, backend, virtual=None):
    if MAC and backend != "auto":
        raise RuntimeError("Use --backend auto for macOS.")
    if not MAC and backend == "auto":
        backend = "wayland" if os.getenv("WAYLAND_DISPLAY") and name != "xterm" else "x11"
    if backend == "wayland" and (name == "xterm" or not os.getenv("WAYLAND_DISPLAY")
                                 or (not virtual and "GNOME" not in os.getenv("XDG_CURRENT_DESKTOP", "").upper())):
        raise RuntimeError("Native Wayland tests require GNOME and a Wayland terminal.")
    if backend == "x11" and not os.getenv("DISPLAY"):
        raise RuntimeError("X11 tests require DISPLAY.")
    env = {k: v for k, v in os.environ.items() if not k.startswith(
        ("TERM", "GHOSTTY", "ALACRITTY", "WEZTERM", "KITTY", "SDL_", "FJORD_", "BASH_FUNC_"))
        and k not in ("PS1", "PROMPT_COMMAND", "ENV", "BASH_ENV", "SSH_AUTH_SOCK")}
    home = folder.parent
    env.update(HOME=str(home), CFFIXED_USER_HOME=str(home), SHELL="/bin/bash",
               XDG_CONFIG_HOME=str(home / ".config"), XDG_CACHE_HOME=str(home / ".cache"),
               XDG_DATA_HOME=str(home / ".local/share"), HISTFILE="/dev/null")
    if not MAC:
        if backend == "x11":
            env.pop("WAYLAND_DISPLAY", None)
            # Xlib otherwise searches the empty benchmark home for its cookie.
            env.setdefault("XAUTHORITY", str(Path.home() / ".Xauthority"))
        env.update(SDL_VIDEO_DRIVER=backend, FJORD_BACKEND=backend, GDK_BACKEND=backend, WINIT_UNIX_BACKEND=backend,
                   XDG_SESSION_TYPE=backend)
        fonts = ROOT / "assets/fonts"
        config = home / "fonts.conf"
        config.write_text(f'<fontconfig><dir>{escape(str(fonts))}</dir><include>/etc/fonts/fonts.conf</include>'
                          '<match target="pattern"><edit name="dpi" mode="assign"><double>96</double></edit>'
                          '</match></fontconfig>')
        env["FONTCONFIG_FILE"] = str(config)

    # A genuine interactive prompt first. Once USS is sampled, replace just
    # this shell with the probe without typing commands into the desktop.
    env.update(BENCH_PYTHON=sys.executable, BENCH_DIR=str(folder),
               BENCH_SCRIPT=str(Path(__file__).with_name("benchmark.py").resolve()))
    # Apple's Bash 3.2 needs a single-byte bind -x target.
    rc = r'''measure() { exec "$BENCH_PYTHON" -B -u "$BENCH_SCRIPT" --probe "$BENCH_DIR"; }
bind -x '"\C-t":measure'
bind '"\e[C":"\C-t"'
bind '"\eOC":"\C-t"'
printf "%s\n" "$$" > "$BENCH_DIR/shell.pid"
''' + "PS1='\\[" + prompt + "\\]\\u@\\h:\\w\\$ '\n"
    for filename in (".bashrc", ".bash_profile"):
        (home / filename).write_text(rc)
    args = command(name, exe, home, backend)
    started = perf_counter()
    proc = subprocess.Popen(args, cwd=home, env=env, start_new_session=True,
                            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        deadline = started + 10
        pid_file = folder / "shell.pid"
        while not pid_file.exists() or not pid_file.stat().st_size:
            if proc.poll() is not None or perf_counter() > deadline:
                raise RuntimeError(f"{name} failed to open Bash. Check the terminal and display.")
            sleep(.005)
        shell = int(pid_file.read_text())

        @contextmanager
        def keyboard():
            with (virtual.keyboard(proc.pid) if virtual else _keyboard(proc.pid)) as send:
                if proc.poll() is not None or shell != shell_pid(proc.pid):
                    raise RuntimeError("Shell ownership changed.")
                send()  # The first Right arrow invokes the private Readline binding.
                yield send

        yield proc.pid, shell, proc.pid, started, keyboard
    finally:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(3)
            except ProcessLookupError:
                proc.wait()
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()


def shell_pid(pid):
    shells = [p for p in psutil.Process(pid).children(recursive=True) if p.name() == "bash"]
    if len(shells) != 1:
        raise RuntimeError("Expected one isolated Bash child.")
    return shells[0].pid


@contextmanager
def _keyboard(pid):
    if MAC:
        import Quartz as q

        def send():
            start = perf_counter()
            for down in (True, False):
                q.CGEventPostToPid(pid, q.CGEventCreateKeyboardEvent(None, 124, down))
            return start
        yield send
    elif "GNOME" in os.getenv("XDG_CURRENT_DESKTOP", "").upper():
        from gi.repository import Gio, GLib
        name = "org.gnome.Mutter.RemoteDesktop"
        bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        session, = bus.call_sync(name, "/org/gnome/Mutter/RemoteDesktop", name, "CreateSession",
                                 None, None, Gio.DBusCallFlags.NONE, 3000, None).unpack()

        def call(method, args=None):
            bus.call_sync(name, session, name + ".Session", method, args, None,
                          Gio.DBusCallFlags.NONE, 3000, None)

        def send():
            start = perf_counter()
            try:
                call("NotifyKeyboardKeycode", GLib.Variant("(ub)", (106, True)))
            finally:
                call("NotifyKeyboardKeycode", GLib.Variant("(ub)", (106, False)))
            return start

        call("Start")
        try:
            yield send
        finally:
            call("Stop")
    else:
        from Xlib import X, XK, display
        from Xlib.ext import xtest
        connection = display.Display()
        key = connection.keysym_to_keycode(XK.XK_Right)

        def send():
            focused = connection.get_input_focus().focus
            if not hasattr(focused, "get_full_property"):
                raise RuntimeError("Test window lost focus.")
            prop = focused.get_full_property(connection.intern_atom("_NET_WM_PID"), X.AnyPropertyType)
            if not prop or prop.value[0] != pid:
                raise RuntimeError("Test window lost focus.")
            start = perf_counter()
            xtest.fake_input(connection, X.KeyPress, key)
            xtest.fake_input(connection, X.KeyRelease, key)
            connection.flush()
            return start

        try:
            yield send
        finally:
            connection.close()
