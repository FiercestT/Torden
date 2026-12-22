"""Window observers for the terminal benchmark. Retain only sampled pixels in memory."""

from contextlib import contextmanager, suppress
import os
from queue import Empty, Full, Queue
import sys
from time import perf_counter, sleep


def colors(index):
    """Distinct top and bottom markers, using colors from the 256-color cube."""
    red = 95 + 40 * (index % 5)
    green = 95 + 40 * (index // 5)
    return (red, green, 0), (red, green, 215)


def matches(bgr, index):
    """Require solid, vertically separated patches in the same captured frame."""
    import numpy as np

    if min(bgr.shape[:2]) < 6:
        return False

    def patch(rgb):
        mask = np.ones(bgr.shape[:2], dtype=bool)
        for channel, value in enumerate(reversed(rgb)):
            plane = bgr[:, :, channel]
            mask &= (plane >= max(0, value - 4)) & (plane <= min(255, value + 4))
        mask = mask[:-1] & mask[1:]
        return mask[:, :-3] & mask[:, 1:-2] & mask[:, 2:-1] & mask[:, 3:]

    top, bottom = map(patch, colors(index))
    if not top.any() or not bottom.any():
        return False
    separation = len(top) - 1 - bottom[::-1].argmax(axis=0) - top.argmax(axis=0)
    return bool((top.any(axis=0) & bottom.any(axis=0) & (separation >= 4)).any())


@contextmanager
def windows(hwnd):
    import ctypes
    from windows_capture import WindowsCapture

    if not hwnd:
        foreground = ctypes.windll.user32.GetForegroundWindow
        foreground.restype = ctypes.c_void_p
        hwnd = foreground()
    if not hwnd:
        raise RuntimeError("Focus the terminal before running the benchmark.")
    frames = Queue(maxsize=3)
    session = WindowsCapture(window_hwnd=int(hwnd), cursor_capture=False)

    @session.event
    def on_frame_arrived(frame, control):
        # The mapped texture is only valid during this callback.
        item = perf_counter(), frame.frame_buffer[::4, ::4, :3].copy()
        try:
            frames.put_nowait(item)
        except Full:
            try:
                frames.get_nowait()
            except Empty:
                pass
            frames.put_nowait(item)

    @session.event
    def on_closed():
        pass

    controller = session.start_free_threaded()
    try:
        yield frames.get
    finally:
        controller.stop()


@contextmanager
def gnome(monitor=False):
    """Watch the primary display during launch, then bind to the focused window."""
    import gi
    import numpy as np
    gi.require_version("Gst", "1.0")
    gi.require_version("GstApp", "1.0")
    from gi.repository import Gio, GLib, Gst, GstApp  # GstApp registers try_pull_sample.

    Gst.init(None)
    name = "org.gnome.Mutter.ScreenCast"
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)

    def call(path, interface, method, args=None):
        return bus.call_sync(name, path, name + interface, method, args, None,
                             Gio.DBusCallFlags.NONE, 3000, None).unpack()

    props = GLib.Variant("(a{sv})", ({},))
    session, = call("/org/gnome/Mutter/ScreenCast", "", "CreateSession", props)
    pipeline = subscription = None
    try:
        if monitor:
            config = "org.gnome.Mutter.DisplayConfig"
            state = bus.call_sync(config, "/org/gnome/Mutter/DisplayConfig", config, "GetCurrentState",
                                  None, None, Gio.DBusCallFlags.NONE, 3000, None).unpack()
            connector = next(output[5][0][0] for output in state[2] if output[4])
            args = GLib.Variant("(sa{sv})", (connector, {}))
            path, = call(session, ".Session", "RecordMonitor", args)
        else:
            path, = call(session, ".Session", "RecordWindow", props)
        nodes = []
        subscription = bus.signal_subscribe(
            name, name + ".Stream", "PipeWireStreamAdded", path, None,
            Gio.DBusSignalFlags.NONE, lambda *args: nodes.extend(args[5].unpack()))
        call(session, ".Session", "Start")
        deadline = perf_counter() + 3
        while not nodes:
            if perf_counter() > deadline:
                raise TimeoutError("No PipeWire window stream.")
            GLib.MainContext.default().iteration(False)
            sleep(.001)
        pipeline = Gst.parse_launch(
            f"pipewiresrc path={nodes[0]} ! videoconvert ! video/x-raw,format=BGRx ! "
            "appsink name=frames sync=false max-buffers=3 drop=true")
        sink = pipeline.get_by_name("frames")
        pipeline.set_state(Gst.State.PLAYING)

        def read(timeout):
            sample = sink.try_pull_sample(int(timeout * Gst.SECOND))
            when = perf_counter()
            if sample is None:
                error = pipeline.get_bus().pop_filtered(Gst.MessageType.ERROR)
                if error:
                    raise RuntimeError(error.parse_error()[0].message)
                raise Empty
            dims = sample.get_caps().get_structure(0)
            w, h = dims.get_value("width"), dims.get_value("height")
            buffer = sample.get_buffer()
            data = buffer.extract_dup(0, buffer.get_size())
            if len(data) < w * h * 4 or len(data) % (4 * h):
                raise Empty
            return when, np.frombuffer(data, dtype=np.uint8).reshape(h, -1, 4)[::4, :w:4, :3]

        yield read
    finally:
        if pipeline is not None:
            pipeline.set_state(Gst.State.NULL)
        if subscription is not None:
            bus.signal_unsubscribe(subscription)
        # Mutter may already have removed the session when the window closed.
        with suppress(GLib.Error):
            call(session, ".Session", "Stop")


