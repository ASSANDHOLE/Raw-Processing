// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "export_dialog.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace rawdev::gui {
namespace {
void edit_heic_compression(QWidget *parent, HeicCompression &value) {
    QDialog page(parent);
    page.setObjectName("heicCompressionDialog");
    page.setWindowTitle("HEIC color compression");
    page.setMinimumWidth(440);
    page.resize(560, 550);
    auto *outer = new QVBoxLayout(&page);
    auto *scroll = new QScrollArea(&page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 4, 0);
    layout->setSizeConstraint(QLayout::SetMinimumSize);
    scroll->setWidget(body);
    outer->addWidget(scroll, 1);
    auto explain = [](const QString &s) {
        auto *label = new QLabel(s);
        label->setWordWrap(true);
        label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
        return label;
    };
    auto *automatic = new QRadioButton("Encoder default", body);
    auto *manual = new QRadioButton("Set color precision", body);
    manual->setObjectName("heicManualCompression");
    layout->addWidget(automatic);
    layout->addWidget(explain("4:4:4 normally uses a +6 color offset. 4:2:2 and 4:2:0 use 0. "
                              "This can make 4:4:4 smaller at the same export quality."));
    layout->addSpacing(8);
    layout->addWidget(manual);
    auto *controls = new QGroupBox("Color quantization", &page);
    auto *form = new QFormLayout(controls);
    auto *cb = new QSpinBox(controls), *cr = new QSpinBox(controls);
    cb->setObjectName("heicCbOffset");
    cr->setObjectName("heicCrOffset");
    for (auto *spin : {cb, cr})
        spin->setRange(-12, 12);
    cb->setValue(value.cb_offset);
    cr->setValue(value.cr_offset);
    auto *split = new QCheckBox("Adjust the two color channels separately", controls);
    split->setObjectName("heicSplitOffsets");
    split->setChecked(value.cb_offset != value.cr_offset);
    auto *first = new QLabel(controls);
    first->setBuddy(cb);
    form->addRow(first, cb);
    form->addRow("Cr offset · red difference", cr);
    form->addRow(split);
    auto *channelHelp =
        explain("Cb describes blue relative to brightness. Cr describes red relative to brightness. "
                "Lower the offset on the channel where you want to keep finer color differences.");
    form->addRow(channelHelp);
    form->addRow(explain("Start at 0 for a sampling comparison. Try −2 to keep finer color differences. "
                         "Positive values quantize color more coarsely and can reduce file size. "
                         "At the same base QP, +6 roughly doubles the quantization step. "
                         "Your sampling grid stays the same."));
    layout->addWidget(controls);
    auto *texture = new QGroupBox("Texture and edges", &page);
    auto *textureLayout = new QVBoxLayout(texture);
    auto *psy = new QCheckBox("Use perceptual optimization (psy-RD)", texture);
    psy->setObjectName("heicPsyRd");
    psy->setChecked(value.psy_rd);
    textureLayout->addWidget(psy);
    textureLayout->addWidget(
        explain("Leave this on to keep the encoder’s usual detail tuning. Turning it off "
                "also changes brightness-detail decisions. Use the same setting in both files "
                "when comparing color offsets."));
    layout->addWidget(texture);
    const auto updateChannels = [&] {
        first->setText(split->isChecked() ? "Cb offset · blue difference"
                                          : "Chroma QP offset · both channels");
        form->setRowVisible(cr, split->isChecked());
        form->setRowVisible(channelHelp, split->isChecked());
    };
    QObject::connect(split, &QCheckBox::toggled, &page, [&](bool) {
        cr->setValue(cb->value());
        updateChannels();
    });
    updateChannels();
    QObject::connect(manual, &QRadioButton::toggled, controls, &QGroupBox::setEnabled);
    QObject::connect(manual, &QRadioButton::toggled, texture, &QGroupBox::setEnabled);
    manual->setChecked(value.manual);
    automatic->setChecked(!value.manual);
    controls->setEnabled(value.manual);
    texture->setEnabled(value.manual);
    layout->addStretch();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &page);
    outer->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &page, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &page, &QDialog::reject);
    if (page.exec() == QDialog::Accepted)
        value = {manual->isChecked(), cb->value(), split->isChecked() ? cr->value() : cb->value(),
                 psy->isChecked()};
}
}
ExportOptions::ExportOptions(const ExportPreferences &preferences, QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    format_ = new QComboBox(this);
    format_->setObjectName("exportFormat");
    for (const auto &[name, type] :
         std::initializer_list<std::pair<QString, ExportKind>>{{"AVIF (.avif)", ExportKind::Avif},
                                                               {"HEIC (.heic)", ExportKind::Heic},
                                                               {"JPEG XL (.jxl)", ExportKind::Jxl},
                                                               {"JPEG (.jpg)", ExportKind::Jpeg},
                                                               {"PNG (.png)", ExportKind::Png},
                                                               {"OpenEXR (.exr)", ExportKind::Exr}})
        format_->addItem(name, int(type));
    form->addRow("Format", format_);
    range_ = new QComboBox(this);
    range_->setObjectName("exportRange");
    form->addRow("Dynamic range", range_);
    quality_ = new QSpinBox(this);
    quality_->setObjectName("exportQuality");
    quality_->setRange(1, 100);
    form->addRow("Quality", quality_);
    sampling_ = new QComboBox(this);
    sampling_->setObjectName("exportChromaSampling");
    form->addRow("Chroma sampling", sampling_);
    heic_options_ = new QPushButton("HEIC color compression…", this);
    heic_options_->setObjectName("heicCompressionOptions");
    form->addRow(QString(), heic_options_);
    connect(heic_options_, &QPushButton::clicked, this, [this] {
        edit_heic_compression(this, preferences_.formats.at(ExportKind::Heic).heic_compression);
        updateOptions();
    });
    white_ = new QSpinBox(this);
    white_->setObjectName("exportWhite");
    white_->setRange(80, 500);
    white_->setSuffix(" nits");
    form->addRow("HDR reference white", white_);
    metadata_ = new QCheckBox("Keep original metadata", this);
    metadata_->setObjectName("exportKeepMetadata");
    metadata_->setToolTip("Keep capture date, camera, lens, exposure, GPS (if present), copyright and "
                          "descriptions. Merged photos use the reference RAW. Dimensions and orientation "
                          "describe the export. OpenEXR stores capture metadata in its provenance header.");
    form->addRow(QString(), metadata_);
    description_ = new QLabel(this);
    description_->setObjectName("exportDescription");
    description_->setWordWrap(true);
    description_->setMinimumHeight(140);
    layout->addWidget(description_);
    connect(format_, &QComboBox::currentIndexChanged, this, [this] {
        preferences_.format = static_cast<ExportKind>(format_->currentData().toInt());
        showFormat();
    });
    connect(quality_, &QSpinBox::valueChanged, this, [this](int quality) {
        preferences_.formats.at(preferences_.format).quality = quality;
        if (preferences_.format == ExportKind::Jpeg)
            updateOptions();
    });
    connect(white_, &QSpinBox::valueChanged, this, [this](int nits) {
        preferences_.formats.at(preferences_.format).reference_white = float(nits);
    });
    connect(metadata_, &QCheckBox::toggled, this, [this](bool keep) {
        preferences_.formats.at(preferences_.format).keep_original_metadata = keep;
    });
    connect(sampling_, &QComboBox::currentIndexChanged, this, [this] {
        preferences_.formats.at(preferences_.format).sampling =
            static_cast<ChromaSampling>(sampling_->currentData().toInt());
    });
    connect(range_, &QComboBox::currentIndexChanged, this, [this](int i) {
        preferences_.formats.at(preferences_.format).hdr = i == 0;
        updateOptions();
    });
    setOptions(preferences);
}
void ExportOptions::setOptions(const ExportPreferences &preferences) {
    preferences_ = preferences;
    const QSignalBlocker block(format_);
    format_->setCurrentIndex(format_->findData(int(preferences_.format)));
    showFormat();
}
void ExportOptions::showFormat() {
    const QSignalBlocker qualityBlock(quality_), whiteBlock(white_), metadataBlock(metadata_);
    const auto &settings = preferences_.current();
    quality_->setValue(settings.quality);
    white_->setValue(qRound(settings.reference_white));
    metadata_->setChecked(settings.keep_original_metadata);
    updateOptions();
}
ExportDialog::ExportDialog(const ExportPreferences &preferences, QWidget *parent)
    : QDialog(parent) {
    setWindowTitle("Export photograph");
    setObjectName("exportDialog");
    setMinimumWidth(440);
    auto *layout = new QVBoxLayout(this);
    options_ = new ExportOptions(preferences, this);
    layout->addWidget(options_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText("Choose file…");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}
void ExportOptions::updateOptions() {
    const auto type = preferences_.format;
    const auto &settings = preferences_.current();
    const auto &compression = settings.heic_compression;
    heic_options_->setVisible(type == ExportKind::Heic);
    heic_options_->setText(compression.manual ? QString("HEIC color compression…  (Cb %1, Cr %2)")
                                                          .arg(compression.cb_offset)
                                                          .arg(compression.cr_offset)
                                                    : QString("HEIC color compression…"));
    const bool modern = supports_hdr_sdr(type);
    const QSignalBlocker samplingBlock(sampling_);
    sampling_->clear();
    const bool selectable = type == ExportKind::Heic || type == ExportKind::Avif || type == ExportKind::Jpeg;
    sampling_->setEnabled(selectable);
    if (selectable) {
        ExportSettings automatic;
        automatic.quality = quality_->value();
        const auto defaultMode = export_sampling(type, automatic);
        sampling_->addItem(defaultMode == ChromaSampling::S444 ? "Format default (4:4:4)"
                                                               : "Format default (4:2:0)",
                           int(ChromaSampling::Auto));
        sampling_->addItem("4:2:0 · Half width and height", int(ChromaSampling::S420));
        sampling_->addItem("4:2:2 · Half width", int(ChromaSampling::S422));
        sampling_->addItem("4:4:4 · Full color detail", int(ChromaSampling::S444));
        sampling_->setCurrentIndex(sampling_->findData(int(settings.sampling)));
        sampling_->setToolTip("Controls color resolution. Full color detail helps on fine colored text and "
                              "edges. Decoder support for 4:2:2 and 4:4:4 varies by device.");
    } else {
        sampling_->addItem(type == ExportKind::Jxl ? "Encoder-managed · RGB input" : "Full-resolution RGB");
        sampling_->setToolTip(
            type == ExportKind::Jxl
                ? "The JPEG XL encoder accepts RGB and manages its color encoding internally."
                : "This export stores RGB channels at the image resolution.");
    }
    const QSignalBlocker block(range_);
    range_->clear();
    if (modern) {
        range_->addItems({"HDR · Rec.2020 PQ", "SDR · sRGB"});
        range_->setCurrentIndex(settings.hdr ? 0 : 1);
    } else {
        range_->addItem(type == ExportKind::Exr ? "Scene-linear · Rec.2020" : "SDR · sRGB");
    }
    range_->setEnabled(modern);
    quality_->setEnabled(modern || type == ExportKind::Jpeg);
    white_->setEnabled(modern && range_->currentIndex() == 0);
    QString text;
    if (type == ExportKind::Exr) {
        text = "32-bit float, scene-linear Rec.2020. Preserves negative values and highlight headroom. "
               "Lossless ZIP compression; includes edit provenance.";
    } else {
        if (type == ExportKind::Avif)
            text = "10-bit AVIF. Quality 100 still includes RGB/YUV rounding.";
        else if (type == ExportKind::Heic)
            text = "10-bit HEVC still image. Use 4:2:0 for the widest playback compatibility.";
        else if (type == ExportKind::Jxl)
            text = "16-bit JPEG XL. Quality 100 preserves the encoded 16-bit pixels losslessly.";
        else
            text = type == ExportKind::Jpeg ? "8-bit JPEG with an sRGB profile. Lossy compression."
                                            : "8-bit PNG with an sRGB profile. Lossless compression.";
        text += modern && range_->currentIndex() == 0
                    ? "\n\nHDR uses Rec.2020 PQ and the selected reference white. The project’s highlight roll-off and HDR export peak are set in Display."
                    : "\n\nSDR uses the same sRGB highlight rendering as the SDR preview.";
    }
    text += "\n\nExports include all enabled edits at full resolution. Preview HDR/SDR does not change these "
            "settings.";
    description_->setText(text);
}
}
