"""Windows regression check: python tests/check_mouse.py build/win-x64/Torden.exe (requires pywin32)."""

import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import sys
import tempfile
import time
import uuid

import win32api
import win32con as win
import win32event
import win32gui
import win32process
import win32service


class GuiThreadInfo(ctypes.Structure):
    _fields_ = [
        ("size", wintypes.DWORD), ("flags", wintypes.DWORD),
        ("active", wintypes.HWND), ("focus", wintypes.HWND),
        ("capture", wintypes.HWND), ("menu", wintypes.HWND),
        ("move", wintypes.HWND), ("caret", wintypes.HWND),
        ("rect", wintypes.RECT),
    ]


def resize_probe():
    """A full-screen app that repaints only the clicked cell until it sees a resize."""
    import msvcrt
    import re

    for fd, mode in ((0, 0x0200), (1, 0x0007)):  # raw VT input and VT output
        if not ctypes.windll.kernel32.SetConsoleMode(wintypes.HANDLE(msvcrt.get_osfhandle(fd)), mode):
            raise ctypes.WinError()
    initial = os.get_terminal_size()
    os.write(1, b"\033[?1049h\033[?25l\033[?1000h\033[?1006h\033[48;2;0;0;255m\033[2J\033[5;8H")
    # Reading the console dimensions causes ConPTY to query and echo the
    # cursor. Neither control is a repaint for the temporary dimensions.
    while os.get_terminal_size() == initial:
        time.sleep(0.005)
    (Path.home() / "small").touch()
    while os.get_terminal_size() != initial:
        time.sleep(0.005)
    report = b""
    while not (press := re.search(rb"\033\[<0;(\d+);(\d+)M", report)):
        chunk = os.read(0, 128)
        if not chunk:
            return
        report += chunk
    col, row = press.groups()
    os.write(1, b"\033[%s;%sH\033[48;2;255;0;0m " % (row, col))
    while os.get_terminal_size() == initial:
        time.sleep(0.02)
    os.write(1, b"\033[48;2;0;255;0m\033[2J")
    # Leave the final frame visible until the harness closes the console.
    while os.read(0, 128):
        pass


def check_resize(hwnd, send, home):
    ctypes.windll.user32.SetThreadDpiAwarenessContext(-4)  # use the same pixels as Fjord
    # Force a smaller restore rectangle even on a small CI desktop.
    win32gui.SetWindowPos(hwnd, 0, 0, 0, 500, 320, win.SWP_NOZORDER | win.SWP_NOACTIVATE)
    send(win.WM_SYSCOMMAND, win.SC_MAXIMIZE)
    width, height = win32gui.GetClientRect(hwnd)[2:]
    middle = width // 2, height // 2
    corner = width - 80, height - 80
    dc = win32gui.GetDC(hwnd)
    copy = win32gui.CreateCompatibleDC(dc)
    bitmap = win32gui.CreateCompatibleBitmap(dc, width, height)
    old = win32gui.SelectObject(copy, bitmap)

    def expect(label, *samples):
        deadline = time.monotonic() + 4
        pixels = []
        while time.monotonic() < deadline:
            time.sleep(0.03)
            if not ctypes.windll.user32.PrintWindow(int(hwnd), int(copy), 2):  # PW_RENDERFULLCONTENT
                raise ctypes.WinError()
            pixels = [win32gui.GetPixel(copy, *point) for point, _ in samples]
            if pixels == [color for _, color in samples]:
                print("PASS", label)
                return
        raise AssertionError(f"{label}: unexpected pixels {pixels}")

    try:
        for ch in '"%TEST_PYTHON%" -B "%TEST_SCRIPT%" --resize-probe':
            send(win.WM_CHAR, ord(ch))
        send(win.WM_KEYDOWN, win.VK_RETURN, 0x1c0001)
        send(win.WM_KEYUP, win.VK_RETURN, 0xc01c0001)
        blue = win32api.RGB(0, 0, 255)
        expect("maximized alternate screen", (middle, blue), (corner, blue))

        # Snap back to the same size without an intervening repaint.
        send(win.WM_ENTERSIZEMOVE)
        send(win.WM_SYSCOMMAND, win.SC_RESTORE)
        deadline = time.monotonic() + 4
        while not (Path(home) / "small").exists():
            if time.monotonic() >= deadline:
                raise AssertionError("app did not receive the smaller dimensions during the drag")
            time.sleep(0.005)
        send(win.WM_SYSCOMMAND, win.SC_MAXIMIZE)
        send(win.WM_EXITSIZEMOVE)
        pos = win32api.MAKELONG(*middle)
        send(win.WM_LBUTTONDOWN, win.MK_LBUTTON, pos)
        send(win.WM_LBUTTONUP, 0, pos)
        expect("click after snap preserves untouched cells", (middle, win32api.RGB(255, 0, 0)), (corner, blue))
        send(win.WM_SYSCOMMAND, win.SC_RESTORE)
        expect("settled restore reaches the app", ((200, 150), win32api.RGB(0, 255, 0)))
    finally:
        win32gui.SelectObject(copy, old)
        win32gui.DeleteObject(bitmap)
        win32gui.DeleteDC(copy)
        win32gui.ReleaseDC(hwnd, dc)


