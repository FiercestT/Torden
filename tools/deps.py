"""Fetch pinned C headers and native libraries. No managed runtime or SDK."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import sysconfig
import tarfile
import tempfile
import zipfile

if os.name == "nt":
    CACHE = Path(os.environ["LOCALAPPDATA"]) / "Torden" / "Cache"
elif sys.platform == "darwin":
    CACHE = Path.home() / "Library" / "Caches" / "Torden"
else:
    CACHE = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "torden"

# Never reuse glibc libraries or CMake's compiler checks in a musl build.
MUSL = sys.platform == "linux" and "musl" in (sysconfig.get_config_var("HOST_GNU_TYPE") or "")
if MUSL:
    CACHE /= "musl"

# A change to the pins or extraction rules gets a fresh set of headers/libraries.
root = CACHE / "deps" / hashlib.sha256(Path(__file__).read_bytes()).hexdigest()[:12]
cache = CACHE / "downloads"
GHOSTTY_REV = "5813c9461d5af78b6307a1254d00b1bc190eaccd"


def fetch(name, url, digest):
    """Return the verified file. Downloads are published only after verification."""
    path = cache / name
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        source = path
        if not path.exists():
            from urllib.request import urlopen

            source = Path(tmp) / name
            with urlopen(url, timeout=120) as response, source.open("wb") as out:
                shutil.copyfileobj(response, out)
        sha = hashlib.sha256()
        with source.open("rb") as stream:
            while block := stream.read(1024 * 1024):
                sha.update(block)
        if sha.hexdigest() != digest:
            raise ValueError(f"SHA256 mismatch for {url}")
        if source != path:
            source.replace(path)
    return path


def save(name, data):
    path = root / name
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_bytes(data)


def ghostty_source():
    return fetch(f"ghostty-{GHOSTTY_REV}.tar.gz", f"https://codeload.github.com/ghostty-org/ghostty/tar.gz/{GHOSTTY_REV}",
                 "c1d0bc5227d024f4b82ee205a647260debd1b700d7b5f390a4c8e8c80362ffb5")


def headers():
    save("include/stb_image.h", fetch("stb_image.h",
         "https://raw.githubusercontent.com/nothings/stb/21866938dc8288aec83f31bb02e655a0d3847cd7/stb_image.h",
         "dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020").read_bytes())
    if MUSL:
        return  # The native build already supplies the matching headers.
    symbols = set()
    with tarfile.open(ghostty_source()) as archive:
        for entry in archive:
            if entry.name.startswith(f"ghostty-{GHOSTTY_REV}/include/ghostty/vt") and entry.name.endswith(".h"):
                body = archive.extractfile(entry).read()
                save(entry.name.split("/", 1)[1], body)
                if os.name == "nt":
                    code = re.sub(rb"/\*.*?\*/|//[^\n]*", b"", body, flags=re.S)
                    symbols.update(re.findall(rb"\b(ghostty_\w+)\s*\(", code))
    # The Windows runtime package ships a DLL but no import library.
    if symbols:
        save("win/ghostty-vt.def", b"LIBRARY ghostty-vt.dll\nEXPORTS\n" + b"\n".join(sorted(symbols)) + b"\n")


def native_archive(package, version, digest):
    filename = f"{package}.{version}.nupkg"
    url = f"https://api.nuget.org/v3-flatcontainer/{package}/{version}/{filename}"
    return zipfile.ZipFile(fetch(filename, url, digest))


def setup_compiler():
    """Unpack Inno Setup only when building the Windows installer."""
    compiler = root / "tools/ISCC.exe"
    if not compiler.is_file():
        with native_archive("tools.innosetup", "7.1.1",
                            "116cc1548c861f2f9bb9aef9b3017ed834e49804b6435853a8b6ba2e8f76ba67") as archive:
            for name in archive.namelist():
                if name.startswith("tools/") and name.count("/") == 1 and name != "tools/ISCC.exe":
                    save(name, archive.read(name))
            save("tools/ISCC.exe", archive.read("tools/ISCC.exe"))
    return compiler


def ghostty(platform):
    win = platform == "win"
    package = "royalapps.royalterminal.ghosttysharp.native." + platform + "64"
    sha = ("825319ea65f3195d2a7b7ea800b3ca0e0ee8f436831857bf57e5fed6d64382aa" if win else
           "042833e42b866198d8ebbd8924c6207e765e23039495e2d85bc0595b1898dc46")
    # Only extract the upstream VT shared library, not bindings or a renderer.
    library = "ghostty-vt.dll" if win else "libghostty-vt.so"
    with native_archive(package, "0.8.0-preview.2", sha) as archive:
        save(f"{platform}/{library}", archive.read(f"runtimes/{platform}-x64/native/{library}"))


def linux():
    if not MUSL:
        return ghostty("linux")
    # The prebuilt shared library targets glibc.
    if not shutil.which("zig"):
        raise SystemExit("Install Zig 0.17.x to build libghostty-vt on musl.")
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        with tarfile.open(ghostty_source()) as archive:
            archive.extractall(tmp, filter="data")
        tree = Path(tmp) / f"ghostty-{GHOSTTY_REV}"
        # The AppImage may run on an older CPU than the build host.
        subprocess.run(["zig", "build", "-Demit-lib-vt", "-Dcpu=baseline", "-Doptimize=ReleaseFast", "-Dstrip=true"],
                       cwd=tree, check=True)
        shutil.copytree(tree / "include/ghostty", root / "include/ghostty", dirs_exist_ok=True)
        save("linux/libghostty-vt.so", (tree / "zig-out/lib/libghostty-vt.so").read_bytes())


def windows():
    ghostty("win")
    # Keep the console host and the ConPTY API from the same Microsoft release.
    with native_archive("microsoft.windows.console.conpty", "1.25.261109001",
                        "3d77f535df848e44225c2a8912ac844fecb23f3057732b639f3034b587496f09") as archive:
        save("win/include/conpty.h", archive.read("inc/conpty.h"))
        save("win/conpty.lib", archive.read("runtimes/win-x64/lib/uap10.0/conpty.lib"))
        save("win/conpty.dll", archive.read("runtimes/win-x64/native/conpty.dll"))
        save("win/OpenConsole.exe", archive.read("build/native/runtimes/x64/OpenConsole.exe"))


def macos():
    # Both architectures use the same Ghostty revision as Windows and Linux.
    package = "royalapps.royalterminal.ghosttysharp.native.osx"
    digest = "2c24816f713f583f3fb85cf4132265d7b2c4119429eee1403ba6e8df90f673ae"
    dest = root / "macos"
    dest.mkdir(parents=True, exist_ok=True)
    library = "libghostty-vt.1.dylib"
    with native_archive(package, "0.8.0-preview.2", digest) as archive, tempfile.TemporaryDirectory() as tmp:
        slices = [archive.extract(f"runtimes/osx-{arch}/native/{library}", tmp) for arch in ("arm64", "x64")]
        subprocess.run([shutil.which("lipo") or "llvm-lipo", "-create", *slices,
                        "-output", dest / library], check=True)


def prepare(target):
    cache.mkdir(parents=True, exist_ok=True)
    tasks = {"headers": headers, "windows": windows, "linux": linux, "macos": macos}
    pending = [name for name in ("headers", target) if not (root / f"{name}.ready").exists()]
    if pending:
        from concurrent.futures import ThreadPoolExecutor

        print(f"Verifying Torden dependencies for {target}...", flush=True)
        with ThreadPoolExecutor(2) as pool:
            jobs = {name: pool.submit(tasks[name]) for name in pending}
            for name, job in jobs.items():
                job.result()
                (root / f"{name}.ready").touch()
    return root
