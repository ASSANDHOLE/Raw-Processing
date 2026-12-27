# Your first edit

Try this with a photo that has a bright sky and a dark foreground. The walkthrough works in [1.3.5](https://github.com/ASSANDHOLE/Raw-Processing/releases/tag/v1.3.5) and later.

## Set the exposure

Click **Open RAW…** and choose your photo. In the right panel, adjust **Light → Exposure** until the foreground looks right. Leave the sky bright for now.

In **All**, toggle an adjustment to compare its effect. Double-click its name to open its controls.

## Darken just the sky

1. Open **Masks → Adjustments** and click **New set**.
2. Select **Local adjustments** in the toolbar. Click the arrow beside **Rectangle** and choose **Linear gradient**.
3. Drag **from the horizon up into the sky**. The effect starts at zero and reaches full strength at the second point.
4. Under **Set edits**, try **Exposure** at **−0.5 EV**. Move the endpoints farther apart for a softer transition. If the foreground darkens instead, choose **Shape → Invert this mask**.

Turn off **Show overlays** to hide the guides. Toggle the checkbox beside the set’s name to compare the result.

## Keep the edit and share a copy

- **File → Save project** keeps your adjustments editable. The project still needs the original RAW, so keep both files together.
- **Export photograph…** creates a finished image. Choose **JPEG** for SDR or **HEIC** with **Dynamic range → HDR · Rec.2020 PQ** for an HDR display. Click **Choose file…**.

## In newer builds

Press **M** in 1.3.6 or later to preview mask strength. In 1.3.7, use [Gradient points and Within](local-masks.md#gradients-with-multiple-peaks) to vary the effect or limit it to an object. If you’ll reopen the project in an older version, use **Save project as** first.

[Illustrated examples](../README.md#raw-refinement) · [Object selection](local-masks.md#object-selection) · [HDR preview](../README.md#hdr-accuracy) · [Connect Codex in 1.3.7](agent.md)
