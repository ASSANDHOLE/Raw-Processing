"""Package a self-contained release .app in a Finder drag-install DMG.
Requires dmgbuild 1.6.7. The app is already signed by package-macos.py.
Does not install, alter user defaults, sign with a private key or submit to Apple.
"""
import argparse
import hashlib
import importlib.metadata
import os
from pathlib import Path
import plistlib
import re
import subprocess
import tempfile

import dmgbuild
from ds_store import DSStore


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def inspect_app(app):
    subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
    root = app / "Contents"
    info = plistlib.loads((root / "Info.plist").read_bytes())
    require(app.name == "Raw Processing.app" and info["CFBundleIdentifier"] == "org.rawprocessing.editor",
            "Use the regular Raw Processing build")
    handlers = {t: d for d in info["CFBundleDocumentTypes"] for t in d["LSItemContentTypes"]}
    require(handlers["org.rawprocessing.project"]["LSHandlerRank"] == "Owner" and
            handlers["org.rawprocessing.project"]["CFBundleTypeRole"] == "Editor" and
            handlers["public.camera-raw-image"]["LSHandlerRank"] == "Alternate" and
            handlers["com.sony.arw-raw-image"]["LSHandlerRank"] == "Alternate" and
            "public.json" not in handlers, "Unexpected Finder registration")
    types = {d["UTTypeIdentifier"]: d for d in info["UTExportedTypeDeclarations"]}
    require(types["org.rawprocessing.project"]["UTTypeTagSpecification"]["public.filename-extension"] == ["rawproc"],
            "Missing .rawproc type")
    project = types["org.rawprocessing.project"]
    icon = "RawProject.icns"
    require(project.get("UTTypeIconFile") == icon and "UTTypeIcons" not in project and
            handlers["org.rawprocessing.project"].get("CFBundleTypeIconFile") == icon and
            "CFBundleTypeIconFile" not in handlers["public.camera-raw-image"] and
            info.get("CFBundleIconFile") == "bayer.icns", "Incorrect project icon registration")
    resource = root / "Resources" / icon
    require(resource.read_bytes() == (Path(__file__).resolve().parents[1] / "assets/icons" / icon).read_bytes(),
            "Project icon differs from the source asset")
    with tempfile.TemporaryDirectory() as scratch:
        sizes = Path(scratch) / "RawProject.iconset"
        subprocess.run(["iconutil", "-c", "iconset", resource, "-o", sizes], check=True)
        for size in (16, 32, 128, 256, 512):
            for scale in ("", "@2x"):
                require((sizes / f"icon_{size}x{size}{scale}.png").is_file(), "Missing project icon size")
    require(not any(p.name in ("model.safetensors", "pytorch_model.bin", "vitmatte-b.fp16.bin") or p.name.endswith(
            (".rawproc", ".rawproc.json", ".ARW")) for p in root.rglob("*")), "Unexpected personal data or model")
    for name, digest in (("alpha.onnx","e12032c4b25c5378a42b71fe30b9d783d5e4bfd733b3f898af731693b2a4e6e6"),
                         ("alpha-fp16.onnx","78713893d2ce0bb12bed14b5f58bdd041120374e26a7caa7d3f1263269a43237")):
        graph = root / "Resources/models/vitmatte-base" / name
        require(hashlib.sha256(graph.read_bytes()).hexdigest() == digest, "Invalid " + name)
    executable = root / "MacOS" / info["CFBundleExecutable"]
    binaries = [executable, *root.rglob("*.dylib")]
    require(len(binaries) > 1, "Missing packaged libraries")
    commands = subprocess.check_output(["otool", "-arch", "arm64", "-l", *binaries], text=True)
    versions = re.findall(r"^\s*minos\s+([0-9.]+)", commands, re.M)
    require(len(versions) == len(binaries), "Check arm64 platform tags in the dependency closure")
    version_tuple = lambda s: tuple(map(int,s.split(".")))
    highest = max(versions, key=version_tuple)
    require(version_tuple(highest) <= version_tuple(info["LSMinimumSystemVersion"]),
            f"Bundled code requires macOS {highest}")
    for name in re.findall(r"^\s*name (.*?) \(offset [0-9]+\)",commands,re.M):
        require(name.startswith(("@loader_path/","@rpath/","/System/Library/","/usr/lib/")),
                "External dependency " + name)
    print(f"Verified {len(binaries)} Apple silicon binaries. Highest deployment target {highest}.")
    return info["CFBundleShortVersionString"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app",type=Path)
    parser.add_argument("destination",type=Path)
    args = parser.parse_args()
    app = args.app.resolve()
    version = inspect_app(app)
    folder = args.destination.resolve()
    folder.mkdir(parents=True,exist_ok=True)
    target = folder / f"Raw-Processing-{version}-arm64.dmg"
    checksum = target.with_suffix(".dmg.sha256")
    require(not target.exists() and not checksum.exists(), "Select a new destination for this build")
    # The disk image includes dmgbuild's built-in arrow graphic and its license.
    dist = importlib.metadata.distribution("dmgbuild")
    license = next(dist.locate_file(f) for f in dist.files if str(f).endswith("/licenses/LICENSE"))
    places = {app.name:(140,108),"Applications":(500,108)}
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        stage = Path(tmp)
        image = stage / target.name
        dmgbuild.build_dmg(str(image), f"Raw Processing {version}", settings={
            "format":"UDZO", "compression_level": 9, "filesystem":"HFS+",
            "files":[str(app),(str(license),".dmgbuild-license.txt")],
            # SetFile -a E adds Finder metadata to a signed bundle. Let Finder
            # decide whether to display the extension without changing the app.
            "symlinks":{"Applications":"/Applications"},
            "window_rect":((180,165),(640,240)), "background":"builtin-arrow",
            "icon_locations":places, "icon_size":104, "text_size":14,
            "icon":str(app/"Contents/Resources/bayer.icns"), "default_view":"icon-view",
            "show_status_bar":False, "show_toolbar":False, "show_sidebar":False,
        })
        subprocess.run(["hdiutil","verify",image],check=True)
        mount = stage / "verify"
        mount.mkdir()
        subprocess.run(["hdiutil","attach","-nobrowse","-readonly","-mountpoint",mount,image],check=True)
        try:
            require(os.readlink(mount/"Applications")=="/Applications", "Invalid Applications link")
            require(inspect_app(mount/app.name)==version, "Wrong app in image")
            require((mount/".background.tiff").is_file(), "Missing background")
            with DSStore.open(str(mount/".DS_Store"), "r") as store:
                for name,location in places.items():
                    require(tuple(store[name]["Iloc"]) == location, "Invalid Finder position for " + name)
            print("Verified Finder layout, application copy and Applications link")
        finally:
            subprocess.run(["/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister",
                            "-u", mount / app.name], check=False)
            subprocess.run(["hdiutil","detach",mount],check=True)
        with image.open("rb") as fh:
            digest = hashlib.file_digest(fh,"sha256").hexdigest()
        image.rename(target)
        checksum.write_text(f"{digest}  {target.name}\n")
    print(target, target.stat().st_size, digest)


if __name__ == "__main__":
    main()
