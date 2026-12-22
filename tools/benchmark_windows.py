"""Windows benchmark launches (64-bit Python, psutil and pywin32).

Use a GPU-enabled desktop at 100% scale with room for a 1230 x 722 window.
Leave the new window visible and the keyboard idle. Use wezterm-gui.exe and
an unpacked Windows Terminal release ZIP (1.17+), never the Store's wt.exe.
Torden uses its software default. WezTerm and Alacritty use OpenGL; Windows
Terminal requests hardware rendering. Alacritty loads the bundled fonts
temporarily for the desktop session.
"""

from contextlib import contextmanager, ExitStack, suppress
import ctypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from time import perf_counter, sleep
import winreg

import psutil
import win32api as api
import win32con as win
import win32console as console
import win32event
import win32file
import win32gui as gui
import win32job as jobs
import win32process as process


ROOT = Path(__file__).resolve().parents[1]
CMD = Path(api.GetSystemDirectory()) / "cmd.exe"
FONTS = ROOT / "assets/fonts"
APPS = {
    "alacritty": ("Alacritty", "alacritty.exe"),
    "wezterm": ("WezTerm", "wezterm-gui.exe"),
    "windows-terminal": ("Windows Terminal", "WindowsTerminal.exe"),
}


def _portable(exe):
    if (exe.name.lower() != "windowsterminal.exe" or "windowsapps" in map(str.lower, exe.parts)
            or (exe.parent / "AppxManifest.xml").exists()
            or not (exe.parent / "OpenConsole.exe").is_file()
            or not (exe.parent / "Microsoft.UI.Xaml.dll").is_file()):
        return False
    try:
        version = api.GetFileVersionInfo(str(exe), "\\")["FileVersionMS"]
    except api.error:
        return False
    return version >= (1 << 16) + 17 and sys.getwindowsversion().build >= 19041


def find(name):
    if name == "torden":
        return ROOT / "build/win-x64/Torden.exe"
    if name not in APPS:
        raise RuntimeError("Windows supports --torden, --baseline EXE, --alacritty, --wezterm and --windows-terminal.")
    directory, binary = APPS[name]
    user = Path(os.environ["LOCALAPPDATA"]) / "Programs"
    system = Path(os.environ["ProgramFiles"])
    paths = []
    paths.extend(Path(p.strip('"')) for p in os.get_exec_path())
    paths.extend([system / directory, user / directory, Path.home() / "scoop/apps" / name / "current"])
    if name == "windows-terminal":
        paths.extend([system / "WindowsTerminal", user / "WindowsTerminal"])
    for path in paths:
        exe = path / binary
        if exe.is_absolute() and exe.is_file():
            exe = exe.resolve()
            if name != "windows-terminal" or _portable(exe):
                return exe
    return None


def _probe(folder):
    # Quote every path, including paths without spaces containing cmd operators.
    # Reject expansion syntax even when the caller has enabled delayed expansion.
    script = ROOT / "tools/benchmark.py"
    command = f'"{sys.executable}" -B -u "{script}" --probe "{folder}"'
    if any(c in command for c in "%!\r\n") or command.count('"') != 6:
        raise RuntimeError("Unsafe path for the cmd.exe benchmark command")
    return command


def _windows_terminal(exe, home):
    # Unpackaged instances use the executable path to distinguish installations.
    # Never share settings, state, or an existing window with another instance.
    if not _portable(exe) or home.resolve().is_relative_to(exe.parent):
        raise RuntimeError("Use WindowsTerminal.exe from a separate Windows Terminal 1.17+ ZIP.")

    def ignore(directory, names):
        return [n for n in names if n.lower() in ("settings", ".portable") or
                (Path(directory) / n).lstat().st_file_attributes & win.FILE_ATTRIBUTE_REPARSE_POINT]

    app = home / "wt"
    if not app.exists():
        shutil.copytree(exe.parent, app, ignore=ignore)
        (app / ".portable").touch()
        (app / "settings").mkdir()
        for font in FONTS.glob("JetBrainsMono-*.ttf"):
            shutil.copyfile(font, app / font.name)
    guid = "{1446fd51-deab-4669-bddb-5d5ecbce1524}"
    profile = dict(guid=guid, name="TordenBench", commandline=str(CMD), startingDirectory=str(home),
                   font=dict(face="JetBrains Mono", size=12), historySize=10000,
                   scrollbarState="hidden", padding="12, 22, 12, 22", closeOnExit="always")
    sources = ("Wsl", "PowershellCore", "VisualStudio", "Azure", "SSH")
    settings = dict(defaultProfile=guid, initialCols=120, initialRows=30, alwaysShowTabs=False,
                    confirmCloseAllTabs=False, profiles={"list": [profile]},
                    disabledProfileSources=["Windows.Terminal." + source for source in sources])
    settings["rendering.software"] = False
    (app / "settings/settings.json").write_text(json.dumps(settings), encoding="utf-8")
    # Passing an explicit command makes WT inherit PROMPT and TORDEN_BENCH.
    return [app / exe.name, "-w", "new", "new-tab", "-p", profile["name"], CMD, "/d"]


