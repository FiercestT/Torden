"""Run `python tools/preview.py` in Torden. Press Enter to return to the shell.

For the README layout use 87 columns × 18 rows, the Torden theme, JetBrains
Mono 12 pt, ligatures on, and Torden + title. Larger windows center the scene.
"""

import base64
import os
from pathlib import Path
import shutil
import sys


def upload_png(image_id, path):
    data = base64.b64encode(path.read_bytes())
    for offset in range(0, len(data), 4096):
        chunk = data[offset:offset + 4096]
        first = f"a=t,f=100,i={image_id},q=2," if not offset else ""
        more = int(offset + len(chunk) < len(data))
        yield f"\033_G{first}m={more};".encode() + chunk + b"\033\\"


def scene(cols, rows, image_id):
    left = (cols - 85) // 2 + 1
    top = (rows - 18) // 2 + 1

    def at(row, col=0):
        return f"\033[{top + row};{left + col}H"

    reset = "\033[0m"
    red, green, yellow, purple, cyan, gray, blue, white = (
        f"\033[{n}m" for n in (31, 32, 33, 35, 36, 90, 94, 97)
    )
    prompt = f"{blue}~/torden  {purple}\ue0a0 main  {green}❯ {reset}"
    code = [
        f"{purple}const {cyan}char {red}*{blue}plan{reset}({purple}const {cyan}Sky {red}*{reset}sky) {{",
        f"    {purple}if {reset}(sky{red}->{reset}wind {red}>= {yellow}60 {red}||",
        f"        sky{red}->{reset}lightning {red}!= {yellow}0{reset}) {{",
        f'        {purple}return {green}"write more C"{reset};',
        "    }",
        f'    {purple}return {green}"touch grass"{reset};',
        "}",
    ]
    yield "\033[?2026h\033]2;forecast.c\007"
    yield at(0) + prompt + "./forecast"
    yield at(2) + f"\033_Ga=p,i={image_id},c=42,r=14,C=1,z=-1,q=2;\033\\"
    yield at(2, 46) + f"{blue}\ue61e  {white}forecast.c  \033[38;2;53;65;90m" + "─" * 24
    for n, line in enumerate(code, 1):
        yield at(n + 3, 46) + f"{gray}{n}   {reset}{line}"
    for i, op in enumerate(("->", "=>", "!=", "===", "<=", ">=", "<=>", "|>")):
        col = 46 + 5 * i
        yield at(12, col) + f"\033[{94 if not i else 90 + i}m{op:^4}"
        yield at(14, col) + f"\033[{40 + i}m    {reset}"
        yield at(15, col) + f"\033[{100 + i}m    {reset}"
    yield at(17) + prompt + "\033[?25h\033[?2026l"


def main():
    if len(sys.argv) > 1:
        print(__doc__)
        return
    cols, rows = shutil.get_terminal_size((87, 18))
    if cols < 85 or rows < 18:
        raise SystemExit(f"Preview needs 85 x 18 cells. Enlarge the window or zoom out ({cols} x {rows} now).")
    out = sys.stdout.buffer
    image_id = os.getpid()
    interactive = sys.stdout.isatty() and sys.stdin.isatty()
    windows_console = os.name == "nt" and sys.stdout.isatty()
    if windows_console:
        import ctypes
        import msvcrt

        console = ctypes.windll.kernel32
        handle = ctypes.c_void_p(msvcrt.get_osfhandle(sys.stdout.fileno()))
        mode = ctypes.c_ulong()
        if not console.GetConsoleMode(handle, ctypes.byref(mode)) or not console.SetConsoleMode(handle, mode.value | 4):
            raise ctypes.WinError()
    try:
        if interactive:
            out.write(b"\033[?1049h\033[?25l")
        # Clearing the screen also discards images that haven't been placed yet.
        out.write(b"\033[0m\033[2J\033[H")
        photo = Path(__file__).resolve().parents[1] / "assets/lightning.png"
        for packet in upload_png(image_id, photo):
            out.write(packet)
        out.write("".join(scene(cols, rows, image_id)).encode())
        out.flush()
        if interactive:
            input()
    except (KeyboardInterrupt, EOFError):
        pass
    finally:
        if interactive:
            out.write(f"\033_Ga=d,d=I,i={image_id},q=2;\033\\\033[0m\033[?25h\033[?1049l\033]2;\007".encode())
            out.flush()
        if windows_console:
            console.SetConsoleMode(handle, mode.value)


if __name__ == "__main__":
    main()
