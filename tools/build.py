"""Build Torden and optionally install it for the current user."""

import argparse
import filecmp
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
import deps


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "build"
CHECKOUT = hashlib.sha256(os.fsencode(os.path.normcase(str(ROOT)))).hexdigest()[:12]
WORK = deps.CACHE / "build" / CHECKOUT
HOST = {"win32": "windows", "linux": "linux", "darwin": "macos"}.get(sys.platform)
FOLDERS = {"windows": "win-x64", "linux": "linux-x64", "macos": "macos"}
DESKTOP = "dev.torden.terminal.desktop"
QUICK_ACTION = "Open in Torden.workflow"


def run(*args, cwd=ROOT):
    subprocess.run(args, cwd=cwd, check=True)


def find_cmake():
    cmake = shutil.which("cmake")
    if not cmake and HOST == "windows":
        vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        if vswhere.is_file():
            matches = subprocess.check_output([
                vswhere, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-find", r"Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe",
            ], text=True).splitlines()
            if matches:
                return matches[0]
    if not cmake:
        raise SystemExit("Install CMake 3.21+ or Visual Studio's C++ CMake tools.")
    return cmake


def toolchain(target):
    prefix = deps.CACHE / "toolchains" / target
    if target == "windows":
        if HOST != "windows":
            raise SystemExit("The Windows target requires the Visual Studio x64 toolchain on Windows.")
        return ["-A", "x64", "-DCMAKE_VS_GLOBALS=PreferredToolArchitecture=x64"]
    options = ["-DCMAKE_BUILD_TYPE=Release"]
    if shutil.which("ninja"):
        options += ["-G", "Ninja"]
    if target == "linux":
        if HOST != "linux":
            raise SystemExit("The Linux target requires Linux or WSL.")
        if (prefix / "usr").is_dir():
            usr = prefix / "usr"
            options.append(f"-DCMAKE_PREFIX_PATH={usr}")
            os.environ["PATH"] = str(usr / "bin") + os.pathsep + os.environ["PATH"]
            pkg = [usr / "share/pkgconfig", *sorted((usr / "lib").glob("*/pkgconfig"))]
            os.environ["PKG_CONFIG_PATH"] = os.pathsep.join(
                [str(p) for p in pkg if p.is_dir()] + [os.getenv("PKG_CONFIG_PATH", "")])
    elif HOST == "linux":
        # Optional local LLVM/macOS SDK, outside the source tree.
        os.environ["PATH"] = str(prefix / "bin") + os.pathsep + os.environ["PATH"]
        sdk = os.getenv("MACOS_SDKROOT") or next(prefix.glob("MacOSX*.sdk"), None)
        if not sdk or not shutil.which("clang") or not shutil.which("rcodesign"):
            raise SystemExit("macOS cross builds need MACOS_SDKROOT, LLVM and rcodesign.")
        llvm = Path(shutil.which("clang")).resolve().parent
        options += ["-DCMAKE_SYSTEM_NAME=Darwin", f"-DCMAKE_C_COMPILER={llvm / 'clang'}",
                    "-DCMAKE_C_COMPILER_TARGET=x86_64-apple-macos13.0",
                    f"-DCMAKE_CXX_COMPILER={llvm / 'clang++'}", "-DCMAKE_CXX_COMPILER_TARGET=x86_64-apple-macos13.0",
                    f"-DCMAKE_OBJC_COMPILER={llvm / 'clang'}", "-DCMAKE_OBJC_COMPILER_TARGET=x86_64-apple-macos13.0",
                    f"-DCMAKE_INSTALL_NAME_TOOL={llvm / 'llvm-install-name-tool'}",
                    f"-DCMAKE_OSX_SYSROOT={sdk}", "-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld",
                    "-DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld"]
    return options


def sign_bundle(app):
    """Sign the bundled libraries before the app. rcodesign does both."""
    if HOST != "macos":
        run("rcodesign", "sign", app)
        return
    for target in [*(app / "Contents/Frameworks").glob("*.dylib"), app]:
        run("codesign", "--force", "--sign", "-", "--timestamp=none", target)
    run("codesign", "--verify", "--deep", "--strict", app)


def package(cmake, target, stage, directory):
    directory.mkdir(parents=True, exist_ok=True)
    if target == "linux":
        name = "Torden-x86_64-musl.AppImage" if deps.MUSL else "Torden-x86_64.AppImage"
        appimage(stage, directory / name)
    elif target == "macos":
        shutil.copytree(ROOT / "assets" / QUICK_ACTION, stage / QUICK_ACTION)
        run(cmake, "-E", "tar", "cf", directory / "Torden-macos-universal.zip", "--format=zip",
            "Torden.app", QUICK_ACTION, cwd=stage)
        shutil.rmtree(stage / QUICK_ACTION)
    else:
        compiler = deps.setup_compiler()
        run(compiler, "/Qp", f"/DStage={stage}", f"/O{directory}", ROOT / "assets/Torden.iss")


