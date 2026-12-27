// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "bracket_dialog.hpp"
#include "control_help.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSlider>
#include <QTableWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace rawdev::gui {
BracketDialog::BracketDialog(const QStringList &paths, QWidget *parent) : QDialog(parent) {
    setWindowTitle("Exposure bracket");
    setObjectName("bracketDialog");
    resize(880, 580);
    auto *layout = new QVBoxLayout(this);
    auto *intro = new QLabel("Combine RAW exposures into one editable linear HDR image. Brightness follows "
                             "the reference; use Exposure afterward to place it on your display.",
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto *heading = new QHBoxLayout;
    enabled_ = new QCheckBox("Merge all exposures", this);
    enabled_->setObjectName("bracketEnabled");
    heading->addWidget(enabled_);
    heading->addStretch();
    auto *help = new QPushButton("?", this);
    help->setObjectName("bracketHelp");
    help->setFixedWidth(30);
    heading->addWidget(help);
    layout->addLayout(heading);
    auto *form = new QFormLayout;
    reference_ = new QComboBox(this);
    reference_->setObjectName("bracketReference");
    reference_->addItem("Automatic — middle exposure");
    for (const auto &path : paths)
        reference_->addItem(QFileInfo(path).fileName());
    form->addRow("Reference frame", reference_);
    align_ = new QCheckBox("Align small camera shifts", this);
    align_->setObjectName("bracketAlign");
    form->addRow(align_);
    auto *motion = new QWidget(this);
    auto *row = new QHBoxLayout(motion);
    row->setContentsMargins(0, 0, 0, 0);
    ghost_ = new QSlider(Qt::Horizontal, motion);
    ghost_->setRange(0, 100);
    ghost_->setObjectName("bracketDeghost");
    strength_ = new QLabel(motion);
    strength_->setMinimumWidth(45);
    row->addWidget(ghost_);
    row->addWidget(strength_);
    form->addRow("Motion / flicker protection", motion);
    layout->addLayout(form);
    auto *note = new QLabel("Higher protection favors the reference where frames disagree. Uncheck Merge all "
                            "exposures to compare the reference alone.",
                            this);
    note->setWordWrap(true);
    layout->addWidget(note);
    sources_ = new QTableWidget(paths.size(), 4, this);
    sources_->setObjectName("bracketSources");
    sources_->setStyleSheet("QTableWidget::item { padding-left: 5px; padding-right: 5px; }");
    sources_->setHorizontalHeaderLabels({"Source", "Relative EV", "Capture", "Alignment (px)"});
    sources_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sources_->verticalHeader()->hide();
    sources_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c < 4; ++c)
        sources_->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    for (qsizetype i = 0; i < paths.size(); ++i) {
        for (int c = 0; c < 4; ++c)
            sources_->setItem(i, c, new QTableWidgetItem(c == 0 ? QFileInfo(paths[i]).fileName() : "—"));
        sources_->item(i, 0)->setToolTip(paths[i]);
    }
    sources_->setMinimumHeight(110);
    layout->addWidget(sources_, 1);
    report_ = new QTextBrowser(this);
    report_->setObjectName("bracketReport");
    report_->setOpenExternalLinks(false);
    report_->setMinimumHeight(90);
    report_->setMaximumHeight(160);
    layout->addWidget(report_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close | QDialogButtonBox::Reset, this);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::hide);
    connect(buttons->button(QDialogButtonBox::Reset), &QPushButton::clicked, this,
            [this] { emit edited(BracketSettings{}); });
    help_ = new ControlHelp(
        "Exposure bracket",
        "<p><b>Double edges?</b> Enable alignment for small camera shifts. Large rotation, parallax and "
        "independently moving objects need a different capture or manual reference choice.</p>"
        "<p><b>Moving shapes or screen flicker?</b> Raise Motion / flicker protection. More protection keeps "
        "the reference's content but gives up some averaging and highlight recovery in those areas.</p>"
        "<p><b>The merge looks dark?</b> It retains the reference exposure's brightness. Adjust Exposure, "
        "shadows or curves after merging. HDR merge does not automatically tone-map or brighten the "
        "scene.</p>"
        "<p><b>Different apertures?</b> These can be merged: each f-number is included in the exposure "
        "normalization. A tripod keeps the framing stable, but cannot keep depth of field, sunstars or "
        "vignetting identical. Inspect those areas. For future brackets, keeping aperture and focus fixed "
        "and varying shutter time makes the sources more consistent.</p>"
        "<p><b>Purple clipped highlights?</b> A single exposure can lose channels and render false color. "
        "The merge rejects clipped sensor neighborhoods and uses darker captures. Single-image highlight "
        "inpainting estimates color; it is disabled here so estimates do not enter the merge as captured "
        "data. If even the darkest capture is clipped, the original highlight cannot be recovered.</p>"
        "<p><b>ISO bracket?</b> Higher ISO changes gain, without collecting the additional photons of a "
        "longer shutter exposure. The merge reports this so a nominal EV span is not mistaken for recovered "
        "dynamic range.</p>",
        "<p>Sources are demosaiced separately. The merge removes their as-shot WB in camera space, "
        "normalizes by shutter × ISO / aperture², aligns translations, then averages reliable unclipped "
        "samples using one RGB weight to protect color. The reference's WB and camera matrix are applied "
        "afterward. Negative working values and HDR headroom remain valid.</p>"
        "<p><b>Match midtones</b> estimates a small correction from corresponding unclipped green-channel "
        "samples, limited to ±0.5 EV around capture metadata. Disable it if a scene-wide lighting change "
        "should remain visible.</p>"
        "<p><b>Input exposure correction ↑</b> says that source was more exposed than estimated, so its "
        "contribution becomes darker after normalization. ↓ makes its normalized contribution brighter. "
        "These offsets apply after automatic matching and are relative to the reference; use the main "
        "Exposure control for overall brightness.</p>"
        "<p>Alignment preserves the reference canvas, using available frames at the borders. All-clipped "
        "areas fall back to the least exposed usable sample; missing captured information cannot be "
        "recovered. This version aligns translation, not perspective or arbitrary rotation. Single-frame "
        "highlight inpainting is disabled for stacks so reconstructed colors are not mistaken for captured "
        "highlights.</p>",
        this);
    help_->setObjectName("bracketHelper");
    match_ = new QCheckBox("Match midtones across exposures", help_);
    match_->setObjectName("bracketMatchExposure");
    help_->controls()->addRow(match_);
    for (qsizetype i = 0; i < paths.size(); ++i) {
        auto *bias = new QDoubleSpinBox(help_);
        bias->setObjectName(QString("bracketBias%1").arg(i));
        bias->setRange(-4, 4);
        bias->setDecimals(2);
        bias->setSingleStep(.05);
        bias->setSuffix(" EV");
        bias->setKeyboardTracking(false);
        help_->controls()->addRow(QFileInfo(paths[i]).fileName(), bias);
        biases_.push_back(bias);
        connect(bias, &QDoubleSpinBox::valueChanged, this, [this, i](double value) {
            if (syncing_)
                return;
            settings_.exposure_bias.resize(biases_.size(), 0);
            settings_.exposure_bias[i] = float(value);
            emit edited(settings_);
        });
    }
    connect(help, &QPushButton::clicked, this, [this] {
        if (testAttribute(Qt::WA_DontShowOnScreen))
            help_->setAttribute(Qt::WA_DontShowOnScreen);
        help_->show();
        help_->raise();
    });
    connect(help_, &ControlHelp::undoRequested, this, &BracketDialog::undoRequested);
    connect(help_, &ControlHelp::redoRequested, this, &BracketDialog::redoRequested);
    connect(enabled_, &QCheckBox::toggled, this, &BracketDialog::changed);
    connect(align_, &QCheckBox::toggled, this, &BracketDialog::changed);
    connect(match_, &QCheckBox::toggled, this, &BracketDialog::changed);
    connect(reference_, &QComboBox::currentIndexChanged, this, &BracketDialog::changed);
    connect(ghost_, &QSlider::valueChanged, this,
            [this](int v) { strength_->setText(QString("%1 %").arg(v)); });
    connect(ghost_, &QSlider::valueChanged, this, [this] {
        if (!ghost_->isSliderDown())
            changed();
    });
    connect(ghost_, &QSlider::sliderReleased, this, &BracketDialog::changed);
}
void BracketDialog::changed() {
    if (syncing_)
        return;
    settings_.enabled = enabled_->isChecked();
    settings_.align = align_->isChecked();
    settings_.match_exposure = match_->isChecked();
    settings_.reference = reference_->currentIndex() - 1;
    settings_.deghost = ghost_->value() / 100.f;
    emit edited(settings_);
}
void BracketDialog::setData(const BracketSettings &settings, const nlohmann::json &information) {
    const QScopedValueRollback guard(syncing_, true);
    settings_ = settings;
    enabled_->setChecked(settings.enabled);
    align_->setChecked(settings.align);
    match_->setChecked(settings.match_exposure);
    reference_->setCurrentIndex(settings.reference + 1);
    ghost_->setValue(qRound(settings.deghost * 100));
    strength_->setText(QString("%1 %").arg(ghost_->value()));
    for (std::size_t i = 0; i < biases_.size(); ++i)
        biases_[i]->setValue(settings.exposure_bias.empty() ? 0 : settings.exposure_bias.at(i));
    if (!information.is_object() || !information.contains("sources")) {
        report_->setPlainText("Merge information appears when processing finishes.");
        return;
    }
    const auto &inputs = information.at("sources");
    for (int i = 0; i < sources_->rowCount() && i < int(inputs.size()); ++i) {
        const auto &s = inputs[i];
        const double t = s.at("shutter_seconds");
        sources_->item(i, 1)->setText(QString::number(s.at("merge_ev").get<double>(), 'f', 2) +
                                      (i == information.at("reference").get<int>() ? "  · reference" : ""));
        sources_->item(i, 2)->setText(
            QString("ISO %1 · %2 s · f/%3")
                .arg(s.at("iso").get<double>(), 0, 'f', 0)
                .arg(t < 1 ? QString("1/%1").arg(1 / t, 0, 'f', 0) : QString::number(t, 'f', 2))
                .arg(s.at("aperture").get<double>(), 0, 'f', 1));
        const auto shift = s.at("offset_pixels").get<std::array<double, 2>>();
        sources_->item(i, 3)->setText(
            s.at("alignment_reliable").get<bool>()
                ? QString("%1, %2").arg(shift[0], 0, 'f', 2).arg(shift[1], 0, 'f', 2)
                : "Uncertain");
    }
    QString text = information.value("merged", true)
                       ? "<b>Linear HDR merge</b> — full resolution, reference canvas."
                       : "<b>Reference only</b> — merge settings retained.";
    for (const auto &warning : information.value("warnings", nlohmann::json::array()))
        text += "<p>" + QString::fromStdString(warning.get<std::string>()).toHtmlEscaped() + "</p>";
    report_->setHtml(text);
}
void BracketDialog::keyPressEvent(QKeyEvent *e) {
    if (e->matches(QKeySequence::Undo)) {
        emit undoRequested();
        e->accept();
        return;
    }
    if (e->matches(QKeySequence::Redo)) {
        emit redoRequested();
        e->accept();
        return;
    }
    QDialog::keyPressEvent(e);
}
}
