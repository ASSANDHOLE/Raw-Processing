# Raw Processing on Apple silicon

Open **Raw Processing.app** and choose **File → Open**, or use Finder’s **Open With** on a supported camera RAW. The development kernels run in Metal. For photos that fit its working-memory budget, the editor keeps a packed RGB buffer on the GPU for global adjustments and reuses the output of noise reduction and sharpening. Masked and larger photos use bounded tiles. The CPU and presenter share the Metal grading output. Sparse pixel edits update the affected pixels at each preview size and are applied at full precision for export. Mask and detail passes run in bounded batches, with up to two tiles in flight. The build has been exercised on a 16 GB M1 MacBook Pro.

Pinch or spread two fingers over the photo or the **Curves** graph to zoom around the pointer. In **Curves**, you can also scroll to zoom. On a zoomed graph, select **Pan** and drag with one finger, or hold **Option** and drag with a pointer. **Fit** restores the full curve and exits Pan mode.

## Camera RAW support

Open, Merge exposure bracket and Files share a list of 15 extensions. The header identifies the sensor layout. A file extension on its own does not guarantee that every camera or compression mode works.

| Camera family | Extensions | Tested examples |
| --- | --- | --- |
| Apple | DNG | iPhone XS Bayer, iPhone 12 Pro and 17 Pro Max ProRAW |
| Canon | CRW, CR2, CR3 | EOS D60, 5D Mark IV, EOS R and R6 Mark III C-RAW |
| Nikon | NEF, NRW | Z 6, COOLPIX P1000 |
| Fujifilm | RAF | X-T4 compressed and X-E5 lossy compressed |
| Sony | ARW, SR2, SRF | a7 III, DSC-R1, four-color DSC-F828 |
| Panasonic and OM System | RW2, ORF | G9, OM-1 |
| Pentax, Samsung and Hasselblad | PEF, SRW, 3FR | K-r, NX3300, CFV-50c |
| Ricoh and DJI | DNG | GR III, Mavic 3 Pro |

**Bayer.** These files retain the original reconstruction, RawNIND, Bayer cleanup and Auto Estimate options. This includes mosaic DNGs.

**X-Trans.** Choose Markesteijn with three passes (default), one pass or Fast on the RAW tab. The 6 × 6 color pattern is read in active sensor coordinates. Single-frame highlight inpainting is available.

