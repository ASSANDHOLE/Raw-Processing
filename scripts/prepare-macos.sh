#!/bin/bash
# Prepare isolated arm64 SDKs. Core C++ dependencies are pinned in CMake.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-"$repo/.deps/macos"}
if [[ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]]; then
    echo "Run in a native Apple silicon shell." >&2
    exit 1
fi
mkdir -p "$work/vendor"
work=$(cd "$work" && pwd)
for name in qt-core desktop-extra; do
    if [[ ! -f "$work/$name/conda-meta/history" ]]; then
        tool=${CONDA_EXE:-$(command -v micromamba || command -v conda || true)}
        if [[ -z "$tool" ]]; then
            echo "Install arm64 micromamba or conda for the pinned SDKs." >&2
            exit 1
        fi
        "$tool" create -y -p "$work/$name" --file "$repo/packaging/macos/$name-osx-arm64.txt"
    fi
done
archive="$work/vendor/lensfun-0.3.4.tar.gz"
if [[ ! -f "$archive" ]]; then
    curl --fail --location --proto '=https' --proto-redir '=https' --retry 2 \
        https://codeload.github.com/lensfun/lensfun/tar.gz/refs/tags/v0.3.4 -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "dafb39c08ef24a0e2abd00d05d7341b1bf1f0c38bfcd5a4c69cf5f0ecb6db112  $archive" | shasum -a 256 -c -
if [[ ! -d "$work/vendor/lensfun" ]]; then
    temporary=$(mktemp -d "$work/vendor/lensfun.XXXXXXXX")
    tar -xf "$archive" -C "$temporary" --strip-components 1
    mv "$temporary" "$work/vendor/lensfun"
fi
printf 'Dependencies prepared in %s\n' "$work"
