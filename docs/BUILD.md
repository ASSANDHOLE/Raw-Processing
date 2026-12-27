# Build and test

Use a clean checkout. The default CTest suite uses synthetic or bundled inputs and does not require a camera roll or downloaded model weights. The desktop tests need a graphical session and a supported GPU.

## Apple silicon

The Mac target is arm64 on macOS 14 or later. Use the native arm64 shell, Xcode command line tools, a recent macOS SDK, CMake 3.24 or newer, Ninja, Homebrew in `/opt/homebrew`, and micromamba or conda. The release script currently checks for GLib 2.90.x headers.

```sh
brew install cmake ninja pkgconf glib
bash scripts/prepare-macos.sh
RAWDEV_LAB_NAME="Local" bash scripts/build-release-macos.sh
export QT_PLUGIN_PATH="$PWD/.deps/macos/qt-core/lib/qt6/plugins"
build=.deps/macos/release-arm64/editor
ctest --test-dir "$build" --output-on-failure
"$build/rawdev" --help
```

To run the development editor in the same shell, use the executable under `Raw Processing Lab – Local.app/Contents/MacOS` in the build directory. A Lab name gives the app a distinct identifier and disables Finder document priority. Keep the build directory path free of spaces for pkg-config.

The preparation script creates two isolated conda environments from the explicit specifications under [packaging/macos](../packaging/macos) and verifies the Lensfun archive. The build script compiles Lensfun and the patched HEIC stack. CMake downloads the other pinned dependencies. For offline builds you may supply a prepared work directory as the first argument to both scripts. Use `qt-core/` and `desktop-extra/` for the environments, `vendor/{libraw,rtprocess,imath,openexr,json}/` for unpacked source trees, `vendor/lensfun-0.3.4.tar.gz` for Lensfun, `heic/` for x265 and libheif archives, and `desktop/_deps/` for the ONNX Runtime archive.

## Windows x64

Use Visual Studio 2022 with Desktop development with C++, a Windows SDK, CMake 3.24 or newer, PowerShell and 7-Zip. The setup scripts use pinned Qt and vcpkg downloads.

```powershell
.\scripts\setup-qt.ps1
.\scripts\setup-processing.ps1
cmake --preset windows-msvc -DRAWDEV_BUILD_GUI=ON
cmake --build --preset release
ctest --preset release
```

To launch the editor, run `.\scripts\run-editor.ps1`. Keep deployed plugins, runtimes and asset directories beside the executable.

For a separate Windows developer app with isolated preferences, configure with `-DRAWDEV_WINDOWS_LAB=ON` in its own build directory. Leave this off for MSI packaging. The package script reads the project icon from the PNG frames in `assets/icons/RawProject.icns` and registers only `.rawproc`. SAM and ViTMatte checkpoints remain optional downloads.

On Windows, the Display menu and Display Settings both offer Windows SDR content brightness. Apply changes the active HDR display for all apps. The undocumented Windows setter may be unavailable. In that case use the Windows HDR settings link. On quit, the editor offers to restore changes it still owns. The photo-free tests use a simulated writer.

## Tests and optional inputs

The default desktop selection covers keyboard and mouse input, masks, project storage, crop, curves and preview versus CPU rendering. The developer suite also contains photo-specific tests. Configure with `-DRAWDEV_TEST_WITH_PHOTOS=ON` to run the entire desktop suite when its local reference inputs are available. A full run can write reports under `output/`.

- Set `RAWDEV_TEST_CAMERAS` to a folder containing only sample RAW files to run the `camera_formats` desktop test.
- Set `RAWDEV_TEST_WORKFLOW_RAW` to a local RAW for workflows such as `ellipse_editor`. Some older integration tests expect specific camera models, framing or bracket sequences.
- The optional embedded lens reference check reads `TestImages/sony-embedded-ofx.json` and matching RAW files. Synthetic lens tests always run.
- Model validation uses opt-in environment variables. See [model tests](../tests/model_tests.cpp) and [desktop tests](../tests/gui_tests.cpp) before enabling downloads.

## Distribution

For a normal Apple silicon package, omit `RAWDEV_LAB_NAME`, rebuild and use Python 3.11 or newer with `dmgbuild==1.6.7`, `ds-store==1.3.4` and `mac-alias==2.2.4` installed. Then run `python3 scripts/package-release-macos.py .deps/macos dist`. This makes an ad hoc signed image for local use. Developer ID signing and notarization are separate release steps. For the Windows installer see [package-windows.ps1](../scripts/package-windows.ps1).

Before publishing a binary, review the actual components in the final package. Preserve notices for the relevant build. Offer equivalent access to its complete corresponding source, including covered dependencies, patches, build and installation scripts, alongside the binary. A GitHub snapshot of this application repository alone omits dependency source trees. Review third-party data, model and codec terms separately. Keep private signing credentials, local model caches and photographs out of release archives.