def appimage(stage, output):
    if not shutil.which("mksquashfs"):
        raise SystemExit("Install squashfs-tools to package Torden as an AppImage.")
    runtime = deps.fetch("runtime-x86_64-20251108",
        "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64",
        "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d")
    app = stage.parent / "AppDir"
    folder = app / "usr/lib/torden"
    shutil.copytree(stage, folder, copy_function=os.link)
    linux_files(folder)
    linux_launchers(folder, remove=False, data=app / "usr/share")
    shutil.copyfile(ROOT / "assets/AppRun", app / "AppRun")
    (app / "AppRun").chmod(0o755)
    (app / ".DirIcon").symlink_to("Torden.png")
    for name in ("Torden.png", DESKTOP):
        (app / name).symlink_to((folder / name).relative_to(app))

    # A type 2 AppImage is the runtime followed by a read-only SquashFS.
    image = stage.parent / output.name
    run("mksquashfs", app, image, "-offset", str(runtime.stat().st_size), "-all-root", "-quiet", "-no-progress")
    with image.open("r+b") as stream:
        stream.write(runtime.read_bytes())
    image.chmod(0o755)
    copy_file(image, output)


def move_running(path, error):
    # Windows can rename a loaded executable or DLL, but not overwrite or delete it.
    if HOST != "windows" or path.suffix.lower() not in (".exe", ".dll"):
        raise error
    WORK.mkdir(parents=True, exist_ok=True)
    old = WORK / f"running-{os.getpid()}-{path.parent.name}-{path.name}.bin"
    path.rename(old)
    return old


def copy_file(source, destination):
    # Do not touch identical DLLs (they may be in use by a running window).
    dest = Path(destination)
    if dest.is_file() and filecmp.cmp(source, dest, shallow=False):
        return
    # Don't follow a pre-existing .next link while staging an update.
    with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as temp:
        pending = Path(temp.name)
    try:
        shutil.copy2(source, pending)
        try:
            pending.replace(dest)
        except PermissionError as error:
            old = move_running(dest, error)
            try:
                pending.rename(dest)
            except OSError:
                old.rename(dest)
                raise
    finally:
        pending.unlink(missing_ok=True)


