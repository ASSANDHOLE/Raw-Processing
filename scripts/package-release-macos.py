"""Collect the portable arm64 release and make a verified, personal-use DMG.

Run build-release-macos.sh first. Provide the prepared macOS work directory
and destination. Requires Python 3.11+ and dmgbuild 1.6.7 on the build machine.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    tools = Path(__file__).resolve().parent
    work = args.work.resolve()
    release = work / "release-arm64"
    build = release / "editor"
    qt = work / "qt-core"
    with tempfile.TemporaryDirectory(prefix="package-",dir=release) as temp:
        app = Path(temp) / "Raw Processing.app"
        try:
            subprocess.run([
                sys.executable, tools / "package-macos.py", build / app.name, app, qt,
                release / "heic/codecs/lib", qt / "lib", work / "desktop-extra/lib",
                release / "lensfun/lib", build / "_deps/onnxruntime-osx-arm64-1.24.4/lib"
            ], check=True)
            subprocess.run([
                sys.executable, tools / "make-macos-dmg.py", app, args.destination.resolve()
            ], check=True)
        finally:
            if app.exists():
                subprocess.run(["/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister",
                                "-u", app], check=False)


if __name__ == "__main__":
    main()
