"""Generate one read-only C translation unit in the out-of-tree CMake build."""

from pathlib import Path
import struct
import sys


def window_icon(assets):
    # The ICO already contains a prefiltered PNG. Avoid decoding the 512px
    # artwork and scaling it down five times on every startup.
    ico = (assets / "Torden.ico").read_bytes()
    for i in range(struct.unpack_from("<H", ico, 4)[0]):
        width, height, size, offset = struct.unpack_from("<BB6xII", ico, 6 + 16*i)
        if width == height == 128 and ico[offset:offset+4] == b"\x89PNG":
            return ico[offset:offset+size]
    return (assets / "Torden.png").read_bytes()


def emit(out, path, embed):
    name = path.stem.replace("-", "_")
    if embed and not any(c in str(path) for c in '"\n\r'):
        out.write(f'static const unsigned char {name}[] = {{\n#embed "{path.as_posix()}"\n')
        length = f"sizeof({name})"
    else:
        # Short, independently initialized rows avoid MSVC's string literal limit.
        data = path.read_bytes()
        length = len(data)
        out.write(f"static const unsigned char {name}[][256] = {{\n")
        for i in range(0, length, 256):
            out.write('"\\x' + data[i:i+256].hex(" ").replace(" ", "\\x") + '",\n')
    out.write("};\n")
    return f"{{(const unsigned char *){name}, {length}}}"


def generate(destination, embed):
    assets = Path(__file__).resolve().parents[1] / "assets"
    fonts = assets / "fonts"
    icon = destination.with_name("icon.png")
    icon.write_bytes(window_icon(assets))
    with destination.open("w", encoding="utf-8", newline="\n") as out:
        out.write('#include "assets.h"\n')
        for key, path in [
            ("torden_icon", icon),
            ("noto_symbols", fonts / "NotoSansSymbols2-Regular.ttf"),
            ("nerd_icons", fonts / "SymbolsNerdFontMono-Regular.ttf"),
            ("noto_emoji", fonts / "NotoEmoji-Regular.ttf"),
        ]:
            data = emit(out, path, embed)
            out.write(f"const Asset {key} = {data};\n")
        variants = ("Regular", "Bold", "Italic", "BoldItalic")
        faces = [emit(out, fonts / f"JetBrainsMono-{style}.ttf", embed) for style in variants]
        out.write("const Asset jetbrains[4] = {" + ", ".join(faces) + "};\n")


if __name__ == "__main__":
    generate(Path(sys.argv[1]), "--embed" in sys.argv)