def _command(name, exe, home, cleanup):
    if name in ("torden", "baseline"):
        # Torden launches the system cmd.exe without /d. Refuse startup hooks.
        for hive in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
            try:
                with winreg.OpenKey(hive, r"Software\Microsoft\Command Processor") as key:
                    if winreg.QueryValueEx(key, "AutoRun")[0]:
                        raise RuntimeError("Torden benchmark requires cmd.exe without AutoRun.")
            except FileNotFoundError:
                pass
        config = home / "Torden"
        config.mkdir(exist_ok=True)
        (config / "shell").write_bytes(b"Command Prompt\n")
        (config / "font").write_bytes(b"JetBrains Mono\n12\n")
        (config / "window").write_bytes(b"1230x722 0\n")
        return [exe]
    if name == "alacritty":
        gdi = ctypes.windll.gdi32
        for font in FONTS.glob("JetBrainsMono-*.ttf"):
            if not gdi.AddFontResourceExW(str(font), 0, None):
                raise RuntimeError(f"Cannot load {font}")
            cleanup.callback(gdi.RemoveFontResourceExW, str(font), 0, None)
        config = home / "alacritty.toml"
        config.write_text('[window]\ndimensions={columns=120,lines=30}\npadding={x=12,y=22}\n'
                          'decorations="None"\n[scrolling]\nhistory=10000\n[font]\n'
                          'normal={family="JetBrains Mono"}\noffset={x=1,y=1}\nsize=12\n')
        return [exe, "--config-file", config, "-e", CMD, "/d"]
    if name == "wezterm":
        config = home / "wezterm.lua"
        config.write_text('local w=require("wezterm")\nreturn {font=w.font("JetBrains Mono"),'
                          f'font_dirs={{{json.dumps(FONTS.as_posix(), ensure_ascii=False)}}},'
                          'font_size=12, initial_cols=120, initial_rows=30, scrollback_lines=10000,'
                          'window_padding={left=12,right=12,top=22,bottom=22},window_decorations="NONE",'
                          'enable_tab_bar=false,check_for_updates=false,front_end="OpenGL",'
                          'window_close_confirmation="NeverPrompt"}', encoding="utf-8")
        return [exe, "--config-file", config, "start", "--always-new-process",
                "--no-auto-connect", "--", CMD, "/d"]
    if name == "windows-terminal":
        return _windows_terminal(exe, home)
    raise RuntimeError(f"Unsupported Windows terminal: {name}")


def _members(job):
    return jobs.QueryInformationJobObject(job, jobs.JobObjectBasicProcessIdList)


def _window(pid, handle):
    found = []

    def visit(hwnd, _):
        if process.GetWindowThreadProcessId(hwnd)[1] == pid and gui.IsWindowVisible(hwnd):
            width, height = gui.GetClientRect(hwnd)[2:]
            if width > 500 and height > 260:
                found.append(hwnd)
        return True

    deadline = perf_counter() + 5
    while perf_counter() < deadline:
        if win32event.WaitForSingleObject(handle, 0) != win.WAIT_TIMEOUT:
            raise RuntimeError("Terminal exited before creating its own window.")
        gui.EnumWindows(visit, None)
        if len(found) > 1:
            raise RuntimeError("Multiple benchmark windows")
        if found:
            return found[0]
        sleep(.005)
    raise TimeoutError("No visible window belonging to the launched terminal.")


