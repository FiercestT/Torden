"""Measure terminal output in captured frames. Keep the test window visible and focused.

  python tools/benchmark.py --kitty --alacritty --torden --rounds 10
  python tools/benchmark.py --torden --rounds 1
  python tools/benchmark.py --torden --baseline /path/to/SDL/Torden --rounds 10 --latency
  python tools/benchmark.py --torden --loaded --rounds 6
  python tools/benchmark.py --torden --backend wayland --virtual
  python tools/benchmark.py --torden /path/to/Torden --backend x11 --best --json runs.json

Select one or more terminals. Each flag accepts an optional executable path.
--torden selects this checkout's build. --baseline takes the old SDL
executable. With no flags, measure output here instead.
Use a quiet desktop, 100% scaling and enough room for a 120x30 window.
The benchmark sends Right arrows. On GNOME it samples the primary display
at startup and the focused window thereafter. Results contain timings and
private memory measurements only.

Each launch measures the first visible shell prompt, idle private RAM after
800 ms, input to visible response, 10,000 colored lines, full-screen rewrites
and private RAM after 1 s. Shell and workload processes are excluded. Input
and rewrite scores are medians of eight events after two warm-ups. Launch
order rotates each round. The comparison reports medians by default.
--latency also pools scored keys across launches and reports the median
and nearest-rank p95 for delivery to the child and the captured response.
--loaded runs a separate input test during continuous colored output. It
scores 12 keys per launch after two warm-ups and reports the writer's rate.

Requires NumPy, psutil and the following platform dependencies:
  Windows: 64-bit Python 3.10+, windows-capture 2.0.1+ and pywin32.
           Use wezterm-gui.exe for --wezterm. For --windows-terminal
           use WindowsTerminal.exe from an unpacked portable ZIP.
  GNOME: Bash, PyGObject, GStreamer with PipeWire and the Mutter desktop APIs
  Other X11 desktops: Bash and python-xlib
  Linux --virtual: Bash, python-xlib, Xvfb and (for Wayland) Weston
  macOS: Pillow 12.1+, pyobjc-framework-Quartz, JetBrains Mono and
         permission to record windows and deliver keyboard events
"""

import argparse
from contextlib import contextmanager, ExitStack, nullcontext
from itertools import islice
import json
import os
from pathlib import Path
import sys
from statistics import median
from tempfile import TemporaryDirectory
from time import perf_counter, sleep

if __package__:
    from . import frame_capture
else:
    import frame_capture


def logs():
    methods = ("GET", "POST", "GET", "PUT", "GET", "PATCH", "GET", "DELETE")
    for i in range(10000):
        if i % 71 == 0:
            status, color = "503 BUSY", 31
        elif i % 23 == 0:
            status, color = "429 LIMITED", 33
        elif i % 17 == 0:
            status, color = "404 MISSING", 33
        elif i % 7 == 0:
            status, color = "304 CACHED", 36
        else:
            status, color = ("201 CREATED" if i % 8 == 1 else "200 OK"), 32
        level = "ERROR" if color == 31 else "WARN" if color == 33 else "INFO"
        elapsed = 1 + i * 47 % 8000
        yield (
            f"\033[90m14:{i // 6000:02}:{i // 100 % 60:02}.{i * 10 % 1000:03}\033[0m "
            f"\033[{32 if color == 36 else color}m{level:<5}\033[0m "
            f"\033[36m{methods[i % 8]:<6}\033[0m /v1/repos/torden/commits/{i * 3571:08x} "
            f"\033[{color}m{status:<12}\033[0m "
            f"\033[{33 if elapsed > 6500 else 35}m{elapsed:4} us\033[0m span={i * 12317:08x}\r\n"
        )


def terminal_ram():
    # Count the terminal and its Windows console host, not the shell, this
    # benchmark, or any other programs running inside the terminal.
    try:
        import psutil
    except ImportError:
        return None
    terminals = set(APPS) | {"wezterm-gui", "windowsterminal"}
    try:
        for process in psutil.Process().parents():
            if process.name().lower().removesuffix(".exe") in terminals:
                size = process.memory_full_info().uss
                if os.name == "nt":
                    size += sum(p.memory_full_info().uss for p in process.children()
                                if p.name().lower() in ("openconsole.exe", "conhost.exe"))
                return size / 2**20
    except psutil.Error:
        return None


