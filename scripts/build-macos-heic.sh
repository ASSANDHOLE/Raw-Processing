#!/bin/bash
# Build the same 10-bit encoder and literal chroma offset controls used by the editor.
set -euo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
build=${1:-"$project/build/mac-heic"}
mkdir -p "$build"
build=$(cd "$build" && pwd)
prefix="$build/codecs"

fetch() {
    local url=$1 archive=$2 algorithm=$3 expected=$4
    if [[ ! -f "$archive" ]]; then
        curl --fail --location --retry 2 "$url" --output "$archive.part"
        mv "$archive.part" "$archive"
    fi
    echo "$expected  $archive" | shasum -a "$algorithm" -c -
}
fetch 'https://bitbucket.org/multicoreware/x265_git/get/4.2.tar.gz' "$build/x265-4.2.tar.gz" 512 \
    53fe7b3a1c9f10bfad33f3d794b9ace87973993a5ebfabb2021b2679b1c9c44a0da9d33e9b75347571a14e6bb8224ed55d619d93c9d106d1637dcd28f99a3895
fetch 'https://github.com/strukturag/libheif/releases/download/v1.23.7/libheif-1.23.7.tar.gz' "$build/libheif-1.23.7.tar.gz" 256 \
    f7483e818503ea6224c8863e4a56ac02c7089021a98472c811c12aa19faf2475

mkdir -p "$build/x265-src" "$build/heif-src"
tar xf "$build/x265-4.2.tar.gz" --strip-components 1 -C "$build/x265-src"
tar xf "$build/libheif-1.23.7.tar.gz" --strip-components 1 -C "$build/heif-src"
patch -d "$build/x265-src" -p1 -i "$project/cmake/ports/x265/explicit-chroma-qp.patch"
cmake -S "$build/x265-src/source" -B "$build/x265-build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DHIGH_BIT_DEPTH=ON \
    -DMAIN12=OFF -DENABLE_SHARED=ON -DENABLE_CLI=OFF -DENABLE_ASSEMBLY=OFF
cmake --build "$build/x265-build" --parallel 6
cmake --install "$build/x265-build"
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
cmake -S "$build/heif-src" -B "$build/heif-build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DX265_LIBRARY="$prefix/lib/libx265.dylib" \
    -DX265_INCLUDE_DIR="$prefix/include" -DWITH_LIBDE265=ON -DWITH_X265=ON -DENABLE_PLUGIN_LOADING=OFF \
    -DWITH_X264=OFF -DWITH_OpenH264_DECODER=OFF -DWITH_AOM_DECODER=OFF -DWITH_AOM_ENCODER=OFF \
    -DWITH_LIBSHARPYUV=OFF -DWITH_EXAMPLES=OFF -DWITH_GDK_PIXBUF=OFF -DBUILD_TESTING=OFF -DBUILD_DOCUMENTATION=OFF
cmake --build "$build/heif-build" --parallel 6
cmake --install "$build/heif-build"
