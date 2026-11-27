"""Build and reload the ESP32 Agent Desk desktop preview on Windows."""

import argparse
import hashlib
import msvcrt
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import time
import urllib.request


ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / "build-preview"
SDL_NAME = "SDL2-devel-2.32.10-mingw.tar.gz"
SDL_BASE = "SDL2-2.32.10"
SDL_ARCH = "x86_64-w64-mingw32"
SDL_SHA256 = "83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2"


def required_tool(name, *fallbacks):
    candidates = [shutil.which(name), *(str(path) for path in fallbacks)]
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return str(Path(candidate).resolve())
    raise RuntimeError(f"{name} not found. Add the x64 MinGW / CMake / Ninja tools to PATH.")


def toolchain():
    esp = Path(os.environ.get("IDF_TOOLS_PATH", r"C:\Espressif\tools"))
    cmake = required_tool("cmake", esp / "cmake/3.30.2/bin/cmake.exe")
    ninja = required_tool("ninja", esp / "ninja/1.12.1/ninja.exe")
    gcc = required_tool("gcc", Path(r"C:\mingw64\bin\gcc.exe"))
    env = os.environ.copy()
    env["PATH"] = str(Path(gcc).parent) + os.pathsep + env.get("PATH", "")
    arch = subprocess.check_output([gcc, "-dumpmachine"], env=env, text=True).strip()
    if arch != SDL_ARCH:
        raise RuntimeError(f"gcc targets {arch}, expected {SDL_ARCH}.")
    return cmake, ninja, gcc, env


def project_source(explicit):
    config = ROOT / "preview-source.local.txt"
    if explicit is not None:
        project = explicit.resolve()
    elif config.is_file():
        value = config.read_text(encoding="utf-8-sig").strip()
        if not value:
            raise RuntimeError(f"Empty preview source path in {config}.")
        project = (ROOT / value).resolve()
    else:
        project = ROOT
    if not (project / "main").is_dir():
        raise RuntimeError(f"Firmware project not found at {project}; expected a main directory. "
                           f"Check --project-source or {config}.")
    return project


def lvgl_source(explicit, project):
    candidates = ([explicit] if explicit else [project / "managed_components/lvgl__lvgl", CACHE / "deps/lvgl",
                                               ROOT / "managed_components/lvgl__lvgl"])
    for directory in candidates:
        directory = directory.resolve()
        header = directory / "include/lvgl/lv_version.h"
        if not (directory / "CMakeLists.txt").is_file() or not header.is_file():
            continue
        source = header.read_text(encoding="utf-8")
        if all(re.search(rf"^\s*#\s*define\s+LVGL_VERSION_{part}\s+{n}\b", source, re.M)
               for part, n in [("MAJOR", 9), ("MINOR", 6), ("PATCH", 0)]):
            return directory
    raise RuntimeError("Locked LVGL 9.6.0 not found. Run 'idf.py build' in this project once, "
                       "or pass --lvgl-source pointing to the unpacked locked component.")


def sdl_sdk():
    deps = CACHE / "deps"
    sdk = deps / SDL_BASE / SDL_ARCH
    required = ["bin/SDL2.dll", "include/SDL2/SDL.h", "lib/libSDL2.dll.a"]
    if all((sdk / name).is_file() for name in required):
        return sdk
    deps.mkdir(parents=True, exist_ok=True)
    archive = deps / SDL_NAME
    if archive.is_file():
        data = archive.read_bytes()
    else:
        print(f"Downloading official {SDL_NAME} into the project cache ...")
        with urllib.request.urlopen(f"https://www.libsdl.org/release/{SDL_NAME}", timeout=45) as response:
            data = response.read(32 * 1024 * 1024)
    if hashlib.sha256(data).hexdigest() != SDL_SHA256:
        raise RuntimeError(f"Unexpected SDL2 package checksum. Check {archive} and retry.")
    if not archive.is_file():
        archive.write_bytes(data)
    with tarfile.open(archive, "r:gz") as package:
        for entry in package.getmembers():
            prefix = f"{SDL_BASE}/{SDL_ARCH}/include/SDL2/"
            fixed = {f"{SDL_BASE}/{SDL_ARCH}/{name}" for name in required}
            if entry.name not in fixed and not (entry.name.startswith(prefix) and entry.name.endswith(".h")):
                continue
            relative = Path(entry.name).parts
            if not entry.isfile() or ".." in relative or Path(entry.name).is_absolute():
                raise RuntimeError(f"Invalid SDL2 archive entry: {entry.name}")
            destination = deps.joinpath(*relative)
            destination.parent.mkdir(parents=True, exist_ok=True)
            with package.extractfile(entry) as source:
                destination.write_bytes(source.read())
    if not all((sdk / name).is_file() for name in required):
        raise RuntimeError(f"Incomplete SDL2 development kit in {sdk}.")
    return sdk