def dashboard(cols, rows, state):
    jobs = ("gateway", "ingest", "render", "indexer", "scheduler", "api", "dispatcher", "cache")
    regions = ("us-east-1", "eu-west-1", "ap-south-1", "ca-west-1")
    screen = []
    for y in range(1, rows + 1):
        i = y + state * 47
        cpu = 1 + i * 37 % 98
        bar = 1 + cpu // 6
        status = (31, "RETRY") if i % 13 == 0 else (33, "WAIT") if i % 5 == 0 else (32, "RUN")
        fields = [
            ("0;90", f" {1840 + i * 29:5}  "), ("1;37", f"{jobs[i % 8]:<10}-{i % 31:02}  "),
            ("0;34", f"{regions[i % 4]:<11}  "), (status[0], f"{status[1]:<8}  "),
            (91 if cpu > 80 else 96, f"{cpu + i % 10 / 10:5.1f}%  "),
            ("0;37", f"{128 + i * 167 % 8000:5} MiB  {i * 47 % 1829:6}  "),
            ("0;35", f"{1 + i * 23 % 193:5} ms   "),
            (31 if cpu > 80 else 33 if cpu > 55 else 32, "#" * bar),
            (90, "." * (17 - bar) + "  "), ("0;37", f"{i * 761 % 9105:7}   "), (90, f"{i * 4529:06x}"),
        ]
        if y == 1:
            fields = [("1;97;44" if state else "1;30;46",
                       " TORDEN  /   worker dashboard    " + ("production" if state else "staging   ") + "     "),
                      ("22;97", "CPU 74%   RAM 63%     13062 req/s     p95  102 ms     13:24:39" if state else
                       "CPU 38%   RAM 52%      9482 req/s     p95   82 ms     13:24:38")]
        elif y == 2:
            fields = [("1;36", "   PID  WORKER         REGION       STATE       CPU "
                       + ("v     MEM  " if state else "      MEM v")
                       + "    REQ/S   LATENCY    UTILIZATION         QUEUED")]
        elif y == rows:
            fields = [("1;30;47", " F1 "), ("0;36", " Help   "), ("1;30;47", " F3 "), ("0;36", " Search   "),
                      ("1;30;47", " F6 "), ("0;36", " Sort   "), ("1;30;47", " F10 "), ("0;36", " Quit      "),
                      ("1;33", "Sorted by: " + ("CPU" if state else "MEM") + "       "),
                      ("0;90", f"update {334 + state:04}   27 workers")]
        screen.append(f"\033[{y};1H")
        remaining = cols - (y == rows)  # Don't wrap the bottom-right cell.
        for color, value in fields:
            if remaining <= 0:
                break
            screen.append(f"\033[{color}m{value[:remaining]}")
            remaining -= len(value)
        screen.append(" " * remaining + "\033[0m")
    return "".join(screen).encode()


@contextmanager
def terminal():
    if os.name == "nt":
        import ctypes as c
        import msvcrt

        api = c.windll.kernel32
        stdout = c.c_void_p(msvcrt.get_osfhandle(1))
        saved = c.c_ulong()
        if not api.GetConsoleMode(stdout, c.byref(saved)) or not api.SetConsoleMode(stdout, saved.value | 7):
            raise c.WinError()
        try:
            yield
        finally:
            api.SetConsoleMode(stdout, saved.value)
    else:
        import termios

        saved = termios.tcgetattr(1)
        flags = saved.copy()
        flags[1] &= ~termios.OPOST
        try:
            termios.tcsetattr(1, termios.TCSADRAIN, flags)
            yield
        finally:
            termios.tcsetattr(1, termios.TCSADRAIN, saved)


def marker(cols, rows, index):
    # A different pair for each update prevents a stale frame from counting.
    def patch(y, rgb):
        color = ";".join(map(str, rgb))
        # Some console hosts discard spaces in the first prompt.
        body = f"38;2;{color};48;2;{color}m########" if index == 0 else f"48;2;{color}m        "
        return f"\033[{y};{cols-9}H\033[{body}\033[0m"
    return "".join(patch(y, rgb) for y, rgb in zip((1, rows), frame_capture.colors(index))).encode()


