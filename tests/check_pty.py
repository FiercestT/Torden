"""Exercise shell startup and a round trip through Torden and Ghostty on macOS/Linux."""

import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import tty


def probe():
    # Executed by the real shell inside Torden, before any prompt is printed.
    assert os.isatty(0) and os.isatty(1)
    assert os.environ["TERM_PROGRAM"] == "Torden"
    assert os.environ["TERM"] == "xterm-256color"
    assert Path.cwd().samefile(os.environ["TORDEN_CHECK_DIRECTORY"]), Path.cwd()
    cols, rows = os.get_terminal_size()
    assert cols > 10 and rows > 3
    # An unrelated descriptor deliberately left inheritable by the test launcher
    # must not be passed to a shell or its children.
    try:
        inherited = os.fstat(int(os.environ["TORDEN_TEST_FD"]))
    except OSError:
        pass
    else:
        assert not os.path.samestat(inherited, os.stat(Path.home() / "launch-only")), "Leaked launcher descriptor"
    tty.setraw(0)
    round_trip(b"\x1b[3;10H", b"\x1b[3;10R")
    # Applications can set a title, but querying it must never feed title
    # text back to the shell. Only the cursor report should be returned.
    round_trip(b"\x1b]2;test title\x07\x1b[21t", b"\x1b[3;10R")
    write_all(b"\x1b]0;\x1b\\")
    # Cross multiple PTY reads and the output queue limit. Cursor reports
    # interleaved with the text must arrive in order, including the last one.
    blocks, replies = [], []
    for i in range(64):
        count = i % 8 + 1
        blocks.append(b"\r12345678" * 455 + b"\r" + b"x" * count + b"\x1b[6n")
        replies.append(f"\x1b[1;{count + 1}R".encode())
    round_trip(b"\x1b[H" + b"".join(blocks) + b"\r", b"".join(replies) + b"\x1b[1;1R")
    # Force scrollback eviction and split both a UTF-8 character and CSI.
    chunk = b"\x1b[36mTorden\x1b[0m \xe2\x86\x92 " + b"log " * 14 + b"\r\n"
    write_all(chunk * 15000)
    write_all(b"\x1b[?1049h\x1b[2J\x1b[H\xe2")
    write_all(b"\x86\x92\x1b[4;")
    round_trip(b"11Hok", b"\x1b[4;13R")
    # A cancelled control string and a rejected image must leave ordinary
    # text, cursor reports and the primary screen working.
    write_all(b"\x1b]0;cancelled\x18\x1b_Ga=T,f=100,i=91,q=2;YWJj\x1b\\")
    round_trip(b"\x1b[?1049l\x1b[2;5Hdone", b"\x1b[2;9R")
    Path(os.environ["TORDEN_CHECK_RESULT"]).write_text(
        f"{os.environ['SHELL']}, {cols}x{rows}, fd isolation, 15k lines, alternate screen, replies OK")


def write_all(data):
    remaining = memoryview(data)
    while remaining:
        n = os.write(1, remaining)
        if not n:
            raise RuntimeError("PTY closed during write")
        remaining = remaining[n:]


def round_trip(text, expected):
    write_all(text + b"\x1b[6n")
    reply = b""
    deadline = time.monotonic() + 4
    while len(reply) < len(expected):
        if not select.select([0], [], [], max(0, deadline - time.monotonic()))[0]:
            raise RuntimeError("No cursor-position reply")
        data = os.read(0, 128)
        if not data:
            break
        reply += data
    assert reply == expected, reply


def check(path):
    mac = sys.platform == "darwin"
    if mac:
        subprocess.run(["codesign", "--verify", "--strict", "--deep", path], check=True)
        path = path / "Contents/MacOS/Torden"
    with tempfile.TemporaryDirectory() as directory:
        home = Path(directory)
        config = home / ("Library/Application Support/Torden" if mac else ".config/Torden")
        config.mkdir(parents=True)
        (config / "font").write_text(("Menlo" if mac else "DejaVu Sans Mono") + "\n12\n")
        # Only a login zsh will load .zprofile. Linux uses interactive bash.
        (home / (".zprofile" if mac else ".bashrc")).write_text(
            'exec "$TORDEN_CHECK_PYTHON" "$TORDEN_CHECK_SCRIPT" --probe\n')
        result = home / "result"
        folder = home / "Torden & café $(literal)"
        folder.mkdir()
        env = dict(os.environ, HOME=directory, CFFIXED_USER_HOME=directory, XDG_DATA_HOME=str(home / "data"),
                   XDG_CONFIG_HOME=str(home / ".config"), ZDOTDIR=directory,
                   SHELL="/bin/zsh" if mac else "/bin/bash", TORDEN_CHECK_DIRECTORY=str(folder),
                   TORDEN_CHECK_PYTHON=sys.executable, TORDEN_CHECK_SCRIPT=str(Path(__file__).resolve()),
                   TORDEN_CHECK_RESULT=str(result))
        env.setdefault("FJORD_BACKEND", "memory")
        if sys.platform == "linux" and not Path("/dev/fuse").exists():
            env.setdefault("APPIMAGE_EXTRACT_AND_RUN", "1")
        appimage = path.suffix == ".AppImage"
        command = [path, "--working-directory", folder]
        if appimage:
            subprocess.run([path, "--install"], env=env, check=True, timeout=20)
            path = home / ".local/bin/torden"
            menu = home / "data/applications/dev.torden.terminal.desktop"
            assert menu.is_file() and path.resolve(strict=True).is_relative_to(home)
            script = home / "data/nautilus/scripts/Open in Torden"
            service = home / "data/kio/servicemenus/dev.torden.terminal.desktop"
            assert os.access(script, os.X_OK) and os.access(service, os.X_OK)
            assert "--working-directory %f" in service.read_text()
            command = [script, folder.name]
        with (home / "launch-only").open("wb") as sentinel:
            env["TORDEN_TEST_FD"] = str(sentinel.fileno())
            subprocess.run(command, env=env, cwd=home, pass_fds=(sentinel.fileno(),),
                           check=True, timeout=20)
        if not result.is_file():
            raise RuntimeError("Torden exited without completing the terminal probe")
        print("PASS", result.read_text(), "and selected working directory")
        if appimage:
            subprocess.run([path, "--uninstall"], env=env, check=True, timeout=20)
            assert not path.is_symlink() and not menu.is_symlink() and (config / "font").is_file()
            assert not script.is_symlink() and not service.is_symlink()
            print("PASS AppImage install, launch, uninstall and settings retention")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: python3 tests/check_pty.py path/to/Torden.app-or-Linux-executable")
    if sys.argv[1] == "--probe":
        probe()
    else:
        # Exercise the installed launcher, including its symlink and library search.
        check(Path(sys.argv[1]).absolute())
