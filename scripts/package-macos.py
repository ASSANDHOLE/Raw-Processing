"""Package the arm64 editor, Qt Cocoa plugins, and their Mach-O dependencies.

Usage: python3 scripts/package-macos.py INPUT.app OUTPUT.app QT_PREFIX [LIB_DIR ...]
Run after building the editor. The output must be a new bundle path.
"""
import argparse
from collections import deque
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def output(*args):
    return subprocess.check_output(args, text=True)


def rpaths(binary):
    lines = output("otool", "-l", binary).splitlines()
    return [lines[i+2].strip().removeprefix("path ").rsplit(" (offset", 1)[0]
            for i, line in enumerate(lines) if line.strip() == "cmd LC_RPATH"]


def dependencies(binary):
    return [line.strip().split(" (compatibility version", 1)[0]
            for line in output("otool", "-L", binary).splitlines()[1:]]


def resolve(name, source, exe, search):
    def expand(path):
        return Path(path.replace("@loader_path", str(source.parent))
                        .replace("@executable_path", str(exe.parent)))
    if name.startswith("@rpath/"):
        tail = name[len("@rpath/"):]
        paths = [expand(path) / tail for path in rpaths(source)]
        paths.extend(folder / tail for folder in search)
    else:
        paths = [expand(name)]
    for path in paths:
        if path.is_file():
            return path.resolve()
    raise RuntimeError(f"Cannot resolve {name} required by {source}")


def package(src, dest, qt, search):
    contents = dest / "Contents"
    shutil.copytree(src, dest, symlinks=True)
    executable = next((src / "Contents/MacOS").iterdir())
    framework_dir = contents / "Frameworks"
    framework_dir.mkdir(exist_ok=True)
    pending = deque([(executable, contents / "MacOS" / executable.name)])
    plugins = qt / "lib/qt6/plugins"
    for pattern in ("platforms/libqcocoa.dylib", "styles/libqmacstyle.dylib",
                    "imageformats/*.dylib", "iconengines/*.dylib", "tls/libqsecuretransportbackend.dylib"):
        matches = list(plugins.glob(pattern))
        if not matches:
            raise RuntimeError(f"Missing Qt plugins matching {pattern}")
        for plugin in matches:
            target = contents / "PlugIns" / plugin.relative_to(plugins)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(plugin, target)
            pending.append((plugin, target))
    processed = set()
    origins = {}
    while pending:
        source, target = pending.popleft()
        if target in processed:
            continue
        processed.add(target)
        changes = []
        refs = dependencies(source)
        # Qt plugins have a .dylib suffix but are Mach-O bundles with no ID entry.
        if source.suffix == ".dylib" and output("otool", "-D", source).splitlines()[1:]:
            refs = refs[1:]  # LC_ID_DYLIB
            changes += ["-id", "@rpath/" + target.name]
        for name in refs:
            if name.startswith(("/usr/lib/", "/System/Library/")):
                continue
            original = resolve(name, source, executable, search)
            filename = Path(name).name
            if filename in origins and origins[filename] != original:
                if origins[filename].read_bytes() != original.read_bytes():
                    # Keep distinct provider builds when two prefixes expose the same SONAME.
                    tag = hashlib.sha256(original.read_bytes()).hexdigest()[:10]
                    filename = tag + "-" + filename
            dep = framework_dir / filename
            if filename not in origins:
                origins[filename] = original
                shutil.copy2(original, dep)
                pending.append((original, dep))
            changes += ["-change", name, "@loader_path/" + os.path.relpath(dep, target.parent)]
        for path in set(rpaths(source)):
            changes += ["-delete_rpath", path]
        if changes:
            subprocess.run(["install_name_tool", *changes, target], check=True)
    resources = contents / "Resources"
    (resources / "qt.conf").write_text("[Paths]\nPlugins = PlugIns\n")
    project = Path(__file__).resolve().parents[1]
    shutil.copytree(project / "licenses", resources / "licenses", dirs_exist_ok=True)
    shutil.copy2(project / "LICENSE", resources / "licenses/RawProcessing.txt")
    for name in ("THIRD-PARTY-NOTICES.md", "LICENSE-MIT"):
        if (project / name).is_file():
            shutil.copy2(project / name, resources / "licenses" / name)
    for binary in processed:
        if binary != contents / "MacOS" / executable.name:
            subprocess.run(["codesign", "--force", "-s", "-", binary], check=True)
    subprocess.run(["codesign", "--force", "-s", "-", dest], check=True)
    subprocess.run(["codesign", "--verify", "--deep", "--strict", dest], check=True)
    print(f"Verified {len(processed)} Mach-O files")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("source", "destination", "qt"):
        parser.add_argument(key, type=Path)
    parser.add_argument("library_dirs", type=Path, nargs="*")
    args = parser.parse_args()
    dest = args.destination.absolute()
    if dest.exists():
        parser.error(f"Destination already exists: {dest}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as stage:
        temp = Path(stage) / dest.name
        package(args.source.resolve(), temp, args.qt.resolve(), [d.resolve() for d in args.library_dirs])
        temp.rename(dest)
    print(dest)


if __name__ == "__main__":
    main()