def write(data):
    rest = memoryview(data)
    while rest:
        n = os.write(1, rest)
        if not n:
            raise OSError("Terminal output closed")
        rest = rest[n:]


def workload(cols, rows):
    screens = [dashboard(cols, rows, n) for n in (0, 1)]
    lines = logs()
    return screens, ["".join(islice(lines, 100)).encode() for _ in range(100)]


def interactive():
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        raise SystemExit("Run inside an interactive terminal.")
    cols, rows = os.get_terminal_size()
    if cols < 20 or rows < 4:
        raise SystemExit("Enlarge the terminal before running the benchmark.")
    frames, batches = workload(cols, rows)

    def measure(index, chunks):
        if os.get_terminal_size() != (cols, rows):
            raise SystemExit("Window resized during the benchmark.")
        end = marker(cols, rows, index)
        start = perf_counter()
        for chunk in chunks:
            write(chunk)
        write(end)
        return (wait(index, start) - start) * 1000

    def rewrites(first):
        samples = []
        for i in range(10):
            sleep(.074 + i % 4 * .007)
            samples.append(measure(first + i, [frames[i % 2]]))
        return samples[2:]

    with frame_capture.capture() as wait, terminal():
        try:
            measure(0, [b"\033[?25l\033[2J\033[Hready"])
            sleep(.8)
            idle = terminal_ram()
            before = rewrites(1)
            sleep(.13)
            write(b"\r")
            elapsed = measure(11, batches)
            sleep(1)
            used = terminal_ram()
            after = rewrites(12)
        except KeyboardInterrupt:
            return
        finally:
            write(b"\033[0m\033[?25h\033[H\033[2J")
    print(f"{os.getenv('TERM_PROGRAM', 'Terminal')} | {cols} x {rows}")
    if idle is not None and used is not None:
        print(f"Terminal RAM:         {idle:.1f} MiB idle, {used:.1f} MiB after logs")
    print(f"10k colored lines:    {elapsed:.2f} ms")
    print(f"Full-screen rewrite:  {median(after):.2f} ms after logs ({median(before):.2f} ms before)")


APPS = {"torden": "Torden (Fjord)", "baseline": "Torden (SDL)",
        "kitty": "kitty", "alacritty": "Alacritty", "ghostty": "Ghostty",
        "wezterm": "WezTerm", "xterm": "xterm", "windows-terminal": "Windows Terminal"}
GRID = (120, 30)
# Frame 0 is the shell prompt, frame 1 is the probe's ready signal.
KEY_FRAMES = range(2, 12)
LOADED_FRAMES = range(2, 16)
LOG_FRAME = 12
REWRITES = range(13, 23)
WARMUP_EVENTS = 2
METRICS = {"first_ms": "First Frame (ms)", "idle_mib": "Idle RAM (MiB)",
           "after_mib": "RAM After Print (MiB)", "input_ms": "Input Latency (ms)",
           "print_ms": "Print 10k Colored Lines (ms)", "rewrite_ms": "Full Screen Rewrite (ms)"}


def wait_for(check, message, seconds=10):
    deadline = perf_counter() + seconds
    while perf_counter() < deadline:
        value = check()
        if value:
            return value
        sleep(.005)
    raise TimeoutError(message)


@contextmanager
def raw_input():
    if os.name == "nt":
        import ctypes as c
        import msvcrt

        handle = c.c_void_p(msvcrt.get_osfhandle(0))
        saved = c.c_ulong()
        api = c.windll.kernel32
        if not api.GetConsoleMode(handle, c.byref(saved)) or not api.SetConsoleMode(handle, 0x200):
            raise c.WinError()
        msvcrt.setmode(1, os.O_BINARY)
        try:
            yield
        finally:
            api.SetConsoleMode(handle, saved.value)
    else:
        import termios
        import tty

        saved = termios.tcgetattr(0)
        tty.setraw(0)
        try:
            yield
        finally:
            termios.tcsetattr(0, termios.TCSANOW, saved)


def right_arrow():
    while True:
        key = b"".join(os.read(0, 1) for _ in range(3))
        if key in (b"\033[C", b"\033OC"):
            return
        if key != b"\033[I":  # Some terminals report focus on enabling focus events.
            raise RuntimeError("Unexpected key or focus change")


