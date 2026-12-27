// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "adjustment_panel.hpp"
#include "control_help.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <cmath>

namespace rawdev::gui {
namespace {
// Use the full wheel for a normal drag and a relative adjustment for portraits.
// A fine drag starts at the current value even when pressed off the handle.
class HueSlider final : public QSlider {
  public:
    explicit HueSlider(QWidget *parent) : QSlider(Qt::Horizontal, parent) {
        setRange(0, 36000); // One slider unit is 0.01 degree.
        setSingleStep(10);
        setPageStep(100);
    }
  protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::ShiftModifier)) {
            fine_ = true;
            start_ = event->position().x();
            initial_ = value();
            setSliderDown(true);
            event->accept();
        } else {
            QSlider::mousePressEvent(event);
        }
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (!fine_) {
            QSlider::mouseMoveEvent(event);
            return;
        }
        moveTo(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (!fine_) {
            QSlider::mouseReleaseEvent(event);
            return;
        }
        if (event->button() == Qt::LeftButton) {
            moveTo(event);
            fine_ = false;
            setSliderDown(false);
        }
    }
  private:
    bool fine_{};
    double start_{};
    int initial_{};
    void moveTo(QMouseEvent *event) {
        const auto dx = qRound(event->position().x()-start_);
        setSliderPosition(initial_ + (isRightToLeft() ? -dx : dx));
        event->accept();
    }
};

