// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "pixelshift_dialog.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSlider>
#include <QTableWidget>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <cmath>
namespace rawdev::gui {
PixelShiftDialog::PixelShiftDialog(const QStringList &sources, QWidget *parent) : QDialog(parent) {
    setWindowTitle("Pixel-shift settings");
    setObjectName("pixelShiftDialog");
    resize(700, 620);
    auto *layout = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    method_ = new QComboBox(this);
    method_->setObjectName("pixelShiftMethod");
    method_->addItem("Sharp cubic", "cubic");
    method_->addItem("Adaptive RAW fusion", "adaptive");
    method_->addItem("Adaptive + cubic detail", "detail");
    form->addRow("Reconstruction", method_);
    scale_ = new QComboBox(this);
    scale_->setObjectName("pixelShiftScale");
    scale_->addItem("Native size · 1×", 1);
    if (sources.size() == 16)
        scale_->addItem("Double sampling · 2× width and height", 2);
    form->addRow("Output", scale_);
    reference_ = new QComboBox(this);
    reference_->setObjectName("pixelShiftReference");
    for (int i = 0; i < sources.size(); ++i)
        reference_->addItem(QString("%1 · %2").arg(i + 1).arg(QFileInfo(sources[i]).fileName()), i);
    reference_->setToolTip(
        "Motion fallback and capture metadata source. The canvas remains anchored to frame 1.");
    form->addRow("Reference", reference_);
    reference_only_ = new QCheckBox("Reference only · MHC single-frame comparison", this);
    reference_only_->setObjectName("pixelShiftReferenceOnly");
    form->addRow(QString(), reference_only_);
    auto slider = [&](const QString &name, const QString &label) {
        auto *s = new QSlider(Qt::Horizontal, this);
        s->setObjectName(name);
        s->setRange(0, 100);
        auto *row = new QWidget(this);
        auto *box = new QHBoxLayout(row);
        box->setContentsMargins(0, 0, 0, 0);
        box->addWidget(s);
        auto *value = new QLabel("0%", row);
        value->setMinimumWidth(38);
        box->addWidget(value);
        connect(s, &QSlider::valueChanged, value,
                [value](int v) { value->setText(QString::number(v) + "%"); });
        form->addRow(label, row);
        connect(s, &QSlider::sliderReleased, this, &PixelShiftDialog::changed);
        return s;
    };
    motion_ = slider("pixelShiftMotion", "Motion protection");
    detail_ = slider("pixelShiftDetail", "Cubic detail blend");
    chroma_ = slider("pixelShiftChroma", "Colour noise cleanup");
    motion_->setToolTip("Higher values favor one coherent reference in inconsistent regions. Zero disables "
                        "motion rejection; original RAW clipping checks remain active.");
    positions_ = new QTableWidget(sources.size(), 4, this);
    positions_->setObjectName("pixelShiftPositions");
    positions_->setHorizontalHeaderLabels({"Capture", "ΔY (native px)", "ΔX (native px)", "Alignment"});
    positions_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int i = 1; i < 4; ++i)
        positions_->horizontalHeader()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    positions_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    positions_->setMinimumHeight(130);
    positions_->setMaximumHeight(220);
    for (int i = 0; i < sources.size(); ++i)
        positions_->setItem(i, 0, new QTableWidgetItem(QFileInfo(sources[i]).fileName()));
    layout->addWidget(positions_);
    report_ = new QTextBrowser(this);
    report_->setObjectName("pixelShiftReport");
    report_->setMinimumHeight(110);
    layout->addWidget(report_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto *help = buttons->addButton("?", QDialogButtonBox::HelpRole);
    connect(help, &QPushButton::clicked, this, [this] {
        QMessageBox::information(
            this, "Choosing pixel-shift settings",
            "Sharp cubic preserves the detailed baseline using measured fractional positions on each CFA "
            "plane. "
            "Adaptive fusion uses noise and edge-aware weights; it can be smoother. The detail option "
            "borrows cubic luminance at strong edges.\n\n"
            "Motion protection uses an expanded, feathered reference fallback, including on the detail "
            "branch. Moving regions retain only single-capture detail; 2× enlarges that fallback. "
            "This is a basic consistency test, not dense motion tracking.\n\n"
            "Four captures provide native-size full colour. Sixteen captures also support a genuinely "
            "interleaved 2× grid, but extra resolving power depends on the scene and alignment. "
            "Positions are measured from the images; group tags are used for ordering only. Weak alignment "
            "falls back to the reference.\n\n"
            "Normal local masks, curves, crop and optics work on the merged image. Single-frame RAW "
            "demosaicing regions and highlight inpainting are replaced by the fusion settings. "
            "Reconstruction is CPU work; ordinary subsequent adjustments still use the GPU. Private CFA "
            "caches are removed when the group closes.");
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::hide);
    layout->addWidget(buttons);
    for (auto *combo : {method_, scale_, reference_})
        connect(combo, &QComboBox::currentIndexChanged, this, &PixelShiftDialog::changed);
    connect(reference_only_, &QCheckBox::toggled, this, &PixelShiftDialog::changed);
    setData({}, {});
}
void PixelShiftDialog::setData(const PixelShiftSettings &s, const nlohmann::json &r) {
    syncing_ = true;
    settings_ = s;
    method_->setCurrentIndex(method_->findData(QString::fromStdString(s.method)));
    scale_->setCurrentIndex(scale_->findData(s.scale));
    reference_->setCurrentIndex(s.reference);
    reference_only_->setChecked(!s.enabled);
    motion_->setValue(int(std::lround(s.motion * 100)));
    detail_->setValue(int(std::lround(s.detail * 100)));
    chroma_->setValue(int(std::lround(s.chroma * 100)));
    method_->setEnabled(s.enabled);
    motion_->setEnabled(s.enabled);
    detail_->setEnabled(s.enabled && s.method == "detail");
    chroma_->setEnabled(s.enabled);
    if (r.is_object() && r.contains("positions")) {
        const auto &p = r.at("positions");
        for (int i = 0; i < positions_->rowCount() && i < int(p.size()); ++i) {
            const QStringList values{QString::number(p[i].at("dy").get<double>(), 'f', 4),
                                     QString::number(p[i].at("dx").get<double>(), 'f', 4),
                                     p[i].value("reliable", false)
                                         ? QString("%1 · spread %2 px")
                                               .arg(p[i].value("correlation", 0.), 0, 'f', 4)
                                               .arg(p[i].value("regional_spread", 0.), 0, 'f', 3)
                                         : "Weak · reference fallback"};
            for (int c = 0; c < 3; ++c)
                positions_->setItem(i, c + 1, new QTableWidgetItem(values[c]));
            if (p[i].contains("matched_patches")) {
                const auto count = p[i].at("matched_patches").get<int>();
                positions_->item(i, 3)->setToolTip(QString("%1 matching patches. %2")
                                                       .arg(count)
                                                       .arg(p[i].value("texture_search", false)
                                                                ? "Automatic texture search was used."
                                                                : "Measured on the initial grid."));
            }
        }
        report_->setPlainText(
            QString("%1 captures · %2× output sampling\nReference fallback: %3% · original-CFA clipping "
                    "guard: %4 pixels\n"
                    "Canvas stays aligned to capture 1; the table is relative to the selected reference. "
                    "Noise estimation is empirical. "
                    "Synthetic motion checks do not establish robustness for real people, water or foliage.")
                .arg(r.value("frames", 0))
                .arg(r.value("scale", 1))
                .arg(100 * r.value("fallback_fraction", 0.), 0, 'f', 2)
                .arg(qulonglong(r.value("clipping_guard_pixels", std::uint64_t{}))));
        if (r.value("uneven_sampling", false))
            report_->append("Sampling coverage is uneven in at least one colour channel; extra resolving "
                            "power is not assured.");
    } else
        report_->setPlainText("Waiting for measured alignment and reconstruction diagnostics…");
    syncing_ = false;
}
void PixelShiftDialog::changed() {
    if (syncing_)
        return;
    settings_.method = method_->currentData().toString().toStdString();
    settings_.scale = scale_->currentData().toInt();
    settings_.reference = reference_->currentIndex();
    settings_.enabled = !reference_only_->isChecked();
    settings_.motion = motion_->value() / 100.f;
    settings_.detail = detail_->value() / 100.f;
    settings_.chroma = chroma_->value() / 100.f;
    emit edited(settings_);
}
void PixelShiftDialog::keyPressEvent(QKeyEvent *e) {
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