def loaded_keys(marks, events):
    """Keep writing to rows 3–28, leaving both response markers intact."""
    from threading import Event, Lock, Thread

    rows = [f"\033[{3 + i % 26};1H".encode() + line[:-2].encode()
            for i, line in enumerate(islice(logs(), 1280))]
    batches = [b"".join(rows[i:i + 8]) for i in range(0, len(rows), 8)]
    lock = Lock()
    pending, stop = Event(), Event()
    lines = 0

    def writer():
        nonlocal lines
        deadline = perf_counter() + 20
        try:
            while perf_counter() < deadline:
                for batch in batches:
                    if stop.is_set():
                        return
                    with lock:
                        write(batch)
                        lines += 8
                    if pending.is_set():
                        sleep(0)  # Let the reader acquire the lock between complete batches.
        finally:
            stop.set()

    thread = Thread(target=writer)
    thread.start()
    try:
        for i in LOADED_FRAMES:
            right_arrow()
            received = perf_counter()
            pending.set()
            with lock:
                if stop.is_set():
                    raise RuntimeError("Continuous output ended before the last key")
                write(marks[i])
                print(i, received, perf_counter(), lines, file=events)
            pending.clear()
    finally:
        stop.set()
        thread.join()


def probe(folder):
    """Run inside the test shell. The controller only advances on a matching frame."""
    loaded = (folder / "loaded").exists()
    if not loaded:
        screens, batches = workload(*GRID)
    marks = [marker(*GRID, i) for i in range(REWRITES.stop)]

    def gate(i):
        wait_for((folder / str(i)).exists, "Observer disconnected", 15)
        if os.get_terminal_size() != GRID:
            raise RuntimeError("The window changed size")

    with (folder / "events").open("x", buffering=1) as events, terminal(), raw_input():
        def stamp(i, start):
            write(marks[i])
            print(i, start, perf_counter(), file=events)

        cols, rows = os.get_terminal_size()
        print(os.getpid(), cols, rows, file=events)
        if (cols, rows) != GRID:
            return
        write(b"\033[?25l\033[2J\033[H" + (b"" if os.name == "nt" or loaded else b"\033[?1004h"))
        stamp(1, perf_counter())
        if loaded:
            loaded_keys(marks, events)
            gate(LOADED_FRAMES.stop)
            return
        for i in KEY_FRAMES:
            right_arrow()
            stamp(i, perf_counter())
        gate(LOG_FRAME)
        write(b"\033[?1004l\033[2J\033[H")
        start = perf_counter()
        for batch in batches:
            write(batch)
        stamp(LOG_FRAME, start)
        for i in REWRITES:
            gate(i)
            start = perf_counter()
            write(screens[(i - REWRITES.start) % 2])
            stamp(i, start)
        gate(REWRITES.stop)  # Hold the last dashboard for the memory sample.
        write(b"\033[0m\033[?25h")


def private_ram(pid, shell):
    """Count the terminal and its helpers; exclude the shell and its children."""
    import psutil

    def total(process):
        if process.pid == shell:
            return 0
        return process.memory_full_info().uss + sum(total(p) for p in process.children())

    return total(psutil.Process(pid)) / 2**20