def check(hwnd, home):
    thread, _ = win32process.GetWindowThreadProcessId(hwnd)
    inside = win32api.MAKELONG(80, 120)
    outside = win32api.MAKELONG(win32gui.GetClientRect(hwnd)[2] + 40, 140)

    def send(message, wparam=0, lparam=0):
        win32gui.SendMessageTimeout(hwnd, message, wparam, lparam, win.SMTO_ABORTIFHUNG | win.SMTO_BLOCK, 1500)

    def expect(label, captured):
        info = GuiThreadInfo()
        info.size = ctypes.sizeof(info)
        # The window procedure queues input for the Fjord event loop.
        deadline = time.monotonic() + 1
        while time.monotonic() < deadline:
            time.sleep(0.05)
            if not ctypes.windll.user32.GetGUIThreadInfo(thread, ctypes.byref(info)):
                raise ctypes.WinError()
            if info.capture == (int(hwnd) if captured else None):
                print("PASS", label)
                return
        raise AssertionError(f"{label}: unexpected capture owner {info.capture}")

    expect("startup", False)
    send(win.WM_MOUSEMOVE, 0, inside)
    send(win.WM_LBUTTONDOWN, win.MK_LBUTTON, inside)
    expect("selection starts", True)
    send(win.WM_MOUSEMOVE, win.MK_LBUTTON, outside)
    expect("drag outside with button held", True)
    send(win.WM_LBUTTONUP, 0, outside)
    expect("normal release", False)

    def release(label, *messages):
        send(win.WM_LBUTTONDOWN, win.MK_LBUTTON, inside)
        expect("selection starts", True)
        for message in messages:
            send(*message)
        expect(label, False)

    release("missed mouse-up", (win.WM_MOUSEMOVE, 0, outside))
    release("release with side button held", (win.WM_LBUTTONUP, 0x20, inside))
    release("Escape", (win.WM_KEYDOWN, win.VK_ESCAPE), (win.WM_KEYUP, win.VK_ESCAPE))
    release("deactivation", (win.WM_ACTIVATE, win.WA_INACTIVE))
    send(win.WM_ACTIVATE, win.WA_ACTIVE)
    release("focus loss", (win.WM_KILLFOCUS,))
    send(win.WM_SETFOCUS)
    check_resize(hwnd, send, home)


def main(exe, home):
    # Use a private desktop without switching to it. All test messages go
    # directly to the window belonging to this process, never the real mouse.
    cursor_x, cursor_y = win32api.GetCursorPos()
    name = "TordenTest" + uuid.uuid4().hex
    desktop = win32service.CreateDesktop(name, 0, 0x1FF, None)
    desktop.SetThreadDesktop()
    startup = win32process.STARTUPINFO()
    startup.lpDesktop = "WinSta0\\" + name
    # Use a fresh profile for both the shell and Torden's saved window size.
    env = dict(os.environ, APPDATA=home, LOCALAPPDATA=home, USERPROFILE=home, HOME=home, SHELL="cmd.exe",
               TEST_PYTHON=sys.executable, TEST_SCRIPT=str(Path(__file__).resolve()))
    process, _, pid, _ = win32process.CreateProcess(str(exe), None, None, None, False, 0, env, home, startup)
    hwnd = None
    try:
        ctypes.windll.user32.WaitForInputIdle(int(process), 5000)
        deadline = time.monotonic() + 5
        while not hwnd and time.monotonic() < deadline:
            hwnd = next((w for w in desktop.EnumDesktopWindows()
                         if win32process.GetWindowThreadProcessId(w)[1] == pid
                         and win32gui.IsWindowVisible(w) and win32gui.GetClassName(w) == "Fjord.NativeWindow.1"), None)
            if not hwnd:
                time.sleep(0.05)
        if not hwnd:
            raise RuntimeError("Torden window did not open")
        # Put the private window's test cell under the actual cursor.
        win32gui.SetWindowPos(hwnd, 0, cursor_x-80, cursor_y-120, 0, 0,
                              win.SWP_NOSIZE | win.SWP_NOZORDER | win.SWP_NOACTIVATE)
        check(hwnd, home)
    finally:
        if hwnd and win32gui.IsWindow(hwnd):
            win32gui.PostMessage(hwnd, win.WM_CLOSE, 0, 0)
        if win32event.WaitForSingleObject(process, 3000) != win.WAIT_OBJECT_0:
            win32process.TerminateProcess(process, 1)
            raise RuntimeError("Torden did not respond to close")


if __name__ == "__main__":
    if sys.argv[1:] == ["--resize-probe"]:
        resize_probe()
        sys.exit()
    with tempfile.TemporaryDirectory() as home:
        main(Path(sys.argv[1]).resolve(strict=True), home)
