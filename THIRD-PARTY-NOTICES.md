# Third-party notices

Raw Processing combines original editor code with separately licensed source, data, inference graphs and linked libraries. This inventory identifies important boundaries for source reuse. Individual notices and attribution remain in the [licenses directory](licenses) and alongside the assets. The [build inventory](docs/dependencies.md) gives dependency versions and locations.

## Code and data present in the repository

| Paths | Origin and terms |
| --- | --- |
| [noise_profiles.inc](src/noise_profiles.inc) | ISO measurements by [darktable contributors](https://github.com/darktable-org/darktable/blob/b06f8befdeab32bb9c818df7ef8edb5a69f4c4a4/data/noiseprofiles.json), GPL-3.0-or-later. The [generator](tools/generate_noise_profiles.py) retains contributor credits, filters unsupported samples and merges repeated ISO values. |
| [classical_demosaic.cpp](src/classical_demosaic.cpp) and [reference generator](tools/generate_classical_reference.py) | Menon and Malvar–He–Cutler implementation and numerical reference based on Colour Demosaicing v0.2.6. Retain the [BSD-3-Clause notice](licenses/colour-demosaicing.txt). The pixel-shift pipeline also calls this code. |
| [temperature_table.hpp](src/temperature_table.hpp) | Robertson table from LittleCMS 2.19.1 by Marti Maria Saguer. The source header contains the original [MIT notice](licenses/LittleCMS-MIT.txt). |
| [embedded_lens.cpp](src/embedded_lens.cpp) and [embedded_lens.hpp](include/rawdev/embedded_lens.hpp) | Derived from the Lens Correction OFX metadata reader. The source identifies its provenance. No Adobe LCP profiles are included. |
| [vcpkg overlays](cmake/ports) | Adapted port definitions from Microsoft vcpkg. Retain the [vcpkg MIT notice](licenses/vcpkg-MIT.txt). Patches also contain excerpts from the respective upstream projects and must be used with their terms. |
| [x265 patch](cmake/ports/x265/explicit-chroma-qp.patch) | Raw Processing modifies x265 to expose manual chroma QP offsets. The Mac and Windows build scripts apply the same local change. See the [x265 notice](licenses/x265-COPYRIGHT.txt). |

## Assets and inference

- **RawNIND** includes the FP32 Bayer denoiser, originally by Benoit Brummer at UCLouvain and converted to ONNX by RAWmakase. The [attribution](assets/rawnind-bayer-v1/NOTICE) and [CC BY 4.0 license](assets/rawnind-bayer-v1/LICENSE) accompany the model. The generated [MPSGraph topology](src/platform/macos/rawnind_graph.inc) derives from this model.
- **SAM 2.1 Base+** uses Meta's model and Transformers. The [ONNX graphs](assets/sam2-base-plus/NOTICE.txt) and [Core ML templates](assets/sam2-coreml/NOTICE.txt) have separate conversion notices. See [SAM 2](licenses/SAM2-Apache-2.0.txt) and [Transformers](licenses/Transformers-Apache-2.0.txt) for the Apache 2.0 terms.
- **ViTMatte-B** uses HUST Vision Lab's Composition-1k model. The [graph notice](assets/vitmatte-base/NOTICE.txt) describes the FP32 and modified FP16 graphs and the tensor range table. See [Apache 2.0](licenses/Transformers-Apache-2.0.txt).
- The full SAM and ViTMatte checkpoints are obtained separately. They are excluded from this source tree. Lensfun camera and lens profile data come from the Lensfun build and retain the [CC BY-SA 3.0 notice](licenses/Lensfun-Database-CC-BY-SA-3.0.txt).

## Linked libraries

The engine compiles selected [librtprocess](https://github.com/CarVac/librtprocess/tree/9a858270acb2096e2e403d932760ee688fcac425) sources directly. Retain its [original license file](licenses/librtprocess.txt), including the Boost Software License for the specified SLEEF portions. The application links [Exiv2](https://exiv2.org/download) and, through libheif, [x265](https://x265.readthedocs.io/en/master/introduction.html). These components use GPL terms in this build.

The combined application is released under [GPL-3.0-or-later](LICENSE). Verify the precise libraries, runtime plugins, models, license texts and corresponding source for each platform when making a binary distribution. Different components have different conditions. See the [distribution checklist](docs/BUILD.md#distribution).
