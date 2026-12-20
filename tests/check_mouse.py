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


def check(hwnd):
    thread, _ = win32process.GetWindowThreadProcessId(hwnd)
    inside = win32api.MAKELONG(80, 120)
    outside = win32api.MAKELONG(win32gui.GetClientRect(hwnd)[2] + 40, 140)

    def send(message, wparam=0, lparam=0):
        win32gui.SendMessageTimeout(hwnd, message, wparam, lparam, win.SMTO_ABORTIFHUNG | win.SMTO_BLOCK, 1500)

    def expect(label, captured):
        info = GuiThreadInfo()
        info.size = ctypes.sizeof(info)
        # The window procedure queues input for Torden's SDL event loop.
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
    env = dict(os.environ, APPDATA=home, LOCALAPPDATA=home, USERPROFILE=home, HOME=home, SHELL="cmd.exe")
    process, _, pid, _ = win32process.CreateProcess(str(exe), None, None, None, False, 0, env, home, startup)
    hwnd = None
    try:
        ctypes.windll.user32.WaitForInputIdle(int(process), 5000)
        deadline = time.monotonic() + 5
        while not hwnd and time.monotonic() < deadline:
            hwnd = next((w for w in desktop.EnumDesktopWindows()
                         if win32process.GetWindowThreadProcessId(w)[1] == pid
                         and win32gui.IsWindowVisible(w) and win32gui.GetClassName(w) == "SDL_app"), None)
            if not hwnd:
                time.sleep(0.05)
        if not hwnd:
            raise RuntimeError("Torden window did not open")
        # SDL can sample the real cursor before processing a synthetic press.
        # Put the private window's test cell under it, even near a screen edge.
        win32gui.SetWindowPos(hwnd, 0, cursor_x-80, cursor_y-120, 0, 0,
                              win.SWP_NOSIZE | win.SWP_NOZORDER | win.SWP_NOACTIVATE)
        check(hwnd)
    finally:
        if hwnd and win32gui.IsWindow(hwnd):
            win32gui.PostMessage(hwnd, win.WM_CLOSE, 0, 0)
        if win32event.WaitForSingleObject(process, 3000) != win.WAIT_OBJECT_0:
            win32process.TerminateProcess(process, 1)
            raise RuntimeError("Torden did not respond to close")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as home:
        main(Path(sys.argv[1]).resolve(strict=True), home)