@contextmanager
def launch(name, exe, folder, prompt, backend):
    if backend != "auto":
        raise RuntimeError("Use --backend auto on Windows.")
    home = folder.parent
    with ExitStack() as cleanup:
        args = _command(name, exe.resolve(strict=True), home, cleanup)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("WT_", "SDL_", "FJORD_", "TERM", "WEZTERM_", "ALACRITTY_", "XDG_"))}
        paths = ("APPDATA", "LOCALAPPDATA", "USERPROFILE", "HOME", "TEMP", "TMP", "XDG_CONFIG_HOME",
                 "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR")
        if name != "windows-terminal":  # WT uses .portable and needs the OS's known folders.
            env.update(dict.fromkeys(paths, str(home)))
        env.update(SHELL=str(CMD), COMSPEC=str(CMD), PROMPT=prompt.replace("\x1b", "$E") + "$P$G",
                   TORDEN_BENCH=_probe(folder), SDL_WINDOW_ACTIVATE_WHEN_SHOWN="0")
        # Suspend before assigning the private job so even short-lived launchers
        # cannot leave an untracked helper or shell behind.
        job = jobs.CreateJobObject(None, "")
        cleanup.callback(job.Close)
        kind = jobs.JobObjectExtendedLimitInformation
        limits = jobs.QueryInformationJobObject(job, kind)
        limits["BasicLimitInformation"]["LimitFlags"] = jobs.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        jobs.SetInformationJobObject(job, kind, limits)
        startup = process.STARTUPINFO()
        startup.dwFlags = win.STARTF_USESHOWWINDOW
        startup.wShowWindow = win.SW_SHOWNOACTIVATE
        flags = win.CREATE_SUSPENDED | win.CREATE_UNICODE_ENVIRONMENT
        exe, command = str(args[0]), subprocess.list2cmdline(args)
        started = perf_counter()
        handle, thread, pid, _ = process.CreateProcess(
            exe, command, None, None, False, flags, env, str(home), startup)
        cleanup.callback(handle.Close)
        cleanup.callback(thread.Close)
        try:
            jobs.AssignProcessToJobObject(job, handle)
        except BaseException:
            process.TerminateProcess(handle, 1)
            win32event.WaitForSingleObject(handle, 5000)
            raise
        hwnd = None
        try:
            process.ResumeThread(thread)
            hwnd = _window(pid, handle)
            shell = _shell(job, pid, folder, wait=True)

            @contextmanager
            def keyboard():
                _start_probe(job, pid, shell, folder)
                yield lambda: _send(job, pid, hwnd)

            yield pid, shell, hwnd, started, keyboard
        finally:
            if hwnd and gui.IsWindow(hwnd) and process.GetWindowThreadProcessId(hwnd)[1] == pid:
                gui.PostMessage(hwnd, win.WM_CLOSE, 0, 0)
                win32event.WaitForSingleObject(handle, 500)
            jobs.TerminateJobObject(job, 1)
            win32event.WaitForSingleObject(handle, 5000)
            # A helper may still be holding a DLL in the temporary WT copy.
            deadline = perf_counter() + 5
            while _members(job):
                if perf_counter() > deadline:
                    raise TimeoutError("Benchmark processes did not exit.")
                sleep(.01)


def _shell(job, pid, folder, wait=False):
    # The first visible WT window can precede the creation of its tab's shell.
    deadline = perf_counter() + (5 if wait else 0)
    terminal = psutil.Process(pid)
    while True:
        members = _members(job)
        if pid not in members:
            raise RuntimeError("Benchmark terminal exited")
        shells = [p for p in terminal.children(recursive=True)
                  if p.pid in members and p.name().lower() == "cmd.exe"]
        if shells or perf_counter() >= deadline:
            break
        sleep(.005)
    if (len(shells) != 1 or not CMD.samefile(shells[0].exe())
            or shells[0].environ().get("TORDEN_BENCH") != _probe(folder)):
        raise RuntimeError("Expected one isolated system cmd.exe under the benchmark terminal.")
    return shells[0].pid


def _start_probe(job, pid, shell_pid, folder):
    """Attach from a detached helper so the runner never leaves its own console."""
    me = api.GetCurrentProcess()
    query = api.DuplicateHandle(me, job, me, jobs.JOB_OBJECT_QUERY, True, 0)
    try:
        startup = subprocess.STARTUPINFO(lpAttributeList={"handle_list": [int(query)]})
        result = subprocess.run(
            [sys.executable, "-B", __file__, str(int(query)), str(pid), str(shell_pid), folder],
            creationflags=win.DETACHED_PROCESS, startupinfo=startup, timeout=5,
            stdin=subprocess.DEVNULL, capture_output=True, text=True)
        if result.returncode:
            raise RuntimeError(f"Cannot start benchmark probe: {result.stderr.strip()}")
    finally:
        query.Close()


def _buffer(name):
    share = win.FILE_SHARE_READ | win.FILE_SHARE_WRITE
    handle = win32file.CreateFile(name, win.GENERIC_READ | win.GENERIC_WRITE, share,
                                  None, win.OPEN_EXISTING, 0, None)
    return console.PyConsoleScreenBufferType(handle)


