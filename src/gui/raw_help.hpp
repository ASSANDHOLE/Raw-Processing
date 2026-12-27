// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QDialog>
#include <QDialogButtonBox>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace rawdev::gui {
inline QDialog *createRawChoiceHelp(QWidget *parent) {
    auto *dialog = new QDialog(parent);
    dialog->setObjectName("rawChoiceHelp");
    dialog->setWindowTitle("RAW — help me choose");
    dialog->setModal(false);
    dialog->resize(700, 740);
    dialog->setMinimumSize(480, 360);
    auto *layout = new QVBoxLayout(dialog);
    auto *guide = new QTextBrowser(dialog);
    guide->setObjectName("rawChoiceGuide");
    guide->setOpenExternalLinks(false);
    guide->document()->setDefaultStyleSheet(
        "h2 {font-size:19px;} h3 {font-size:15px; margin-top:18px;} "
        "p,li {line-height:135%;} td {padding:8px;} th {padding:8px;text-align:left;}");
    guide->setHtml(
        "<h2>Help me choose</h2>"
        "<p><b>Start with AMaZE.</b> If an edge or texture looks odd, compare RCD. "
        "You can keep a different choice for a difficult region.</p>"
        "<table width='100%' border='1' cellspacing='0'>"
        "<tr><th>What you see</th><th>Try first</th><th>Watch for</th></tr>"
        "<tr><td>Fine detail in good light</td><td><b>AMaZE</b> or <b>RCD</b></td>"
        "<td>False color on repeating patterns. RCD is also worth comparing on small round edges.</td></tr>"
        "<tr><td>Noisy shadows / high ISO</td><td><b>LMMSE</b> or <b>IGV</b></td>"
        "<td>Fine texture may soften. Compare with the same noise-reduction settings.</td></tr>"
        "<tr><td>Colored moiré or false color in fabric, mesh or screens</td>"
        "<td><b>IGV</b>, then <b>DCB</b></td><td>Less color artifact can mean less detail; "
        "neither is a guaranteed cure.</td></tr>"
        "<tr><td>Maze / worm-like patterns</td><td><b>VNG4</b></td>"
        "<td>A softer result, often useful as a local alternative.</td></tr></table>"
#ifdef RAWDEV_HAS_RAWNIND
        "<h3>RawNIND Bayer</h3><p>Select RAW denoising in the adjustments list to use the bundled GPU model. "
        "Start at 70% strength. Compare smooth walls, individual hairs and highlight edges. "
        "Enable separate color strength to keep color speckles down while retaining more grain.</p>"
#endif
        "<h3>The other choices</h3>"
        "<p><b>DDFAPD / Menon:</b> another way of choosing edge directions; compare it when an edge "
        "still looks broken. <b>AHD / HPHD:</b> older alternatives for comparison. "
        "<b>MHC:</b> a simple reconstruction baseline; complex patterns can still alias. "
        "Treat these as alternatives to compare on your own crop.</p>"
        "<h3>Only one area is troublesome?</h3>"
        "<p>Use <b>RAW refinement</b> for that region. <b>Full RGB</b> changes detail and color. "
        "<b>Chroma only</b> keeps the current brightness detail and takes color from an alternative. "
        "<b>Chroma cleanup</b> smooths color artifacts without changing demosaicers; larger scale "
        "can also remove real color texture.</p>"
        "<h3>Which highlight option?</h3>"
        "<p>Leave <b>Preserve / no recovery</b> on for normal editing. For a single RAW with an oddly "
        "colored clipped light, use <b>Inpaint highlights</b> to estimate the surrounding color. "
        "<b>White ceiling</b> gives blown cores equal RGB at the white-balanced sensor peak. Later edits still apply. "
        "Bracket merges use the shorter captured exposures instead; inpainting is unavailable there.</p>"
        "<h3>Make the comparison useful</h3>"
        "<p>Inspect the same crop at <b>100%</b> (200% for tiny defects), then check the whole photo. "
        "Keep exposure, sharpening and noise reduction the same while switching. "
        "Look for stable edges and believable texture. Demosaicing cannot repair lens color misalignment "
        "or detail that every exposure clipped.</p>");
    layout->addWidget(guide, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    return dialog;
}
}
