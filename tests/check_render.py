"""Compare direct and layered terminal rendering on a private Linux display.

    python3 tests/check_render.py x11 build/linux-x64/Torden
    python3 tests/check_render.py wayland build/linux-x64/Torden

Uses the same Xvfb and Weston dependencies as the virtual benchmark.
"""

import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from time import perf_counter, sleep

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import benchmark as bench


def repaint(i, first, last):
    # One solid patch per row. An erase followed by half a repaint would
    # expose the background at the last patch, even if the first looks right.
    r, g, b = bench.frame_capture.colors(i)[0]
    return (f"\033[48;2;{r};{g};{b}m" +
            "".join(f"\033[{y};48H        " for y in range(first, last + 1)) + "\033[0m").encode()


def probe():
    # The child runs in a private home. Mark both ends of each completed frame.
    assert os.get_terminal_size() == bench.GRID
    page = ("\033[?1049h\033[?25l\033[0m\033[2J"
            "\033[2;1H\033[48;2;42;131;67m" + " " * 32 + "\033[0m"
            "\033[3;1H\033[48;2;42;131;67m\033[32X\033[0m"
            "\033[4;1H\033[4;38;2;213;94;121m        \033[0m"
            "\033[5;1H\033[9;38;2;213;94;121m        \033[0m"
            "\033[6;1Habc\033[48;2;42;131;67m \033[0mdef"
            "\033[7;1H=== != => -> ffi p/2b3c9d  \033[3mitalic\033[0m"
            "\033[8;1He\u0301 x\u0301\u0302   \u0327 \u0301  ⣿  █▓▒░  ╔══╗"
            "\033[9;1H\033[1;34mWWWWWWWW\033[0m    \033[7m       \033[0m"
            "\033[12;1Htest\033[14;1H\033[48;2;255;0;0mtest\033[0m")
    changes = [
        page,
        "\033]12;#157ad9\007\033[2 q\033[?25h",
        "\033[?25l",
        # A red pixel stretched behind text forces separate background and
        # glyph passes. Compare its coverage against a red cell background.
        "\033[12;1H\033_Ga=T,f=24,s=1,v=1,c=4,r=2,C=1,q=2,i=45,z=-1;/wAA\033\\",
        "\033_Ga=d,d=A,q=2\033\\",
    ]
    for i, change in enumerate(changes):
        bench.wait_for(Path(str(i)).exists, "waiting for frame request")
        bench.write(b"\033[?2026h" + change.encode() + bench.marker(*bench.GRID, i) +
                    b"\033[2;16H\033[?2026l")
    # An input echo under heavy output must still respect synchronized updates.
    burst = b"\033[10;1H" + b"buffered text " * 6
    with bench.raw_input():
        Path("keys").touch()
        bench.right_arrow()
        bench.write(b"\033[?2026h" + burst * 256 + bench.marker(*bench.GRID, 5))
        sleep(.06)
        bench.write(b"\033[?2026l")
        bench.right_arrow()
        # No end sequence until the terminal's 150 ms fallback has fired.
        bench.write(b"\033[?2026h" + bench.marker(*bench.GRID, 6))
        bench.right_arrow()
        bench.write(b"\033[?2026l" + burst * 1024)
        bench.write(bench.marker(*bench.GRID, 7))
    # Move and erase sparse content on distant rows. Both the previous and the
    # new columns must reach the display, even when only a caret is left.
    edits = (
        ("\033[16;3H\033[3mfff\033[0m\033[27;3H\033[48;2;42;131;67m   \033[0m", 3),
        ("\033[16;1H\033[2K\033[27;1H\033[2K\033[27;114H█╳⣿", 115),
        ("\033[27;1H\033[2K", 115),
    )
    for i, (change, column) in enumerate(edits, 8):
        bench.wait_for(Path(str(i)).exists, "waiting for a partial redraw")
        caret = f"\033[23;{column}H" + ("\033[?25l" if i == 10 else "\033[?25h")
        bench.write(b"\033[?2026h" + change.encode() + bench.marker(*bench.GRID, i) +
                    caret.encode() + b"\033[?2026l")
    for i in range(11, 18):
        bench.wait_for(Path(str(i)).exists, "waiting for a split repaint")
        # Alternate a complete erase with an erase that shares its first
        # write with the start of the next page.
        lines = 10 if i % 2 else 0
        start_page = b"\033[2J\033[H" + (repaint(i, 1, lines) if lines else b"")
        rest = repaint(i, lines + 1, 30)
        if i == 14:  # Split the erase sequence itself across PTY reads.
            bench.write(start_page[:3])
            sleep(.005)
            start_page = start_page[3:]
        start = perf_counter()
        bench.write(start_page)
        if i > 11:
            sleep(.0006)  # Distinct PTY reads, even on a fast local display.
        bench.write(rest)
        Path(f"{i}.elapsed").write_text(str(perf_counter() - start))
    bench.wait_for(Path("clear").exists, "waiting for a standalone clear")
    bench.write(b"\033[2J\033[H")
    # A TUI can see both resizes in one iteration and only send a small edit
    # for the final size. Synchronize via files so the PTY stays quiet.
    bench.wait_for(Path("resize").exists, "waiting for resize test")
    bench.write(b"\033[48;2;0;0;255m\033[2J\033[1;1H\033[48;2;0;255;0m \033[0m")
    bench.wait_for(lambda: os.get_terminal_size() == (80, 20), "first shrink")
    Path("small").touch()
    bench.wait_for(lambda: os.get_terminal_size() == bench.GRID, "return to original size")
    bench.write(b"\033[5;5H\033[48;2;255;0;0m \033[0m")
    bench.wait_for(lambda: os.get_terminal_size() == (80, 20), "second shrink")
    # A real resize must take effect before the first cursor-addressed write.
    bench.write(b"\033[999;999H\033[48;2;255;0;0m \033[0m")
    # Clients using mode 2048 can wait for the report before writing again.
    def expect_size(expected):
        reply = b"".join(os.read(0, 1) for _ in expected)
        assert reply == expected, reply

    with bench.raw_input():
        bench.write(b"\033[?2048h")
        expect_size(b"\033[48;20;80;440;800t")
        Path("reports").touch()
        expect_size(b"\033[48;15;60;330;600t")
        bench.write(b"\033[?2048l")
    bench.wait_for(Path("done").exists, "waiting for frame checks")


