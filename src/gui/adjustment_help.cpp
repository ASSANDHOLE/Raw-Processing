// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "adjustment_panel.hpp"
#include "control_help.hpp"
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>

namespace rawdev::gui {
void AdjustmentPanel::setupHelp() {
    using Help = std::pair<QString, QString>;
    const std::array<Help, Count> text{
        {{"<p><b>Too blue?</b> Increase Temperature. <b>Too orange?</b> Decrease it. Use Tint for a "
          "green/magenta cast.</p>"
          "<p>Start with As shot. For a neutral picker, choose a bright gray or white area with visible "
          "detail, not a clipped light source.</p>",
          "<p><b>Temperature (K)</b> changes the assumed illuminant; higher K warms the developed image. "
          "Positive tint adds magenta; negative adds green. "
          "As-shot/picked gains are exact; their displayed Kelvin/tint are estimates from the camera "
          "matrix.</p><p>A wrong neutral sample can create a new color cast. "
          "White balance cannot recover a saturated color channel.</p>"},
         {"<p><b>Whole photo too dark or bright?</b> Start with Exposure. For only dark or bright areas, use "
          "Highlights / shadows.</p>",
          "<p>+1 EV doubles linear light; −1 EV halves it. It affects every pixel before tone and color "
          "edits. HDR values above white remain available. "
          "Lowering exposure can reveal retained highlights, but cannot reconstruct sensor-clipped "
          "detail.</p>"},
         {"<p><b>Bright areas lack detail?</b> Lower Highlights, then Whites. <b>Dark areas are blocked?</b> "
          "Raise Shadows, then Blacks gently.</p>"
          "<p>Too much shadow lift reveals noise; aggressive highlight compression can make the image "
          "flat.</p>",
          "<p>Shadows favor darker brightness values; Highlights favor brighter values. Whites act more "
          "strongly at the bright end. Blacks lift/lower the darkest tones. "
          "These are smooth brightness-dependent operations, not spatial masks. Use curves for narrower "
          "tonal targeting. A clipped light may need RAW highlight inpainting.</p>"},
         {"<p><b>Flat image?</b> Increase Contrast modestly. <b>Harsh image?</b> Decrease it. Watch both "
          "shadow texture and bright edges.</p>",
          "<p>Contrast pivots around scene-linear 0.18: increasing it darkens values below that pivot and "
          "brightens values above it. "
          "It does not hard-clip the float image, but may move content outside the display/export range. Use "
          "curves when you need a different pivot or only one tonal region.</p>"},
         {"<p><b>Colors too weak?</b> Try Vibrance first, then Saturation. <b>Colors too intense?</b> Lower "
          "Saturation.</p>"
          "<p>Use white balance for a global warm/cool or green/magenta cast; Hue rotates colors and is a "
          "creative adjustment. Shift-drag Hue for fine control or type a value to 0.01°.</p>",
          "<p>Saturation scales color differences from luminance: 0% is neutral, 100% unchanged, 200% "
          "doubles those differences. "
          "Vibrance gives less-saturated colors more weight. Hue rotates opponent color axes while retaining "
          "luminance. Strong settings may exceed a display's gamut; float processing retains those "
          "values.</p>"},
         {"<p><b>Shape contrast:</b> start with a gentle S. Lift a point to brighten that tonal region; "
          "lower it to darken it. Use Y for brightness, R/G/B for color.</p>"
          "<p>The larger curves editor includes an edited-image histogram and output scopes. Its own "
          "<b>?</b> contains precision controls and troubleshooting.</p>",
          "<p>Smooth interpolates without overshooting adjacent points. Straight segments preserve the older "
          "rendering. "
          "A descending section reverses local contrast and can deliberately create the peaks/dips seen in a "
          "grading curve. Reset if the image starts to look solarized.</p>"},
         {"<p>Compare a smooth wall with hair or a fine edge. RawNIND Bayer denoises and demosaics together "
          "on the GPU. "
          "Start at 70%. Uncheck RAW denoising to compare your selected conventional demosaicer.</p>",
          "<p>Independent color strength can remove colored speckles while retaining more brightness "
          "texture. "
          "Sensor cleanup smooths same-color samples before the selected reconstruction. Pixel-level Noise "
          "reduction runs later.</p>"},
         {"<p>Inspect at <b>100%</b>, preferably both a smooth shadow and a textured area.</p>"
          "<table border='1' cellspacing='0'><tr><th>What you see</th><th>Try</th><th>Tradeoff</th></tr>"
          "<tr><td>Colored speckles</td><td>Raise Color noise</td><td>Fine color texture can soften</td></tr>"
          "<tr><td>Light/dark grain</td><td>Raise Brightness noise</td><td>Fine texture can look "
          "waxy</td></tr>"
          "<tr><td>Texture looks plastic</td><td>Raise Keep fine detail or reduce Brightness "
          "noise</td><td>More noise remains</td></tr>"
          "<tr><td>Large color patches remain</td><td>Raise Color blotches</td><td>Nearby colors may blend "
          "with "
          "similar colors</td></tr></table>"
          "<p>Presets are starting points. Uncheck the module to compare without losing settings.</p>",
          "<p><b>Speckle size</b> is the radius in pixels: 1 looks within a 3×3 neighborhood, 3 within 7×7, "
          "5 within 11×11. Larger does not simply mean stronger; it reaches more distant neighbors.</p>"
          "<p><b>Keep fine detail ↑:</b> only more-similar neighbors contribute, preserving texture and "
          "noise. <b>↓:</b> more different neighbors contribute, smoothing more and risking texture loss.</p>"
          "<p>Brightness and color amounts blend filtered brightness/chroma independently. The edge-aware "
          "filter examines them jointly; its range threshold also depends on the larger amount. "
          "At detail 50%, it matches the previous filter. Internally its threshold is (0.02 + 0.4 × max "
          "amount) × 2^(3 × (0.5 − detail)). These are perceptual opponent values, not ISO or sensor "
          "electrons.</p>"
          "<p>This is spatial noise reduction. It does not fix misaligned color edges, lost focus, or "
          "clipped highlights. Release a slider to apply.</p>"
          "<p><b>Multiscale wavelet:</b> Brightness and color control the fine grain independently. "
          "Coarser grain also reduces a wider band. Keep fine detail protects brightness texture. "
          "Raise color detail protection below for fine colored lines, or lower it for stubborn colored "
          "speckles. "
          "If texture looks waxy, lower Coarser grain first. For noise spreading into colored specks during "
          "reconstruction, try a small amount of sensor cleanup in RAW denoising.</p>"
          "<p><b>High quality (patch-based)</b> estimates noise from the reconstructed photo. It compares "
          "small neighborhoods to distinguish grain from repeated detail. Brightness noise controls fine "
          "grain. Coarser grain independently cleans larger brightness variations. Natural detail balances "
          "noise and texture; Extra clean smooths more strongly in dark or very noisy photos. Watch the edge "
          "of a "
          "glasses frame at 100% and the skin beside it at 50%. Lower Coarser grain if pores flatten.</p>"
          "<p><b>Color blotches:</b> A separate pass averages color differences at progressively wider "
          "spacings. "
          "Pixel brightness stays fixed. Increase color detail protection to guard a colored thread or rim, "
          "or lower the blotch amount if skin color starts bleeding across an edge.</p>"},
         {"<p><b>Soft fine edges?</b> Increase Edge sharpness gently. <b>Noise gets crunchy?</b> Increase "
          "Noise protection. <b>Broad shapes look flat?</b> Try Clarity.</p>",
          "<p>Detail size controls the blur radius used to separate fine detail; larger values can create "
          "wider halos. Clarity uses a broader neighborhood. "
          "Noise protection attenuates small luminance differences. Suppress halos limits sharpening "
          "overshoot "
          "against nearby tones. Clarity is independent. The "
          "threshold below is scene-linear: at an edge difference equal to the threshold, half of the "
          "requested boost is applied. "
          "Sharpening cannot restore missing detail or remove motion blur.</p>"},
         {"<p>Use <b>Auto — RAW first</b>. Embedded correction follows the lens and focal length of each "
          "capture; missing components can fall back to Lensfun.</p>"
          "<p>Enable distortion for bowed lines, vignetting for lens shading. At 50% strength a corner "
          "that needs +1 EV gets +0.5 EV. Lens correction and chromatic "
          "aberration are separate checkable modules.</p>",
          "<p>Manual distortion modifies geometry; manual scale trades border coverage for field of view. "
          "Auto fill removes empty borders by enlarging the correction. "
          "Focal length/aperture/crop overrides affect profile fallback, not embedded RAW tables. Correcting "
          "lens shading brightens edge noise too. This does not remove purple/green halos around clipped or "
          "out-of-focus edges.</p>"},
         {"<p><b>Red/cyan or blue/yellow edges, worse toward corners?</b> Enable lens correction data first, "
          "then fine-tune the two pixel offsets.</p>"
          "<p><b>Still a purple/green glow without a clear offset?</b> Use Color fringing instead. Alignment "
          "and defringing solve different visible problems.</p>"
          "<p>0 px is neutral. Positive pulls the selected color inward; negative pushes it outward. Inspect "
          "opposite corners, not just one edge.</p>",
          "<p>Lateral CA changes the relative radial size of camera color channels before they are mixed "
          "into working RGB. The basic sliders show approximate displacement at the image corner; effect "
          "approaches zero near the optical center.</p>"
          "<p>The exact scales below use <b>100% = unchanged</b>. Increasing a scale samples farther from "
          "the center, pulling that channel's detail inward. Decreasing pushes it outward. "
          "A 0.1% scale difference means roughly 0.001 × the half-diagonal in pixels at the corner. These "
          "manual scales are added to the selected calibration.</p>"
          "<p>If one corner improves and another worsens, a simple radial scale may not match the remaining "
          "distortion. It cannot fix axial/longitudinal fringes, demosaic false color or missing highlight "
          "data.</p>"},
         {"<p><b>Purple or green halos at contrast edges?</b> Raise the matching removal amount after "
          "checking lateral CA alignment.</p>"
          "<table border='1' cellspacing='0'><tr><th>Problem</th><th>Try</th><th>Consequence</th></tr>"
          "<tr><td>Fringe remains</td><td>Raise Edge sensitivity; then inspect hue target/width</td><td>More "
          "edges/colors may be affected</td></tr>"
          "<tr><td>Real green/purple objects fade</td><td>Raise Protect strong colors; narrow hue "
          "range</td><td>Strongly colored fringes may remain</td></tr>"
          "<tr><td>Only part of a wide halo changes</td><td>Increase Fringe width</td><td>Selection reaches "
          "farther around edges</td></tr></table>"
          "<p>It removes selected color, not blur. Clipped magenta lights may need highlight inpainting "
          "instead.</p>",
          "<p><b>Target hue</b> is the center of the color selection: 0° red, 60° yellow, 120° green, 180° "
          "cyan, 240° blue, 300° magenta. "
          "<b>Hue range ±</b> widens/narrows around that center, with a soft falloff. Change the target if "
          "the fringe is more blue-purple or yellow-green than the default.</p>"
          "<p><b>Fringe width</b> sets the distance of neighboring samples used to detect contrast, not a "
          "blur radius. Higher sensitivity lowers the required contrast. "
          "Protect strong colors reduces correction on saturated objects; it is not object recognition.</p>"
          "<p>Correction runs after white balance, before grading/curves, on CPU and GPU. It moves selected "
          "edge colors toward neutral while preserving luminance and HDR headroom. "
          "Real colored edges can still be selected. This is manual hue-targeted suppression, not "
          "reconstruction of missing color.</p>"},
         {"<p>Negative Amount darkens edges; positive brightens them. Midpoint moves where the effect "
          "begins. Use lens vignetting correction for measured optical shading.</p>",
          "<p>Amount is an exposure change in EV at the outer image region. Midpoint moves the start of the "
          "smooth radial falloff. Increasing it leaves more of the center unchanged. "
          "Brightening edges raises visible noise. This creative vignette is separate from embedded lens "
          "shading data.</p>"},
         {"<p>Use crop trims for framing, quarter-turn rotation for orientation, and Straighten for a tilted "
          "horizon.</p>"
          "<p><b>Rectangle greyed out?</b> Temporarily uncheck Crop / straighten, edit regions, then "
          "re-enable it. Your framing settings remain stored.</p>",
          "<p>Quarter turns and flips reposition pixels. Arbitrary straightening resamples them. Fill "
          "enlarges the rotated image to avoid blank borders, reducing field of view. "
          "Reconstruction regions stay in original sensor coordinates; editing them in a geometrically "
          "transformed view is not implemented yet.</p>"},
         {"<p>Choose <b>Local adjustments</b> or <b>RAW refinement</b> in the toolbar or workspace tabs. "
          "They have separate lists. Local adjustment sets share color/exposure edits across masks; RAW "
          "regions blend different demosaicers.</p><p>Use the drawing button's arrow to choose a shape. "
          "For polygons, click points; Ctrl+Z removes the last unfinished point. Click near the first "
          "point or Enter to close. Esc cancels. Middle-drag pans.</p><p>Turn drawing off, then hover an "
          "outline or point to move or reshape it. The adjustment tab's ? explains shared sets and "
          "ranges.</p>",
          "<p>100% strength uses the alternative in the region's interior; 0% leaves the base. Feather is an "
          "inward distance, so a very wide feather can leave little full-strength interior in a small "
          "region. "
          "Later regions blend over earlier ones. Algorithms trade fine detail, smoothness and false color; "
          "none is guaranteed to remove optical fringes.</p>"
          "<p>RAW region editing requires Enable RAW refinement on, Bypass edits off, a loaded photo and no "
          "active crop/straighten transformation.</p>"}}};
    for (int i = 0; i < Count; ++i) {
        help_[i] = new ControlHelp(list_->item(i)->text(), text[i].first, text[i].second, this);
        help_[i]->setObjectName("adjustmentHelp" + QString::number(i));
        connect(help_[i], &ControlHelp::undoRequested, this, &AdjustmentPanel::undoRequested);
        connect(help_[i], &ControlHelp::redoRequested, this, &AdjustmentPanel::redoRequested);
    }
    const auto moveControl = [this](const char *name, Module module) {
        auto *widget = findChild<QDoubleSpinBox *>(name);
        auto *form = qobject_cast<QFormLayout *>(widget->parentWidget()->layout());
        const auto row = form->takeRow(widget);
        help_[module]->controls()->addRow(row.labelItem->widget(), row.fieldItem->widget());
        delete row.labelItem;
        delete row.fieldItem;
    };
    moveControl("noiseRadius", Noise);
    number(help_[Noise]->controls(), "noiseColorDetail", "Color detail protection", 0, 100, 1, 0, " %",
           [](const Edits &e) { return 100 * e.noise.chroma_detail; },
           [](Edits &e, double v) { e.noise.chroma_detail = float(v / 100); });
    for (const char *name :
         {"fringeRadius", "fringePurpleHue", "fringePurpleWidth", "fringeGreenHue", "fringeGreenWidth"})
        moveControl(name, Fringe);
    number(
        help_[CA]->controls(), "caRedScale", "Exact red scale", 98, 102, .001, 4, " %",
        [](const Edits &e) { return e.ca.red_scale * 100; },
        [](Edits &e, double v) { e.ca.red_scale = float(v / 100); });
    number(
        help_[CA]->controls(), "caBlueScale", "Exact blue scale", 98, 102, .001, 4, " %",
        [](const Edits &e) { return e.ca.blue_scale * 100; },
        [](Edits &e, double v) { e.ca.blue_scale = float(v / 100); });
    ca_detail_status_ = new QLabel(this);
    ca_detail_status_->setWordWrap(true);
    help_[CA]->controls()->addRow(ca_detail_status_);
    number(
        help_[Sharpen]->controls(), "sharpThresholdLinear", "Exact luminance threshold", 0, .1, .001, 4, "",
        [](const Edits &e) { return e.sharpening.threshold; },
        [](Edits &e, double v) { e.sharpening.threshold = float(v); });
    auto *curves = new QPushButton("Open curves and precision controls…", this);
    help_[CurveModule]->controls()->addRow(curves);
    connect(curves, &QPushButton::clicked, this, &AdjustmentPanel::curvesRequested);
}
void AdjustmentPanel::showHelp() {
    const int row = list_->currentRow();
    if (row >= 0 && row < Count) {
        help_[row]->show();
        help_[row]->raise();
        help_[row]->activateWindow();
    }
}
}
