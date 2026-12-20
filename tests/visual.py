"""Run in Torden with Python 3 to visually check shaping and inline images."""

import os
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(root / "tools"))
from preview import upload_png


def main():
    image_id = os.getpid()
    print("Spacing:    The quick brown fox jumps over the lazy dog.  iii WWW 123")
    print("Status:     ◐ Working   ○ Idle   ● Done   ✓ Complete   × Blocked")
    print("Symbols:    ⠋ ⠙ ⠹ ⠸ ⠼ ⠴ ⠦ ⠧ ⠇ ⠏    \ue0a0 main   \uf120 terminal   \uf07b folder")
    print("Columns:    ┌────────────┬────────────┐")
    print("            │  Minimum   │  WWW iii   │")
    # The Xs should stack vertically even in a proportional font.
    print("            │iiiiiiiiiiiX│WWWWWWWWWWWX│")
    print("            │WWWWWWWWWWWX│iiiiiiiiiiiX│")
    print("            │           X│           X│")
    print("            └────────────┴────────────┘")
    print("Scrollbars: ▕ │ ┃ ║ ▐ ▏ ▌ ▎ ▍  ┏━━━━┳━━━━┓")
    print("            ▕ │ ┃ ║ ▐ ▏ ▌ ▎ ▍  ┃    ┃    ┃")
    print("            ▕ │ ┃ ║ ▐ ▏ ▌ ▎ ▍  ┗━━━━┻━━━━┛")
    print("Ligatures:   ->   =>   !=   ===   <=   >=   <=>   |>   //")
    print("ANSI:       ", *(f"\033[{color}m██\033[0m" for color in range(31, 38)))
    print("Kitty graphics: a blue lightning bolt should appear below.", flush=True)

    # Send and place separately, like a TUI redrawing an image at the cursor.
    out = sys.stdout.buffer
    for i, packet in enumerate(upload_png(image_id, root / "assets/Torden.png")):
        if os.name == "nt" and i == 1 and sys.stdout.isatty():
            # Herdr checks the console size while an upload is in flight.
            # ConPTY may insert a cursor query right in the image payload.
            split = len(packet) // 2
            out.write(packet[:split])
            out.flush()
            os.get_terminal_size(sys.stdout.fileno())
            packet = packet[split:]
        out.write(packet)
    out.write(f"\033_Ga=p,i={image_id},p=1,c=12,r=5,C=1,q=2,z=-1;\033\\".encode())
    out.flush()
    print("\n" * 5)


if __name__ == "__main__":
    main()