def _inject(job, pid, child, folder):
    # The helper only inherits a query handle to this otherwise unnamed job.
    # Keep a process handle open across AttachConsole to pin the shell PID.
    shell = api.OpenProcess(win.PROCESS_QUERY_INFORMATION, False, child)
    if job <= 0 or not jobs.IsProcessInJob(shell, job) or _shell(job, pid, folder) != child:
        raise RuntimeError("Console target is outside the benchmark job")
    # A Python virtual environment can launch a second process with its own console.
    with suppress(api.error):
        console.FreeConsole()
    console.AttachConsole(child)
    try:
        inp, out = _buffer("CONIN$"), _buffer("CONOUT$")
        info = out.GetConsoleScreenBufferInfo()
        size, pos = info["Size"], info["CursorPosition"]
        if (size.X, size.Y) != (120, 30):
            raise RuntimeError(f"Expected 120x30; got {size.X}x{size.Y}. Check fonts and scaling.")
        last = console.PyCOORDType((pos.X - 1) % size.X, pos.Y - (pos.X == 0))
        if (out.ReadConsoleOutputCharacter(1, last) != ">"
                or not inp.GetConsoleMode() & console.ENABLE_LINE_INPUT):
            raise RuntimeError("Expected an idle cmd.exe prompt")
        keys = []
        for char in "%TORDEN_BENCH%\r":
            key = console.PyINPUT_RECORDType(console.KEY_EVENT)
            key.Char, key.KeyDown, key.RepeatCount = char, True, 1
            key.VirtualKeyCode = win.VK_RETURN if char == "\r" else 0xE7  # VK_PACKET
            keys.append(key)
        if (set(console.GetConsoleProcessList()) != {child, os.getpid()}
                or any(e.EventType == console.KEY_EVENT for e in inp.PeekConsoleInput(128))):
            raise RuntimeError("Unexpected console client or pending keyboard input")
        if inp.WriteConsoleInput(keys) != len(keys):
            raise RuntimeError("Incomplete console input")
    finally:
        console.FreeConsole()


def _recipient(pid, hwnd):
    if gui.GetClassName(hwnd) != "CASCADIA_HOSTING_WINDOW_CLASS":
        return hwnd
    sites, bridges = [], []

    def visit(child, _):
        if process.GetWindowThreadProcessId(child)[1] == pid and gui.IsWindowVisible(child):
            name = gui.GetClassName(child)
            if name in ("Windows.UI.Input.InputSite.WindowClass",
                        "Microsoft.UI.Input.InputSite.WindowClass"):
                sites.append(child)
            elif name in ("Windows.UI.Composition.DesktopWindowContentBridge",
                          "Microsoft.UI.Content.DesktopChildSiteBridge"):
                bridges.append(child)
        return True

    gui.EnumChildWindows(hwnd, visit, None)
    candidates = sites or bridges or [hwnd]
    if len(candidates) != 1:
        raise RuntimeError("Ambiguous Windows Terminal input window")
    return candidates[0]


def _send(job, pid, hwnd):
    """Post one extended Right key pair directly to the launched window."""
    if pid not in _members(job):
        raise RuntimeError("Invalid benchmark window")
    target = _recipient(pid, hwnd)
    thread, owner = process.GetWindowThreadProcessId(target)

    def check():
        if (owner != pid or process.GetWindowThreadProcessId(hwnd)[1] != pid
                or tuple(process.GetWindowThreadProcessId(target)) != (thread, pid)
                or (target != hwnd and not gui.IsChild(hwnd, target))):
            raise RuntimeError("Benchmark input window changed owner")

    if (gui.IsIconic(hwnd) or not gui.IsWindowVisible(target)
            or not gui.IsWindowEnabled(hwnd) or not gui.IsWindowEnabled(target)):
        raise RuntimeError("Terminal is hidden, minimized or disabled")
    scan = api.MapVirtualKey(win.VK_RIGHT, 0, api.GetKeyboardLayout(thread))
    modifiers = (win.VK_SHIFT, win.VK_CONTROL, win.VK_MENU, win.VK_LWIN, win.VK_RWIN)
    if not 0 < scan < 256 or any(api.GetAsyncKeyState(k) & 0x8000 for k in modifiers):
        raise RuntimeError("Cannot send an unmodified Right arrow")
    down = 1 | (scan << 16) | (1 << 24)
    check()
    started = perf_counter()
    gui.PostMessage(target, win.WM_KEYDOWN, win.VK_RIGHT, down)
    check()
    gui.PostMessage(target, win.WM_KEYUP, win.VK_RIGHT, down | 0xC0000000)
    return started


if __name__ == "__main__":
    if len(sys.argv) != 5:
        raise SystemExit("Run tools/benchmark.py to launch a benchmark.")
    _inject(*map(int, sys.argv[1:4]), Path(sys.argv[4]))
