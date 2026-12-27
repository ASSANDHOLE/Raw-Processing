// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "defaults.hpp"
#include "raw_detail_dialog.hpp"
#include "adjustment_panel.hpp"
#include "curve_editor.hpp"
#include "export_dialog.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFontDatabase>
#include <QScrollArea>
#include <QListView>
#include <QSignalBlocker>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QDir>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

namespace rawdev::gui {
namespace {
constexpr auto settingsKey = "defaults/v1";
}
void EditorDefaults::copyGlobalAdjustments(const Edits &e) {
    edits.grade = e.grade;
    edits.white_balance = e.white_balance;
    edits.noise = e.noise;
    edits.copy_raw_denoising(e);
    edits.sharpening = e.sharpening;
    edits.lens = e.lens;
    edits.ca = e.ca;
    edits.defringe = e.defringe;
    edits.vignette = e.vignette;
}
Edits EditorDefaults::newEdits(int source_count, bool pixel_shift) const {
    auto e = edits;
    if (source_count) {
        e.highlights = HighlightMode::None;
        e.dual = {};
    }
    if (pixel_shift)
        e.raw_denoising.enabled = false;
    if (!pixel_shift || source_count != 16)
        e.pixel_shift.scale = 1;
    return e;
}
static EditorDefaults decodeDefaults(const QByteArray &bytes) {
    EditorDefaults d;
    const auto j = nlohmann::json::parse(bytes.toStdString());
    auto e = edits_from_json(j.at("edits"));
    d.copyGlobalAdjustments(e);
    d.edits.raw_detail = e.raw_detail;
    d.edits.dual = e.dual;
    d.edits.algorithm = e.algorithm;
    d.edits.highlights = e.highlights;
    d.edits.bracket = e.bracket;
    d.edits.bracket.enabled = true;
    d.edits.bracket.reference = -1;
    d.edits.bracket.exposure_bias.clear();
    d.edits.pixel_shift = e.pixel_shift;
    d.edits.pixel_shift.enabled = true;
    d.edits.pixel_shift.reference = 0;
    d.exports = ExportPreferences::fromJson(j.at("export"));
    const int white = j.at("white_mode");
    d.custom_white = j.at("custom_white");
    if (white < 0 || white > 2 || d.custom_white < 80 || d.custom_white > 500)
        throw std::invalid_argument("Invalid display defaults");
    d.white_mode = static_cast<Viewport::WhiteMode>(white);
    d.hdr_preview = j.at("hdr_preview");
    return d;
}
static EditorDefaults readDefaults() {
    const auto bytes = QSettings().value(settingsKey).toByteArray();
    if (!bytes.isEmpty()) {
        try {
            return decodeDefaults(bytes);
        } catch (const std::exception &e) {
            qWarning("Unable to read editor defaults: %s", e.what());
        }
    }
    return {};
}

void migrateLegacyPreferences(QSettings &legacy, QSettings &current) {
    constexpr auto marker = "migration/legacyPreferencesV1";
    legacy.setFallbacksEnabled(false);
    current.setFallbacksEnabled(false);
    if (current.value(marker, false).toBool())
        return;

    // Explicit new-editor defaults already specify every output format.
    if (!current.contains(settingsKey)) {
        ExportPreferences::migrateRemembered(legacy, current);
        if (legacy.contains(settingsKey)) {
            auto bytes = legacy.value(settingsKey).toByteArray();
            try {
                decodeDefaults(bytes);
                current.setValue(settingsKey, bytes);
            } catch (const std::exception &e) {
                qWarning("Skipping incompatible legacy defaults: %s", e.what());
            }
        }
    }
    for (auto key : {"folders/lastOpen", "folders/lastPhoto", "segmentation/modelDirectory",
                     "view/whiteBackground", "view/showOverlays", "view/photoGrid", "view/cropGrid",
                     "view/gridDivisions", "view/histogramDomain", "view/adjustmentListSplit"}) {
        const QString name = QString::fromLatin1(key);
        if (!legacy.contains(name) || current.contains(name))
            continue;
        const auto value = legacy.value(name);
        if (name.startsWith("folders/") || name == "segmentation/modelDirectory") {
            if (QDir::isAbsolutePath(value.toString()))
                current.setValue(name, value.toString());
        } else if (name == "view/adjustmentListSplit") {
            if (!value.toByteArray().isEmpty())
                current.setValue(name, value.toByteArray());
        } else if (name == "view/gridDivisions" || name == "view/histogramDomain") {
            bool ok = false;
            const auto n = value.toInt(&ok);
            if (ok && (name == "view/gridDivisions" ? (n == 3 || n == 6 || n == 24) : (n >= 0 && n <= 2)))
                current.setValue(name, n);
        } else {
            const auto flag = value.toString().toLower();
            if (flag == "true" || flag == "false" || flag == "1" || flag == "0")
                current.setValue(name, flag == "true" || flag == "1");
        }
    }
    current.sync();
    if (legacy.status() == QSettings::NoError && current.status() == QSettings::NoError) {
        current.setValue(marker, true);
        current.sync();
    }
}
EditorDefaults EditorDefaults::load() {
    auto d = readDefaults();
    d.appearance = Appearance::load();
    d.exports.loadRemembered();
    return d;
}
bool EditorDefaults::save() const {
    auto output = exports.json();
    output["metadata"] = exports.current().keep_original_metadata; // Readable by pre-0.18.4 builds.
    nlohmann::json j = {{"edits", edits_to_json(edits)},
                        {"white_mode", int(white_mode)},
                        {"custom_white", custom_white},
                        {"hdr_preview", hdr_preview},
                        {"gpu", true},
                        {"export", std::move(output)}};
    QSettings settings;
    appearance.write(settings);
    settings.setValue(settingsKey, QByteArray::fromStdString(j.dump()));
    // The explicit defaults now contain the effective settings for every format.
    settings.remove("exportMemory");
    settings.sync();
    return settings.status() == QSettings::NoError;
}
DefaultsDialog::DefaultsDialog(const EditorDefaults &defaults, const Edits *current, QWidget *parent)
    : QDialog(parent), draft_(defaults) {
    setWindowTitle("Preferences");
    setObjectName("defaultsDialog");
    resize(650, 680);
    auto *layout = new QVBoxLayout(this);
    auto *tabs = new QTabWidget(this);
    layout->addWidget(tabs, 1);
    auto page = [&](const QString &name) {
        auto *widget = new QWidget(tabs);
        auto *form = new QFormLayout(widget);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        auto *scroll = new QScrollArea(tabs);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(widget);
        scroll->setBackgroundRole(QPalette::Window);
        widget->setBackgroundRole(QPalette::Window);
        tabs->addTab(scroll, name);
        return form;
    };
    auto combo = [](QFormLayout *form, const QString &label, const char *id) {
        auto *box = new QComboBox;
        box->setObjectName(id);
        form->addRow(label, box);
        return box;
    };
    auto check = [](QFormLayout *form, const QString &label, const char *id) {
        auto *box = new QCheckBox(label);
        box->setObjectName(id);
        form->addRow(box);
        return box;
    };
    auto number = [](QFormLayout *form, const QString &label, const char *id, int low, int high,
                     const QString &suffix) {
        auto *v = new QSpinBox;
        v->setObjectName(id);
        v->setRange(low, high);
        v->setSuffix(suffix);
        form->addRow(label, v);
        return v;
    };
    auto *raw = page("RAW && merges");
    algorithm_ = combo(raw, "Demosaicing", "defaultAlgorithm");
    for (const auto &a : demosaicers())
        if (std::string_view(a.id) != "rawnind")
            algorithm_->addItem(a.label, a.id);
    highlights_ = combo(raw, "Single-photo highlights", "defaultHighlights");
    highlights_->addItems({"Preserve RAW values", "Inpaint clipped highlights"});
    auto *detailButton = new QPushButton("RAW detail…");
    detailButton->setToolTip("Demosaicing refinement and dual demosaicing");
    raw->addRow(detailButton);
    connect(detailButton, &QPushButton::clicked, this, [this] { editRawDetail(draft_.edits.raw_detail, this, &draft_.edits.dual); });
    raw->addRow(new QLabel("Exposure brackets"));
    align_ = check(raw, "Align exposures", "defaultBracketAlign");
    match_ = check(raw, "Match exposure levels", "defaultBracketMatch");
    deghost_ = number(raw, "Motion protection", "defaultDeghost", 0, 100, " %");
    raw->addRow(new QLabel("Pixel shift"));
    fusion_ = combo(raw, "Reconstruction", "defaultFusion");
    fusion_->addItem("Sharp cubic", "cubic");
    fusion_->addItem("Adaptive RAW fusion", "adaptive");
    fusion_->addItem("Adaptive + cubic detail", "detail");
    sampling_ = combo(raw, "Sixteen-shot sampling", "defaultSampling");
    sampling_->addItems({"Native size", "2× width and height"});
    motion_ = number(raw, "Motion protection", "defaultMotion", 0, 100, " %");
    detail_ = number(raw, "Cubic detail blend", "defaultDetail", 0, 100, " %");
    chroma_ = number(raw, "Colour noise cleanup", "defaultChroma", 0, 100, " %");
    connect(fusion_, &QComboBox::currentIndexChanged, this,
            [this] { detail_->setEnabled(fusion_->currentData() == "detail"); });

    auto *adjustPage = new QWidget(tabs);
    auto *adjustLayout = new QVBoxLayout(adjustPage);
    adjustments_ = new AdjustmentPanel(new QWidget, adjustPage);
    adjustments_->setDefaultsMode();
    adjustLayout->addWidget(adjustments_, 1);
    auto *copy = new QPushButton("Copy global adjustments from current photo");
    copy->setEnabled(current != nullptr);
    adjustLayout->addWidget(copy);
    connect(copy, &QPushButton::clicked, this, [this, current] {
        if (current) {
            draft_.copyGlobalAdjustments(*current);
            algorithm_->setEnabled(!(draft_.edits.raw_denoising.enabled && draft_.edits.raw_denoising.model));
            adjustments_->setEdits(draft_.edits, true);
        }
    });
    connect(adjustments_, &AdjustmentPanel::edited, this, [this](const Edits &e) {
        draft_.copyGlobalAdjustments(e);
        algorithm_->setEnabled(!(draft_.edits.raw_denoising.enabled && draft_.edits.raw_denoising.model));
        adjustments_->setEdits(draft_.edits, true);
    });
    connect(adjustments_, &AdjustmentPanel::curvesRequested, this, [this] {
        CurveDialog curves(this);
        curves.setWindowTitle("Default tone curves");
        curves.setPhotoToolsVisible(false);
        curves.setCurves(draft_.edits.grade.curves);
        connect(&curves, &CurveDialog::edited, this, [this](const Curves &c) {
            draft_.edits.grade.curves = c;
            draft_.edits.grade.curves_enabled = true;
            algorithm_->setEnabled(!(draft_.edits.raw_denoising.enabled && draft_.edits.raw_denoising.model));
            adjustments_->setEdits(draft_.edits, true);
        });
        curves.exec();
    });
    tabs->addTab(adjustPage, "Global adjustments");
    auto *view = page("Display");
    hdr_ = check(view, "Start in HDR preview", "defaultHdr");
    white_ = combo(view, "Photo white", "defaultWhiteMode");
    white_->addItems({"Match HDR export white", "System SDR white", "Custom photo white"});
    custom_ = number(view, "Custom photo white", "defaultCustomWhite", 80, 500, " nits");
    connect(white_, &QComboBox::currentIndexChanged, this, [this](int i) { custom_->setEnabled(i == 2); });
    auto *exportPage = page("Export");
    exports_ = new ExportOptions(draft_.exports);
    exportPage->addRow(exports_);
    auto *appearance = page("Appearance");
    theme_ = combo(appearance, "Theme", "appearanceTheme");
    theme_->addItems({"Dark", "Light"});
    fontFamily_ = combo(appearance, "Interface font", "appearanceFontFamily");
    fontFamily_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    fontFamily_->setMinimumContentsLength(18);
    auto families = QFontDatabase::families();
    families.prepend(tr("System font (%1)").arg(QFontDatabase::systemFont(QFontDatabase::GeneralFont).family()));
    fontFamily_->addItems(families);
    if (auto *list = qobject_cast<QListView *>(fontFamily_->view()))
        list->setUniformItemSizes(true);
    fontPoints_ = number(appearance, "Text size", "appearanceFontPoints",
                         Appearance::minPoints, Appearance::maxPoints, " pt");
    fontSmoothing_ = combo(appearance, "Text smoothing", "appearanceFontSmoothing");
    fontSmoothing_->addItems({"System default", "Grayscale"});
    fontPreview_ = new QLabel(tr("Exposure +0.75 EV   ·   White balance 5600 K"));
    fontPreview_->setObjectName("appearanceFontPreview");
    fontPreview_->setWordWrap(true);
    appearance->addRow("Preview", fontPreview_);
    auto *fontHint = new QLabel(tr("Save to apply this font to the editor."));
    fontHint->setProperty("secondaryText", true);
    appearance->addRow(QString(), fontHint);
    connect(theme_, &QComboBox::currentIndexChanged, this, [this](int index) {
        apply_theme_colors(*qApp, index == 1);
        previewFont();
    });
    connect(fontFamily_, &QComboBox::currentIndexChanged, this, &DefaultsDialog::previewFont);
    connect(fontPoints_, &QSpinBox::valueChanged, this, &DefaultsDialog::previewFont);
    connect(fontSmoothing_, &QComboBox::currentIndexChanged, this, &DefaultsDialog::previewFont);
    connect(this, &QDialog::rejected, this, [light = defaults.appearance.light] { apply_theme_colors(*qApp, light); });
    connect(this, &QDialog::accepted, this, [this] { apply_appearance(*qApp, selectedAppearance()); });
    auto *note = new QLabel(
        "New photos and merges start with these defaults. Saved projects restore their own settings.");
    note->setWordWrap(true);
    layout->addWidget(note);
    connect(tabs, &QTabWidget::currentChanged, note, [=](int index) {
        note->setVisible(index != tabs->count() - 1);
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel |
                                         QDialogButtonBox::RestoreDefaults);
    buttons->setObjectName("defaultButtons");
    layout->addWidget(buttons);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this, [this] {
        draft_ = {};
        refresh();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        try {
            if (!values().save())
                throw std::runtime_error("The application could not save your defaults.");
            accept();
        } catch (const std::exception &e) {
            QMessageBox::warning(this, "Save defaults", QString::fromUtf8(e.what()));
        }
    });
    refresh();
}
void DefaultsDialog::refresh() {
    {
        const QSignalBlocker theme(theme_), family(fontFamily_), size(fontPoints_), smoothing(fontSmoothing_);
        theme_->setCurrentIndex(draft_.appearance.light ? 1 : 0);
        fontFamily_->setCurrentIndex(std::max(0, fontFamily_->findText(draft_.appearance.family)));
        fontPoints_->setValue(draft_.appearance.points);
        fontSmoothing_->setCurrentIndex(draft_.appearance.grayscaleText ? 1 : 0);
    }
    apply_theme_colors(*qApp, draft_.appearance.light);
    previewFont();
    const auto &e = draft_.edits;
    algorithm_->setCurrentIndex(algorithm_->findData(QString::fromStdString(e.algorithm)));
    highlights_->setCurrentIndex(e.highlights == HighlightMode::Inpaint);
    align_->setChecked(e.bracket.align);
    match_->setChecked(e.bracket.match_exposure);
    deghost_->setValue(qRound(100 * e.bracket.deghost));
    fusion_->setCurrentIndex(fusion_->findData(QString::fromStdString(e.pixel_shift.method)));
    sampling_->setCurrentIndex(e.pixel_shift.scale - 1);
    motion_->setValue(qRound(100 * e.pixel_shift.motion));
    detail_->setValue(qRound(100 * e.pixel_shift.detail));
    detail_->setEnabled(e.pixel_shift.method == "detail");
    chroma_->setValue(qRound(100 * e.pixel_shift.chroma));
    algorithm_->setEnabled(!(e.raw_denoising.enabled && e.raw_denoising.model));
    adjustments_->setEdits(e, true);
    hdr_->setChecked(draft_.hdr_preview);
    white_->setCurrentIndex(int(draft_.white_mode));
    custom_->setValue(draft_.custom_white);
    custom_->setEnabled(draft_.white_mode == Viewport::WhiteMode::Custom);
    exports_->setOptions(draft_.exports);
}
void DefaultsDialog::previewFont() {
    fontPreview_->setFont(selectedAppearance().interfaceFont());
}
Appearance DefaultsDialog::selectedAppearance() const {
    return {theme_->currentIndex() == 1, fontFamily_->currentIndex() > 0 ? fontFamily_->currentText() : QString(),
            fontPoints_->value(), fontSmoothing_->currentIndex() == 1};
}
EditorDefaults DefaultsDialog::values() const {
    auto d = draft_;
    d.appearance = selectedAppearance();
    auto &e = d.edits;
    e.algorithm = algorithm_->currentData().toString().toStdString();
    e.highlights = highlights_->currentIndex() ? HighlightMode::Inpaint : HighlightMode::None;
    e.bracket.align = align_->isChecked();
    e.bracket.match_exposure = match_->isChecked();
    e.bracket.deghost = deghost_->value() / 100.f;
    e.pixel_shift.method = fusion_->currentData().toString().toStdString();
    e.pixel_shift.scale = sampling_->currentIndex() + 1;
    e.pixel_shift.motion = motion_->value() / 100.f;
    e.pixel_shift.detail = detail_->value() / 100.f;
    e.pixel_shift.chroma = chroma_->value() / 100.f;
    d.hdr_preview = hdr_->isChecked();
    d.white_mode = Viewport::WhiteMode(white_->currentIndex());
    d.custom_white = custom_->value();
    d.exports = exports_->preferences();
    return d;
}
}