def is_cmake_file(path):
    return path.suffix.lower() == ".cmake" or path.name == "CMakeLists.txt"


def snapshot(project):
    suffixes = {".c", ".h", ".inc", ".hpp", ".cc", ".cpp"}
    files = {}
    for directory in (project / "main", ROOT / "preview", ROOT / "tests/ui_host/stubs"):
        for path in directory.rglob("*"):
            if path.suffix.lower() not in suffixes and not is_cmake_file(path):
                continue
            try:
                props = path.stat()
                files[path] = props.st_mtime_ns, props.st_size
            except FileNotFoundError:  # editors may atomically replace a file
                continue
    return files


def stop(child):
    if child is not None and child.poll() is None:
        child.terminate()
        child.wait(timeout=5)


def run(args):
    project = project_source(args.project_source)
    print(f"Firmware source and watch directory: {project / 'main'}")
    cmake, ninja, gcc, env = toolchain()
    lvgl = lvgl_source(args.lvgl_source, project)
    sdk = sdl_sdk()
    variant = "quick" if args.quick else "normal"
    build = CACHE / f"cmake-agent-desk-{variant}"
    configure = [cmake, "-G", "Ninja", "-S", str(ROOT / "preview"), "-B", str(build),
                 f"-DCMAKE_MAKE_PROGRAM={ninja}", f"-DCMAKE_C_COMPILER={gcc}",
                 f"-DLVGL_SOURCE_DIR={lvgl}", f"-DSDL2_SDK={sdk}", f"-DBUDDY_PROJECT_SOURCE={project}",
                 "-DCMAKE_BUILD_TYPE=Release", f"-DBUDDY_PREVIEW_QUICK={'ON' if args.quick else 'OFF'}"]
    command = [cmake, "--build", str(build), "--parallel", str(min(8, os.cpu_count() or 2))]

    child = None
    slot = 0
    configured = None
    attempted = None
    candidate = snapshot(project)
    last_change = time.monotonic() - 1
    try:
        while True:
            if child is not None and child.poll() is not None:
                return child.returncode
            current = snapshot(project)
            if current != candidate:
                candidate, last_change = current, time.monotonic()
            if candidate != attempted and time.monotonic() - last_change >= 0.30:
                attempted = candidate
                cmake_inputs = {path: stamp for path, stamp in candidate.items() if is_cmake_file(path)}
                if cmake_inputs != configured:
                    print("Configuring LVGL preview ...")
                    result = subprocess.run(configure, cwd=ROOT, env=env)
                    configured = cmake_inputs if result.returncode == 0 else None
                built = False
                if configured is not None:
                    print("\nBuilding LVGL preview ...")
                    built = subprocess.run(command, cwd=ROOT, env=env).returncode == 0
                if built:
                    # Do not relink or overwrite a running .exe on Windows.
                    stage = CACHE / f"run-{slot}"
                    stage.mkdir(exist_ok=True)
                    exe = stage / "buddy_preview.exe"
                    shutil.copy2(build / exe.name, exe)
                    shutil.copy2(sdk / "bin/SDL2.dll", stage)
                    if args.self_test:
                        return subprocess.run([str(exe), "--self-test"], cwd=stage, env=env).returncode
                    if child is not None and child.poll() is not None:
                        return child.returncode
                    stop(child)
                    child = subprocess.Popen([str(exe)], cwd=stage, env=env)
                    slot ^= 1
                    print(f"Preview ready (PID {child.pid}). Save edits to reload; close the window to stop.")
                    if args.once:
                        return child.wait()
                else:
                    print("Build failed. " + ("Previous window kept. " if child else "") +
                          "Fix and save to retry.")
                    if args.self_test or args.once:
                        return 1
            time.sleep(0.20)
    finally:
        stop(child)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project-source", type=Path, help="Firmware project to compile and watch; overrides preview-source.local.txt")
    parser.add_argument("--lvgl-source", type=Path, help="Use a specific unpacked LVGL 9.6.0 component")
    parser.add_argument("--quick", action="store_true", help="Standby after 5s, then display-off after 10s")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--once", action="store_true", help="Build and run without watching files")
    modes.add_argument("--self-test", action="store_true", help="Run the SDL input regression and exit")
    args = parser.parse_args()
    CACHE.mkdir(exist_ok=True)
    with (CACHE / "preview.lock").open("a+b") as lock:
        lock.seek(0)
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError:
            print("A preview or build is already running for this project. Close it first.")
            return 1
        try:
            return run(args)
        except KeyboardInterrupt:
            return 0
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            print(f"Preview error: {error}")
            return 1


if __name__ == "__main__":
    raise SystemExit(main())
