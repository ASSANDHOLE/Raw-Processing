# Raw Processing 1.3.7 for Apple silicon

## Install or update

1. Save open projects and quit Raw Processing. Open **Raw-Processing-1.3.7-arm64.dmg**.
2. Drag **Raw Processing** onto **Applications**. Choose **Replace** to update a previous installation.
3. Eject the disk image and launch **Raw Processing** from Applications.
4. If prompted about Sony ARW files, choose **Make Default** to open them in Raw Processing or **Keep Current** to preserve your viewer. You can choose **File → Make Default for Sony ARW…** later.

The [1.3.7 release](https://github.com/ASSANDHOLE/Raw-Processing/releases/tag/v1.3.7) targets Apple silicon on macOS 14 or later and was tested on macOS 27.3. The release DMG and app are signed with Developer ID and notarized by Apple. The DMG includes the notarization ticket.

## Projects and models

- The regular app declares **.rawproc** as its own document type. Finder can also offer it under Open With for camera RAW images. It leaves existing user choices in place.
- For **.rawproc.json**, choose **File → Open project**. Finder also recognizes that suffix as ordinary JSON. Avoid changing the default for all JSON files.
- If you need an older editor to open the original project, use **Save project as** before adding gradient points, linking masks with **Within** or choosing **White ceiling**. These features require 1.3.7 or later.
- Keep the original RAW file or capture group with its project. The DMG contains the editor, resources and native libraries. It excludes photos and personal projects.
- SAM and ViTMatte reuse verified files from the standard RawProcessing models folder in your account’s Library/Application Support. On another Mac, install the models on first use or select the folder containing your existing files. Previously saved masks still open offline.

## Changes in 1.3.7

- Press M to preview local mask strength. Use Gradient points for more complex transitions and Within to limit an edit to another mask in the same set.
- Inpaint estimates the tint of blown light cores. White ceiling makes the cores neutral at the white-balanced sensor peak. Custom gradient stops, linked masks and White ceiling use pipeline 29.
- Agent access is off by default. Use Edit → Allow agent for this photo… to connect an MCP client to the current image. The editor keeps control of saving and export.

## Changes in 1.3.6

- Installed SAM and ViTMatte files are verified in the background at launch.
- Auto Estimate now uses offline camera profiles when they agree with measured Bayer noise.
- Press M to preview mask strength. Adjust a gradient with the center diamond or the Shape controls. A gradient with a custom midpoint or linear falloff uses pipeline 28 and requires 1.3.6 or later.

## Changes in 1.3.5

- Enter a value in a numeric control and click elsewhere, press Tab, Return or keypad Enter. Return and Enter keep the editor open. In **Select object → Refine edges…**, you can edit **Maximum hole size** without opening Help. When you close the separate mask-edge editor during an update, it finishes the last change first.
- Select an ellipse with overlays visible and drawing off. Drag its round arrow to rotate it, or hold Shift to snap to 15° steps. Enter an exact angle in **Shape → Rotation** to a tenth of a degree. Drag a corner to resize with the opposite corner fixed. Escape cancels a drag.
- Projects with a rotated ellipse use pipeline 27. Use 1.3.5 or later to open them. Both the binary and JSON project formats store the angle. Earlier projects open with zero rotation. Projects without any rotated ellipses keep their previous format rules.

## Changes in 1.3.4

- The first launch from Applications offers to change the default for **.ARW** only. Other RAW formats and **.rawproc** keep their current associations.
- With an existing ViTMatte installation, open **Select object** or **Repair selection** and click **AI model…**. New users see the same choice after the original download. **Use FP32** keeps full precision. **Convert to FP16…** converts locally and removes the original file after verification. Choose **Use FP16** to refine. The converted file occupies 193.4 MB. **Restore FP32…** downloads 386.8 MB and removes the verified FP16 copy after the original passes verification.
- Saved masks stay as they were. Newly refined edges can differ slightly. The first use of each precision may take a minute to compile. Core ML can keep separate caches for each precision. A cancelled switch leaves the previously installed model available through **Verify local model**.
- Object selection prepares the full-resolution guide in parallel. SAM still encodes the entire frame once per selection window and reuses its features for subsequent points.

## Changes in 1.3.3

In **Display Settings → Edit list…**, check any factory or custom presets you want to see and select one under **Default**. Click **Save** to keep the list for this display. The default appears first in Preferred. Click **Change preset** to apply it. The editor shows configured x and y coordinates for custom white points when available.

## Changes in 1.3.2

- In **Display Settings**, **Preferred** starts checked and lists HDR Photography, Photography (P3-D65) and HDR Video where available. Uncheck it for the full list. The description appears below the controls.
- Select a preset and click **Change preset** to apply it to the editor’s screen for all apps. Browsing the list and switching the HDR/SDR preview leave macOS alone.
- On normal quit, choose **Restore**, **Keep current** or **Cancel quit**. Restore uses the preset from before the first change and its brightness slider position, when available. Switching back yourself in the editor does the same. If you subsequently select a different preset in System Settings, the editor leaves that choice alone.
- Direct switching and brightness restoration depend on undocumented macOS interfaces. If unavailable, use **Open macOS Displays**.

## Changes in 1.3.1

- Open iPhone ProRAW, including JPEG XL DNG, through the RAW decoder in macOS. Linear files use the full-resolution image and skip Bayer reconstruction.
- Develop Fujifilm X-Trans RAF files with Markesteijn (three passes or one) or Fast. Bayer-specific controls become available again when you switch back to a Bayer photo.
- The file picker and Files sidebar now list 15 camera RAW extensions. Support depends on the camera and compression mode.
- Finder shows a larger Bayer grid on .rawproc files. If an existing window still shows the old badge, select the file, press Command-I and close Get Info.
