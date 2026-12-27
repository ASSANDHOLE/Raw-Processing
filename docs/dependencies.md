# Dependencies

The following table records the original Windows dependency selection and shared engine sources. The Mac build uses the same CMake pins for the engine. The platform runtimes differ.

| Dependency | Exact selection | License / role |
|---|---|---|
| [LibRaw](https://www.libraw.org/download) | 0.22.2 | LGPL-2.1 option of its LGPL/CDDL dual license · decode, sensor preprocessing, matrix metadata and reference AHD |
| [librtprocess](https://github.com/CarVac/librtprocess/tree/9a858270acb2096e2e403d932760ee688fcac425) | `9a858270acb2096e2e403d932760ee688fcac425` | GPLv3-family source notices. AMaZE, RCD, LMMSE, DCB, IGV, VNG4, AHD, HPHD, border handling and optional highlight inpainting |
| [Colour Demosaicing](https://github.com/colour-science/colour-demosaicing/tree/v0.2.6) | v0.2.6, Menon and MHC source hashes in `tests/fixtures/classical-demosaic.json` | BSD-3-Clause · native C++ adaptations, reference numerical fixtures. notice in `licenses/colour-demosaicing.txt` |
| [OpenEXR](https://github.com/AcademySoftwareFoundation/openexr/releases/tag/v3.5.2) | 3.5.2 | BSD-3-Clause · FLOAT RGB EXR and metadata |
| [Imath](https://github.com/AcademySoftwareFoundation/Imath/releases/tag/v3.2.3) | 3.2.3 | BSD-3-Clause · OpenEXR dependency |
| libdeflate, bundled in OpenEXR | 1.26 | MIT · lossless compression |
| OpenJPH, bundled in OpenEXR | 0.32.0 | BSD-2-Clause. OpenEXR transitive codec (not selected for exports) |
| zstd, bundled in OpenEXR | 1.5.7 | BSD-3-Clause option. OpenEXR transitive codec (not selected for exports) |
| [nlohmann/json](https://github.com/nlohmann/json/releases/tag/v3.12.0) | 3.12.0 | MIT · reports and provenance |
| [Qt Base / Widgets](https://download.qt.io/official_releases/qt/6.12/6.12.0/) | 6.12.0, official MSVC 2022 x64 build `6.12.0-0-202609280346` | GPLv3/LGPLv3 options. Core, Gui, Widgets, Concurrent. Qt Test for validation |
| [OpenCV](https://github.com/opencv/opencv/tree/4.12.0) | 4.12.0, vcpkg port 7, `intrinsics` feature, default features off | Apache-2.0 and bundled notices · core/imgproc for bilateral noise reduction, Gaussian detail filters and cubic remapping |
| [Lensfun](https://github.com/lensfun/lensfun/tree/v0.3.4) | 0.3.4, local overlay port 3 | Library LGPLv3 · profile database CC-BY-SA-3.0. calibrated optics and manual distortion/CA |
| LittleCMS Robertson temperature table | `lcms2.19.1/src/cmswtpnt.c`, SHA-256 `825DB15623E9E9E5095AED5B8D802EB8CD946C75DCFD541F690AD6075A8461FE` | MIT · table and attribution vendored in `src/temperature_table.hpp` |
| [libavif](https://github.com/AOMediaCodec/libavif/tree/v1.4.2) / libaom | 1.4.2 port 1 / 3.13.3 | BSD-2-Clause/Apache-2.0 notices / BSD-2-Clause. AVIF encoding and readback, AOM feature |
| libyuv / libjpeg-turbo | 1916 / 3.2.0 | BSD-3-Clause / IJG, BSD-3-Clause and zlib notices · libavif transitive conversion/runtime libraries |
| [libjxl](https://github.com/libjxl/libjxl/tree/v0.11.2) | 0.11.2, command-line tools disabled | BSD-3-Clause. JPEG XL encoding, color signaling and readback |
| Brotli / Highway / LittleCMS | 1.2.0 / 1.4.0 / 2.19.1 port 1 | MIT / Apache-2.0 or BSD-3-Clause plus bundled notices / MIT · libjxl dependencies |
| GLib | 2.88.2 | LGPL-2.1-or-later AND (LGPL-2.1-only OR MPL-1.1), plus bundled notices. Lensfun runtime dependency |
| gettext-libintl / libiconv | 0.22.5 port 4 / 1.19 | LGPL family and bundled notices. GLib runtime dependencies |
| libffi / PCRE2 / zlib | 3.7.1 / 10.47 port 1 / 1.3.2 port 1 | MIT / BSD family / zlib notices. GLib runtime dependencies |
| dirent | 1.26 | MIT. GLib Windows build dependency |

## Offline camera noise estimates

Auto Estimate checks [darktable measurements](../src/noise_profiles.inc) against noise measured in the current Bayer RAW. The table includes 7,783 ISO samples for 430 camera models. The editor requires a matching model, a compatible make and an ISO in the calibrated range. It interpolates between neighboring samples in log ISO. Only when all four Bayer phases agree with the prediction does the profile contribute 25% to the estimate. Unknown cameras, conflicting measurements and out-of-range ISO values keep the measured result.

Refresh the table deliberately using the [pinned JSON](https://github.com/darktable-org/darktable/blob/b06f8befdeab32bb9c818df7ef8edb5a69f4c4a4/data/noiseprofiles.json) and `python3 tools/generate_noise_profiles.py noiseprofiles.json`. The generator verifies the source digest, skips flagged or unusable samples, and merges duplicate ISO entries by channel median. Camera support for loading files and the Bayer-only Auto Estimate tool are separate.

## Additional codecs and metadata

The Windows HEIC build uses libheif 1.23.1, x265 4.2 and libde265 1.1.1. The Apple silicon script builds libheif 1.23.7 and x265 4.2 with the chroma-offset patch. Both link Exiv2 0.28.9 for EXIF, XMP and IPTC metadata. The Mac SDK specifications list exact package versions and hashes for other libraries, including Qt 6.10.2.

## Rebuild inputs

- [Core source archives](../cmake/Dependencies.cmake) include SHA-256 values for LibRaw, librtprocess, Imath, OpenEXR and nlohmann/json.
- [Mac Qt SDK](../packaging/macos/qt-core-osx-arm64.txt) and [supplementary SDK](../packaging/macos/desktop-extra-osx-arm64.txt) are explicit conda environment specifications. The [preparation script](../scripts/prepare-macos.sh) pins Lensfun. The [HEIC script](../scripts/build-macos-heic.sh) pins x265 and libheif.
- [Windows dependencies](../scripts/setup-processing.ps1) use the checked vcpkg snapshot with [overlays](../cmake/ports). The [Qt bootstrap](../scripts/setup-qt.ps1) verifies the SDK archive.
- [Windows inference](../cmake/SegmentationDependencies.cmake) uses ONNX Runtime with DirectML. [Mac inference](../cmake/platform/DarwinViTMatte.cmake) uses ONNX Runtime 1.24.4 with Core ML for ViTMatte. ONNX Runtime also supplies [third-party notices](../licenses/ONNXRuntime-ThirdPartyNotices.txt).
- See [third-party notices](../THIRD-PARTY-NOTICES.md) for included source and data, [model settings](../src/gui/model_store.cpp) for checkpoint revisions, and [build instructions](BUILD.md) for platform steps.