def run_once(platform, name, exe, backend, folder):
    import psutil

    prompt = "\0337" + marker(*GRID, 0).decode() + "\0338"
    events = folder / "events"
    loaded = (folder / "loaded").exists()
    counts = []

    def event(i):
        if not events.exists():
            return
        data = events.read_text()
        lines = data.splitlines()
        if data.endswith("\n") and len(lines) > i:
            return lines[i].split()

    def measure(i, send=None):
        # Vary the pause so the events don't always land at the same refresh phase.
        sleep(.058 + i % 5 * .0035)
        if not process.is_running() or process.status() == psutil.STATUS_ZOMBIE:
            raise RuntimeError("Test program exited or lost focus")
        if send:
            start = send()
        else:
            start = perf_counter()
            (folder / str(i)).touch()
        end = seen(i, start)
        index, received, written, *extra = wait_for(lambda: event(i), "Missing workload timestamp")
        received, written = float(received), float(written)
        if int(index) != i or not start <= received < end or written < received:
            raise RuntimeError("Mismatched input or frame timestamp")
        if send:
            delivery.append((received - start) * 1000)
        if loaded:
            if len(extra) != 1 or int(extra[0]) <= (counts[-1][1] if counts else 0) or (
                    counts and written <= counts[-1][0]):
                raise RuntimeError("No continuous output between keystrokes")
            counts.append((written, int(extra[0])))
        # Input starts at dispatch. Printing starts at the child's first write.
        return (end - (start if send else received)) * 1000

    # GNOME's focused-window stream would attach to the preceding window if
    # the shell starts before the compositor maps the new terminal.
    capture = getattr(platform, "capture", frame_capture.capture)
    gnome = sys.platform == "linux" and "GNOME" in os.getenv("XDG_CURRENT_DESKTOP", "").upper()
    with ExitStack() as launch:
        with (frame_capture.capture(monitor=True) if gnome else nullcontext()) as desktop:
            app = platform.launch(name, exe, folder, prompt, backend)
            pid, shell, hwnd, started, keyboard = launch.enter_context(app)
            first = desktop(0, started) if desktop else None
        if first:
            sleep(.15)  # Give Mutter time to focus the new window before binding to it.
        with capture(hwnd) as seen:
            bound = seen(0, started)
            first = first or bound
            sleep(max(0, first + .8 - perf_counter()))
            if not loaded:
                idle = private_ram(pid, shell)
            launched = perf_counter()
            with keyboard() as send:
                child, cols, rows = map(int, wait_for(lambda: event(0), "Test program did not start"))
                if (cols, rows) != GRID:
                    raise RuntimeError(f"Expected 120x30, got {cols}x{rows}. Check font, DPI and window size.")
                process = psutil.Process(child)
                if pid not in [p.pid for p in process.parents()] or process.cmdline()[-2:] != ["--probe", str(folder)]:
                    raise RuntimeError("Test process is outside the terminal")
                seen(1, launched)
                delivery = []
                keys = [measure(i, send) for i in (LOADED_FRAMES if loaded else KEY_FRAMES)]
            if loaded:
                (folder / str(LOADED_FRAMES.stop)).touch()
                start, first_count = counts[WARMUP_EVENTS]
                end, last_count = counts[-1]
                return dict(keys_ms=keys, delivery_ms=delivery, lines=last_count - first_count,
                            seconds=end - start, lines_per_second=(last_count - first_count) / (end - start))
            printed = measure(LOG_FRAME)
            frames = [measure(i) for i in REWRITES]
            sleep(1)
            after = private_ram(pid, shell)
        (folder / str(REWRITES.stop)).touch()
        return dict(first_ms=(first - started) * 1000, idle_mib=idle, after_mib=after,
                    input_ms=median(keys[WARMUP_EVENTS:]), print_ms=printed, rewrite_ms=median(frames[WARMUP_EVENTS:]),
                    keys_ms=keys, frames_ms=frames, delivery_ms=delivery)


def report(results, best):
    aggregate = min if best else median
    rows = {name: [round(aggregate(run[key] for run in runs), 1 if i < 3 else 2)
                   for i, key in enumerate(METRICS)] for name, runs in results.items()}
    print("| Terminal | " + " | ".join(METRICS.values()) + " |")
    print("|:--|" + "--:|" * len(METRICS))
    winners = list(map(min, zip(*rows.values())))
    for name, row in rows.items():
        cells = []
        for i, value in enumerate(row):
            text = f"{value:.{1 if i < 3 else 2}f}"
            cells.append(f"**{text}**" if len(rows) > 1 and value == winners[i] else text)
        print("| " + APPS[name] + " | " + " | ".join(cells) + " |")


