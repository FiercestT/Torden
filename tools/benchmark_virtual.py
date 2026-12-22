"""Private Linux display for comparing two Torden builds without touching a live desktop."""

from contextlib import contextmanager, ExitStack
import os
import secrets
import select
import socket
import struct
import subprocess
from time import perf_counter

from Xlib import display, error, X, XK
from Xlib.ext import xtest

if __package__:
    from . import frame_capture
else:
    import frame_capture


def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


class Desktop:
    def __init__(self, connection, platform, weston):
        self.connection = connection
        self.platform = platform
        self.weston = weston
        self.pid_atom = connection.intern_atom("_NET_WM_PID")

    def launch(self, *args):
        return self.platform.launch(*args, virtual=self)

    def find(self, pid):
        if self.weston and self.weston.poll() is not None:
            raise RuntimeError("The nested Weston server exited.")
        for w in self.connection.screen().root.query_tree().children:
            try:
                if w.get_attributes().map_state != X.IsViewable:
                    continue
                if self.weston:
                    if "weston" in str(w.get_wm_class()).lower():
                        return w
                else:
                    owner = w.get_full_property(self.pid_atom, X.AnyPropertyType)
                    if owner and owner.value[0] == pid:
                        return w
            except error.BadWindow:
                continue

    def capture(self, pid):
        window = frame_capture.wait_window(lambda: self.find(pid))
        window.set_input_focus(X.RevertToParent, X.CurrentTime)
        window.warp_pointer(75, 265)
        self.connection.sync()
        return frame_capture.capture(x11_window=window.id)

    @contextmanager
    def keyboard(self, pid):
        window = frame_capture.wait_window(lambda: self.find(pid))
        key = self.connection.keysym_to_keycode(XK.XK_Right)

        def send():
            if self.connection.get_input_focus().focus != window:
                raise RuntimeError("Test window lost focus.")
            start = perf_counter()
            xtest.fake_input(self.connection, X.KeyPress, key)
            xtest.fake_input(self.connection, X.KeyRelease, key)
            self.connection.flush()
            return start
        yield send


@contextmanager
def desktop(folder, backend, platform):
    # Xvfb chooses an unused display and reports it through a private pipe.
    # Use a fresh local-host cookie because the display number isn't known yet.
    authority = folder / "Xauthority"
    fields = (socket.gethostname().encode(), b"", b"MIT-MAGIC-COOKIE-1", secrets.token_bytes(16))
    authority.write_bytes(struct.pack(">H", 256) +
                          b"".join(struct.pack(">H", len(s)) + s for s in fields))
    authority.chmod(0o600)
    keys = ("DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "XDG_RUNTIME_DIR",
            "XDG_CURRENT_DESKTOP", "DBUS_SESSION_BUS_ADDRESS")
    saved = {k: os.environ[k] for k in keys if k in os.environ}
    try:
        with ExitStack() as cleanup:
            for k in keys:
                os.environ.pop(k, None)
            os.environ.update(XAUTHORITY=str(authority), XDG_RUNTIME_DIR=str(folder))
            read, write = os.pipe()
            with os.fdopen(read, "rb") as reader:
                with os.fdopen(write, "wb"):
                    xvfb = subprocess.Popen(["Xvfb", "-displayfd", str(write), "-auth", authority,
                                             "-nolisten", "tcp", "-noreset", "-screen", "0", "1680x1000x24",
                                             "-dpi", "96"], pass_fds=(write,))
                    cleanup.callback(stop, xvfb)
                if not select.select([reader], [], [], 8)[0]:
                    raise RuntimeError("Xvfb did not start.")
                number = reader.readline(12).strip()
                if not number.isdigit() or xvfb.poll() is not None:
                    raise RuntimeError("No private X11 display available.")
            os.environ["DISPLAY"] = ":" + number.decode()
            connection = display.Display()
            cleanup.callback(connection.close)
            weston = None
            if backend == "wayland":
                weston = subprocess.Popen(["weston", "--backend=x11-backend.so", "--renderer=pixman",
                    "--shell=kiosk-shell.so", "--idle-time=0", "--socket=fjord-bench", "--no-config",
                    "--width=1230", "--height=722", "--log=" + str(folder / "weston.log")])
                cleanup.callback(stop, weston)
                frame_capture.wait_window(lambda: (folder / "fjord-bench").is_socket())
                os.environ["WAYLAND_DISPLAY"] = "fjord-bench"
            yield Desktop(connection, platform, weston)
    finally:
        for k in keys:
            os.environ.pop(k, None)
        os.environ.update(saved)