def check(backend, exe):
    import numpy as np
    from Xlib import X
    import benchmark_posix
    import benchmark_virtual

    with TemporaryDirectory() as tmp, benchmark_virtual.desktop(Path(tmp), backend, benchmark_posix) as desktop:
        home = Path(tmp) / "home"
        home.mkdir()
        args = benchmark_posix.command("torden", exe, home, backend)
        env = {k: v for k, v in os.environ.items() if not k.startswith("BASH_FUNC_")
               and k not in ("ENV", "BASH_ENV", "PROMPT_COMMAND", "SSH_AUTH_SOCK")}
        env.update(HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
                   XDG_DATA_HOME=str(home / ".local"), XDG_CACHE_HOME=str(home / ".cache"),
                   FJORD_BACKEND=backend, SHELL="/bin/bash", HISTFILE="/dev/null",
                   TEST_PYTHON=sys.executable, TEST_SCRIPT=str(Path(__file__).resolve()))
        (home / ".bashrc").write_text('exec "$TEST_PYTHON" -B "$TEST_SCRIPT" --probe\n')
        proc = subprocess.Popen(args, env=env, cwd=home, start_new_session=True,
                                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        try:
            with desktop.capture(proc.pid) as seen:
                window = desktop.find(proc.pid)

                def frame(i):
                    start = perf_counter()
                    (home / str(i)).touch()
                    seen(i, start)
                    # 12 pt JetBrains Mono at 96 dpi: 10 x 22 cells, 12 x 35 inset.
                    image = window.get_image(12, 35, 1200, 660, X.ZPixmap, 0xffffffff)
                    return np.frombuffer(image.data, np.uint8).reshape(30, 22, 120, 10, 4)[:, :, :, :, 2::-1]

                direct = frame(0)
                green = (42, 131, 67)
                assert np.all(direct[1:3, :, :32] == green)
                assert np.all(direct[5, :, 3] == green)
                for row in (3, 4):
                    line = direct[row, :, :8] == (213, 94, 121)
                    assert np.all(line.all(axis=3).any(axis=0)), "missing decoration on spaces"
                assert not np.all(direct[6:9] == direct[10]), "missing text"
                cursor = frame(1)
                assert np.all(cursor[1, :, 15] == (21, 122, 217))
                assert np.all(cursor[1, :, :15] == green) and np.all(cursor[1, :, 16:32] == green)
                assert np.array_equal(frame(2)[1:9], direct[1:9])
                layered = frame(3)
                assert np.all(layered[12, :, :4] == (255, 0, 0)), "missing inline image"
                assert np.array_equal(layered[11, :, :4], direct[13, :, :4]), "text over inline image"
                assert np.array_equal(layered[1:9], direct[1:9]), "glyph composition differs"
                assert np.array_equal(frame(4)[1:29], direct[1:29]), "stale pixels after image removal"
                bench.wait_for((home / "keys").exists, "waiting for raw input")
                with desktop.keyboard(proc.pid) as send:
                    start = send()
                    elapsed = seen(5, start) - start
                    assert elapsed >= .055, "synchronized update appeared before release"
                    start = send()
                    elapsed = seen(6, start) - start
                    assert elapsed >= .14, "synchronized update timed out too early"
                    seen(7, send())  # No more output will arrive to wake a lost final frame.
                left = frame(8)
                assert not np.array_equal(left[15], direct[15]), "missing italic text"
                assert np.all(left[26, :, 2:5] == green)
                assert np.all(left[22, :, 2] == (21, 122, 217))
                right = frame(9)
                assert np.array_equal(right[15], direct[15]), "old glyphs survived erasure"
                assert np.array_equal(right[26, :, :113], direct[26, :, :113])
                assert not np.array_equal(right[26], direct[26]), "missing cell graphics"
                assert np.array_equal(right[22, :, :114], direct[22, :, :114])
                assert np.all(right[22, :, 114] == (21, 122, 217))
                assert np.array_equal(frame(10)[15:28], direct[15:28]), "stale pixels after sparse edits"

                def sample():
                    pixel = window.get_image(495, 684, 1, 1, X.ZPixmap, 0xffffffff)
                    return tuple(pixel.data[2::-1])

                bg = tuple(direct[20, 0, 48, 0])
                fast = [0, 0]
                for i in range(11, 18):
                    expected = bench.frame_capture.colors(i)[0]
                    (home / str(i)).touch()
                    deadline = perf_counter() + 2
                    blank = False
                    while (color := sample()) != expected:
                        assert perf_counter() < deadline, "repaint never arrived"
                        blank |= color == bg
                    record = home / f"{i}.elapsed"
                    bench.wait_for(lambda: record.exists() and record.stat().st_size, "missing write time")
                    # A loaded host can suspend the child beyond the grace period.
                    if i > 11 and float(record.read_text()) < .0025:
                        fast[i % 2] += 1
                        assert not blank, "blank frame between erase and immediate repaint"
                assert all(fast), "no consecutive writes inside the clear deadline"
                (home / "clear").touch()
                bench.wait_for(lambda: sample() == bg, "standalone clear was lost", 1)

                def pixel(col, row):
                    image = window.get_image(12 + col*10, 35 + row*22, 1, 1, X.ZPixmap, 0xffffffff)
                    return tuple(image.data[2::-1])

                def resize(width, height):
                    window.configure(width=width, height=height)
                    desktop.connection.sync()

                (home / "resize").touch()
                bench.wait_for(lambda: pixel(0, 0) == (0, 255, 0), "initial alternate screen")
                assert pixel(119, 29) == (0, 0, 255), "missing original bottom right"
                resize(830, 482)
                bench.wait_for((home / "small").exists, "PTY did not shrink")
                resize(1230, 722)
                bench.wait_for(lambda: pixel(4, 4) == (255, 0, 0), "missing partial update")
                assert pixel(0, 0) == (0, 255, 0), "resize shifted the first row"
                assert pixel(119, 29) == (0, 0, 255), "resize lost untouched cells"
                resize(830, 482)
                bench.wait_for(lambda: pixel(79, 19) == (255, 0, 0), "cursor missed new bottom right")
                bench.wait_for((home / "reports").exists, "in-band size reports were not enabled")
                resize(630, 372)
                (home / "done").touch()
                result = proc.wait(5)
                assert result == 0
                print(f"{backend}: backgrounds, decorations, caret, glyphs, images, synchronized output, "
                      f"sparse edits, {sum(fast)} split repaints, standalone clear and resizing OK")
        finally:
            benchmark_virtual.stop(proc)


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run the test with Python assertions enabled.")
    if sys.argv[1:] == ["--probe"]:
        probe()
    elif len(sys.argv) == 3 and sys.argv[1] in ("x11", "wayland"):
        check(sys.argv[1], Path(sys.argv[2]).resolve(strict=True))
    else:
        raise SystemExit(__doc__)