def report_latency(results, loaded=False):
    # Pair each dispatch with its own response before computing quantiles.
    # The gap includes the child's response, rendering, presentation and capture.
    print("\nPooled keys" + (" during continuous output" if loaded else "") + " (ms, median / p95):\n")
    print("| Terminal | Keys | Dispatch to child | Child to capture | Dispatch to capture |" +
          (" Median lines/s |" if loaded else ""))
    print("|:--|--:|--:|--:|--:|" + ("--:|" if loaded else ""))
    for name, runs in results.items():
        pairs = [(run["delivery_ms"][i], run["keys_ms"][i]) for run in runs
                 for i in range(WARMUP_EVENTS, len(LOADED_FRAMES if loaded else KEY_FRAMES))]
        values = ([d for d, _ in pairs], [k - d for d, k in pairs], [k for _, k in pairs])
        cells = []
        for series in values:
            series.sort()
            p95 = series[(95 * len(series) - 1) // 100]
            cells.append(f"{median(series):.3f} / {p95:.3f}")
        if loaded:
            cells.append(f"{median(run['lines_per_second'] for run in runs):,.0f}")
        print(f"| {APPS[name]} | {len(pairs)} | " + " | ".join(cells) + " |")


def main():
    if len(sys.argv) == 1:
        return interactive()
    if len(sys.argv) == 3 and sys.argv[1] == "--probe":
        return probe(Path(sys.argv[2]))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in APPS:
        parser.add_argument("--" + name, dest=name, nargs="?", const="", metavar="EXE")
    parser.add_argument("--backend", choices=["auto", "x11", "wayland"], default="auto")
    parser.add_argument("--virtual", action="store_true", help="use a private Linux display for paired comparisons")
    parser.add_argument("--rounds", type=int, default=10, help="scored launches per terminal, plus one warm-up")
    parser.add_argument("--best", action="store_true", help="show best per metric instead of medians")
    parser.add_argument("--latency", action="store_true", help="also show median and p95 for all scored keys")
    parser.add_argument("--loaded", action="store_true", help="measure input and line rate during continuous output")
    parser.add_argument("--json", type=Path, metavar="FILE", help="save individual measurements")
    args = parser.parse_args()
    names = [n for n in APPS if vars(args)[n] is not None]
    if "baseline" in names and not args.baseline:
        parser.error("Supply the original Torden executable after --baseline.")
    if args.loaded and args.best:
        parser.error("--loaded reports pooled keys and median throughput; remove --best.")
    if args.virtual and (sys.platform != "linux" or args.backend == "auto" or
                         set(names) - {"baseline", "torden"}):
        parser.error("--virtual requires Linux, --backend x11 or wayland, and Torden builds only.")
    if not names or args.rounds < 1:
        parser.error("Select at least one terminal and a positive number of rounds.")
    from importlib import import_module
    module = "benchmark_windows" if os.name == "nt" else "benchmark_posix"
    platform = import_module(f".{module}", __package__) if __package__ else import_module(module)
    if "xterm" in names:
        if args.backend == "wayland":
            parser.error("xterm requires X11.")
        args.backend = "x11"
    programs = {}
    for name in names:
        path = vars(args)[name]
        exe = Path(path).expanduser().absolute() if path else platform.find(name)
        if not exe or not exe.is_file():
            parser.error(f"Cannot find {APPS[name]}. Supply --{name} /path/to/executable.")
        programs[name] = exe
    results = {name: [] for name in names}
    mode = "continuous output" if args.loaded else "best" if args.best else "median"
    print(f"120x30, JetBrains Mono 12 pt, {mode}, {args.rounds} rounds", file=sys.stderr)
    # Private profiles survive the warm-up so font and shader caches can settle.
    with TemporaryDirectory(prefix="torden-bench-") as tmp, ExitStack() as stack:
        if args.virtual:
            package = f"{__package__}." if __package__ else ""
            virtual = import_module(package + "benchmark_virtual")
            platform = stack.enter_context(virtual.desktop(Path(tmp), args.backend, platform))
        for i in range(args.rounds + 1):
            for name in names:
                print(f"{i or 'Warm-up'}: {APPS[name]}", file=sys.stderr, flush=True)
                folder = Path(tmp) / name / str(i)
                folder.mkdir(parents=True)
                if args.loaded:
                    (folder / "loaded").touch()
                try:
                    sample = run_once(platform, name, programs[name], args.backend, folder)
                except (RuntimeError, OSError) as exc:
                    raise RuntimeError(f"{APPS[name]}: {exc}") from exc
                if i:
                    results[name].append(sample)
                    if args.json:
                        args.json.write_text(json.dumps(results, indent=2), encoding="utf8")
            names = names[1:] + names[:1]
    if not args.loaded:
        report(results, args.best)
    if args.latency or args.loaded:
        report_latency(results, args.loaded)


if __name__ == "__main__":
    try:
        main()
    except (ImportError, OSError, RuntimeError) as exc:
        raise SystemExit(f"{exc}\nSee benchmark.py --help for requirements.") from exc