def linked(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    return stat.S_ISLNK(info.st_mode) or (os.name == "nt" and info.st_reparse_tag == stat.IO_REPARSE_TAG_MOUNT_POINT)


def install_dir():
    if HOST == "windows":
        folder = Path(os.environ["LOCALAPPDATA"]) / "Programs/Torden"
    elif HOST == "macos":
        folder = Path.home() / "Applications/Torden.app"
    else:
        folder = Path.home() / ".local/lib/torden"

    # Never replace or remove a different application with the same name.
    if linked(folder):
        raise SystemExit(f"Refusing to modify symlink {folder}")
    if folder.exists():
        if HOST == "macos":
            with (folder / "Contents/Info.plist").open("rb") as info:
                owned = plistlib.load(info).get("CFBundleIdentifier") == "dev.torden.terminal"
        else:
            manifest = folder / ".torden-install"
            owned = manifest.is_file() and not linked(manifest)
        if not owned:
            raise SystemExit(f"Not a Torden installation: {folder}")
    return folder


def windows_shortcut(folder, remove):
    link = Path(os.environ["APPDATA"]) / "Microsoft/Windows/Start Menu/Programs/Torden.lnk"
    if remove and not link.exists():
        return
    link.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", """
        $ErrorActionPreference = 'Stop'
        $shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($env:TORDEN_LINK)
        if ($env:TORDEN_ACTION -eq 'remove') {
            if ($shortcut.TargetPath -eq $env:TORDEN_EXE) { Remove-Item -LiteralPath $env:TORDEN_LINK }
        } else {
            if ((Test-Path -LiteralPath $env:TORDEN_LINK) -and $shortcut.TargetPath -ne $env:TORDEN_EXE) {
                throw "Shortcut already exists: $env:TORDEN_LINK"
            }
            $shortcut.TargetPath = $env:TORDEN_EXE
            $shortcut.WorkingDirectory = $env:USERPROFILE
            $shortcut.Save()
        }
    """], check=True, env=dict(os.environ, TORDEN_LINK=str(link), TORDEN_EXE=str(folder / "Torden.exe"),
                               TORDEN_ACTION="remove" if remove else "install"))


def windows_folder_menu(folder, remove):
    import ctypes
    import winreg

    root = winreg.HKEY_CURRENT_USER
    exe = str(folder / "Torden.exe")
    for kind, path in (("Directory", "%1"), (r"Directory\Background", "%V")):
        key = rf"Software\Classes\{kind}\shell\dev.torden.terminal"
        command = rf'"{exe}" --working-directory "{path}\."'
        try:
            if winreg.QueryValue(root, key + r"\command") != command:
                continue
        except FileNotFoundError:
            if remove:
                continue
        if remove:
            winreg.DeleteKey(root, key + r"\command")
            winreg.DeleteKey(root, key)
        else:
            with winreg.CreateKey(root, key) as verb:
                winreg.SetValueEx(verb, "", 0, winreg.REG_SZ, "Open in Torden")
                winreg.SetValueEx(verb, "Icon", 0, winreg.REG_SZ, exe)
                winreg.SetValue(verb, "command", winreg.REG_SZ, command)
    ctypes.windll.shell32.SHChangeNotify(0x08000000, 0, None, None)  # SHCNE_ASSOCCHANGED


def finder_action(remove):
    source = ROOT / "assets" / QUICK_ACTION
    target = Path.home() / "Library/Services" / QUICK_ACTION
    if linked(target):
        return
    if not remove:
        if not target.exists():
            shutil.copytree(source, target)
        return
    # Leave user edits and other workflows alone.
    contents = target / "Contents"
    if not target.is_dir() or linked(contents) or not contents.is_dir():
        return
    files = list((source / "Contents").iterdir())
    for file in files:
        dest = contents / file.name
        if linked(dest) or not dest.is_file() or not filecmp.cmp(file, dest, shallow=False):
            return
    for file in files:
        (contents / file.name).unlink()
    for directory in (contents, target):
        if not any(directory.iterdir()):
            directory.rmdir()


def linux_files(stage, folder=None):
    assets = ROOT / "assets"
    if folder:
        # Desktop entries have a second level of escaping inside Exec.
        exe = "".join(("\\" if c in '\\"$`' else "") + c for c in str(folder / "Torden"))
        exe = exe.replace("\\", "\\\\").replace("%", "%%")
    shutil.copyfile(assets / "Torden.png", stage / "Torden.png")
    shutil.copyfile(assets / "open-in-torden", stage / "open-in-torden")
    (stage / "open-in-torden").chmod(0o755)
    for name in (DESKTOP, "open-in-torden.desktop"):
        desktop = (assets / name).read_text(encoding="utf-8")
        if folder:
            desktop = desktop.replace("Exec=torden", f'Exec="{exe}"')
            desktop = desktop.replace("Icon=Torden", f'Icon={folder / "Torden.png"}')
        (stage / name).write_text(desktop, encoding="utf-8")
    (stage / "open-in-torden.desktop").chmod(0o755)


def linux_launchers(folder, remove, data=None):
    prefix = folder.parents[1]
    data = data or Path(os.getenv("XDG_DATA_HOME", ""))
    if not data.is_absolute():
        data = prefix / "share"
    for target, link in [(folder / "Torden", prefix / "bin/torden"),
                         (folder / DESKTOP, data / "applications" / DESKTOP),
                         (folder / "open-in-torden", data / "nautilus/scripts/Open in Torden"),
                         (folder / "open-in-torden.desktop", data / "kio/servicemenus" / DESKTOP)]:
        relative = Path(os.path.relpath(target, link.parent.resolve()))
        if link.is_symlink() and link.readlink() in (target, relative):
            if remove:
                link.unlink()
        elif not remove:
            if target.name.startswith("open-in-torden") and (link.is_symlink() or link.exists()):
                continue
            link.parent.mkdir(parents=True, exist_ok=True)
            link.symlink_to(relative)


def sync_files(folder, stage):
    """Remove obsolete files on update, or all installed files on uninstall."""
    manifest = folder / ".torden-install"
    files = {p.relative_to(stage).as_posix() for p in stage.rglob("*")} if stage else set()
    if stage:
        for name in files:
            target = folder / name
            if linked(target):
                raise SystemExit(f"Refusing to install through a link: {target}")
    previous = manifest.read_text(encoding="utf-8").splitlines() if manifest.is_file() else []
    obsolete = set(previous) - files
    if obsolete:
        # Visit children before parents and never follow paths supplied by the manifest.
        def remove_old(directory):
            for path in directory.iterdir():
                name = path.relative_to(folder).as_posix()
                if (name not in obsolete and name not in files) or linked(path):
                    continue
                if path.is_dir():
                    remove_old(path)
                    if name in obsolete and not any(path.iterdir()):
                        path.rmdir()
                elif name in obsolete:
                    try:
                        path.unlink()
                    except PermissionError as error:
                        move_running(path, error)
        remove_old(folder)
    if stage:
        folder.mkdir(parents=True, exist_ok=True)
        manifest.write_text("\n".join(sorted(files)) + "\n", encoding="utf-8")
        shutil.copytree(stage, folder, dirs_exist_ok=True, copy_function=copy_file)
    else:
        manifest.unlink()
        if not any(folder.iterdir()):
            folder.rmdir()


def install_bundle(stage, folder):
    # Finish copying the signed bundle before replacing a working installation.
    folder.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=folder.parent) as temp:
        pending = Path(temp) / "Torden.app"
        previous = Path(temp) / "previous.app"
        shutil.copytree(stage / "Torden.app", pending, symlinks=True)
        if folder.exists():
            folder.rename(previous)
        try:
            pending.rename(folder)
        except OSError:
            if previous.exists():
                previous.rename(folder)
            raise


def launchers(folder, remove):
    if HOST == "windows":
        windows_shortcut(folder, remove)
        windows_folder_menu(folder, remove)
    elif HOST == "linux":
        linux_launchers(folder, remove)
    elif folder.exists():
        finder_action(remove)


def install(stage):
    folder = install_dir()
    if HOST == "macos":
        install_bundle(stage, folder)
    else:
        if HOST == "linux":
            linux_files(stage, folder)
        sync_files(folder, stage)
    launchers(folder, remove=False)
    print(f"Installed Torden in {folder}")


def uninstall():
    folder = install_dir()
    launchers(folder, remove=True)
    if folder.exists():
        if HOST == "macos":
            shutil.rmtree(folder)
        else:
            sync_files(folder, None)
        print(f"Uninstalled Torden from {folder}")
    else:
        print("Torden is not installed.")


def build(target, archives, do_install=False):
    if HOST == "windows" and target != "windows":
        wsl = ["wsl.exe", "--cd", str(ROOT), "--exec"]
        cmd = [*wsl, "python3", "tools/build.py", target]
        if archives:
            directory = subprocess.check_output([*wsl, "wslpath", "-u", str(archives)], text=True).strip()
            cmd += ["--package", directory]
        run(*cmd)
        return

    cmake = find_cmake()
    options = toolchain(target)
    native = deps.prepare(target)
    work = WORK / FOLDERS[target]
    output = OUTPUT / FOLDERS[target]
    run(cmake, "-S", ROOT, "-B", work, "-DCMAKE_INSTALL_MESSAGE=NEVER",
        f"-DPython3_EXECUTABLE:FILEPATH={sys.executable}", f"-DDEPS:PATH={native.as_posix()}", *options)
    run(cmake, "--build", work, "--config", "Release", "--parallel")
    with tempfile.TemporaryDirectory(dir=work) as temp:
        stage = Path(temp) / "Torden"
        run(cmake, "--install", work, "--config", "Release", "--prefix", stage,
            *(["--strip"] if target == "linux" else []))
        if target == "linux":
            run("strip", "--strip-unneeded", *stage.glob("*.so.*"))
        if target == "macos":
            sign_bundle(stage / "Torden.app")
        if archives:
            package(cmake, target, stage, archives)
        if target == "macos" and (output / "Torden.app").exists():
            shutil.rmtree(output / "Torden.app")
        shutil.copytree(stage, output, symlinks=True, dirs_exist_ok=True, copy_function=copy_file)
        # Drop the previous runtime when rebuilding a 1.0.0 checkout in place.
        if target != "macos":
            for name in ("SDL3.dll" if target == "windows" else "libSDL3.so.0", "licenses/SDL.txt"):
                obsolete = output / name
                if not linked(obsolete.parent):
                    try:
                        obsolete.unlink(missing_ok=True)
                    except PermissionError as error:
                        move_running(obsolete, error)
        print(f"Built {output}", flush=True)
        if do_install:
            install(stage)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", nargs="?", choices=[*FOLDERS, "all", "clean"], default=HOST,
                        help="build the host by default, build all three targets, or clean generated files")
    parser.add_argument("--package", type=Path, metavar="DIR", help="create the installer, AppImage or Mac ZIP in DIR")
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--install", action="store_true", help="build and install Torden for the current user")
    actions.add_argument("--uninstall", action="store_true", help="remove Torden without building or deleting settings")
    args = parser.parse_args()
    if not HOST:
        parser.error("Torden supports Windows, Linux and macOS")
    if (args.install or args.uninstall) and args.target != HOST:
        parser.error(f"--install and --uninstall require the host target ({HOST})")
    if args.uninstall:
        if args.package:
            parser.error("--uninstall cannot be combined with --package")
        uninstall()
        return
    if args.target == "clean":
        for folder in [*(OUTPUT / name for name in FOLDERS.values()), WORK]:
            if folder.is_dir():
                shutil.rmtree(folder)
        if OUTPUT.is_dir() and not any(OUTPUT.iterdir()):
            OUTPUT.rmdir()
        return
    archives = args.package.resolve() if args.package else None
    for target in FOLDERS if args.target == "all" else [args.target]:
        build(target, archives, args.install)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(f"build.py: {error}") from error