QScrollArea *scrollPage(QWidget *content) {
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Reserve the scrollbar width even for short pages, so fields never reflow.
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 6, 0);
    layout->addWidget(content);
    layout->addStretch();
    scroll->setWidget(body);
    return scroll;
}
}
QFormLayout *AdjustmentPanel::page(const QString &title) {
    auto *widget = new QWidget(this);
    auto *form = new QFormLayout(widget);
    form->setContentsMargins(0, 8, 0, 8);
    form->setFormAlignment(Qt::AlignTop);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto *scroll = scrollPage(widget);
    scroll->setAccessibleName(title);
    pages_->addWidget(scroll);
    return form;
}
void AdjustmentPanel::number(QFormLayout *form, const char *name, const QString &label, double low,
                             double high, double step, int decimals, const QString &suffix,
                             std::function<double(const Edits &)> read,
                             std::function<void(Edits &, double)> write) {
    auto *spin = new QDoubleSpinBox(this);
    spin->setObjectName(name);
    spin->setRange(low, high);
    spin->setSingleStep(step);
    spin->setDecimals(decimals);
    spin->setSuffix(suffix);
    spin->setKeyboardTracking(false);
    if (QString(name) == "lensFocal" || QString(name) == "lensAperture" || QString(name) == "lensCrop")
        spin->setSpecialValueText("Auto");
    numbers_.push_back({spin, std::move(read)});
    form->addRow(label, spin);
    connect(spin, &QDoubleSpinBox::valueChanged, this, [this, write, label](double value) {
        if (syncing_)
            return;
        auto next = edits_;
        write(next, value);
        emit edited(next, label);
    });
}
void AdjustmentPanel::check(QFormLayout *form, const char *name, const QString &label,
                            std::function<bool(const Edits &)> read,
                            std::function<void(Edits &, bool)> write) {
    auto *box = new QCheckBox(label, this);
    box->setObjectName(name);
    checks_.push_back({box, std::move(read)});
    form->addRow(box);
    connect(box, &QCheckBox::toggled, this, [this, write, label](bool value) {
        if (syncing_)
            return;
        auto next = edits_;
        write(next, value);
        emit edited(next, label);
    });
}
void AdjustmentPanel::note(QFormLayout *form, const QString &text) {
    auto *label = new QLabel(text, this);
    label->setWordWrap(true);
    label->setProperty("secondaryText", true);
    label->setProperty("adjustmentHint", true);
    form->addRow(label);
}
void AdjustmentPanel::slider(QFormLayout *form, const char *name, const QString &label, double low,
                             double high, double step, int decimals, const QString &suffix,
                             std::function<double(const Edits &)> read,
                             std::function<void(Edits &, double)> write, const QString &help) {
    number(form, name, label, low, high, step, decimals, suffix, std::move(read), write);
    auto *spin = numbers_.back().widget;
    const int row = form->rowCount() - 1;
    form->removeWidget(spin);
    auto *field = new QWidget(this);
    auto *layout = new QHBoxLayout(field);
    layout->setContentsMargins(0, 0, 0, 0);
    const bool fineHue = QLatin1String(name) == QLatin1String("hue");
    QSlider *bar = fineHue ? new HueSlider(field) : new QSlider(Qt::Horizontal, field);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    bar->setMinimumWidth(70);
    bar->setObjectName(QString::fromLatin1(name) + "Slider");
    bar->setAccessibleName(label);
    spin->setAccessibleName(label);
    if (!fineHue) {
        bar->setRange(0, 1000);
        bar->setSingleStep(std::max(1, int(1000 * step / (high - low))));
    }
    bar->setToolTip(help);
    spin->setToolTip(help);
    spin->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    layout->addWidget(bar, 1);
    layout->addWidget(spin);
    form->setWidget(row, QFormLayout::FieldRole, field);
    if (auto *caption = form->labelForField(field))
        caption->setToolTip(help);
    connect(spin, &QDoubleSpinBox::valueChanged, this, [spin, bar](double value) {
        const QSignalBlocker block(bar);
        bar->setValue(
            int(std::lround((value - spin->minimum()) / (spin->maximum() - spin->minimum()) * bar->maximum())));
    });
    const auto value = [spin, bar, fineHue] {
        if (fineHue)
            return (bar->value() - 18000) / 100.0;
        return std::lerp(spin->minimum(), spin->maximum(), double(bar->value()) / bar->maximum());
    };
    connect(bar, &QSlider::valueChanged, this, [spin, bar, value](int) {
        if (bar->isSliderDown()) {
            const QSignalBlocker block(spin);
            spin->setValue(value());
        } else
            spin->setValue(value());
    });
    connect(bar, &QSlider::sliderReleased, this, [this, write, value, label] {
        if (!syncing_) {
            auto edits = edits_;
            write(edits, value());
            emit edited(edits, label);
        }
    });
}
AdjustmentPanel::AdjustmentPanel(QWidget *local_regions, QWidget *parent, bool rememberListLayout) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *title = new QLabel("Adjustments", this);
    title->setProperty("sectionTitle", true);
    title->setObjectName("adjustmentTarget");
    title->setTextFormat(Qt::PlainText);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header_ = new QHBoxLayout;
    header_->addWidget(title, 1);
    layout->addLayout(header_);
    auto *split = new QSplitter(Qt::Vertical, this);
    split_ = split;
    split->setObjectName("adjustmentListSplit");
    split->setChildrenCollapsible(false);
    split->setHandleWidth(7);
    layout->addWidget(split, 1);
    list_ = new QListWidget(split);
    list_->setObjectName("adjustmentList");
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const QStringList names{"White balance",
                            "Exposure",
                            "Highlights / shadows",
                            "Contrast",
                            "Saturation / color",
                            "Tone curves",
                            "RAW denoising",
                            "Noise reduction",
                            "Sharpening / clarity",
                            "Lens correction",
                            "Chromatic aberration",
                            "Color fringing",
                            "Vignette",
                            "Crop / straighten",
                            "Masks / local tools"};
    for (const auto &name : names) {
        auto *item = new QListWidgetItem(name, list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
        item->setToolTip(
            "Select to view controls. Uncheck to bypass this adjustment while keeping its settings.");
    }
    list_->item(Local)->setFlags(list_->item(Local)->flags() & ~Qt::ItemIsUserCheckable);
    const int rowHeight = list_->sizeHintForRow(0);
    list_->setMinimumHeight(3 * rowHeight + 2 * list_->frameWidth());
    list_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    split->addWidget(list_);
    auto *detailPane = new QWidget(split);
    auto *details = new QVBoxLayout(detailPane);
    details->setContentsMargins(0, 0, 0, 0);
    split->addWidget(detailPane);
    state_ = new QLabel(this);
    state_->setProperty("sectionTitle", true);
    auto *stateRow = new QHBoxLayout;
    stateRow->addWidget(state_, 1);
    auto *help = new QToolButton(this);
    help->setObjectName("adjustmentHelpButton");
    help->setText("?");
    help->setAccessibleName("Help and detailed controls for the selected adjustment");
    help->setToolTip("Help and detailed controls for the selected adjustment");
    help->setMinimumSize(28, 25);
    stateRow->addWidget(help);
    details->addLayout(stateRow);
    connect(help, &QToolButton::clicked, this, &AdjustmentPanel::showHelp);
    pages_ = new QStackedWidget(this);
    pages_->setObjectName("adjustmentPages");
    pages_->setMinimumHeight(80);
    details->addWidget(pages_, 1);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 1);
    split->setSizes({180, 320});
    split->handle(1)->setToolTip("Drag to resize the adjustment list");
    if (rememberListLayout) {
        const auto state = QSettings().value("view/adjustmentListSplit").toByteArray();
        if (!state.isEmpty())
            split->restoreState(state);
        connect(split, &QSplitter::splitterMoved, this, [split] {
            QSettings().setValue("view/adjustmentListSplit", split->saveState());
        });
    }
    auto *wb = page("White balance");
    slider(
        wb, "temperature", "Temperature", 2000, 25000, 20, 0, " K",
        [this](const Edits &e) {
            return e.white_balance.kelvin > 0 ? e.white_balance.kelvin : wb_values_[0];
        },
        [this](Edits &e, double v) {
            const float tint = e.white_balance.kelvin > 0 ? e.white_balance.tint_shift : wb_values_[1];
            const bool enabled = e.white_balance.enabled;
            e.white_balance = {};
            e.white_balance.enabled = enabled;
            e.white_balance.kelvin = float(v);
            e.white_balance.tint_shift = tint;
        }, "Drag to change temperature broadly. Each arrow click adjusts by 20 K.");
    number(
        wb, "tint", "Tint", -150, 150, .1, 1, "",
        [this](const Edits &e) {
            return e.white_balance.kelvin > 0 ? e.white_balance.tint_shift : wb_values_[1];
        },
        [this](Edits &e, double v) {
            const float kelvin = e.white_balance.kelvin > 0 ? e.white_balance.kelvin : wb_values_[0];
            const bool enabled = e.white_balance.enabled;
            e.white_balance = {};
            e.white_balance.enabled = enabled;
            e.white_balance.kelvin = kelvin;
            e.white_balance.tint_shift = float(v);
        });
    wb_status_ = new QLabel(this);
    wb_status_->setWordWrap(true);
    wb->addRow(wb_status_);
    auto *presets = new QComboBox(this);
    presets->setObjectName("wbPreset");
    presets->addItem("Choose a preset…", 0);
    presets->addItem("Tungsten — 2850 K", 2850);
    presets->addItem("Daylight / flash — 5500 K", 5500);
    presets->addItem("Cloudy — 6500 K", 6500);
    presets->addItem("Shade — 7500 K", 7500);
    wb->addRow("Preset", presets);
    connect(presets, &QComboBox::activated, this, [this, presets](int index) {
        const float kelvin = presets->itemData(index).toFloat();
        if (kelvin == 0)
            return;
        auto e = edits_;
        e.white_balance = {};
        e.white_balance.kelvin = kelvin;
        emit edited(e, "White balance preset");
        presets->setCurrentIndex(0);
    });
    auto *pick = new QPushButton("Pick neutral from photo…", this);
    pick->setObjectName("whiteBalancePicker");
    wb->addRow(pick);
    pick->setToolTip("Click a bright, unclipped neutral patch. Temporarily disable crop/straighten to pick.");
    connect(pick, &QPushButton::clicked, this, &AdjustmentPanel::whitePickerRequested);
    auto *shot = new QPushButton("As shot", this);
    wb->addRow(shot);
    connect(shot, &QPushButton::clicked, this, [this] {
        auto e = edits_;
        e.white_balance = {};
        emit edited(e, "As-shot white balance");
    });
    auto *exposure = page("Exposure");
    slider(
        exposure, "exposure", "Exposure", -10, 10, .05, 2, " EV",
        [](const Edits &e) { return e.grade.exposure; },
        [](Edits &e, double v) { e.grade.exposure = float(v); },
        "Drag to adjust exposure in stops, or type an exact value.");
    auto *tone = page("Highlights and shadows");
    slider(
        tone, "highlightsAmount", "Highlights", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.grade.highlights * 100; },
        [](Edits &e, double v) { e.grade.highlights = float(v / 100); }, "Drag or enter an exact value.");
    slider(
        tone, "shadowsAmount", "Shadows", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.grade.shadows * 100; },
        [](Edits &e, double v) { e.grade.shadows = float(v / 100); }, "Drag or enter an exact value.");
    slider(
        tone, "whitesAmount", "Whites", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.grade.whites * 100; },
        [](Edits &e, double v) { e.grade.whites = float(v / 100); }, "Drag or enter an exact value.");
    slider(
        tone, "blacksAmount", "Blacks", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.grade.blacks * 100; },
        [](Edits &e, double v) { e.grade.blacks = float(v / 100); }, "Drag or enter an exact value.");
    auto *contrast = page("Contrast");
    slider(
        contrast, "contrast", "Contrast", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.grade.contrast * 100; },
        [](Edits &e, double v) { e.grade.contrast = float(v / 100); }, "Drag or enter an exact value.");
    auto *color = page("Saturation and color");
    slider(
        color, "saturation", "Saturation", 0, 200, 1, 0, " %",
        [](const Edits &e) { return e.grade.saturation * 100; },
        [](Edits &e, double v) { e.grade.saturation = float(v / 100); },
        "Drag to change color strength. 100% is the original saturation.");
    slider(
        color, "vibrance", "Vibrance", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.grade.vibrance * 100; },
        [](Edits &e, double v) { e.grade.vibrance = float(v / 100); }, "Drag or enter an exact value.");
    slider(
        color, "hue", "Hue", -180, 180, .1, 2, "°", [](const Edits &e) { return e.grade.hue; },
        [](Edits &e, double v) { e.grade.hue = float(v); },
        tr("Shift-drag for fine adjustments. Arrows change hue by 0.1°. Type a value to 0.01°."));
    auto *mono = new QPushButton("Black and white", this);
    color->addRow(mono);
    connect(mono, &QPushButton::clicked, this, [this] {
        auto e = edits_;
        e.grade.color_enabled = true;
        e.grade.saturation = 0;
        emit edited(e, "Black and white");
    });
    auto *curves = page("Tone curves");
    auto *curveNote = new QLabel(
        "Shape luminance and RGB, or adjust hue, saturation and brightness by color or tone.", this);
    curveNote->setObjectName("curveNote");
    curveNote->setWordWrap(true);
    curves->addRow(curveNote);
    auto *curveButton = new QPushButton("Open curves editor…", this);
    curveButton->setObjectName("openCurves");
    curves->addRow(curveButton);
    connect(curveButton, &QPushButton::clicked, this, &AdjustmentPanel::curvesRequested);
    auto *rawNoise = page("RAW denoising");
    raw_noise_method_ = new QComboBox;
    raw_noise_method_->setObjectName("rawNoiseMethod");
    if (algorithm_valid("rawnind"))
        raw_noise_method_->addItem("RawNIND Bayer (GPU)", true);
    raw_noise_method_->addItem("Bayer sensor cleanup", false);
    rawNoise->addRow("Method", raw_noise_method_);
    connect(raw_noise_method_, &QComboBox::currentIndexChanged, this, [this] {
        if (syncing_)
            return;
        auto e = edits_;
        e.raw_denoising.model = raw_noise_method_->currentData().toBool();
        if (!e.raw_denoising.model && e.raw_detail.mosaic_strength == 0)
            e.raw_detail.mosaic_strength = .20f;
        enable(e, RawNoise, true);
        emit edited(e, "RAW denoising method");
    });
    slider(
        rawNoise, "rawNindStrength", "Strength", 0, 100, 1, 0, " %",
        [](const Edits &e) { return 100 * e.raw_detail.rawnind_strength; },
        [](Edits &e, double v) {
            e.raw_detail.rawnind_strength = float(v / 100);
            if (!e.raw_denoising.separate_color)
                e.raw_detail.rawnind_color = e.raw_detail.rawnind_strength;
        },
        "Lower values retain more original grain and texture.");
    check(
        rawNoise, "rawNindSeparateColor", "Set color strength separately",
        [](const Edits &e) { return e.raw_denoising.separate_color; },
        [](Edits &e, bool v) {
            e.raw_denoising.separate_color = v;
            if (!v)
                e.raw_detail.rawnind_color = e.raw_detail.rawnind_strength;
        });
    slider(
        rawNoise, "rawNindColor", "Color strength", 0, 100, 1, 0, " %",
        [](const Edits &e) { return 100 * e.raw_detail.rawnind_color; },
        [](Edits &e, double v) { e.raw_detail.rawnind_color = float(v / 100); },
        "Raise to reduce colored speckles.");
    check(
        rawNoise, "rawNindTexture", "Keep fine texture in cleaner areas",
        [](const Edits &e) { return e.raw_detail.rawnind_texture; },
        [](Edits &e, bool v) { e.raw_detail.rawnind_texture = v; });
    slider(
        rawNoise, "mosaicStrength", "Sensor cleanup", 0, 100, 1, 0, " %",
        [](const Edits &e) { return 100 * e.raw_detail.mosaic_strength; },
        [](Edits &e, double v) { e.raw_detail.mosaic_strength = float(v / 100); },
        "Smooth same-color Bayer samples before reconstruction. Start low to preserve fine detail.");
    auto *noise = page("Noise reduction");
    noise_method_ = new QComboBox;
    noise_method_->setObjectName("noiseMethod");
    noise_method_->addItems({"Bilateral", "Multiscale wavelet", "High quality (patch-based)"});
    noise->addRow("Method", noise_method_);
    connect(noise_method_, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (syncing_) return;
        auto next = edits_;
        next.noise.method = static_cast<NoiseMethod>(i);
        next.noise.enabled = true;
        emit edited(next, "Noise reduction method");
    });
    note(noise, "Inspect fine detail at 100% and uneven skin or sky at 50%. "
                "Start with color noise, then add brightness smoothing while watching fine texture.");
    slider(
        noise, "noiseLuminance", "Brightness noise", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.noise.luminance * 100; },
        [](Edits &e, double v) { e.noise.luminance = float(v / 100); },
        "Smooth fine light/dark grain. In High quality mode the Coarser grain slider works independently.");
    slider(
        noise, "noiseChroma", "Color noise", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.noise.chroma * 100; },
        [](Edits &e, double v) { e.noise.chroma = float(v / 100); },
        "Smooth colored speckles independently of brightness. This does not align color edges or remove lens "
        "fringes.");
    slider(
        noise, "noiseDetail", "Keep fine detail", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.noise.detail * 100; },
        [](Edits &e, double v) { e.noise.detail = float(v / 100); },
        "Higher values protect smaller tonal/color differences, retaining texture but also more noise. 50 is "
        "the previous filter behavior.");
    number(
        noise, "noiseRadius", "Speckle size", 1, 5, 1, 0, " px",
        [](const Edits &e) { return e.noise.radius; }, [](Edits &e, double v) { e.noise.radius = int(v); });
    note(noise,
         "Release sliders to apply. Open detailed controls for exact speckle size.");
    slider(noise, "noiseCoarse", "Coarser grain", 0, 100, 1, 0, " %",
           [](const Edits &e) { return 100 * e.noise.coarse; },
           [](Edits &e, double v) { e.noise.coarse = float(v / 100); },
           "In High quality mode, smooth brightness clumps visible at 50% independently of fine grain. In Wavelet mode, adjust the second band.");
    slider(noise, "noiseBlotches", "Color blotches", 0, 100, 1, 0, " %",
           [](const Edits &e) { return 100 * e.noise.blotches; },
           [](Edits &e, double v) { e.noise.blotches = float(v / 100); },
           "Smooth wider red/green or blue/yellow patches while retaining pixel brightness. Check colored edges at 100%.");
    auto *noisePresets = new QComboBox(this);
    noisePresets->setObjectName("noisePreset");
    noisePresets->addItems({"Choose a starting point…", "Color speckles only", "Gentle", "Balanced", "Strong",
                            "Portrait color blotches", "High quality · natural detail",
                            "High quality · extra clean", "Portrait reference (patch-based)"});
    noise->insertRow(1, "Preset", noisePresets);
    connect(noisePresets, &QComboBox::activated, this, [this, noisePresets](int index) {
        if (!index)
            return;
        auto edits = edits_;
        edits.noise.enabled = true;
        if (index == 8) {
            edits.noise = NoiseReduction::portrait_reference();
        } else if (index == 6 || index == 7) {
            edits.noise = NoiseReduction::high_quality(index == 7);
        } else if (index == 5) {
            edits.noise = NoiseReduction::portrait();
        } else {
            edits.noise.luminance = std::array<float, 4>{0, .15f, .35f, .65f}[index - 1];
            edits.noise.chroma = std::array<float, 4>{.6f, .35f, .6f, .8f}[index - 1];
            edits.noise.detail = index == 4 ? .35f : .6f;
            edits.noise.radius = index == 4 ? 5 : 3;
            edits.noise.blotches = 0;
            if (edits.noise.method == NoiseMethod::Patch)
                edits.noise.coarse = std::array<float,4>{0,.22f,.40f,.70f}[index-1];
        }
        emit edited(edits, "Noise preset");
        noisePresets->setCurrentIndex(0);
    });
    auto *sharp = page("Sharpening and clarity");
    slider(
        sharp, "sharpAmount", "Edge sharpness", 0, 300, 1, 0, " %",
        [](const Edits &e) { return e.sharpening.amount * 100; },
        [](Edits &e, double v) { e.sharpening.amount = float(v / 100); },
        "Drag for larger changes. Each arrow click adjusts edge sharpness by one percentage point.");
    number(
        sharp, "sharpRadius", "Detail size", 0.3, 5, 0.1, 1, " px",
        [](const Edits &e) { return e.sharpening.radius; },
        [](Edits &e, double v) { e.sharpening.radius = float(v); });
    number(
        sharp, "sharpThreshold", "Noise protection", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.sharpening.threshold * 1000; },
        [](Edits &e, double v) { e.sharpening.threshold = float(v / 1000); });
    number(
        sharp, "clarity", "Clarity", -100, 100, 1, 0, "",
        [](const Edits &e) { return e.sharpening.clarity * 100; },
        [](Edits &e, double v) { e.sharpening.clarity = float(v / 100); });
    slider(sharp, "sharpHaloLimit", "Suppress halos", 0, 100, 1, 0, " %",
           [](const Edits &e) { return 100 * e.sharpening.halo_limit; },
           [](Edits &e, double v) { e.sharpening.halo_limit = float(v / 100); },
           "Keep sharpened brightness within nearby tones. Increase for bright outlines on dark edges.");
    auto *lens = page("Lens correction");
    lens_source_ = new QComboBox(this);
    lens_source_->setObjectName("lensSource");
    lens_source_->addItem("Auto — RAW first", "auto");
    lens_source_->setToolTip(
        "Prefer correction tables in this RAW, with independent profile fallback for missing components.");
    lens_source_->addItem("Embedded RAW only", "embedded");
    lens_source_->addItem("Lens profiles only", "profiles");
    lens_source_->addItem("Manual only", "manual");
    lens->addRow("Data source", lens_source_);
    connect(lens_source_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (syncing_ || index < 0)
            return;
        auto e = edits_;
        e.lens.source = lens_source_->itemData(index).toString().toStdString();
        emit edited(e, "Lens correction source");
    });
    lens_status_ = new QLabel(this);
    lens_status_->setObjectName("lensStatus");
    lens_status_->setWordWrap(true);
    lens->addRow(lens_status_);
    profile_ = new QComboBox(this);
    profile_->setObjectName("lensProfile");
    profile_->addItem("Auto match if needed", "auto");
    profile_->addItem("No fallback profile", "none");
    for (const auto &p : lens_profiles())
        profile_->addItem(QString::fromStdString(p.label), QString::fromStdString(p.id));
    profile_->setEditable(true);
    profile_->setInsertPolicy(QComboBox::NoInsert);
    profile_->completer()->setFilterMode(Qt::MatchContains);
    profile_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    profile_->setMinimumContentsLength(14);
    lens->addRow("Fallback profile", profile_);
    connect(profile_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (syncing_ || index < 0)
            return;
        auto e = edits_;
        e.lens.profile = profile_->itemData(index).toString().toStdString();
        emit edited(e, "Lens profile");
    });
    check(
        lens, "lensDistortion", "Correct distortion", [](const Edits &e) { return e.lens.distortion; },
        [](Edits &e, bool v) { e.lens.distortion = v; });
    check(
        lens, "lensVignetting", "Correct vignetting", [](const Edits &e) { return e.lens.vignetting; },
        [](Edits &e, bool v) { e.lens.vignetting = v; });
    slider(lens, "lensVignettingStrength", "Vignetting correction", 0, 100, 1, 0, " %",
           [](const Edits &e) { return 100 * e.lens.vignetting_strength; },
           [](Edits &e, double v) { e.lens.vignetting_strength = float(v / 100); },
           "Amount of calibrated lens shading correction. At 50%, a corner needing +1 EV receives +0.5 EV.");
    check(
        lens, "lensAutoScale", "Scale to fill frame", [](const Edits &e) { return e.lens.auto_scale; },
        [](Edits &e, bool v) { e.lens.auto_scale = v; });
    number(
        lens, "lensManual", "Manual distortion", -30, 30, .01, 2, "",
        [](const Edits &e) { return e.lens.manual_distortion * 100; },
        [](Edits &e, double v) { e.lens.manual_distortion = float(v / 100); });
    number(
        lens, "lensScale", "Scale", 50, 200, .1, 1, " %", [](const Edits &e) { return e.lens.scale * 100; },
        [](Edits &e, double v) { e.lens.scale = float(v / 100); });
    number(
        lens, "lensFocal", "Fallback focal length", 0, 2000, .1, 1, " mm",
        [](const Edits &e) { return e.lens.focal; }, [](Edits &e, double v) { e.lens.focal = float(v); });
    number(
        lens, "lensAperture", "Fallback aperture", 0, 128, 0.1, 1, "",
        [](const Edits &e) { return e.lens.aperture; },
        [](Edits &e, double v) { e.lens.aperture = float(v); });
    number(
        lens, "lensCrop", "Fallback crop factor", 0, 10, .01, 2, "×",
        [](const Edits &e) { return e.lens.crop_factor; },
        [](Edits &e, double v) { e.lens.crop_factor = float(v); });
    auto *ca = page("Align color edges (lateral CA)");
    note(ca, "Lateral CA appears as offset red/cyan or blue/yellow outlines, usually near image corners. "
             "Use the RAW's correction first, then fine-tune at 100–200%.");
    check(
        ca, "caProfile", "Use lens correction data", [](const Edits &e) { return e.ca.profile; },
        [](Edits &e, bool v) { e.ca.profile = v; });
    slider(
        ca, "caRed", "Red / cyan", -20, 20, .01, 2, " px",
        [this](const Edits &e) { return (e.ca.red_scale - 1) * ca_radius_; },
        [this](Edits &e, double v) { e.ca.red_scale = std::clamp(1 + float(v) / ca_radius_, .98f, 1.02f); },
        "Approximate correction in pixels at the image corner. 0 is neutral. Positive pulls red detail "
        "inward; negative pushes it outward.");
    slider(
        ca, "caBlue", "Blue / yellow", -20, 20, .01, 2, " px",
        [this](const Edits &e) { return (e.ca.blue_scale - 1) * ca_radius_; },
        [this](Edits &e, double v) { e.ca.blue_scale = std::clamp(1 + float(v) / ca_radius_, .98f, 1.02f); },
        "Approximate correction in pixels at the image corner. Positive pulls blue detail inward; negative "
        "pushes it outward. Smaller effect near the center.");
    note(ca, "0 px adds no manual correction. These controls align channels; use Color fringing for residual "
             "purple/green halos.");
    ca_status_ = new QLabel(this);
    ca_status_->setWordWrap(true);
    ca->addRow(ca_status_);
    auto *fringe = page("Remove purple / green fringes");
    note(fringe, "Reduces selected colors along contrast edges. Use after color-edge alignment. "
                 "Check at 100%; real purple/green edges can also be affected.");
    slider(
        fringe, "fringePurple", "Purple removal", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.defringe.purple * 100; },
        [](Edits &e, double v) { e.defringe.purple = float(v / 100); },
        "Reduce purple/magenta color at detected edges while retaining brightness.");
    slider(
        fringe, "fringeGreen", "Green removal", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.defringe.green * 100; },
        [](Edits &e, double v) { e.defringe.green = float(v / 100); },
        "Reduce green color at detected edges while retaining brightness.");
    slider(
        fringe, "fringeSensitivity", "Edge sensitivity", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.defringe.sensitivity * 100; },
        [](Edits &e, double v) { e.defringe.sensitivity = float(v / 100); },
        "Higher values include weaker edges. Lower values restrict correction to strong contrast "
        "boundaries.");
    slider(
        fringe, "fringeProtection", "Protect strong colors", 0, 100, 1, 0, " %",
        [](const Edits &e) { return e.defringe.protection * 100; },
        [](Edits &e, double v) { e.defringe.protection = float(v / 100); },
        "Reduce the effect on strongly saturated colors. Increase this if real colored objects lose color.");
    number(
        fringe, "fringeRadius", "Fringe width", 1, 8, 1, 0, " px",
        [](const Edits &e) { return e.defringe.radius; },
        [](Edits &e, double v) { e.defringe.radius = int(v); });
    note(fringe,
         "? explains which kind of fringe each control can fix, and opens precise width and hue targeting.");
    number(
        fringe, "fringePurpleHue", "Purple target hue", 0, 360, 1, 0, "°",
        [](const Edits &e) { return e.defringe.purple_hue; },
        [](Edits &e, double v) { e.defringe.purple_hue = float(v); });
    number(
        fringe, "fringePurpleWidth", "Purple hue range ±", 5, 90, 1, 0, "°",
        [](const Edits &e) { return e.defringe.purple_width; },
        [](Edits &e, double v) { e.defringe.purple_width = float(v); });
    number(
        fringe, "fringeGreenHue", "Green target hue", 0, 360, 1, 0, "°",
        [](const Edits &e) { return e.defringe.green_hue; },
        [](Edits &e, double v) { e.defringe.green_hue = float(v); });
    number(
        fringe, "fringeGreenWidth", "Green hue range ±", 5, 90, 1, 0, "°",
        [](const Edits &e) { return e.defringe.green_width; },
        [](Edits &e, double v) { e.defringe.green_width = float(v); });
    auto *vignette = page("Vignette");
    number(
        vignette, "vignetteAmount", "Corner exposure", -3, 3, .05, 2, " EV",
        [](const Edits &e) { return e.vignette.amount; },
        [](Edits &e, double v) { e.vignette.amount = float(v); });
    number(
        vignette, "vignetteMidpoint", "Midpoint", 0, 120, 1, 0, " %",
        [](const Edits &e) { return e.vignette.midpoint * 100; },
        [](Edits &e, double v) { e.vignette.midpoint = float(v / 100); });
    auto *crop = page("Crop and straighten");
    auto *drawCrop = new QPushButton("Crop on photo…", this);
    drawCrop->setObjectName("cropOnPhoto");
    crop->addRow(drawCrop);
    connect(drawCrop, &QPushButton::clicked, this, &AdjustmentPanel::cropRequested);
    rotation_ = new QComboBox(this);
    rotation_->setObjectName("rotation");
    rotation_->addItems({"0°", "90° clockwise", "180°", "90° counterclockwise"});
    crop->addRow("Rotation", rotation_);
    connect(rotation_, &QComboBox::currentIndexChanged, this, [this](int value) {
        if (syncing_)
            return;
        auto e = edits_;
        e.geometry.quarter_turns = value;
        emit edited(e, "Rotation");
    });
    number(
        crop, "straighten", "Straighten", -45, 45, .01, 2, "°",
        [](const Edits &e) { return e.geometry.straighten; },
        [](Edits &e, double v) { e.geometry.straighten = float(v); });
    check(
        crop, "fillRotation", "Fill rotated frame", [](const Edits &e) { return e.geometry.fill; },
        [](Edits &e, bool v) { e.geometry.fill = v; });
    check(
        crop, "flipHorizontal", "Flip horizontal", [](const Edits &e) { return e.geometry.flip_horizontal; },
        [](Edits &e, bool v) { e.geometry.flip_horizontal = v; });
    check(
        crop, "flipVertical", "Flip vertical", [](const Edits &e) { return e.geometry.flip_vertical; },
        [](Edits &e, bool v) { e.geometry.flip_vertical = v; });
    number(
        crop, "cropLeft", "Trim left", 0, 99, .5, 1, " %",
        [](const Edits &e) { return e.geometry.left * 100; },
        [](Edits &e, double v) { e.geometry.left = std::min(float(v / 100), e.geometry.right - 0.001f); });
    number(
        crop, "cropRight", "Trim right", 0, 99, .5, 1, " %",
        [](const Edits &e) { return (1 - e.geometry.right) * 100; },
        [](Edits &e, double v) {
            e.geometry.right = std::max(1 - float(v / 100), e.geometry.left + 0.001f);
        });
    number(
        crop, "cropTop", "Trim top", 0, 99, .5, 1, " %", [](const Edits &e) { return e.geometry.top * 100; },
        [](Edits &e, double v) { e.geometry.top = std::min(float(v / 100), e.geometry.bottom - 0.001f); });
    number(
        crop, "cropBottom", "Trim bottom", 0, 99, .5, 1, " %",
        [](const Edits &e) { return (1 - e.geometry.bottom) * 100; },
        [](Edits &e, double v) {
            e.geometry.bottom = std::max(1 - float(v / 100), e.geometry.top + 0.001f);
        });
    auto *cropNote = new QLabel(
        "Temporarily disable this adjustment to edit reconstruction regions or pick white balance.", this);
    cropNote->setWordWrap(true);
    crop->addRow(cropNote);
    auto *localPage = scrollPage(local_regions);
    localPage->setAccessibleName("Masks and local tools");
    pages_->addWidget(localPage);
    auto *resetButton = new QPushButton("Reset selected adjustment", this);
    resetButton->setObjectName("resetAdjustment");
    layout->addWidget(resetButton);
    connect(resetButton, &QPushButton::clicked, this, &AdjustmentPanel::reset);
    auto *scopes = new QPushButton("Histogram / waveform…", this);
    scopes->setObjectName("openScopes");
    layout->addWidget(scopes);
    connect(scopes, &QPushButton::clicked, this, &AdjustmentPanel::scopesRequested);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0)
            return;
        pages_->setCurrentIndex(row);
        if (grouped_)
            selectModule(row);
        updateModuleTitle();
    });
    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (syncing_)
            return;
        auto e = edits_;
        enable(e, Module(list_->row(item)), item->checkState() == Qt::Checked);
        emit edited(e, "Enable " + item->text());
    });
    setupHelp();
    list_->setCurrentRow(Exposure);
    setEdits({}, false);
}
bool AdjustmentPanel::enabled(Module m) const {
    switch (m) {
    case White:
        return edits_.white_balance.enabled;
    case Exposure:
        return edits_.grade.exposure_enabled;
    case Tone:
        return edits_.grade.tone_enabled;
    case Contrast:
        return edits_.grade.contrast_enabled;
    case Color:
        return edits_.grade.color_enabled;
    case CurveModule:
        return edits_.grade.curves_enabled;
    case RawNoise:
        return edits_.raw_denoising.enabled;
    case Noise:
        return edits_.noise.enabled;
    case Sharpen:
        return edits_.sharpening.enabled;
    case Lens:
        return edits_.lens.enabled;
    case CA:
        return edits_.ca.enabled;
    case Fringe:
        return edits_.defringe.enabled;
    case VignetteModule:
        return edits_.vignette.enabled;
    case Crop:
        return edits_.geometry.enabled;
    case Local:
        return edits_.local_enabled;
    default:
        return false;
    }
}
void AdjustmentPanel::enable(Edits &e, Module m, bool v) {
    switch (m) {
    case White:
        e.white_balance.enabled = v;
        break;
    case Exposure:
        e.grade.exposure_enabled = v;
        break;
    case Tone:
        e.grade.tone_enabled = v;
        break;
    case Contrast:
        e.grade.contrast_enabled = v;
        break;
    case Color:
        e.grade.color_enabled = v;
        break;
    case CurveModule:
        e.grade.curves_enabled = v;
        break;
    case RawNoise:
        e.raw_denoising.enabled = v;
        if (v && e.raw_denoising.model && !algorithm_valid("rawnind")) {
            e.raw_denoising.model = false;
            if (e.raw_detail.mosaic_strength == 0)
                e.raw_detail.mosaic_strength = .20f;
        }
        break;
    case Noise:
        e.noise.enabled = v;
        break;
    case Sharpen:
        e.sharpening.enabled = v;
        break;
    case Lens:
        e.lens.enabled = v;
        break;
    case CA:
        e.ca.enabled = v;
        break;
    case Fringe:
        e.defringe.enabled = v;
        break;
    case VignetteModule:
        e.vignette.enabled = v;
        break;
    case Crop:
        e.geometry.enabled = v;
        break;
    case Local:
        e.local_enabled = v;
        break;
    default:
        break;
    }
}
void AdjustmentPanel::setEdits(const Edits &edits, bool ready, const LensStatus &lens,
                               const nlohmann::json &metadata, bool bayerAvailable) {
    syncing_ = true;
    edits_ = edits;
    const bool model = edits.raw_denoising.model && algorithm_valid("rawnind");
    raw_noise_method_->setCurrentIndex(raw_noise_method_->findData(model));
    list_->item(RawNoise)->setFlags(
        list_->item(RawNoise)->flags().setFlag(Qt::ItemIsEnabled, bayerAvailable));
    pages_->widget(RawNoise)->setEnabled(bayerAvailable);
    const auto rawForm = qobject_cast<QFormLayout *>(raw_noise_method_->parentWidget()->layout());
    rawForm->setRowVisible(findChild<QDoubleSpinBox *>("rawNindStrength")->parentWidget(), model);
    rawForm->setRowVisible(findChild<QCheckBox *>("rawNindSeparateColor"), model);
    rawForm->setRowVisible(findChild<QDoubleSpinBox *>("rawNindColor")->parentWidget(),
                           model && edits.raw_denoising.separate_color);
    rawForm->setRowVisible(findChild<QCheckBox *>("rawNindTexture"), model);
    noise_method_->setCurrentIndex(static_cast<int>(edits.noise.method));
    findChild<QDoubleSpinBox *>("noiseCoarse")->parentWidget()->setEnabled(edits.noise.method != NoiseMethod::Bilateral);
    findChild<QDoubleSpinBox *>("noiseRadius")->setEnabled(edits.noise.method == NoiseMethod::Bilateral);
    findChild<QDoubleSpinBox *>("noiseColorDetail")->setEnabled(edits.noise.method != NoiseMethod::Bilateral || edits.noise.blotches > 0);
    ca_radius_ =
        metadata.is_object()
            ? float(std::max(10.0,
                             std::hypot(metadata.value("width", 1600), metadata.value("height", 1200)) * .5))
            : 1000.f;
    ca_detail_status_->setText(
        QString("For this image, a +0.1% scale change is approximately %1 px at the corner.")
            .arg(ca_radius_ * .001f, 0, 'f', 2));
    for (const char *name : {"caRed", "caBlue"})
        findChild<QDoubleSpinBox *>(name)->setRange(-.02 * ca_radius_, .02 * ca_radius_);
    bool wb_available = true;
    try {
        if (metadata.contains("camera_to_linear_srgb")) {
            RawFrame frame;
            frame.metadata = metadata;
            frame.camera_to_srgb = metadata.at("camera_to_linear_srgb").get<Matrix3>();
            wb_values_ = white_balance_temperature(edits.white_balance, frame);
        }
    } catch (const std::exception &) {
        wb_available = false;
        wb_values_ = {6500, 0};
    }
    wb_status_->setText(defaults_mode_ && edits.white_balance == WhiteBalance{} ? "As-shot white balance from each RAW."
                        : metadata.is_object() && metadata.value("raw_layout", "") == "linear"
                            ? "White balance is relative to the decoded RGB. 6500 K is the neutral starting point."
                        : !wb_available ? "Camera WB estimate unavailable · 6500 K is a control starting point."
                        : edits.white_balance.kelvin > 0
                            ? "Custom WB · Higher K warms. Positive tint adds magenta."
                            : "Camera / picked WB · Temperature and tint are estimates.");
    setEnabled(ready);
    for (int i = 0; i < Count; ++i)
        if (i == Local)
            list_->item(i)->setData(Qt::CheckStateRole, QVariant{});
        else
            list_->item(i)->setCheckState(enabled(Module(i)) ? Qt::Checked : Qt::Unchecked);
    for (const auto &n : numbers_) {
        auto *bar = findChild<QSlider *>(n.widget->objectName() + "Slider");
        if (bar && bar->isSliderDown())
            continue;
        if (n.widget->value() != n.read(edits))
            n.widget->setValue(n.read(edits));
        if (bar) {
            const QSignalBlocker block(bar);
            bar->setValue(int(std::lround((n.widget->value() - n.widget->minimum()) /
                                          (n.widget->maximum() - n.widget->minimum()) * bar->maximum())));
        }
    }
    for (const auto &c : checks_)
        c.widget->setChecked(c.read(edits));
    const int profileIndex = profile_->findData(QString::fromStdString(edits.lens.profile));
    if (profile_->currentIndex() != profileIndex)
        profile_->setCurrentIndex(profileIndex);
    lens_source_->setCurrentIndex(lens_source_->findData(QString::fromStdString(edits.lens.source)));
    const bool fallback = edits.lens.source == "auto" || edits.lens.source == "profiles";
    profile_->setEnabled(fallback);
    findChild<QDoubleSpinBox *>("lensVignettingStrength")->parentWidget()->setEnabled(edits.lens.vignetting);
    for (const char *name : {"lensFocal", "lensAperture", "lensCrop"})
        findChild<QDoubleSpinBox *>(name)->setEnabled(fallback);
    rotation_->setCurrentIndex(edits.geometry.quarter_turns);
    lens_status_->setText(QString::fromStdString(lens.description));
    ca_status_->setText(lens.ca ? "Lateral CA data: " + QString::fromStdString(lens.ca_source)
                                : "No lateral CA data is available. Manual scales remain available.");
    findChild<QPushButton *>("whiteBalancePicker")->setEnabled(ready && !geometry_active(edits.geometry));
    if (grouped_)
        syncGroups();
    if (list_->currentRow() >= 0)
        updateModuleTitle();
    syncing_ = false;
}
void AdjustmentPanel::setLayerMode(const QString &name, bool locked) {
    const bool layer = !name.isEmpty();
    auto *title = findChild<QLabel *>("adjustmentTarget");
    const auto text = layer ? tr("Editing · %1").arg(name) : tr("Adjustments · Base");
    title->setToolTip(text);
    const int reserved = grouped_ ? jump_->sizeHint().width() + mask_options_->sizeHint().width() + 20 : 10;
    title->setText(title->fontMetrics().elidedText(locked ? tr("Locked · %1").arg(name) : text,
                                                   Qt::ElideRight, std::max(150, width() - reserved)));
    for (int i : {int(RawNoise), int(Lens), int(CA), int(Crop)})
        list_->item(i)->setHidden(layer);
    if (!grouped_ && list_->currentItem() && list_->currentItem()->isHidden())
        list_->setCurrentRow(Exposure);
}
void AdjustmentPanel::setLocalMode() {
    for (int i : {int(RawNoise), int(Noise), int(Sharpen), int(Lens), int(CA), int(VignetteModule), int(Crop),
                  int(Local)})
        list_->item(i)->setHidden(true);
    if (auto *picker = findChild<QPushButton *>("whiteBalancePicker"))
        picker->hide();
    if (auto *scopes = findChild<QPushButton *>("openScopes"))
        scopes->hide();
}
void AdjustmentPanel::updateModuleTitle() {
    const auto title = pages_->currentWidget()->accessibleName();
    const auto module = Module(list_->currentRow());
    state_->setText(module == Local || enabled(module) ? title : title + " · Off");
}
void AdjustmentPanel::showLocal() {
    list_->setCurrentRow(Local);
    if (grouped_)
        selectModule(Local);
    else
        list_->scrollToItem(list_->item(Local));
}
void AdjustmentPanel::setDefaultsMode() {
    defaults_mode_=true;
    list_->item(Crop)->setHidden(true);
    list_->item(Local)->setHidden(true);
    findChild<QPushButton *>("whiteBalancePicker")->hide();
    findChild<QPushButton *>("openScopes")->hide();
    ca_detail_status_->hide();
    lens_status_->hide();
    ca_status_->hide();
}
void AdjustmentPanel::reset() {
    resetModule(Module(list_->currentRow()));
}
void AdjustmentPanel::resetModule(Module module) {
    auto e = edits_;
    switch (module) {
    case White:
        e.white_balance = {};
        break;
    case Exposure:
        e.grade.exposure = 0;
        e.grade.exposure_enabled = true;
        break;
    case Tone:
        e.grade.highlights = e.grade.shadows = e.grade.whites = e.grade.blacks = 0;
        e.grade.tone_enabled = true;
        break;
    case Contrast:
        e.grade.contrast = 0;
        e.grade.contrast_enabled = true;
        break;
    case Color:
        e.grade.saturation = 1;
        e.grade.vibrance = e.grade.hue = 0;
        e.grade.color_enabled = true;
        break;
    case CurveModule:
        e.grade.curves = {};
        e.grade.curves_enabled = false;
        break;
    case RawNoise:
        e.copy_raw_denoising(Edits{});
        break;
    case Noise:
        e.noise = {};
        break;
    case Sharpen:
        e.sharpening = {};
        break;
    case Lens:
        e.lens = {};
        break;
    case CA:
        e.ca = {};
        break;
    case Fringe:
        e.defringe = {};
        break;
    case VignetteModule:
        e.vignette = {};
        break;
    case Crop:
        e.geometry = {};
        break;
    case Local:
        e.regions.clear();
        e.masks.clear();
        e.local_enabled = true;
        break;
    default:
        return;
    }
    emit edited(e, "Reset " + list_->item(module)->text());
}
}
