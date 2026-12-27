#!/bin/bash
# Build from the SDKs prepared by prepare-macos.sh. Optional source trees in vendor/ allow offline builds.
set -euo pipefail
source_root=$(cd "$(dirname "$0")/.." && pwd)
work=$(cd "${1:-$source_root/.deps/macos}" && pwd)
root="$work/release-arm64"
qt="$work/qt-core"
extra="$work/desktop-extra"
lens="$root/lensfun"
build="$root/editor"
heic="$root/heic"
export MACOSX_DEPLOYMENT_TARGET=14.0
export CMAKE_GENERATOR=Ninja
export PATH="$extra/bin:$qt/bin:$PATH"
# Build the pinned, patched HEIC stack at the same deployment target as the app.
mkdir -p "$heic" "$root/glib/lib/pkgconfig" "$build/_deps"
if [[ ! -f "$heic/codecs/lib/pkgconfig/libheif.pc" ]]; then
    for archive in x265-4.2.tar.gz libheif-1.23.7.tar.gz; do
        if [[ -f "$work/heic/$archive" ]]; then cp "$work/heic/$archive" "$heic/"; fi
    done
    PKG_CONFIG_PATH="$extra/lib/pkgconfig:$qt/lib/pkgconfig" CMAKE_PREFIX_PATH="$extra:$qt" \
        bash "$source_root/scripts/build-macos-heic.sh" "$heic"
fi
# Use the arm64 redistributable GLib runtime. Homebrew's runtime targets the host OS.
# Its 2.90 headers include the generated glibconfig.h missing from the Qt prefix.
glib_version=$(/opt/homebrew/bin/pkg-config --modversion glib-2.0)
[[ "$glib_version" = 2.90.* ]]
ln -sf "$qt/lib/libglib-2.0.0.dylib" "$root/glib/lib/libglib-2.0.dylib"
ln -sf "$qt/lib/libintl.8.dylib" "$root/glib/lib/libintl.dylib"
cat > "$root/glib/lib/pkgconfig/glib-2.0.pc" <<EOF
Name: GLib
Description: GLib runtime in the Apple silicon SDK
Version: 2.90.1
Libs: -L$root/glib/lib -lglib-2.0 -lintl
Cflags: $(/opt/homebrew/bin/pkg-config --cflags glib-2.0)
EOF
export PKG_CONFIG_PATH="$heic/codecs/lib/pkgconfig:$lens/lib/pkgconfig:$root/glib/lib/pkgconfig:$extra/lib/pkgconfig:$qt/lib/pkgconfig"
if [[ ! -f "$lens/lib/pkgconfig/lensfun.pc" ]]; then
cmake --fresh -S "$work/vendor/lensfun" -B "$root/lensfun-build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$lens" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DPYTHON=OFF -DBUILD_DOC=OFF -DBUILD_TESTS=OFF -DBUILD_LENSTOOL=OFF \
    -DINSTALL_HELPER_SCRIPTS=OFF -DINSTALL_PYTHON_MODULE=OFF -DBUILD_FOR_SSE=OFF -DBUILD_FOR_SSE2=OFF
cmake --build "$root/lensfun-build" --parallel 8
cmake --install "$root/lensfun-build"
fi
export CMAKE_PREFIX_PATH="$qt:$extra"
if [[ -f "$work/desktop/_deps/onnxruntime-osx-arm64-1.24.4.tgz" ]]; then
    cp "$work/desktop/_deps/onnxruntime-osx-arm64-1.24.4.tgz" "$build/_deps/"
fi
options=(-DRAWDEV_BUILD_GUI=ON -DBUILD_TESTING=ON)
for dep in libraw rtprocess imath openexr json; do
    key=$(printf '%s' "$dep" | tr '[:lower:]' '[:upper:]')
    if [[ -d "$work/vendor/$dep" ]]; then
        options+=("-DFETCHCONTENT_SOURCE_DIR_$key=$work/vendor/$dep")
    else
        options+=("-U" "FETCHCONTENT_SOURCE_DIR_$key")
    fi
done
# Refresh the GLib header paths exported by Lensfun after Homebrew patch updates.
cmake -S "$source_root" -B "$build" -U __pkg_config_checked_LENSFUN -DPython3_EXECUTABLE=/usr/bin/python3 -DCMAKE_BUILD_TYPE=Release -DRAWDEV_LAB_NAME="${RAWDEV_LAB_NAME:-}" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DOpenCV_DIR="$qt/lib/cmake/opencv4" -Drawdev_lensfun_database="$lens/share/lensfun/version_1" \
    "${options[@]}" -DOpenMP_libomp_LIBRARY="$qt/lib/libomp.dylib" \
    -DOpenMP_CXX_FLAGS="-Xclang -fopenmp" -DOpenMP_CXX_LIB_NAMES=libomp -DOpenMP_CXX_INCLUDE_DIR="$qt/include"
cmake --build "$build" --parallel 10 --target rawdev_editor rawdev_desktop_tests rawdev rawdev_model_tests \
    rawdev_pixelshift_tests rawdev_adjustment_tests rawdev_embedded_tests rawdev_bracket_tests rawdev_editor_tests rawdev_tests