**Linear DNG and four-color sensors.** The Mac uses [Apple's RAW decoder](https://developer.apple.com/documentation/coreimage/cirawfilter) with full-sized output, native baseline exposure, no boost and [local tone mapping disabled](https://developer.apple.com/documentation/coreimage/cirawfilter/localtonemapamount) where available. The editor keeps floating-point linear BT.2020 pixels and applies orientation once. White balance adjustments work relative to this decoded color. The initial temperature control is relative to D65. Rendering can differ from Photos. Support depends on the RAW decoders installed with macOS.

Regular masks, layers, RGB denoising, curves and HDR export are available for all three paths. Bayer-specific tools and local demosaicing are unavailable for X-Trans and decoded RGB. Projects that select these new reconstruction methods require a compatible build.

For the optional desktop regression test, point `RAWDEV_TEST_CAMERAS` at a folder containing only RAW fixtures and run `./rawdev_desktop_tests camera_formats`. Set `RAWDEV_TEST_CAMERA_HDR=1` to include a masked layer and HDR HEIC readback. These tests use temporary projects and exports. Samples came from [raw.pixls.us](https://raw.pixls.us/) and the [RevelRaw CC0 collection](https://github.com/tellodaniel/revelraw-sample-raw-files). The editor and installer contain no sample photographs.

## Saving projects

New projects default to a single **.rawproc** file, including projects without masks. **Save** keeps the path and format of the project you opened. To switch formats or make a copy, choose **File → Save project as → Binary (.rawproc)** or **JSON (.rawproc.json)**. Keep your source RAW alongside it. **Open project** accepts these two suffixes. Ordinary JSON files are excluded.

A project containing a rotated ellipse requires pipeline 27. Object masks otherwise use pipeline 26. See [mask storage](local-masks.md#project-storage-for-object-masks) for details.

## Grouped inspector

The histogram starts open. Click **Histogram** to collapse it or enable **View → Fit histogram to window height** to fold it automatically in short windows. In **All**, click the checkbox to compare an adjustment or double-click its name to jump to the controls. Space toggles the focused adjustment and Return opens it. **Light**, **Color**, **Detail**, **Lens**, **RAW** and **Masks** group the controls. Each mask set has its own checkbox. Base also has a separate RAW refinement switch. Turn off **View → Grouped inspector** for the original list.

## Layers and selective curves

Choose **Layers** at the top of the left pane, beside **Files**, or press ⌘⇧L. **Base · RAW** holds the RAW reconstruction, sensor denoising, optical corrections and first adjustments. **+ New layer** starts from the result of the preceding enabled layers and gives you a fresh inspector. Each layer has its own white balance, exposure, tone, contrast, color, curves, noise reduction, sharpening, defringing, vignette and mask sets. Crop, straighten, pixel overrides and export rendering follow the entire stack.

Layers run from top to bottom in full-resolution scene-linear RGB. Select a row to edit it in the main inspector. The canvas shows the combined result. Double-click a name to rename it, uncheck a row to bypass that pass, or use **Earlier** and **Later** to change the order. **Lock adjustments** prevents edits to the selected layer’s controls. Earlier edits still feed into later layers. All steps remain editable after reopening.

**Masks / local tools** shows only the current layer’s masks. Ranges sample that layer’s global result. **Ignore global adjustments** starts from the input to that pass. **Sets…** controls protection between sets in the same pass. A new editing layer receives the completed pixels, including the protected result.

**Curves…** edits the selected layer. Local curves in the mask controls affect only the selected set. Use **Luma vs Luma / RGB** for the original tone and channel curves. The other curves start on a horizontal neutral line. Use **Pick from photo** to place a point, add anchors around it and adjust **Point change**. A hue input wraps at red. Luminance inputs follow the graph headroom. All six selective curves sample the same color after the Y and RGB curves in that layer.

- **Luma vs Sat** adjusts color intensity by brightness.
- **Hue vs Hue**, **Hue vs Sat** and **Hue vs Luma** rotate, intensify or lighten the selected colors.
- **Sat vs Sat** and **Sat vs Luma** target colors by their saturation.

Select a point and enable **Preview affected colors** in the right pane. The sampled SDR view keeps the strongest matches in color and dims the rest. The graph shades the same falloff. **Auto** follows the selected point’s actual interpolation and strength. Type a half-width in hue degrees or a percentage of the input axis to try a narrower range. **Set band** inserts boundary anchors up to the existing neighbors in one undo step. The preview shows where the point can act, including local mask coverage, even while the point is neutral. It stays out of exports.

## HDR preview

The Display menu controls SDR/HDR preview, photo white and output roll-off. **Match HDR export** uses the export reference white, normally 203 nits. Set the intended peak to 500 nits for a 500-nit delivery. Roll-off introduces a shoulder near the target peak. Disable roll-off to inspect literal input patch levels. Changing display brightness affects the preview headroom and can make some targets physically unreachable.

The Metal surface uses extended-linear sRGB and floating-point EDR. The editor converts scene-linear Rec.2020 into this space once. When a per-display system white estimate is available, the renderer requests each intended luminance divided by that estimate. With unknown system white, preview uses ordinary display white as 1.0 and labels this mode **Relative white**. The HDR status also reports the current headroom and estimated current peak when known. A colorimeter is required to verify emitted luminance. The preview scale and the display’s current peak do not change the exported PQ encoding.

**Display Settings** shows the active macOS preset above the picker. **Preferred** starts checked with HDR Photography, Photography (P3-D65) and HDR Video where available. Uncheck it to see all available presets.

Choose **Edit list…** to include factory or custom presets. Check the ones you want and select one in the **Default** column. Choosing a default also checks that preset. **Save** puts it first and selects it whenever you open Display Settings with Preferred on. The actual display only changes when you click **Change preset**. **Restore Defaults** resets the selection in the editor. Save to keep that change or cancel to keep your previous list.

The list is saved for each screen in app preferences. A renamed or reordered preset keeps its place when macOS preserves its ID. If the default disappears, the next available preferred preset is selected. If all are unavailable, the app falls back to the starting list or shows all modes. For custom white points, the description shows the reported x and y coordinates when available.

**Change preset** applies your selection to that display for all apps. Selecting an item alone does nothing to the screen. The HDR/SDR preview toggle and Photo white remain independent of this change.

The first successful change on each display starts a temporary session. The editor remembers the prior preset and reads its brightness slider if adjustable. Returning to that preset in the editor restores the slider too. On normal quit, choose **Restore**, **Keep current** or **Cancel quit**. A display with a different active preset chosen outside the editor is skipped. Only connected, active, unmirrored displays with identifiable presets can be switched. A fixed-white reference preset has no adjustable brightness to save.

Preset switching uses [CoreDisplay](https://github.com/totocaster/refmode) and the slider uses [DisplayServices](https://github.com/nriley/brightness/blob/master/brightness.c). Both interfaces are undocumented. **Open macOS Displays** remains available if a system update or a particular panel prevents direct switching. The app checks each change and reports failures. It does not change automatic brightness preferences. Force quitting cannot trigger the restoration prompt.

For a lower-brightness HDR comparison, apply **HDR Video (P3-ST 2084)** and set **Photo white** to **System SDR white**. That uses the display’s reported 100-nit SDR white for the preview. **Match HDR export white** uses your export’s reference white for the photo. The 13-inch M1 Retina display uses adaptive EDR. Repeat the patch test and measure the physical screen when moving to PROLED XDR. [Apple display reference modes](https://support.apple.com/en-us/108321)

### PROLED XDR preset guide

These are example targets for a MacBook Pro display. Other Apple displays may offer different modes or luminance targets. [Apple PROLED XDR technical paper, pp. 12–18](https://images.apple.com/macbook-pro/proled-xdr-display/pdf/PROLED_XDR_Display_Technical_Paper.pdf#page=12)

| Preset | SDR white | HDR peak | Room light | Use |
| --- | ---: | ---: | ---: | --- |
| HDR Photography (P3-D65) | 203 nits | 1,624 nits | 64 lux | Grade wide-gamut HDR stills with a D65 white point. |
| HDR Video (P3-ST 2084) | 100 nits | 1,000 nits sustained full-screen | 16 lux | Master PQ/HDR10 video in P3/D65, or compare HDR with a dimmer SDR white. |
| Apple XDR Display (P3-2000 nits) | Adjustable | 2,000 nits | Adaptive | General desktop use with P3 color and HDR. |
| Apple XDR Display (P3 + Adobe RGB-2000 nits) | Adjustable | 2,000 nits | Adaptive | General desktop use in workflows that also need Adobe RGB colors. |
| HDTV Video (BT.709-BT.1886) | 100 nits | SDR | 10 lux | Grade SDR HD video in Rec.709 with the BT.1886 display curve. |
| NTSC Video (BT.601 SMPTE-C) | 100 nits | SDR | 10 lux | Review or master NTSC archival SD video using SMPTE-C primaries. |
| PAL & SECAM Video (BT.601 EBU) | 100 nits | SDR | 10 lux | Review or master PAL/SECAM archival SD video using EBU primaries. |
| Digital Cinema (P3-DCI) | 48 nits | SDR | 0.03 lux | Grade theatrical P3 content using the DCI white point. |
| Digital Cinema (P3-D65) | 48 nits | SDR | 0.03 lux | Grade theatrical P3 content targeting D65 white. |
| Design & Print (P3-D50) | 160 nits | SDR | 32 lux | Design or proof print work using P3 and D50 white. |
| Design & Print (Adobe RGB-D50) | 160 nits | SDR | 32 lux | Design or proof print work using Adobe RGB and D50 white. |
| Photography (P3-D65) | 160 nits | SDR | 64 lux | Edit SDR photos for wide-gamut P3 displays. |
| Photography (Adobe RGB-D65) | 160 nits | SDR | 64 lux | Edit SDR photos in Adobe RGB with D65 white. |
| Internet & Web (sRGB) | 80 nits | SDR | 64 lux | Check photos and graphics targeting the web’s sRGB gamut. |
| Medical Imaging (DICOM-350 nits) | 350 nits | SDR | 25 lux | Non-diagnostic grayscale review using DICOM GSDF and a 350:1 luminance ratio. |
| Medical Imaging (DICOM-600 nits) | 600 nits | SDR | 25 lux | Non-diagnostic grayscale review using DICOM GSDF and a 600:1 luminance ratio. |

## RAW denoising

Enable **RAW denoising** in the adjustments list to use the bundled FP32 model. See [RawNIND on macOS](rawnind-mac.md) for its resource layout and GPU path.

## Object selection

Install SAM 2.1 Base+ from the model dialog or choose a folder containing the verified official `model.safetensors`. The default folder is `~/Library/Application Support/RawProcessing/models/sam2.1-base-plus-v1/`. Verification precedes local Core ML model assembly. The reconstructed weight blobs are verified again. Runtime installation and inference require no Python. The encoder runs once per image and the decoder reuses its embeddings for subsequent clicks.

### Sony ARW in Finder

On the first launch of the regular editor from /Applications or ~/Applications, choose **Make Default** to request that macOS open Sony ARW files with this copy. The editor targets only com.sony.arw-raw-image. Other formats retain their defaults. Choose **File → Make Default for Sony ARW…** to request the change later. Copies on the disk image, developer builds and test programs skip setup.

### Paint repairs and optional ViTMatte-B

The Mac version offers **Convert to FP16…** in **AI model…**. It creates and verifies a 193.4 MB model locally before removing the verified original. To return to FP32, use **Restore FP32…** and confirm the 386.8 MB download. Core ML maintains separate caches for the two graphs. Only switch after saving work if another version of the editor also needs the original model.

Before refinement, **Paint in** and **Paint out** edit the SAM mask. This locks the points and candidate picker. **Clear paint** or undo every stroke to unlock SAM. **Show paint** marks additions in gold and removals in coral.

With **Use AI edges** on, the refined matte is locked. Add or remove pixels locally without recalculating any other edges. **Clear touch-ups** restores the uncorrected matte and leaves the earlier SAM edits intact. Switch AI edges off and back on to compare. Changing the underlying SAM input while AI edges are off invalidates the prior matte and its touch-ups. Undo restores them. Reopen a saved object via **Masks → Shape → Repair selection…** to correct it offline.

**Refine with ViTMatte** offers a separate 386.8 MB download on first use. Confirm **Download and install** or choose an existing folder from **⋯**. The default path is `~/Library/Application Support/RawProcessing/models/vitmatte-base/pytorch_model.bin`. The application verifies the size and SHA-256 before use. Core ML compiles the model on first use and can cache about 1.7 GB of derived data in the application cache. The initial compilation can take a minute or two. Subsequent loads reuse the cache where available. See [local masks](local-masks.md) for the band settings, comparison and offline behavior.
