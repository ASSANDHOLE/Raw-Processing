# Raw Processing

A non-destructive RAW photo editor for **Apple silicon and Windows**. Use different demosaicing algorithms in different parts of a photo, grade in scene-linear Rec.2020, and check HDR highlights in nits.

**[Quick start · Your first edit](docs/guide.md)** — Set exposure, darken a bright sky and export a copy.

**New in 1.3.7** · [Multipoint gradients and linked masks](docs/local-masks.md#gradients-with-multiple-peaks), White ceiling for clipped lights and [opt-in Codex integration](docs/agent.md).

| Download 1.3.7 | Signing and notarization |
| --- | --- |
| [macOS · Apple silicon (DMG)](https://github.com/ASSANDHOLE/Raw-Processing/releases/download/v1.3.7/Raw-Processing-1.3.7-arm64.dmg) | The disk image and app are **signed with Developer ID and notarized by Apple**. |
| [Windows · x64 (MSI)](https://github.com/ASSANDHOLE/Raw-Processing/releases/download/v1.3.7/Raw-Processing-1.3.7-windows-x64.msi) | The installer and editor are **unsigned**. Windows may show an unknown publisher or a SmartScreen warning. |

[Release notes and SHA-256 checksums](https://github.com/ASSANDHOLE/Raw-Processing/releases/tag/v1.3.7) · [Mac installation](packaging/macos/INSTALL.md) · [Build on macOS or Windows](docs/BUILD.md)

[RAW refinement](#raw-refinement) · [RAW denoising](#raw-denoising) · [SAM and ViTMatte](#sam-and-vitmatte) · [Curves](#preview-affected-colors) · [Fine control](#fine-control-and-pixel-editing) · [HDR accuracy](#hdr-accuracy)

## RAW refinement

Raw Processing started with a metal grille in a sunset photo. The grille had sharp lines and bands of false color. Changing the demosaicing algorithm fixed the color but changed detail elsewhere. We built **RAW refinement** to borrow color from a second reconstruction only where the photo needed it.

| Base reconstruction · VNG4 | RAW refinement · AMaZE color only |
| :---: | :---: |
| ![Blue and orange moiré across a neutral metal grille reconstructed with VNG4](docs/images/grille-vng4.png) | ![The same lines with most false color removed by taking chroma from AMaZE](docs/images/grille-amaze-chroma.png) |

*Same synthetic Bayer pattern at 2×. The right crop takes color from AMaZE while preserving the luminance of the VNG4 reconstruction.*

On a Bayer RAW, choose **RAW refinement** and draw a rectangle or polygon around the problem area. The editor reconstructs the full mosaic and blends the result into your selection before tone and color adjustments.

| What you see | What to try |
| --- | --- |
| Sharp detail with rainbow bands on fabric, grilles or roof tiles | **Chroma only** borrows color from another demosaicer while keeping the current luminance. |
| Colored speckles or moiré | **Chroma cleanup** smooths color using brightness edges as a guide. Start at 2 px and raise the strength gradually. |
| Broken lines or jagged edges | **Full RGB** blends in both detail and color from the alternative reconstruction. |

Feather the boundary inward and toggle **Enabled** to compare at 100%.

## RAW denoising

The bundled [RawNIND Bayer model](assets/rawnind-bayer-v1/NOTICE) denoises and demosaics on the GPU. Look at the dark puzzle piece around the yellow tab. The colored speckles fade while the curved seam stays visible.

| RCD · denoising off | RawNIND · 70% strength |
| :---: | :---: |
| ![Red, green and blue speckles on the dark surface of a jigsaw puzzle](docs/images/puzzle-rcd.png) | ![The same puzzle piece with less color noise around the curved seam](docs/images/puzzle-rawnind.png) |

*Same [Panasonic GX850 RAW](docs/model-examples.md#raw-denoising) at ISO 2000. Both crops use +1.25 EV and 2× magnification.*

Start at **70% strength** and inspect fine texture at 100% zoom. To reduce colored speckles while keeping more grain, enable **Set color strength separately** and raise only **Color strength**.

Prefer a specific demosaicer? **Bayer sensor cleanup** smooths same-color samples before reconstruction. **Noise reduction** works later on the developed RGB image.

## SAM and ViTMatte

Choose **Select object…** and click to include or exclude areas. SAM 2.1 encodes the photo once per selection window and reuses that work for each click. **Refine with ViTMatte** estimates how much of each edge pixel belongs to the subject.

| Source crop | SAM 2.1 mask | After ViTMatte |
| :---: | :---: | :---: |
| ![Blue and orange points of a folded paper star](docs/images/paper-source.png) | ![Jagged edges and gaps near the tips of the paper star](docs/images/paper-sam.png) | ![Refined mask following the straight folds and pointed tips](docs/images/paper-vitmatte.png) |
| ![A dark curl and wisps of hair against white](docs/images/hair-source.png) | ![SAM selects the main curl but misses the hooked tip and loose strands](docs/images/hair-sam.png) | ![Refined mask tracing the hooked tip and individual strands above and below it](docs/images/hair-vitmatte.png) |

*White is selected, black is excluded and gray means partial coverage. The middle column shows the mask sent to ViTMatte with **Fill small gaps** on. Neither example uses manual painting. [Photos and settings](docs/model-examples.md#object-selection)*

- **Folded paper · General (±64 px)** follows the straight sides of the points and closes the gaps inside the star.
- **Flyaway hair · Hair (±160 px)** searches farther from the outline. Look for the thin strands above the curl and the hook at its left tip.

Use **Paint in** or **Paint out** before refinement to correct the starting mask. After refinement, painting changes only the pixels you touch and preserves the rest of the matte.

Both models run locally. The editor asks before downloading weights. [Saved masks](docs/local-masks.md#project-storage-for-object-masks) reopen offline, even without the models installed.

## Preview affected colors

In **Hue vs Sat**, use **Pick from photo** on an orange petal and turn on **Preview affected colors**. The preview keeps the strongest matches in color and dims the rest toward gray. Look for unexpected matches elsewhere in the frame before you raise saturation.

![Hue vs Sat curve with the selected hue band shaded on the graph and orange flowers isolated against dim gray foliage in the influence preview](docs/images/curve-influence.png)

*Here the selected point raises saturation by 28% at 10° hue. The rest of the photo is dimmed only in this preview. [CC0 Sony DSC-R1 sample, archive 3221](https://github.com/tellodaniel/revelraw-sample-raw-files)*

**Auto** follows the curve’s current falloff. Enter a half-width such as **±10°** to preview a tighter range, then click **Set band** to add boundary points in one undo step. If two objects share the same hue, use a local mask to separate them.

## Fine control and pixel editing

- **Gradient points** · Draw a gradient, then open **Shape → Gradient points…** to set up to 16 positions and strengths. Choose **Within** to clip a gradient to a second mask, including an object selection. Hover for the local strength. [Mask guide](docs/local-masks.md#gradients-with-multiple-peaks)
- **Local agent control** · **Edit → Allow agent for this photo…** lets an MCP client inspect the current viewport, sample linear RGB and make undoable edits. Access ends when you change photos or stop it. [Connect Codex](docs/agent.md)
- **Highlight recovery** · On a single mosaic RAW, **Inpaint highlights** estimates nearby color. **White ceiling** gives fully clipped light cores equal RGB at the white-balanced sensor peak. Exposure and later grades can still alter the result. These options cannot recover detail that the sensor never recorded.
- **Hue** · Use the arrow keys for 0.1° steps, Shift-drag for finer control, or type a value to 0.01°.
- **Curves** · Shift-drag a point vertically at one-tenth speed while keeping its input fixed. In a tone curve, type a change such as −0.05 EV.
- **Pixel Edit** · Zoom to 64× and repair one developed pixel. Copy a color from its 5 × 5 neighborhood while preserving the target’s luminance, or enter linear Rec.2020 RGB values directly, including values above 1.0.

<img src="docs/images/pixel-edit.png" width="492" alt="Pixel Edit dialog showing the 5 × 5 neighborhood, the outlined center pixel, linear RGB controls and the original swatch with Keep target luminance checked">

*On the [paper star](docs/model-examples.md#object-selection), sampling the upper-left swatch gives the center pixel a warmer color while keeping its luminance. Compare the pixel inside the gold outline with **Original** before clicking **Apply pixel**.*

## HDR accuracy

**Reference white and peak brightness are separate controls.** With reference white at 203 nits and highlight roll-off disabled, a neutral pixel at 1.0 maps to 203 nits. One stop above white maps to **406 nits** and two stops above maps to **812 nits**.

Choose **Photo white → Match HDR export white** to preview at the export reference. Switch to **System SDR white** to judge the same edit relative to your desktop. Switching preview modes leaves the exported PQ values unchanged. Use the histogram, waveform or RGB parade in **HDR · nits** to inspect highlights beyond the display’s current headroom.

The [HDR tests](tests/gui_tests.cpp) verify the digital signal at two stages.

- **Preview.** The Mac Metal test reads back five neutral patches from 100 to 500 nits at three simulated system-white levels. In the 1.3.5 Mac test, every channel was within 0.5 nits of its target.
- **Export.** The tests encode and decode Rec.2020 PQ patches in AVIF, HEIC and JPEG XL and compare them with expected PQ values. The HEIC test also checks 203-nit white and an 812-nit highlight.

Physical screen brightness depends on the preset, available headroom and calibration. Verifying light emitted by the panel requires a meter.

## Editing and saving

Use **Layers** for independent passes, each with its own adjustments and masks. In **All**, toggle an adjustment for a quick comparison or double-click its name to open its controls.

Open a single RAW, merge an exposure bracket, or reconstruct a Sony pixel-shift capture. Save edits as `.rawproc` or `.rawproc.json` and keep the original captures alongside the project.

- **HDR or SDR** — 10-bit HEIC and AVIF, or 16-bit JPEG XL. HEIC offers 4:4:4 sampling for fine color detail.
- **SDR** — JPEG or PNG with an sRGB profile.
- **Scene-linear** — 32-bit floating-point OpenEXR for further processing.

[Mask guide](docs/local-masks.md) · [Mac display and camera guide](docs/macos.md) · [Build and test on macOS or Windows](docs/BUILD.md) · [Third-party notices](THIRD-PARTY-NOTICES.md)

## Developer reference

The editor uses C++20 and Qt 6. macOS uses Metal, Core ML and MPSGraph. Windows uses Direct3D 11 and DirectML.

<details>
<summary>Command line and source map</summary>

### Command line

The `rawdev` executable can inspect a RAW file and compare reconstructions. Use a new directory for each development run.

```sh
rawdev inspect photo.ARW
rawdev develop photo.ARW --out output/comparison --algorithms amaze,rcd,lmmse
rawdev compare output/comparison/amaze.exr output/comparison/rcd.exr
```

The comparison files use 32-bit floating-point linear Rec.2020 RGB with a D65 white point. The command line retains sensor orientation.

### Source map

| Directory | Contents |
| --- | --- |
| [include/rawdev](include/rawdev) | Image, adjustment, reconstruction and project interfaces |
| [src](src) | RAW development, layers, masks, color processing and command line |
| [src/gui](src/gui) | Editor, scopes, project storage, segmentation and export |
| [src/platform](src/platform) | macOS and Windows rendering, display and inference backends |
| [assets](assets) | Icons, model graphs, denoiser and attribution |
| [tests](tests) | Engine and desktop regressions with synthetic and optional local inputs |
| [scripts](scripts) and [cmake](cmake) | Dependency setup, build, conversion and packaging |

</details>

## Licensing

Raw Processing as a combined application is licensed under [GPL-3.0-or-later](LICENSE). For independent reuse, files with the SPDX expression `MIT OR GPL-3.0-or-later` may be used under either license at your choice. Keep the [MIT notice](LICENSE-MIT) with copies or substantial portions when using the MIT option.

The MIT option applies only to the marked files. It does not extend to the complete editor, linked GPL code, included tables, generated model assets, or other unmarked files. Check each dependency when extracting a component. For example, the full imaging pipeline depends on GPL demosaicing code and camera data. Third-party source, models and data retain their respective terms. See [third-party notices](THIRD-PARTY-NOTICES.md) and the [dependency inventory](docs/dependencies.md).

To distribute a compiled build, provide the complete corresponding source for that version, including applicable dependency sources, modifications and build scripts. See the [release checklist](docs/BUILD.md#distribution).