def wait_window(find):
    # The shell can start before the compositor has mapped the new window.
    deadline = perf_counter() + 5
    while perf_counter() < deadline:
        window = find()
        if window:
            return window
        sleep(.005)
    raise TimeoutError("No visible terminal window. Keep the test window focused.")


@contextmanager
def x11(pid=None, window_id=None):
    import numpy as np
    from Xlib import X, display

    connection = display.Display()
    try:
        owner = connection.intern_atom("_NET_WM_PID")

        def focused():
            window = connection.get_input_focus().focus
            if hasattr(window, "get_image"):
                prop = window.get_full_property(owner, X.AnyPropertyType)
                if pid is None or (prop and prop.value[0] == pid):
                    return window

        window = connection.create_resource_object("window", window_id) if window_id else wait_window(focused)
        size = window.get_geometry()

        def read(timeout):
            image = window.get_image(0, 0, size.width, size.height, X.ZPixmap, 0xffffffff)
            when = perf_counter()
            if len(image.data) != size.width * size.height * 4:
                raise RuntimeError("Expected an X11 window with 32-bit pixels.")
            pixels = np.frombuffer(image.data, dtype=np.uint8).reshape(size.height, size.width, 4)
            return when, pixels[::4, ::4, :3]

        yield read
    finally:
        connection.close()


@contextmanager
def macos(pid=None):
    import numpy as np
    import Quartz
    from PIL import ImageGrab

    flags = Quartz.kCGWindowListOptionOnScreenOnly | Quartz.kCGWindowListExcludeDesktopElements

    def find():
        windows = Quartz.CGWindowListCopyWindowInfo(flags, Quartz.kCGNullWindowID)
        return next((w["kCGWindowNumber"] for w in windows if w["kCGWindowLayer"] == 0
                     and (pid is None or w["kCGWindowOwnerPID"] == pid)), None)

    window = wait_window(find)

    def read(timeout):
        image = ImageGrab.grab(window=window)
        return perf_counter(), np.asarray(image.convert("RGB"))[::4, ::4, ::-1]

    yield read


@contextmanager
def capture(hwnd=None, *, monitor=False, x11_window=None):
    if x11_window:
        source = x11(window_id=x11_window)
    elif os.name == "nt":
        source = windows(hwnd)
    elif sys.platform == "darwin":
        source = macos(hwnd)
    elif sys.platform == "linux" and "GNOME" in os.getenv("XDG_CURRENT_DESKTOP", "").upper():
        source = gnome(monitor=monitor)
    elif os.getenv("DISPLAY") and (hwnd or not os.getenv("WAYLAND_DISPLAY")):
        source = x11(hwnd)
    else:
        raise SystemExit("No supported window capture backend for this desktop.")

    with source as read:
        if monitor:
            # Make startup independent of PipeWire setup and reject a stale prompt.
            try:
                _, pixels = read(3)
            except Empty:
                raise TimeoutError("No initial monitor frame.") from None
            if matches(pixels, 0):
                raise RuntimeError("A previous benchmark window is still visible.")

        def wait(index, start):
            while (timeout := start + 5 - perf_counter()) > 0:
                try:
                    when, pixels = read(timeout)
                except Empty:
                    continue
                if when > start and matches(pixels, index):
                    return when
            raise TimeoutError(f"Missing rendered markers for frame {index}. Keep the terminal focused and visible.")

        yield wait
