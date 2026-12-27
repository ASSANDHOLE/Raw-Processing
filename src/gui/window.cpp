// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include <QDesktopServices>
#include "window.hpp"
#include "agent_control.hpp"
#ifdef Q_OS_MACOS
#include "arw_handler.hpp"
#endif
#include "zoom_control.hpp"
#include "workspace_icons.hpp"
#include "menu_caption.hpp"
#ifdef Q_OS_WIN
#include "sdr_white.hpp"
#endif
#ifdef Q_OS_MACOS
#include "../platform/macos/window_header.hpp"
#include "../platform/macos/reference_presets.hpp"
#include "../platform/macos/preferred_presets.hpp"
#endif
#include "adjustment_panel.hpp"
#include "bracket_dialog.hpp"
#include "pixelshift_dialog.hpp"
#include "pixel_editor.hpp"
#include <QStandardItemModel>
#include "control_help.hpp"
#include "curve_editor.hpp"
#include "export_dialog.hpp"
#include "mask_panel.hpp"
#include "layer_panel.hpp"
#include "model_store.hpp"
#include "raw_help.hpp"
#include "raw_detail_dialog.hpp"
#include "estimate_dialog.hpp"
#include "scopes.hpp"
#include "segmentation_dialog.hpp"
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include "project_storage.hpp"
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSlider>
#include <QTabBar>
#include <QWheelEvent>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUndoCommand>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
namespace {
QString editorTitle() {
    const auto name = qApp->applicationDisplayName();
    return name.startsWith("Raw Processing Lab") ? name : QStringLiteral("Raw Processing");
}
int layerFormat(const Edits &edits) {
    if (!edits.layers.empty())
        return 24;
    const bool selective = edits.grade.curves.hasSelectiveEdits() ||
        std::any_of(edits.masks.begin(), edits.masks.end(), [](const MaskGroup &g) {
            return g.whole_image || g.protect || g.grade.curves.hasSelectiveEdits();
        });
    return selective ? 23 : 0;
}
class EditCommand : public QUndoCommand {
    Edits before_, after_;
    std::function<void(const Edits &)> apply_;
    qint64 time_{QDateTime::currentMSecsSinceEpoch()};

  public:
    EditCommand(Edits before, Edits after, const QString &text, std::function<void(const Edits &)> apply)
        : QUndoCommand(text), before_(std::move(before)), after_(std::move(after)), apply_(std::move(apply)) {
    }
    void undo() override {
        apply_(before_);
    }
    void redo() override {
        apply_(after_);
    }
    int id() const override {
        return 1;
    }
    bool mergeWith(const QUndoCommand *other) override {
        auto next = dynamic_cast<const EditCommand *>(other);
        if (!next || next->text() != text() || next->time_ - time_ > 600 || next->before_ != after_ ||
            text().startsWith("Agent · ") || text().startsWith("Add ") || text().startsWith("Delete ") || text().startsWith("Duplicate ") ||
            text().startsWith("Repair object selection") || text() == "Auto Estimate" ||
            text() == "Crop photograph" || text() == "Reorder masks" || text() == "Mask geometry" ||
            text() == "Reorder layers" || text().startsWith("Region geometry") || text().startsWith("Edit pixel"))
            return false;
        after_ = next->after_;
        time_ = next->time_;
        setObsolete(before_ == after_);
        return true;
    }
};
Edits carryCorrections(const Edits &from, Edits target) {
    target.grade = from.grade;
    target.noise = from.noise;
    target.output_rolloff = from.output_rolloff;
    target.output_peak_nits = from.output_peak_nits;
    target.sharpening = from.sharpening;
    target.defringe = from.defringe;
    target.vignette = from.vignette;
    const auto &wb = from.white_balance;
    if (wb.kelvin > 0 || wb.neutral_gains == Rgb{1, 1, 1}) {
        target.white_balance = wb;
        target.white_balance.neutral_gains = {1, 1, 1};
    }
    target.white_balance.enabled = wb.enabled;
    target.lens.enabled = from.lens.enabled;
    target.lens.distortion = from.lens.distortion;
    target.lens.vignetting = from.lens.vignetting;
    target.lens.vignetting_strength = from.lens.vignetting_strength;
    target.lens.auto_scale = from.lens.auto_scale;
    if (from.lens.source != "manual" && target.lens.source != "manual")
        target.lens.source = from.lens.source;
    target.ca.enabled = from.ca.enabled;
    target.ca.profile = from.ca.profile;
    return target;
}
QStringList rawPatterns() {
    // One list for Open, exposure brackets and the Files sidebar. Use both cases
    // for native dialogs on case-sensitive volumes.
    QStringList patterns;
    for (const char *extension : {"arw", "sr2", "srf", "dng", "nef", "nrw", "cr2", "cr3", "crw",
                                  "raf", "rw2", "orf", "pef", "srw", "3fr"}) {
        const QString pattern = "*." + QString::fromLatin1(extension);
        patterns << pattern << pattern.toUpper();
    }
    return patterns;
}
QString rawFilter() {
    return QObject::tr("RAW photographs (%1);;All files (*)").arg(rawPatterns().join(' '));
}
void populateAlgorithms(QComboBox *box, RawLayout layout, bool includeModel) {
    const QSignalBlocker blocker(box);
    box->clear();
    for (const auto &value : demosaicers(layout)) {
        if (!includeModel && std::string_view(value.id) == "rawnind")
            continue;
        box->addItem(value.label, value.id);
        box->setItemData(box->count() - 1, value.description, Qt::ToolTipRole);
    }
}
QComboBox *algorithms(QWidget *parent, const char *name, bool includeModel = true) {
    auto *box = new QComboBox(parent);
    box->setObjectName(name);
    populateAlgorithms(box, RawLayout::Bayer, includeModel);
    return box;
}
QDoubleSpinBox *spin(QWidget *parent, const char *name, double low, double high, double step,
                     const QString &suffix, int decimals = 0) {
    auto *box = new QDoubleSpinBox(parent);
    box->setObjectName(name);
    box->setDecimals(decimals);
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    return box;
}
}
MainWindow::MainWindow(bool interactive, QWidget *parent) : QMainWindow(parent), interactive_(interactive) {
    defaults_=EditorDefaults::load();
    exports_ = defaults_.exports;
    setObjectName("mainWindow");
    resize(1440, 950);
    setMinimumSize(1000, 680);
    const auto appTitle = editorTitle();
    setWindowTitle(appTitle + "[*]");
    menu_caption_ = install_menu_caption(*this);
    controller_ = new Controller(this);
    undo_ = new QUndoStack(this);
    viewport_ = new Viewport(this);
    viewport_->setWhiteMode(defaults_.white_mode);
    viewport_->setExportWhite(exports_.current().reference_white);
    viewport_->setCustomWhite(defaults_.custom_white);
    viewport_->setHdrEnabled(defaults_.hdr_preview);
    auto *toolbar = addToolBar("Photo");
    toolbar->setMovable(false);
    toolbar->setObjectName("photoToolbar");
    toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toolbar->setIconSize(QSize(16, 16));
    auto *open = toolbar->addAction("Open RAW…");
    open->setObjectName("openRaw");
    open->setIcon(toolIcon(WorkspaceTool::Open));
    open->setShortcut(QKeySequence::Open);
    connect(open, &QAction::triggered, this, [this] {
        auto path = QFileDialog::getOpenFileName(this, "Open RAW", browseFolder(), rawFilter());
        if (!path.isEmpty())
            openPath(path);
    });
    auto *project = new QAction("Open project…", this);
    project->setObjectName("openProject");
    connect(project, &QAction::triggered, this, [this] {
        QString path;
#ifdef Q_OS_MACOS
        // Cocoa's extension filter alone treats a compound suffix as "json".
        if (qApp->platformName() == "cocoa" && !QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs))
            path = chooseMacProject(browseFolder(true));
        else
#endif
            path = QFileDialog::getOpenFileName(this, tr("Open project"), browseFolder(true),
                                                tr("Raw Processing projects (*.rawproc *.rawproc.json)"));
        if (!path.isEmpty())
            openPath(path);
    });
    save_action_ = new QAction("Save project", this);
    save_action_->setObjectName("saveProject");
    save_action_->setShortcut(QKeySequence::Save);
    save_action_->setEnabled(false);
    connect(save_action_, &QAction::triggered, this, [this] { saveDialog(); });
    auto *appMenu = menuBar()->addMenu("&Raw Processing");
    appMenu->setObjectName("applicationMenu");
    QFont menuFont; // Only override weight so live interface font changes propagate.
    menuFont.setWeight(QFont::DemiBold);
    appMenu->menuAction()->setFont(menuFont);
    auto *aboutAction = new QAction("About " + appTitle, appMenu);
    aboutAction->setObjectName("aboutApp");
    aboutAction->setMenuRole(QAction::AboutRole);
    appMenu->addAction(aboutAction);
    connect(aboutAction, &QAction::triggered, this, [this, appTitle] {
        auto *box = new QMessageBox(QMessageBox::NoIcon, "About " + appTitle, appTitle,
                                    QMessageBox::Ok, this);
        box->setObjectName("aboutRawProcessing");
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setTextFormat(Qt::PlainText);
        box->setInformativeText(tr("Version %1\nHDR RAW photo editor").arg(QCoreApplication::applicationVersion()));
        if (!windowIcon().isNull())
            box->setIconPixmap(windowIcon().pixmap(QSize(48,48), devicePixelRatioF()));
        box->open();
    });
    appMenu->addSeparator();
    auto *fileMenu = menuBar()->addMenu("&File");
    fileMenu->setObjectName("fileMenu");
    fileMenu->addAction(open);
    fileMenu->addAction(project);
#ifdef Q_OS_MACOS
    auto *arwDefault = fileMenu->addAction(tr("Make Default for Sony ARW…"));
    arwDefault->setObjectName("makeDefaultArw");
    connect(arwDefault, &QAction::triggered, this, [this] { offerArwDefault(this, false); });
#endif
    fileMenu->addSeparator();
    auto *merge = new QAction("Merge bracket…", this);
    merge->setObjectName("mergeBracket");
    merge->setToolTip("Select 2–9 RAW exposures of the same scene and merge them into editable HDR.");
    fileMenu->addAction(merge);
    connect(merge, &QAction::triggered, this, [this] {
        const auto paths = QFileDialog::getOpenFileNames(
            this, "Merge exposure bracket", browseFolder(),
            rawFilter());
        if (!paths.isEmpty() && openBracket(paths))
            show_bracket_when_ready_ = true;
    });
    auto *pixelShift = new QAction("Merge pixel shift…", this);
    pixelShift->setObjectName("mergePixelShift");
    fileMenu->addAction(pixelShift);
    pixelShift->setToolTip("Open one complete 4- or 16-frame RAW pixel-shift capture. Actual positions are "
                           "measured from the photos.");
    connect(pixelShift, &QAction::triggered, this, [this] {
        const auto paths = QFileDialog::getOpenFileNames(
            this, "Merge pixel-shift capture", browseFolder(), "Sony pixel-shift RAWs (*.arw *.ARW);;All files (*)");
        if (!paths.isEmpty() && openPixelShift(paths))
            show_pixel_shift_when_ready_ = true;
    });
    fileMenu->addSeparator();
    fileMenu->addAction(save_action_);
    auto *saveAs = fileMenu->addMenu(tr("Save project as"));
    auto *binary = saveAs->addAction(tr("Binary (.rawproc)…"));
    auto *json = saveAs->addAction(tr("JSON (.rawproc.json)…"));
    binary->setObjectName("saveProjectBinary");
    json->setObjectName("saveProjectJson");
    binary->setShortcut(QKeySequence::SaveAs);
    connect(binary, &QAction::triggered, this, [this] { saveDialog(true, false); });
    connect(json, &QAction::triggered, this, [this] { saveDialog(true, true); });
    saveAs->setEnabled(save_action_->isEnabled());
    connect(save_action_, &QAction::enabledChanged, saveAs, &QMenu::setEnabled);
    toolbar->addSeparator();
    auto *undoAction = undo_->createUndoAction(this, "Undo");
    undoAction->setShortcut(QKeySequence::Undo);
    auto *redoAction = undo_->createRedoAction(this, "Redo");
    redoAction->setShortcut(QKeySequence::Redo);
    auto *editMenu = menuBar()->addMenu("&Edit");
    editMenu->addAction(undoAction);
    editMenu->addAction(redoAction);
    editMenu->addSeparator();
    auto *defaultsAction = new QAction("Preferences…", appMenu);
    defaultsAction->setMenuRole(QAction::PreferencesRole);
    appMenu->addAction(defaultsAction);
    defaultsAction->setObjectName("editDefaults");
    defaultsAction->setShortcut(QKeySequence("Ctrl+,"));
    connect(defaultsAction, &QAction::triggered, this, [this] {
        DefaultsDialog dialog(EditorDefaults::load(), ready_ ? &edits_ : nullptr, this);
        if (dialog.exec() == QDialog::Accepted) {
            defaults_ = dialog.values();
            if (source_.isEmpty()) {
                exports_ = defaults_.exports;
                viewport_->setWhiteMode(defaults_.white_mode);
                viewport_->setCustomWhite(defaults_.custom_white);
                viewport_->setExportWhite(exports_.current().reference_white);
                viewport_->setHdrEnabled(defaults_.hdr_preview);
            }
        }
    });
    auto *viewMenu = menuBar()->addMenu("&View");
    overlays_action_ = viewMenu->addAction("Show overlays");
    overlays_action_->setObjectName("showOverlays");
    overlays_action_->setCheckable(true);
    overlays_action_->setShortcut(QKeySequence("Ctrl+H"));
    overlays_action_->setShortcutContext(Qt::ApplicationShortcut);
    overlays_action_->setAutoRepeat(false);
    qApp->installEventFilter(this);
    overlays_action_->setToolTip(
        "Show/hide all selection outlines, handles, fills and SAM prompts. Adjustments stay active. "
        "Individual visibility choices are preserved. Ctrl+H");
    overlays_action_->setChecked(!interactive_ || QSettings().value("view/showOverlays", true).toBool());
    viewport_->setOverlaysVisible(overlays_action_->isChecked());
    connect(overlays_action_, &QAction::toggled, viewport_, &Viewport::setOverlaysVisible);
    connect(viewport_, &Viewport::overlaysVisibilityChanged, this, [this](bool shown) {
        overlays_action_->setChecked(shown);
        if (interactive_)
            QSettings().setValue("view/showOverlays", shown);
    });
    auto modelPath = qEnvironmentVariable("RAWDEV_MODEL_DIRECTORY");
    if (modelPath.isEmpty() && interactive_)
        modelPath = QSettings().value("segmentation/modelDirectory").toString();
    model_store_ = new ModelStore(modelPath, sam_model_download(), this);
    matte_store_ = new ModelStore(vitmatte_directory(), vitmatte_model_download(), this);
    if (interactive_ || qEnvironmentVariableIsSet("RAWDEV_MODEL_DIRECTORY"))
        QTimer::singleShot(0, model_store_, &ModelStore::verifyIfNeeded);
    if (interactive_ || qEnvironmentVariableIsSet("RAWDEV_VITMATTE_DIRECTORY"))
        QTimer::singleShot(0, matte_store_, &ModelStore::verifyIfNeeded);
    connect(model_store_, &ModelStore::changed, this, [this, previous = model_store_->directory()]() mutable {
        if (interactive_ && previous != model_store_->directory()) {
            previous = model_store_->directory();
            QSettings().setValue("segmentation/modelDirectory", model_store_->directory());
        }
    });
    agent_ = new AgentControl(*this);
    agent_action_ = editMenu->addAction(tr("Allow agent for this photo…"));
    agent_action_->setObjectName("agentAccess");
    agent_action_->setCheckable(true);
    auto *stopAgent = toolbar->addAction(tr("Stop agent"));
    stopAgent->setObjectName("stopAgent");
    stopAgent->setVisible(false);
    connect(stopAgent, &QAction::triggered, this, [this]{ agent_action_->setChecked(false); });
    connect(agent_action_, &QAction::toggled, this, [this, stopAgent](bool on) {
        if (!on) {
            agent_->stop();
            stopAgent->setVisible(false);
            return;
        }
        if (interactive_) {
            QMessageBox prompt(QMessageBox::Question, tr("Allow local agent access?"),
                tr("Any program running as you can read this photo’s preview and sample pixels, "
                   "change the view and make undoable edits. Your agent may send the preview to its model provider. "
                   "It cannot open files, save or export through this connection.\n\n"
                   "Use Stop agent to revoke access. Opening another photo also stops access."),
                QMessageBox::Cancel,this);
            auto *allow = prompt.addButton(tr("Allow this photo"),QMessageBox::AcceptRole);
            prompt.setDefaultButton(QMessageBox::Cancel);
            auto path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
#ifdef Q_OS_WIN
            path.replace("'", "''");
#else
            path.replace("'", "'\\''");
#endif
            prompt.setDetailedText(tr("One-time Codex setup. Run in a terminal, then restart your Codex session.\n\n") +
                "codex mcp add raw-processing -- '" + path + "' --mcp");
            const auto token = source_token_;
            prompt.exec();
            if (prompt.clickedButton()!=allow || token!=source_token_) {
                agent_action_->setChecked(false);
                return;
            }
        }
        if (!agent_->start()) {
            agent_action_->setChecked(false);
            showError(tr("Agent access is unavailable. Stop access in other Raw Processing windows first."));
            return;
        }
        stopAgent->setVisible(true);
    });
    auto *models = editMenu->addAction("Segmentation model…");
    models->setObjectName("segmentationModels");
    connect(models, &QAction::triggered, this, &MainWindow::showModels);
    bracket_action_ = editMenu->addAction("Bracket settings…");
    bracket_action_->setObjectName("bracketSettings");
    connect(bracket_action_, &QAction::triggered, this, &MainWindow::showBracket);
    pixel_shift_action_ = editMenu->addAction("Pixel-shift settings…");
    pixel_shift_action_->setObjectName("pixelShiftSettings");
    connect(pixel_shift_action_, &QAction::triggered, this, &MainWindow::showPixelShift);
    auto *retryGpu = editMenu->addAction("Retry GPU preview");
    connect(retryGpu, &QAction::triggered, this, &MainWindow::requestPreview);
    auto *resetAll = editMenu->addAction("Reset all adjustments");
    resetAll->setObjectName("resetAllAdjustments");
    connect(resetAll, &QAction::triggered, this, [this] {
        auto e = Edits{};
        e.algorithm = edits_.algorithm;
        e.highlights = edits_.highlights;
        e.bracket = edits_.bracket;
        e.pixel_shift = edits_.pixel_shift;
        changeEdits(e, "Reset all adjustments");
    });
    auto *fit = toolbar->addAction("Fit");
    fit->setShortcut(QKeySequence("F"));
    connect(fit, &QAction::triggered, viewport_, &Viewport::fit);
    viewMenu->addAction(fit);
    auto *actual = viewMenu->addAction("Actual pixels (100%)");
    actual->setShortcut(QKeySequence("Ctrl+1"));
    connect(actual, &QAction::triggered, this, [this] { viewport_->setZoom(1); });
    auto *twice = viewMenu->addAction("Zoom to 200%");
    twice->setShortcut(QKeySequence("Ctrl+2"));
    connect(twice, &QAction::triggered, this, [this] { viewport_->setZoom(2); });
    auto *go = viewMenu->addAction("Go to image position…");
    connect(go, &QAction::triggered, this, [this] {
        if (!ready_)
            return;
        bool ok = false;
        auto value = QInputDialog::getText(this, "Go to image position", "Oriented image coordinates: x, y",
                                           QLineEdit::Normal, "", &ok);
        if (!ok)
            return;
        auto fields = value.split(',');
        bool xok = false, yok = false;
        double x = fields.value(0).toDouble(&xok), y = fields.value(1).toDouble(&yok);
        auto size = viewport_->imageSize();
        if (fields.size() != 2 || !xok || !yok || x < 0 || y < 0 || x >= size.width || y >= size.height) {
            showError("Enter a position inside the oriented photograph.");
            return;
        }
        viewport_->centerOn(x, y);
    });
    zoom_control_ = new ZoomControl(*viewport_, toolbar);
    toolbar->addWidget(zoom_control_);
    toolbar->addAction(overlays_action_);
    toolbar->addSeparator();
    mask_mode_ = new QComboBox(this);
    mask_mode_->setObjectName("maskMode");
    mask_mode_->addItems({"Local adjustments", "RAW refinement"});
    mask_mode_->setToolTip("Separate masks for color adjustments and RAW demosaicing");
    toolbar->addWidget(mask_mode_);
    rectangle_action_ = toolbar->addAction("Rectangle");
    rectangle_action_->setCheckable(true);
    rectangle_action_->setObjectName("rectangleTool");
    rectangle_action_->setToolTip(
        "Draw a new region. Turn this off to select, move or resize existing regions.");
    auto *shapeMenu = new QMenu(this);
    for (const auto &kind : {"Rectangle", "Polygon", "Ellipse", "Brush", "Linear gradient"}) {
        auto *action = shapeMenu->addAction(kind);
        const QString value = QString(kind).startsWith("Linear") ? "linear" : QString(kind).toLower();
        connect(action, &QAction::triggered, this, [this, value] { drawMask(value); });
        if (value != "rectangle" && value != "polygon")
            connect(mask_mode_, &QComboBox::currentIndexChanged, action,
                    [action](int i) { action->setEnabled(i == 0); });
    }
    auto *shapeButton = qobject_cast<QToolButton *>(toolbar->widgetForAction(rectangle_action_));
    shapeButton->setMenu(shapeMenu);
    shapeButton->setPopupMode(QToolButton::MenuButtonPopup);
    select_object_ = shapeMenu->addAction("Select object…");
    select_object_->setObjectName("selectObject");
    connect(select_object_, &QAction::triggered, this, &MainWindow::showSegmentation);
    connect(rectangle_action_, &QAction::toggled, this, [this](bool on) {
        if (on)
            drawMask(mask_kind_);
        else
            viewport_->setMaskTool({});
    });
    bypass_action_ = viewMenu->addAction("Bypass edits");
    bypass_action_->setCheckable(true);
    bypass_action_->setObjectName("bypassEdits");
    bypass_action_->setToolTip(
        "Bypass adjustments while keeping the selected global reconstruction and highlight mode.");
    connect(bypass_action_, &QAction::toggled, this, [this] {
        if (pixel_edit_action_) pixel_edit_action_->setChecked(false);
        cancelPhotoPick();
        if (crop_active_)
            finishCrop(false);
        syncControls();
        requestPreview();
    });
    cancel_action_ = new QAction("Cancel", this);
    cancel_action_->setObjectName("cancelProcessing");
    cancel_action_->setToolTip("Stop pending processing or export. Your edits are kept.");
    cancel_action_->setEnabled(false);
    connect(cancel_action_, &QAction::triggered, this, [this] {
        ++*validation_generation_;
        validation_pending_ = false;
        selection_pending_ = false;
        cancelPhotoPick();
        if (crop_active_) {
            finishCrop(false);
            return;
        }
        controller_->cancel();
#ifdef Q_OS_MACOS
        viewport_->setExposureGain(1);
#endif
        syncControls();
        status_->setText("Cancelling…");
    });

    auto *displayToolbar = addToolBar("Display");
    displayToolbar->setObjectName("displayToolbar");
    displayToolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    displayToolbar->setIconSize(QSize(16, 16));
    displayToolbar->setMovable(false);
    auto *displayMenu = viewMenu->addMenu("Display");
    auto *displayButton = new QToolButton(displayToolbar);
    displayButton->setObjectName("displaySettings");
    displayButton->setMenu(displayMenu);
    displayButton->setPopupMode(QToolButton::MenuButtonPopup);
    displayButton->setAccessibleName("Display and HDR reference white");
    displayToolbar->addWidget(displayButton);
    auto *displayMode = displayMenu->addAction("Switch to SDR");
    displayMode->setObjectName("displayMode");
    displayMode->setShortcut(QKeySequence("Ctrl+Shift+H"));
    displayMode->setToolTip("Compare HDR and SDR preview. This does not change your photograph or exports.");
    auto *displayOptions = new QDialog(this);
    displayOptions->setWindowTitle(tr("Display Settings"));
#ifdef Q_OS_MACOS
    install_mac_dialog_header(*displayOptions);
    displayOptions->setMinimumWidth(550);
#endif
    auto *openDisplayOptions = displayMenu->addAction(tr("Display settings…"));
    connect(openDisplayOptions, &QAction::triggered, displayOptions, [this, displayOptions] {
        viewport_->refreshDisplay();
        displayOptions->show();
        displayOptions->raise();
        displayOptions->activateWindow();
    });
    connect(displayButton, &QToolButton::clicked, openDisplayOptions, &QAction::trigger);
    auto *displayForm = new QFormLayout(displayOptions);
    auto *modeButton = new QToolButton(displayOptions);
    modeButton->setDefaultAction(displayMode);
    displayForm->addRow(tr("Preview"), modeButton);
    white_mode_ = new QComboBox(displayOptions);
    white_mode_->setObjectName("previewWhiteMode");
    white_mode_->addItems({"Match HDR export white", "System SDR white", "Custom photo white"});
    white_mode_->setToolTip("System white is read from system settings. Match export uses the same "
                            "reference white as the HDR export; Custom changes only the photo preview.");
    displayForm->addRow("Photo white", white_mode_);
    white_nits_ = new QDoubleSpinBox(displayOptions);
    white_nits_->setObjectName("previewWhiteNits");
    white_nits_->setRange(80, 500);
    white_nits_->setDecimals(0);
    white_nits_->setSuffix(" nits");
    white_nits_->setValue(203);
    white_nits_->setKeyboardTracking(false);
    white_nits_->setToolTip("Reference white, not peak brightness. In Match HDR export mode, changing this "
                            "value updates both preview and HDR export white.");
    displayForm->addRow("Reference level", white_nits_);
    output_rolloff_ = new QCheckBox("Roll off output highlights", displayOptions);
    output_rolloff_->setObjectName("outputRolloff");
    output_rolloff_->setToolTip(
        "Auto Estimate enables this when you apply exposure. Applies to the preview and rendered exports.");
    displayForm->addRow(QString(), output_rolloff_);
    output_peak_ = new QDoubleSpinBox(displayOptions);
    output_peak_->setRange(80, 10000);
    output_peak_->setDecimals(0);
    output_peak_->setValue(1000);
    output_peak_->setKeyboardTracking(false);
    output_peak_->setSuffix(" nits");
    output_peak_->setObjectName("outputPeakNits");
    output_peak_->setToolTip("PQ export ceiling. HDR preview also respects the monitor's reported peak.");
    displayForm->addRow("HDR export peak", output_peak_);
    connect(output_rolloff_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (syncing_)
            return;
        auto next = edits_;
        next.output_rolloff = enabled;
        changeEdits(next, "Output highlight roll-off");
    });
    connect(output_peak_, &QDoubleSpinBox::valueChanged, this, [this](double nits) {
        if (syncing_ || !output_rolloff_->isChecked())
            return;
        auto next = edits_;
        next.output_peak_nits = float(nits);
        changeEdits(next, "HDR export peak");
    });
    connect(white_mode_, &QComboBox::currentIndexChanged, this,
            [this](int index) { viewport_->setWhiteMode(Viewport::WhiteMode(index)); });
    connect(white_nits_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (viewport_->whiteMode() == Viewport::WhiteMode::Export) {
            exports_.formats.at(exports_.format).reference_white = float(value);
            viewport_->setExportWhite(float(value));
        } else if (viewport_->whiteMode() == Viewport::WhiteMode::Custom)
            viewport_->setCustomWhite(float(value));
    });
    display_label_ = new QLabel(viewport_->displayStatus(), displayOptions);
    display_label_->setObjectName("displayStatus");
    display_label_->setWordWrap(true);
    displayForm->addRow(display_label_);
#ifdef Q_OS_MACOS
    preset_session_ = std::make_shared<PresetSession>();
    auto *presets = new QWidget(displayOptions);
    auto *presetsLayout = new QVBoxLayout(presets);
    presetsLayout->setContentsMargins(0, 0, 0, 0);
    presetsLayout->setSizeConstraint(QLayout::SetMinimumSize);
    // Keep the controls in one place as descriptions change length. A nested
    // form layout can otherwise shrink a word-wrapped label below its text.
    class PresetText final : public QLabel {
      public:
        using QLabel::QLabel;
        void updateHeight() {
            if (width() >= 220)
                setMinimumHeight(heightForWidth(width()));
        }
        void resizeEvent(QResizeEvent *event) override {
            QLabel::resizeEvent(event);
            updateHeight();
        }
    };
    auto *presetLabel = new PresetText(presets);
    presetLabel->setObjectName("macReferencePreset");
    presetLabel->setTextFormat(Qt::PlainText);
    presetLabel->setWordWrap(true);
    presetsLayout->addWidget(presetLabel);
    auto *compare = new QWidget(presets);
    auto *compareLayout = new QVBoxLayout(compare);
    compareLayout->setContentsMargins(0, 0, 0, 0);
    auto *presetChoice = new QComboBox(compare);
    presetChoice->setObjectName("macReferencePresetChoice");
    presetChoice->setAccessibleName(tr("Compare reference presets"));
    presetChoice->setPlaceholderText(tr("Compare reference presets"));
    auto *compareRow = new QHBoxLayout;
    auto *preferred = new QCheckBox(tr("Preferred"), compare);
    preferred->setObjectName("macPreferredPresets");
    preferred->setToolTip(tr("Show this display’s preferred presets. Uncheck to view all presets."));
    preferred->setChecked(true);
    compareRow->addWidget(preferred);
    presetChoice->setMinimumContentsLength(24);
    presetChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    compareRow->addWidget(presetChoice, 1);
    auto *applyPreset = new QPushButton(tr("Change preset"), presets);
    applyPreset->setObjectName("macApplyReferencePreset");
    applyPreset->setAutoDefault(false);
    applyPreset->setEnabled(false);
    compareLayout->addLayout(compareRow);
    auto *presetDetails = new PresetText(presets);
    presetDetails->setObjectName("macReferencePresetDetails");
    presetDetails->setTextFormat(Qt::PlainText);
    presetDetails->setWordWrap(true);
    presetDetails->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    presetsLayout->addWidget(compare);
    auto *presetNote = new PresetText(presets);
    presetNote->setObjectName("macPresetNotice");
    presetNote->setTextFormat(Qt::PlainText);
    presetNote->setWordWrap(true);
    auto *openDisplays = displayMenu->addAction(tr("Open macOS Displays…"));
    auto *presetsButton = new QToolButton(presets);
    presetsButton->setDefaultAction(openDisplays);
    auto *presetActions = new QHBoxLayout;
    auto *editList = new QPushButton(tr("Edit list…"), presets);
    editList->setObjectName("macEditPreferred");
    editList->setAccessibleName(tr("Edit preferred presets"));
    editList->setToolTip(tr("Choose preferred presets and the default selection for this display."));
    editList->setAutoDefault(false);
    presetActions->addWidget(applyPreset);
    presetActions->addWidget(editList);
    presetActions->addWidget(presetsButton);
    presetActions->addStretch();
    presetsLayout->addLayout(presetActions);
    presetsLayout->addWidget(presetNote);
    auto *divider = new QFrame(presets);
    divider->setFrameShape(QFrame::HLine);
    presetsLayout->addWidget(divider);
    presetsLayout->addWidget(presetDetails);
    displayForm->addRow(tr("Reference preset"), presets);
    connect(openDisplays, &QAction::triggered, displayOptions, [displayOptions] {
        if (!QDesktopServices::openUrl(QUrl("x-apple.systempreferences:com.apple.Displays-Settings.extension")))
            QMessageBox::information(displayOptions, tr("Display Settings"),
                                     tr("Open System Settings → Displays and choose a preset for the editor's screen."));
    });
    // Filtered row numbers do not match CoreDisplay slots or the unfiltered list.
    const auto selectedPreset = [presetChoice](const DisplayInfo &display) {
        return presetChoice->currentIndex() < 0 ? nullptr : display.presetAtSlot(presetChoice->currentData().toInt());
    };
    const auto updatePresetDetails = [this, presetChoice, presetDetails, presetNote, applyPreset,
                                      selectedPreset, preferred, divider, editList] {
        const auto &display = viewport_->displayInfo();
        const bool switching = preset_change_.isRunning();
        const auto *active = display.activePreset();
        presetChoice->setEnabled(!switching);
        preferred->setEnabled(!switching);
        editList->setEnabled(!switching && !display.display_uuid.isEmpty() && !display.reference_presets.isEmpty());
        applyPreset->setText(switching ? tr("Changing…") : tr("Change preset"));
        bool canApply = false;
        QString note = tr("Use macOS Displays to change the preset on this screen.");
        QString text;
        if (const auto *selected = selectedPreset(display)) {
            const auto &preset = *selected;
            if (display.preset_switching && active && !preset.uid.isEmpty()) {
                const bool same = preset.uid == active->uid;
                canApply = !switching && !same;
                applyPreset->setToolTip(same ? tr("This preset is already active.")
                                             : tr("Change %1 to %2 for all apps.").arg(display.name, preset.name));
                note = tr("Affects all apps. You can restore previous settings on quit.");
            } else {
                applyPreset->setToolTip(tr("Direct switching is unavailable on this screen."));
            }
            QStringList targets;
            if (preset.fixed_white_nits > 0.)
                targets << tr("%L1 nits fixed SDR white").arg(preset.fixed_white_nits);
            else if (preset.adjustable_white)
                targets << tr("Adjustable SDR white");
            if (preset.hdr_peak_nits > 0.)
                targets << tr("%L1 nits HDR peak").arg(preset.hdr_peak_nits);
            if (preset.ambient_lux > 0.)
                targets << tr("%L1 lux room light").arg(preset.ambient_lux);
            QStringList lines;
            if (!targets.isEmpty())
                lines << targets.join(tr(" · "));
            // The full OS description stays accessible even for the short guide.
            presetDetails->setToolTip(preset.description);
            if (preset.custom && !preset.description.isEmpty())
                lines << preset.description;
            else if (preset.name == "HDR Photography (P3-D65)")
                lines << tr("Review HDR stills in P3 with a D65 white point.");
            else if (preset.name == "Photography (P3-D65)")
                lines << tr("Review SDR stills in P3 with a D65 white point.");
            else if (preset.name == "HDR Video (P3-ST 2084)")
                lines << tr("Review HDR10 video in P3 or compare HDR photos with a dimmer SDR white.");
            else if (!preset.description.isEmpty())
                lines << preset.description;
            if (preset.fixed_white_nits > 0. && preset.hdr_peak_nits > 0.)
                lines << tr("Choose Photo white → System SDR white to preview at this level.");
            text = lines.join('\n');
        }
        applyPreset->setEnabled(canApply);
        if (presetNote->text() != note) {
            presetNote->setText(note);
            presetNote->updateHeight();
        }
        divider->setVisible(!text.isEmpty());
        if (presetDetails->text() != text) {
            presetDetails->setText(text);
            presetDetails->updateHeight();
        }
        presetDetails->setVisible(!text.isEmpty());
    };
    connect(presetChoice, &QComboBox::currentIndexChanged, displayOptions, updatePresetDetails);
    connect(applyPreset, &QPushButton::clicked, displayOptions, [this, displayOptions, selectedPreset, updatePresetDetails] {
        const auto display = viewport_->displayInfo();
        const auto *choice = selectedPreset(display);
        if (closing_ || preset_change_.isRunning() || !display.preset_switching || !choice)
            return;
        const auto screen = query_display(std::uintptr_t(viewport_->winId()));
        if (screen.display_uuid != display.display_uuid || screen.display_id != display.display_id) {
            viewport_->refreshDisplay();
            QMessageBox::information(displayOptions, tr("Display Settings"),
                                     tr("The editor moved to another screen. Check the preset and try again."));
            return;
        }
        const auto target = *choice;
        preset_change_.setFuture(QtConcurrent::run([session = preset_session_, display, target] {
            return session->apply(display, target);
        }));
        updatePresetDetails();
    });
    connect(&preset_change_, &QFutureWatcher<QString>::finished, displayOptions,
            [this, displayOptions, updatePresetDetails] {
        viewport_->refreshDisplay();
        // Headroom and the SDR white estimate can settle after the preset index.
        QTimer::singleShot(350, viewport_, &Viewport::refreshDisplay);
        QTimer::singleShot(1100, viewport_, &Viewport::refreshDisplay);
        updatePresetDetails();
        const auto error = preset_change_.result();
        if (!closing_ && !error.isEmpty())
            QMessageBox::warning(displayOptions, tr("Display Settings"), error);
    });
    const auto populatePresets = [this, presetChoice, preferred, updatePresetDetails](bool preserve) {
        const auto &display = viewport_->displayInfo();
        const auto list = preferred_presets(display);
        const bool filtered = preferred->isChecked() && !list.choices.isEmpty();
        int selected = filtered ? list.defaultSlot : display.active_preset_slot;
        if (preserve && presetChoice->currentIndex() >= 0)
            selected = presetChoice->currentData().toInt();
        const QSignalBlocker blocker(presetChoice);
        presetChoice->clear();
        preferred->setVisible(!list.choices.isEmpty());
        const auto append = [presetChoice](const ReferencePreset &p) {
            presetChoice->addItem(p.name, p.slot);
            presetChoice->setItemData(presetChoice->count() - 1, p.name, Qt::ToolTipRole);
        };
        if (filtered) {
            for (int slot : list.choices)
                if (const auto *p = display.presetAtSlot(slot))
                    append(*p);
        } else {
            for (const auto &p : display.reference_presets)
                append(p);
        }
        const int index = presetChoice->findData(selected);
        presetChoice->setCurrentIndex(index < 0 && presetChoice->count() ? 0 : index);
        updatePresetDetails();
    };
    connect(preferred, &QCheckBox::toggled, displayOptions,
            [populatePresets](bool checked) { populatePresets(!checked); });
    connect(editList, &QPushButton::clicked, displayOptions, [this, displayOptions, preferred, populatePresets] {
        if (edit_preferred_presets(displayOptions, viewport_->displayInfo())) {
            const QSignalBlocker blocker(preferred);
            preferred->setChecked(true);
            populatePresets(false);
        }
    });
    connect(openDisplayOptions, &QAction::triggered, displayOptions, [this, preferred, populatePresets] {
        if (preferred->isChecked() && preferred_presets(viewport_->displayInfo()).customized)
            populatePresets(false);
    });
    auto updatePresets = [this, displayForm, presets, presetLabel, compare, openDisplays, populatePresets,
                                updatePresetDetails, catalog = QList<ReferencePreset>{}, screen = QString{}]() mutable {
        const auto &display = viewport_->displayInfo();
        openDisplays->setVisible(display.preset_help);
        if (display.preset_help) {
            const auto *active = display.activePreset();
            const auto name = active ? active->name : tr("Current preset unavailable");
            const auto text = tr("%1 · %2").arg(display.name, name);
            if (presetLabel->text() != text) {
                presetLabel->setText(text);
                presetLabel->updateHeight();
            }
        }
        if (screen != display.display_uuid || catalog != display.reference_presets) {
            catalog = display.reference_presets;
            screen = display.display_uuid;
            compare->setVisible(!catalog.isEmpty());
            populatePresets(false);
        } else {
            updatePresetDetails();
        }
        if (displayForm->isRowVisible(presets) != display.preset_help)
            displayForm->setRowVisible(presets, display.preset_help);
    };
    compare->hide();
    updatePresets();
    connect(viewport_, &Viewport::displayChanged, displayOptions, std::move(updatePresets));
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive)
            viewport_->refreshDisplay();
    });
#endif
#ifdef Q_OS_WIN
    sdr_session_ = std::make_unique<SdrSession>();
    displayMenu->addSeparator();
    auto *sdrAction = displayMenu->addAction(tr("Windows SDR content brightness…"));
    sdrAction->setObjectName("systemSdrBrightness");
    auto *sdrButton = new QPushButton(sdrAction->text(), displayOptions);
    sdrButton->setAutoDefault(false);
    displayForm->addRow(sdrButton);
    connect(sdrButton, &QPushButton::clicked, sdrAction, &QAction::trigger);
    connect(sdrAction, &QAction::triggered, this, [this] {
        sdr_session_->showSettings(this);
        viewport_->refreshDisplay();
    });
    connect(viewport_, &Viewport::displayChanged, this, [this] { sdr_session_->checkChanges(); });
#endif
    auto *closeDisplay = new QDialogButtonBox(QDialogButtonBox::Close, displayOptions);
    closeDisplay->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(closeDisplay, &QDialogButtonBox::rejected, displayOptions, &QDialog::close);
    displayForm->addRow(closeDisplay);
    const auto updateDisplay = [this, displayMode, displayButton] {
        const QSignalBlocker modeBlock(white_mode_), valueBlock(white_nits_);
        const auto mode = viewport_->whiteMode();
        if (white_mode_->currentIndex() != int(mode))
            white_mode_->setCurrentIndex(int(mode));
        const bool systemWhite = mode == Viewport::WhiteMode::System;
        white_nits_->setEnabled(!systemWhite);
        const int minimum = systemWhite ? 0 : 80;
        const int maximum = systemWhite ? 10000 : 500;
        if (white_nits_->minimum() != minimum || white_nits_->maximum() != maximum) {
            white_nits_->setRange(minimum, maximum);
            white_nits_->setSpecialValueText(systemWhite ? tr("Unknown") : QString());
        }
        const double nits = mode == Viewport::WhiteMode::Export   ? viewport_->exportWhite()
                            : mode == Viewport::WhiteMode::Custom ? viewport_->customWhite()
                                                                  : viewport_->displayInfo().white_nits;
        // Rewriting the same value on every display poll discards uncommitted typing.
        if (white_nits_->value() != qRound(nits))
            white_nits_->setValue(nits);
        displayMode->setText(viewport_->hdrEnabled() ? "Switch to SDR" : "Switch to HDR");
        displayButton->setText(viewport_->hdrActive()
                                   ? QString("HDR · %1 nits").arg(qRound(viewport_->photoWhiteNits()))
                                   : QString("SDR"));
#ifdef Q_OS_MACOS
        if (viewport_->hdrActive() && !viewport_->displayInfo().white_known)
            displayButton->setText(tr("HDR · Relative white"));
#endif
        displayButton->setToolTip(viewport_->displayDetails());
        display_label_->setText(viewport_->displayStatus());
        display_label_->setToolTip(viewport_->displayDetails());
        const bool native = viewport_->gpuActive();
        if (native != native_available_) {
            native_available_ = native;
            if (ready_)
                requestPreview();
        }
    };
    connect(viewport_, &Viewport::displayChanged, this, updateDisplay);
    updateDisplay();
    connect(displayMode, &QAction::triggered, this, [this, updateDisplay] {
        viewport_->setHdrEnabled(!viewport_->hdrEnabled());
        updateDisplay();
    });
    displayToolbar->addSeparator();
    auto *curveAction = displayToolbar->addAction("Curves…");
    curveAction->setObjectName("curvesAction");
    curveAction->setIcon(toolIcon(WorkspaceTool::Curve));
    connect(curveAction, &QAction::triggered, this, &MainWindow::showCurves);
    auto *scopesAction = viewMenu->addAction("Histogram and scopes…");
    scopesAction->setObjectName("scopesAction");
    connect(scopesAction, &QAction::triggered, this, &MainWindow::showScopes);
    crop_action_ = displayToolbar->addAction("Crop");
    crop_action_->setObjectName("cropAction");
    crop_action_->setIcon(toolIcon(WorkspaceTool::Crop));
    crop_action_->setCheckable(true);
    crop_action_->setShortcut(QKeySequence("C"));
    crop_action_->setToolTip("Drag crop borders on the full photo. Enter applies; Esc cancels.");
    auto *gridMenu = viewMenu->addMenu("Composition grid");
    grid_action_ = gridMenu->addAction("Show grid");
    grid_action_->setObjectName("showGrid");
    grid_action_->setIconText("Grid");
    grid_action_->setCheckable(true);
    grid_action_->setShortcut(QKeySequence("G"));
    grid_action_->setAutoRepeat(false);
    grid_action_->setToolTip("Toggle composition guides on the photo or current crop (G).");
    auto *gridPatterns = new QActionGroup(this);
    const int savedGrid = interactive_ ? QSettings().value("view/gridDivisions", 3).toInt() : 3;
    for (auto [divisions, label] : std::initializer_list<std::pair<int, QString>>{
             {3, "Rule of thirds (3 × 3)"}, {6, "Alignment (6 × 6)"}, {24, "Fine alignment (24 × 24)"}}) {
        auto *action = gridMenu->addAction(label);
        gridPatterns->addAction(action);
        action->setCheckable(true);
        action->setData(divisions);
        action->setChecked(divisions == savedGrid);
    }
    if (!gridPatterns->checkedAction())
        gridPatterns->actions().first()->setChecked(true);
    const int divisions = gridPatterns->checkedAction()->data().toInt();
    viewport_->setGridDivisions(false, interactive_ && QSettings().value("view/photoGrid", false).toBool() ? divisions : 0);
    viewport_->setGridDivisions(true, !interactive_ || QSettings().value("view/cropGrid", true).toBool() ? divisions : 0);
    grid_action_->setChecked(viewport_->gridDivisions(false) != 0);
    const auto applyGrid = [this, gridPatterns](bool on) {
        viewport_->setGridDivisions(crop_active_, on ? gridPatterns->checkedAction()->data().toInt() : 0);
        if (on)
            viewport_->setOverlaysVisible(true);
        if (interactive_)
            QSettings().setValue(crop_active_ ? "view/cropGrid" : "view/photoGrid", on);
    };
    connect(grid_action_, &QAction::triggered, this, applyGrid);
    connect(gridPatterns, &QActionGroup::triggered, this, [this, applyGrid](QAction *action) {
        const int divisions = action->data().toInt();
        if (viewport_->gridDivisions(!crop_active_))
            viewport_->setGridDivisions(!crop_active_, divisions);
        grid_action_->setChecked(true);
        applyGrid(true);
        if (interactive_)
            QSettings().setValue("view/gridDivisions", divisions);
    });
    auto *gridButton = new QToolButton(displayToolbar);
    gridButton->setObjectName("compositionGrid");
    gridButton->setDefaultAction(grid_action_);
    gridButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    gridButton->setMenu(gridMenu);
    gridButton->setPopupMode(QToolButton::MenuButtonPopup);
    displayToolbar->addWidget(gridButton);
    pixel_edit_action_ = displayToolbar->addAction("Pixel Edit");
    pixel_edit_action_->setObjectName("pixelEditMode");
    pixel_edit_action_->setIcon(toolIcon(WorkspaceTool::Pixel));
    pixel_edit_action_->setCheckable(true);
    pixel_edit_action_->setToolTip(
        "Click a pixel to edit its final linear RGB. Ctrl-click to zoom to 32×; wheel to 64×. Esc exits.");
    editMenu->addAction(pixel_edit_action_);
    connect(pixel_edit_action_, &QAction::toggled, this, [this](bool on) {
        cancelPhotoPick();
        if (on) {
            rectangle_action_->setChecked(false);
            viewport_->setFocus();
            status_->setText("Pixel Edit · Ctrl-click to magnify · Click to edit one pixel · Esc exits");
        }
        viewport_->setPixelMode(on);
    });
    connect(viewport_, &Viewport::pixelModeCancelled, this,
            [this] { pixel_edit_action_->setChecked(false); });
    connect(viewport_, &Viewport::pixelSelected, this, [this](QPoint at) {
        if (!pixel_edit_action_->isChecked() || !ready_ || pixel_dialog_ || exporting_)
            return;
        if (last_.request.edits != edits_) {
            status_->setText("Wait for the updated photo before picking a pixel.");
            return;
        }
        const Point position{at.x() + .5, at.y() + .5};
        ++pick_token_;
        if (last_.gpu_frame && !last_.gpu_frame->levels.empty() && last_.single_raw &&
            !last_.request.bypass && last_.request.source_token == source_token_) {
            const auto space = pixel_space(edits_, *last_.single_raw);
            // Reprojection of older edits can need an optical map. Keep that work on the worker.
            if (std::all_of(edits_.pixels.begin(), edits_.pixels.end(),
                            [&](const auto &pixel) { return pixel.space == space; })) {
                try {
                    showPixelEditor(hostPixelNeighborhood(*last_.gpu_frame, edits_, *last_.single_raw, position));
                } catch (const std::exception &error) {
                    showError(QString::fromUtf8(error.what()));
                }
                return;
            }
        }
        pending_photo_pick_ = PhotoPickRequest{position, 0, 0, pick_token_, PhotoPickTarget::Pixel};
        requestPreview();
    });
    connect(crop_action_, &QAction::triggered, this, [this](bool on) {
        if (on)
            beginCrop();
        else
            finishCrop(false);
    });
    addToolBarBreak();
    crop_toolbar_ = addToolBar("Crop controls");
    crop_toolbar_->setObjectName("cropToolbar");
    crop_toolbar_->setMovable(false);
    crop_toolbar_->addWidget(new QLabel(" Crop · Aspect ", this));
    crop_aspect_ = new QComboBox(this);
    crop_aspect_->setObjectName("cropAspect");
    crop_aspect_->addItem("Free", 0.);
    crop_aspect_->addItem("Original", -1.);
    crop_aspect_->addItem("1 : 1", 1.);
    crop_aspect_->addItem("3 : 2", 1.5);
    crop_aspect_->addItem("2 : 3", 2. / 3);
    crop_aspect_->addItem("4 : 3", 4. / 3);
    crop_aspect_->addItem("16 : 9", 16. / 9);
    crop_toolbar_->addWidget(crop_aspect_);
    auto *resetCrop = new QPushButton("Full frame", this);
    resetCrop->setObjectName("cropFullFrame");
    crop_toolbar_->addWidget(resetCrop);
    crop_apply_ = new QPushButton("Apply crop", this);
    crop_apply_->setObjectName("cropApply");
    crop_toolbar_->addWidget(crop_apply_);
    auto *cancelCrop = new QPushButton("Cancel", this);
    cancelCrop->setObjectName("cropCancel");
    crop_toolbar_->addWidget(cancelCrop);
    crop_toolbar_->addWidget(
        new QLabel("  Drag edges / corners · Drag inside to move · Middle-drag pans · Enter / Esc", this));
    connect(crop_apply_, &QPushButton::clicked, this, [this] { finishCrop(true); });
    connect(cancelCrop, &QPushButton::clicked, this, [this] { finishCrop(false); });
    connect(resetCrop, &QPushButton::clicked, this, [this] {
        if (!viewport_->cropping())
            return;
        crop_aspect_->setCurrentIndex(0);
        viewport_->setCropRectangle({0, 0, 1, 1});
    });
    connect(crop_aspect_, &QComboBox::currentIndexChanged, this, [this] {
        if (!viewport_->cropping())
            return;
        const auto size = viewport_->imageSize();
        auto ratio = crop_aspect_->currentData().toDouble();
        viewport_->setCropAspect(ratio < 0 ? double(size.width) / size.height : ratio);
    });
    connect(viewport_, &Viewport::cropAccepted, this, [this] { finishCrop(true); });
    connect(viewport_, &Viewport::cropCancelled, this, [this] { finishCrop(false); });
    crop_toolbar_->hide();
#ifdef Q_OS_MACOS
    install_mac_window_header(*this, *toolbar, *displayToolbar);
#endif

    auto *splitter = new QSplitter(this);
    setCentralWidget(splitter);
    auto *filePanel = new QWidget(this);
    auto *left = new QVBoxLayout(filePanel);
    filePanel->setObjectName("photoBrowser");
    left->setContentsMargins(10, 10, 10, 8);
    browser_tabs_ = new QTabWidget(filePanel);
    browser_tabs_->setObjectName("browserTabs");
    left->addWidget(browser_tabs_);
    files_ = new QListWidget(this);
    files_->setObjectName("files");
    files_->setTextElideMode(Qt::ElideMiddle);
    files_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    files_->setMinimumWidth(145);
    browser_tabs_->addTab(files_, tr("Files"));
    layer_panel_ = new LayerPanel(browser_tabs_);
    browser_tabs_->addTab(layer_panel_, tr("Layers"));
    connect(layer_panel_, &LayerPanel::selected, this, &MainWindow::selectLayer);
    connect(layer_panel_, &LayerPanel::changed, this,
            [this](const std::vector<EditLayer> &layers, int selected, const QString &label) {
                auto next = edits_;
                next.layers = layers;
                changeEdits(next, label);
                if (edits_.layers == layers)
                    selectLayer(selected);
            });
    files_->setToolTip("Select a photograph to open it. Use the arrow keys to navigate.");
    splitter->addWidget(filePanel);
    splitter->addWidget(viewport_);
    auto *inspector = new QWidget(this);
    inspector_ = inspector;
    inspector->setObjectName("inspector");
    inspector->setMinimumWidth(330);
    inspector->setMaximumWidth(420);
    auto *panel = new QVBoxLayout(inspector);
    panel->setContentsMargins(14, 14, 14, 14);
    auto *histogramBox = new QWidget(inspector);
    histogramBox->setObjectName("persistentHistogram");
    auto *histogramLayout = new QVBoxLayout(histogramBox);
    histogramLayout->setContentsMargins(6, 4, 6, 4);
    auto *histogramRow = new QHBoxLayout;
    histogram_toggle_ = new QToolButton(histogramBox);
    histogram_toggle_->setObjectName("toggleHistogram");
    histogram_toggle_->setText(tr("Histogram"));
    histogram_toggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    histogram_toggle_->setToolTip(tr("Show or hide the histogram"));
    histogram_toggle_->setAutoRaise(true);
    histogram_toggle_->setCheckable(true);
    histogramRow->addWidget(histogram_toggle_);
    histogram_domain_ = new QComboBox(histogramBox);
    histogram_domain_->setObjectName("histogramDomain");
    addScopeDomains(histogram_domain_);
    histogramRow->addWidget(histogram_domain_);
    histogramRow->addStretch();
    auto *expandScopes = new QPushButton("Expand…", histogramBox);
    expandScopes->setObjectName("expandHistogram");
    histogramRow->addWidget(expandScopes);
    histogramLayout->addLayout(histogramRow);
    histogram_ = new ScopePlot(histogramBox, viewport_);
    histogram_->setObjectName("liveHistogram");
    histogram_->setCompact(true);
    histogram_->setFixedHeight(120);
    histogramLayout->addWidget(histogram_);
    panel->addWidget(histogramBox);
    connect(histogram_toggle_, &QToolButton::toggled, this, [this](bool visible) {
        histogram_toggle_->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
        histogram_->setVisible(visible);
        histogram_domain_->setVisible(visible);
    });
    histogram_toggle_->setChecked(true);
    if (interactive_) {
        const QSettings settings;
        auto_histogram_ = settings.value("view/fitHistogram", false).toBool();
        histogram_toggle_->setChecked(settings.value("view/inspectorHistogram", true).toBool());
    }
    connect(histogram_domain_, &QComboBox::currentIndexChanged, this, [this](int index) {
        const auto domain = ScopeDomain(index);
        histogram_->setMode(0, domain);
        if (scope_dialog_)
            scope_dialog_->setDomain(domain);
        if (interactive_)
            QSettings().setValue("view/histogramDomain", index);
    });
    if (interactive_)
        histogram_domain_->setCurrentIndex(std::clamp(QSettings().value("view/histogramDomain", 0).toInt(),
                                                      0, histogram_domain_->count() - 1));
    connect(expandScopes, &QPushButton::clicked, this, &MainWindow::showScopes);
    auto *rawBox = new QGroupBox("RAW reconstruction", this);
    raw_box_ = rawBox;
    auto *rawForm = new QFormLayout(rawBox);
    algorithm_ = algorithms(this, "algorithm", false);
    auto *algorithmRow = new QWidget(rawBox);
    auto *algorithmLayout = new QHBoxLayout(algorithmRow);
    algorithmLayout->setContentsMargins(0, 0, 0, 0);
    algorithmLayout->setSpacing(6);
    algorithmLayout->addWidget(algorithm_, 1);
    auto *rawChoiceButton = new QToolButton(algorithmRow);
    rawChoiceButton->setObjectName("rawChoiceHelpButton");
    rawChoiceButton->setText("?");
    rawChoiceButton->setAccessibleName("Help me choose a RAW algorithm");
    rawChoiceButton->setToolTip("Help me choose — RAW algorithms and highlights");
    rawChoiceButton->setFixedWidth(28);
    algorithmLayout->addWidget(rawChoiceButton);
    auto *rawChoiceDialog = createRawChoiceHelp(this);
    connect(rawChoiceButton, &QToolButton::clicked, this, [rawChoiceDialog] {
        rawChoiceDialog->show();
        rawChoiceDialog->raise();
        rawChoiceDialog->activateWindow();
    });
    rawForm->addRow("Global algorithm", algorithmRow);
    highlights_ = new QComboBox(this);
    highlights_->setObjectName("highlights");
    highlights_->addItems({"Preserve / no recovery", "Inpaint highlights", "White ceiling"});
    rawForm->addRow("Highlights", highlights_);
    raw_detail_ = new QPushButton("RAW detail…");
    raw_detail_->setToolTip("Demosaicing refinement and dual demosaicing");
    raw_detail_->setObjectName("rawDetailSettings");
    auto *estimateRow = new QHBoxLayout;
    estimateRow->addWidget(raw_detail_, 1);
    auto_estimate_ = new QPushButton("Auto Estimate…");
    auto_estimate_->setObjectName("autoEstimate");
    auto_estimate_->setToolTip("Compare reconstruction and noise recipes on this single Bayer RAW.");
    estimateRow->addWidget(auto_estimate_);
    rawForm->addRow(estimateRow);
    connect(auto_estimate_, &QPushButton::clicked, this, [this] {
        if (!ready_ || !last_.single_raw || busy() || crop_active_ || exporting_)
            return;
        const auto token = source_token_;
        const auto initial = edits_;
        EstimateDialog dialog(last_.single_raw, initial, viewport_->hdrEnabled(),
                              viewport_->hdrReferenceWhiteNits() > 0 ? viewport_->displayInfo().peak_nits / viewport_->hdrReferenceWhiteNits() : 0.f, this);
        if (dialog.exec() == QDialog::Accepted && token == source_token_ && edits_ == initial &&
            dialog.recommendation())
            changeEdits(dialog.recommendation()->edits, "Auto Estimate");
    });
    connect(raw_detail_, &QPushButton::clicked, this, [this] {
        auto next = edits_;
        if (editRawDetail(next.raw_detail, this, bracket_sources_.isEmpty() ? &next.dual : nullptr))
            changeEdits(next, "RAW detail settings");
    });
    panel->addWidget(rawBox);
    auto *localBox = new QGroupBox("Local reconstruction", this);
    auto *local = new QVBoxLayout(localBox);
    raw_masks_enabled_ = new QCheckBox("Enable RAW refinement", this);
    raw_masks_enabled_->setObjectName("rawMasksEnabled");
    local->addWidget(raw_masks_enabled_);
    connect(raw_masks_enabled_, &QCheckBox::toggled, this, [this](bool on) {
        if (syncing_)
            return;
        auto e = edits_;
        e.local_enabled = on;
        changeEdits(e, "Enable RAW refinement");
    });
    auto *hint = new QLabel("Rectangle or polygon: choose a different demosaicer within a region. Color "
                            "adjustment masks have their own list.",
                            this);
    hint->setToolTip("Click a region to select it. Drag inside to move, or drag its handles to resize. "
                     "Middle-drag pans. Esc cancels a drag.");
    hint->setWordWrap(true);
    local->addWidget(hint);
    regions_ = new QListWidget(this);
    local->addWidget(new QLabel("Regions · checkbox shows the overlay", this));
    regions_->setObjectName("regions");
    regions_->setFixedHeight(3 * (regions_->fontMetrics().height() + 4) + 2 * regions_->frameWidth());
    regions_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    regions_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    local->addWidget(regions_);
    auto *localForm = new QFormLayout();
    region_algorithm_ = algorithms(this, "regionAlgorithm");
    region_algorithm_->setCurrentIndex(2);
    region_mode_ = new QComboBox(this);
    region_mode_->setObjectName("regionMode");
    region_mode_->addItem("Full RGB", "rgb");
    region_mode_->addItem("Chroma only", "chroma");
    region_mode_->addItem("Chroma cleanup", "cleanup");
    region_mode_->setToolTip("Full RGB blends detail and color. Chroma only keeps luminance detail. Cleanup "
                             "smooths color artifacts without switching demosaicers.");
    chroma_scale_ = spin(this, "chromaScale", .5, 32, .1, " px", 1);
    chroma_scale_->setToolTip("Larger values suppress broader color patterns; real fine color detail can "
                              "also soften. Luminance stays unchanged.");
    strength_ = spin(this, "strength", 0, 100, 1, " %");
    feather_ = spin(this, "feather", 0, 1000, 1, " px");
    region_enabled_ = new QCheckBox("Enabled", this);
    region_enabled_->setObjectName("regionEnabled");
    localForm->addRow("Operation", region_mode_);
    localForm->addRow("Alternative", region_algorithm_);
    localForm->addRow("Chroma scale", chroma_scale_);
    localForm->addRow("Strength", strength_);
    localForm->addRow("Feather inward", feather_);
    localForm->addRow(region_enabled_);
    auto *rawHelp = new QPushButton("?", this);
    rawHelp->setObjectName("rawRefinementHelp");
    rawHelp->setMaximumWidth(32);
    localForm->addRow("Reconstruction help", rawHelp);
    connect(rawHelp, &QPushButton::clicked, this, [this] {
        auto *help = new ControlHelp(
            "RAW refinement",
            "Try Chroma only when the detail looks right but the color is wrong. Try Chroma cleanup for "
            "colored speckles or moiré; start with 2 px and increase Strength gradually. Toggle Enabled to "
            "compare the selected region.",
            "Full RGB replaces both luminance and color with the alternative, so edges may shift or soften. "
            "Chroma only replaces linear Rec.2020 color differences and preserves current luminance, "
            "including HDR values. Cleanup uses luminance-guided smoothing of color differences: larger "
            "Chroma scale treats broader patterns and can remove real fine color. These operations happen "
            "before global/local tone edits. Every demosaicer uses the full original mosaic and the same "
            "preprocessing, lens corrections and border treatment. Hover an algorithm for its tradeoff. RAW "
            "refinement masks remain separate from normal adjustment sets.",
            this);
        help->setAttribute(Qt::WA_DeleteOnClose);
        help->show();
    });
    local->addLayout(localForm);
    region_bounds_ = new QLabel("No region selected", this);
    region_bounds_->setObjectName("regionBounds");
    local->addWidget(region_bounds_);
    delete_region_ = new QPushButton("Delete region", this);
    delete_region_->setObjectName("deleteRegion");
    local->addWidget(delete_region_);
    outlines_ = new QCheckBox("Show this region's overlay", this);
    outlines_->setObjectName("regionOverlay");
    outlines_->setToolTip("Hide the selected region's outline and handles while keeping its RAW refinement "
                          "active. Ctrl+H controls all overlays.");
    outlines_->setChecked(true);
    local->addWidget(outlines_);
    masks_panel_ = new MaskPanel(this, viewport_);
    mask_strength_action_ = viewMenu->addAction(tr("Show mask strength"));
    mask_strength_action_->setObjectName("toggleMaskStrength");
    mask_strength_action_->setShortcut(QKeySequence("M"));
    mask_strength_action_->setCheckable(true);
    mask_strength_action_->setEnabled(false);
    connect(mask_strength_action_, &QAction::triggered, masks_panel_, &MaskPanel::togglePreview);
    auto *layers = viewMenu->addAction(tr("Layers…"));
    layers->setObjectName("layersAction");
    layers->setShortcut(QKeySequence("Ctrl+Shift+L"));
    layers->setEnabled(false);
    connect(layers, &QAction::triggered, this, [this] { browser_tabs_->setCurrentWidget(layer_panel_); });
    connect(masks_panel_, &MaskPanel::editMasksRequested, this, [this] {
        mask_mode_->setCurrentIndex(0);
        adjustments_->showLocal();
        raise();
        activateWindow();
    });
    mask_tabs_ = new QTabWidget(this);
    mask_tabs_->setObjectName("maskWorkspace");
    mask_tabs_->addTab(masks_panel_, "Adjustments");
    mask_tabs_->addTab(localBox, "RAW refinement");
    adjustments_ = new AdjustmentPanel(mask_tabs_, this, interactive_);
    connect(mask_mode_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (picking_brightness_)
            cancelPhotoPick();
        mask_tabs_->setCurrentIndex(index);
        rectangle_action_->setChecked(false);
        viewport_->setMaskTool({});
        if (index == 1 && mask_kind_ != "rectangle" && mask_kind_ != "polygon") {
            mask_kind_ = "rectangle";
            rectangle_action_->setText("Rectangle");
        }
        syncMasks();
    });
    connect(mask_tabs_, &QTabWidget::currentChanged, mask_mode_, &QComboBox::setCurrentIndex);
    connect(adjustments_, &AdjustmentPanel::rawRefinementRequested, this, [this] {
        mask_mode_->setCurrentIndex(1);
    });
    connect(adjustments_, &AdjustmentPanel::maskSetRequested, this, [this](int id) {
        mask_mode_->setCurrentIndex(0);
        masks_panel_->editSet(id);
    });
    connect(masks_panel_, &MaskPanel::edited, this, &MainWindow::changeStage);
    connect(masks_panel_, &MaskPanel::repairRequested, this, &MainWindow::openSelection);
    connect(masks_panel_, &MaskPanel::overlayVisibilityChanged, this,
            [this](int group, int shape, bool shown) {
                bool exists = false;
                for (const auto &g : activeAdjustments().masks)
                    if (g.id == group) {
                        exists = !shape;
                        for (const auto &s : g.shapes)
                            if (s.id == shape)
                                exists = true;
                    }
                if (!exists)
                    return;
                activeOverlays().setMask(group, shape, shown);
                syncOverlayUi();
                syncMasks();
            });
    connect(masks_panel_, &MaskPanel::selectionChanged, this, [this] {
        if (picking_brightness_ && masks_panel_->group() != pick_group_)
            cancelPhotoPick();
        syncMasks();
    });
    connect(masks_panel_, &MaskPanel::toolRequested, this, [this](const QString &tool) {
        mask_mode_->setCurrentIndex(0);
        drawMask(tool);
    });
    connect(masks_panel_, &MaskPanel::undoRequested, undo_, &QUndoStack::undo);
    connect(masks_panel_, &MaskPanel::redoRequested, undo_, &QUndoStack::redo);
    connect(masks_panel_, &MaskPanel::scopeRequested, this, &MainWindow::requestPreview);
    connect(masks_panel_, &MaskPanel::brushSettingsChanged, this, [this] {
        if (rectangle_action_->isChecked() && mask_mode_->currentIndex() == 0 && mask_kind_ == "brush")
            viewport_->setMaskTool("brush", masks_panel_->brushRadius(), masks_panel_->brushSoftness());
    });
    connect(viewport_, &Viewport::maskCreated, this, [this](const MaskShape &shape) {
        if (mask_mode_->currentIndex() == 0)
            masks_panel_->addShape(shape);
        else
            addRawPolygon(shape);
    });
    connect(viewport_, &Viewport::maskSelected, this, [this](int group, int id) {
        if (group)
            masks_panel_->select(group, id);
        else {
            selected_region_ = id;
            syncControls();
        }
    });
    connect(viewport_, &Viewport::maskGeometryChanged, this, [this](int group, int id, const MaskShape &s) {
        if (group)
            masks_panel_->geometry(group, id, s);
        else
            addRawPolygon(s, id);
    });
    connect(viewport_, &Viewport::maskToolFinished, this, [this] { rectangle_action_->setChecked(false); });
    panel->addWidget(adjustments_, 1);
    auto *grouped = viewMenu->addAction(tr("Grouped inspector"));
    grouped->setObjectName("groupedInspector");
    grouped->setCheckable(true);
    connect(grouped, &QAction::toggled, this, [this, panel](bool on) {
        adjustments_->setGrouped(on, raw_box_);
#ifdef Q_OS_WIN
        const int horizontal = on ? 10 : 14;
        const int vertical = on ? 4 : 14;
        panel->setContentsMargins(horizontal, vertical, horizontal, vertical);
        panel->setSpacing(on ? 3 : -1);
#else
        const int margin = on ? 10 : 14;
        panel->setContentsMargins(margin, margin, margin, margin);
#endif
        if (auto_histogram_)
            histogram_toggle_->setChecked(!on || inspector_->height() >= 790);
        if (interactive_)
            QSettings().setValue("view/groupedInspector", on);
        syncControls();
    });
    auto *fitHistogram = viewMenu->addAction(tr("Fit histogram to window height"));
    fitHistogram->setObjectName("fitHistogram");
    fitHistogram->setCheckable(true);
    fitHistogram->setChecked(auto_histogram_);
    connect(fitHistogram, &QAction::toggled, this, [this](bool on) {
        auto_histogram_ = on;
        if (on)
            histogram_toggle_->setChecked(!adjustments_->grouped() || inspector_->height() >= 790);
        if (interactive_) {
            QSettings settings;
            settings.setValue("view/fitHistogram", on);
            if (on)
                settings.remove("view/inspectorHistogram");
            else
                settings.setValue("view/inspectorHistogram", histogram_toggle_->isChecked());
        }
    });
    connect(histogram_toggle_, &QToolButton::clicked, this, [this, fitHistogram](bool visible) {
        fitHistogram->setChecked(false);
        if (interactive_)
            QSettings().setValue("view/inspectorHistogram", visible);
    });
    connect(adjustments_, &AdjustmentPanel::edited, this, &MainWindow::changeStage);
    connect(adjustments_, &AdjustmentPanel::cropRequested, this, &MainWindow::beginCrop);
    connect(adjustments_, &AdjustmentPanel::undoRequested, undo_, &QUndoStack::undo);
    connect(adjustments_, &AdjustmentPanel::redoRequested, undo_, &QUndoStack::redo);
    connect(adjustments_, &AdjustmentPanel::curvesRequested, this, &MainWindow::showCurves);
    connect(adjustments_, &AdjustmentPanel::scopesRequested, this, &MainWindow::showScopes);
    connect(adjustments_, &AdjustmentPanel::whitePickerRequested, this, [this] {
        pixel_edit_action_->setChecked(false);
        cancelPhotoPick();
        if (!ready_ || geometry_active(edits_.geometry))
            return;
        rectangle_action_->setChecked(false);
        viewport_->setWhiteBalanceTool(true);
        status_->setText("Click a bright neutral patch; Esc cancels.");
    });
    export_button_ = new QPushButton("Export photograph…", this);
    export_button_->setObjectName("exportPhoto");
    panel->addWidget(export_button_);
    fileMenu->addSeparator();
    export_action_ = fileMenu->addAction("Export photograph…");
    export_action_->setShortcut(QKeySequence("Ctrl+E"));
    connect(export_action_, &QAction::triggered, export_button_, &QPushButton::click);
    connect(export_action_, &QAction::changed, this, [this] {
        export_button_->setEnabled(export_action_->isEnabled());
    });
    splitter->addWidget(inspector);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({215, 865, 360});
    status_ = new QLabel("Open a RAW photograph", this);
    status_->setObjectName("processingStatus");
    pixel_ = new QLabel(this);
    info_ = new QLabel("Linear Rec.2020", this);
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 0);
    progress_->setMaximumWidth(100);
    progress_->hide();
    statusBar()->addWidget(status_, 1);
    statusBar()->addWidget(pixel_, 1);
    auto *cancelButton = new QToolButton(this);
    cancelButton->setDefaultAction(cancel_action_);
    cancelButton->setVisible(cancel_action_->isEnabled());
    connect(cancel_action_, &QAction::enabledChanged, cancelButton, &QWidget::setVisible);
    statusBar()->addPermanentWidget(cancelButton);
    statusBar()->addPermanentWidget(progress_);
    statusBar()->addPermanentWidget(info_);

    connect(algorithm_, &QComboBox::currentIndexChanged, this, [this] {
        if (syncing_)
            return;
        auto e = edits_;
        e.algorithm = algorithm_->currentData().toString().toStdString();
        changeEdits(e, "Global algorithm");
    });
    connect(highlights_, &QComboBox::currentIndexChanged, this, [this] {
        if (syncing_)
            return;
        auto e = edits_;
        e.highlights = static_cast<HighlightMode>(highlights_->currentIndex());
        changeEdits(e, "Highlight mode");
    });
    connect(regions_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (syncing_)
            return;
        selected_region_ = row >= 0 && row < int(edits_.regions.size()) ? edits_.regions[row].id : 0;
        syncControls();
    });
    connect(regions_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (syncing_)
            return;
        const int id = item->data(Qt::UserRole).toInt();
        if (!id)
            return;
        overlays_.setRegion(id, item->checkState() == Qt::Checked);
        syncOverlayUi();
        syncMasks();
    });
    connect(region_algorithm_, &QComboBox::currentIndexChanged, this, [this] {
        if (!syncing_)
            updateRegion(
                [this](Region &r) {
                    r.algorithm = region_algorithm_->currentData().toString().toStdString();
                },
                "Region algorithm");
    });
    connect(region_mode_, &QComboBox::currentIndexChanged, this, [this] {
        if (!syncing_)
            updateRegion([this](Region &r) { r.mode = region_mode_->currentData().toString().toStdString(); },
                         "RAW operation");
    });
    connect(chroma_scale_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!syncing_)
            updateRegion([value](Region &r) { r.chroma_scale = float(value); }, "Chroma scale");
    });
    connect(strength_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!syncing_)
            updateRegion([value](Region &r) { r.strength = float(value / 100); }, "Region strength");
    });
    connect(feather_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!syncing_)
            updateRegion([value](Region &r) { r.feather = float(value); }, "Region feather");
    });
    connect(region_enabled_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!syncing_)
            updateRegion([enabled](Region &r) { r.enabled = enabled; }, "Enable region");
    });
    connect(delete_region_, &QPushButton::clicked, this, [this] {
        auto e = edits_;
        std::erase_if(e.regions, [this](const Region &r) { return r.id == selected_region_; });
        changeEdits(e, "Delete rectangle");
    });
    connect(outlines_, &QCheckBox::toggled, this, [this](bool shown) {
        if (syncing_ || !selected_region_)
            return;
        overlays_.setRegion(selected_region_, shown);
        syncOverlayUi();
        syncMasks();
    });
    connect(viewport_, &Viewport::viewChanged, this, [this] {
        zoom_control_->sync();
        if (!viewport_->directGpuActive())
            requestPreview();
    });
    connect(viewport_, &Viewport::whiteBalancePicked, this, &MainWindow::pickWhiteBalance);
    connect(masks_panel_, &MaskPanel::curvePickerRequested, this, &MainWindow::startCurvePick);
    connect(masks_panel_, &MaskPanel::curvePreviewRequested, this, &MainWindow::startCurvePreview);
    connect(masks_panel_, &MaskPanel::brightnessPickerRequested, this, [this](int group, bool active) {
        pixel_edit_action_->setChecked(false);
        cancelPhotoPick();
        masks_panel_->setBrightnessPicking(false);
        if (!active || !group)
            return;
        if (!ready_ || crop_active_ || bypass_action_->isChecked() || exporting_) {
            status_->setText("Finish cropping or exporting and turn off Bypass edits to pick brightness.");
            return;
        }
        pick_group_ = group;
        picking_brightness_ = true;
        masks_panel_->setBrightnessPicking(true);
        rectangle_action_->setChecked(false);
        viewport_->setPhotoPickTool(true);
        viewport_->setFocus();
        status_->setText("Click the brightness to keep in this mask · Esc cancels");
    });
    connect(viewport_, &Viewport::photoPickCancelled, this, [this] { cancelPhotoPick(); });
    connect(viewport_, &Viewport::photoPointPicked, this, [this](const QPointF &point) {
        if (!pick_dialog_ && !picking_brightness_)
            return;
        pending_photo_pick_ = PhotoPickRequest{{point.x(), point.y()}, pick_group_,
                                               pick_dialog_ ? pick_dialog_->channel() : 0, ++pick_token_,
                                               picking_brightness_ ? PhotoPickTarget::MaskBrightness
                                                                   : PhotoPickTarget::Curve};
        if (pick_dialog_)
            pick_dialog_->pickError("Sampling curve input…");
        requestPreview();
    });
    connect(viewport_, &Viewport::gpuPixelSampled, this, [this](QPoint position, const Rgb &rgb) {
        pixel_->setText(QString("%1, %2   RGB %3 / %4 / %5")
                            .arg(position.x()).arg(position.y())
                            .arg(rgb[0], 0, 'f', 3).arg(rgb[1], 0, 'f', 3).arg(rgb[2], 0, 'f', 3));
    });
    connect(viewport_, &Viewport::hovered, this, [this](const QPointF &position) {
        if (!ready_)
            return;
        if (viewport_->directGpuActive()) {
            viewport_->requestPixelValue(position);
            return;
        }
        const int x = int(
            std::floor((position.x() - last_.view.center_x) * last_.view.zoom + last_.view.width * .5));
        const int y = int(
            std::floor((position.y() - last_.view.center_y) * last_.view.zoom + last_.view.height * .5));
        if (x < 0 || y < 0 || x >= last_.linear_image.width() || y >= last_.linear_image.height()) {
            pixel_->clear();
            return;
        }
        const auto *rgb = reinterpret_cast<const float *>(last_.linear_image.constScanLine(y)) + x * 4;
        pixel_->setText(QString("%1, %2   Preview RGB %3 / %4 / %5")
                            .arg(int(position.x()))
                            .arg(int(position.y()))
                            .arg(rgb[0], 0, 'f', 3)
                            .arg(rgb[1], 0, 'f', 3)
                            .arg(rgb[2], 0, 'f', 3));
    });
    connect(files_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (!item)
            return;
        const auto path = item->data(Qt::UserRole).toString();
        // Finish the list's mouse/key event before rebuilding its items. Keep
        // only the most recently selected photo if navigation is rapid.
        QTimer::singleShot(0, this, [this, path] {
            const auto *current = files_->currentItem();
            if (!current || current->data(Qt::UserRole).toString() != path ||
                (path == source_ && bracket_sources_.isEmpty()))
                return;
            if (!openPath(path))
                populateFiles(browseFolder());
        });
    });
    connect(export_button_, &QPushButton::clicked, this, &MainWindow::exportDialog);
    connect(controller_, &Controller::completed, this, [this](const Result &result) {
        if (result.request.kind != Request::Kind::Preview) {
            exporting_ = false;
            status_->setText("Export verified: " + QFileInfo(result.request.destination).fileName());
            emit exportFinished(result.request.destination);
            requestPreview();
            syncControls();
            return;
        }
        if (result.request.source_token != source_token_)
            return;
        last_ = result;
        if (!ready_) {
            adapt_raw_controls(edits_, result.layout);
            populateAlgorithms(algorithm_, result.layout, false);
            if (result.layout == RawLayout::Linear)
                algorithm_->setItemText(0, QString::fromStdString(result.metadata.at("raw_source_type").get<std::string>()));
        }
        if (result.request.pixel_shift) {
            source_ = result.request.path;
            bracket_sources_ = result.request.sources;
            expected_hash_ = result.request.expected_hash;
            expected_hashes_ = result.request.expected_hashes;
        }
        histogram_->setData(result.scopes);
        if (interactive_ && !ready_) {
            const QString photoFolder = QFileInfo(source_).absolutePath();
            QSettings settings;
            settings.setValue("folders/lastPhoto", photoFolder);
            settings.setValue("folders/lastOpen", project_.isEmpty() ? photoFolder : QFileInfo(project_).absolutePath());
        }
        ready_ = true;
        viewport_->setOutputPeak(result.request.bypass ? 0.f : result.request.edits.effective_output_peak());
        if (result.gpu_frame)
            viewport_->setGpuFrame(result.gpu_frame);
        else
            viewport_->setFrame(result.image, result.view, result.storage_size.width,
                                result.storage_size.height, result.orientation, result.linear_image);
        if (crop_active_ && result.request.crop_preview && !viewport_->cropping()) {
            viewport_->beginCrop(crop_initial_);
            crop_apply_->setEnabled(true);
            crop_aspect_->setEnabled(true);
        }
        if (scope_dialog_)
            scope_dialog_->setData(result.scopes);
        if (curve_dialog_)
            curve_dialog_->setScopes(result.scopes);
        masks_panel_->setScopes(result.request.mask_scope_id, result.local_scopes);
        if (preview_dialog_ && result.request.preview_channel == preview_dialog_->channel() &&
            result.request.preview_group == preview_group_ && result.request.edit_layer == active_layer_) {
            auto error = result.curve_preview_error;
            if (result.request.bypass)
                error = tr("Turn off Bypass edits to preview affected colors.");
            else if (!result.curve_preview && error.isEmpty())
                error = tr("A Metal photo preview is required.");
            preview_dialog_->setPreviewData(result.curve_preview, error);
        }
        const auto size = viewport_->imageSize();
        info_->setText(QString("%1 × %2  ·  Linear Rec.2020%3")
                           .arg(size.width)
                           .arg(size.height)
                           .arg(bracket_sources_.isEmpty()
                                    ? QString()
                                    : QString(pixel_shift_source_ ? "  ·  %1-frame pixel shift"
                                                                  : "  ·  %1-frame bracket")
                                          .arg(bracket_sources_.size())));
        zoom_control_->sync();
        status_->setText(
            result.request.bypass
                ? "Edits bypassed"
                : QString("%1 · GPU · Ready (%2 ms)")
                      .arg(pixel_shift_source_
                               ? "Pixel shift / " + QString::fromStdString(edits_.pixel_shift.method)
                               : last_.layout == RawLayout::Linear ? algorithm_->itemText(0)
                               : last_.layout == RawLayout::XTrans ? QStringLiteral("X-Trans")
                               : QString::fromStdString(edits_.primary_algorithm()).toUpper())
                      .arg(result.elapsed_ms));
        if (result.request.pixel_shift && result.metadata.at("pixel_shift").value("alignment_fallback", false))
            status_->setText("Pixel shift · Single-frame fallback: weak alignment");
        status_->setToolTip(result.processing_device + "\n" + result.timings.join("\n"));
        syncControls();
        if (!result.gpu_frame && viewport_->gpuActive() && !result.request.direct_gpu) {
            requestPreview();
            return;
        }
        if (pending_carry_) {
            auto carried = std::move(*pending_carry_);
            pending_carry_.reset();
            changeEdits(carried, "Carry basic corrections");
        }
        emit imageReady();
        if (result.request.photo_pick && pending_photo_pick_ && pixel_edit_action_->isChecked() &&
            result.request.photo_pick->target == PhotoPickTarget::Pixel &&
            result.request.photo_pick->token == pending_photo_pick_->token) {
            pending_photo_pick_.reset();
            if (edits_ == result.request.edits) {
                if (result.pixel_neighborhood)
                    showPixelEditor(*result.pixel_neighborhood);
                else
                    status_->setText(result.pick_error);
            }
        } else if (result.request.photo_pick && pending_photo_pick_ && picking_brightness_ &&
                   result.request.photo_pick->token == pending_photo_pick_->token) {
            const bool current = edits_ == result.request.edits && masks_panel_->group() == pick_group_;
            cancelPhotoPick(false);
            if (current && result.pick_value && *result.pick_value >= -20 && *result.pick_value <= 20) {
                masks_panel_->applyPickedBrightness(*result.pick_value);
                status_->setText(QString("Picked brightness %1 EV").arg(*result.pick_value, 0, 'f', 2));
            } else if (current)
                status_->setText(result.pick_error.isEmpty() ? "Sample outside the mask range of −20 to +20 EV."
                                                             : result.pick_error);
        } else if (result.request.photo_pick && pending_photo_pick_ && pick_dialog_ &&
                   result.request.photo_pick->token == pending_photo_pick_->token) {
            auto dialog = pick_dialog_;
            const bool current =
                edits_ == result.request.edits && dialog->channel() == pending_photo_pick_->channel;
            const int group = pending_photo_pick_->group;
            cancelPhotoPick(false);
            if (current) {
                dialog->show();
                if (group)
                    masks_panel_->setScopes(group, result.local_scopes);
                if (result.pick_value)
                    dialog->picked(*result.pick_value);
                else
                    dialog->pickError(result.pick_error);
                dialog->raise();
                dialog->activateWindow();
            }
        }
        if (selection_pending_) {
            selection_pending_ = false;
            QTimer::singleShot(0, this, [this, source = source_token_, layer = pending_repair_layer_,
                                         group = pending_repair_group_, mask = pending_repair_mask_] {
                if (source == source_token_ && layer == active_layer_)
                    openSelection(group, mask);
            });
        }
        if (show_bracket_when_ready_) {
            show_bracket_when_ready_ = false;
            showBracket();
        }
        if (show_pixel_shift_when_ready_) {
            show_pixel_shift_when_ready_ = false;
            showPixelShift();
        }
    });
    connect(controller_, &Controller::failed, this, [this](const QString &error) {
#ifdef Q_OS_MACOS
        viewport_->setExposureGain(1);
#endif
        selection_pending_ = false;
        exporting_ = false;
        if (picking_brightness_ || (pending_photo_pick_ && pending_photo_pick_->target == PhotoPickTarget::Pixel))
            cancelPhotoPick(false);
        showError(error);
        syncControls();
    });
    connect(controller_, &Controller::progressChanged, this, [this](const QString &stage) {
        status_->setText(stage);
        viewport_->setPlaceholder(QFileInfo(source_).fileName() + "\n\n" + stage);
    });
    connect(controller_, &Controller::busyChanged, this, [this](bool busy, bool exporting) {
        progress_->setVisible(busy || validation_pending_);
        cancel_action_->setEnabled(busy || validation_pending_);
        if (busy)
            status_->setText(exporting ? "Exporting and verifying…" : "Processing…");
        else if (status_->text() == "Cancelling…" || status_->text() == "Processing…")
            status_->setText("Cancelled");
        if (!busy)
            exporting_ = false;
        syncControls();
    });
    connect(undo_, &QUndoStack::cleanChanged, this, [this](bool clean) { setWindowModified(!clean); });
    populateFiles(browseFolder());
    grouped->setChecked(!interactive_ || QSettings().value("view/groupedInspector", true).toBool());
    syncControls();
}
void MainWindow::showError(const QString &error) {
    status_->setText(error);
    viewport_->setPlaceholder(error);
    emit errorOccurred(error);
    if (interactive_) {
        auto *box = new QMessageBox(QMessageBox::Warning, "Raw Processing", error, QMessageBox::Ok, this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
    }
}
Request MainWindow::request(Request::Kind kind) const {
    Request r;
    r.kind = kind;
    r.path = source_;
    r.expected_hash = expected_hash_;
    r.sources = bracket_sources_;
    r.pixel_shift=pixel_shift_source_;
    r.expected_hashes = expected_hashes_;
    r.source_token = source_token_;
    r.edits = edits_;
    r.edit_layer = active_layer_;
    if (kind == Request::Kind::Preview && preview_dialog_ && canEditLayer() && !crop_active_) {
        r.preview_channel = preview_dialog_->channel();
        r.preview_group = preview_group_;
    }
    r.view = viewport_->requestedView();
    r.fit = viewport_->requestedFit();
    r.bypass = bypass_action_->isChecked();
    r.direct_gpu = viewport_->gpuActive();
    r.selection_source = selection_pending_;
    r.photo_pick = pending_photo_pick_;
    if (crop_active_ && kind == Request::Kind::Preview) {
        r.crop_preview = true;
        r.bypass = false;
        r.photo_pick.reset();
        r.edits.geometry.enabled = true;
        r.edits.geometry.left = r.edits.geometry.top = 0;
        r.edits.geometry.right = r.edits.geometry.bottom = 1;
    }
    r.mask_scope_id = pending_photo_pick_ && pick_dialog_ && pending_photo_pick_->group ? pending_photo_pick_->group
                                                                        : masks_panel_->scopeGroup();
    return r;
}
void MainWindow::requestPreview() {
    if (source_.isEmpty() || opening_)
        return;
    const auto next = request();
#ifdef Q_OS_MACOS
    // Exposure scales the already displayed linear frame exactly when no later
    // nonlinear grade, mask or pixel replacement depends on its magnitude.
    float gain = 1.f;
    if (viewport_->directGpuActive() && last_.request.source_token == next.source_token &&
        !last_.request.bypass && !next.bypass && next.edits.layers.empty() && next.edits.masks.empty() && next.edits.pixels.empty()) {
        auto previous = last_.request.edits;
        const float oldEv = previous.grade.exposure_enabled ? previous.grade.exposure : 0.f;
        previous.grade.exposure = next.edits.grade.exposure;
        previous.grade.exposure_enabled = next.edits.grade.exposure_enabled;
        auto residual = next.edits.grade;
        residual.exposure = 0;
        if (previous == next.edits && grade_identity(residual)) {
            const float ev = next.edits.grade.exposure_enabled ? next.edits.grade.exposure : 0.f;
            gain = std::exp2(ev - oldEv);
        }
    }
    viewport_->setExposureGain(gain);
#endif
    controller_->submit(next);
}
MainWindow::~MainWindow() {
    agent_->stop();
    qApp->removeEventFilter(this);
    ++*validation_generation_;
    validation_pool_.waitForDone();
}
void MainWindow::applyEdits(const Edits &edits) {
    if (crop_active_)
        finishCrop(false, false);
    cancelPhotoPick(false);
    if (pixel_edit_action_->isChecked() &&
        (edits.geometry != edits_.geometry || edits.lens != edits_.lens || edits.ca != edits_.ca ||
         edits.pixel_shift.scale != edits_.pixel_shift.scale))
        viewport_->setPixelMode(true);
    ++*validation_generation_;
    validation_pending_ = false;
    if ((edits.geometry != edits_.geometry &&
         (geometry_active(edits.geometry) || geometry_active(edits_.geometry))) ||
        (pixel_shift_source_ && edits.pixel_shift.scale != edits_.pixel_shift.scale))
        viewport_->frameNext({}, true);
    edits_ = edits;
    if (active_layer_ && !edits_.findLayer(active_layer_)) {
        masks_panel_->resetTarget();
        active_layer_ = 0;
    }
    syncControls();
    requestPreview();
}
const LayerAdjustments &MainWindow::activeAdjustments() const {
    if (const auto *layer = edits_.findLayer(active_layer_))
        return layer->adjustments;
    return edits_;
}
OverlayVisibility &MainWindow::activeOverlays() {
    return active_layer_ ? layer_overlays_[active_layer_] : overlays_;
}
bool MainWindow::canEditLayer() const {
    const auto *layer = edits_.findLayer(active_layer_);
    return !layer || (layer->enabled && !layer->locked);
}
void MainWindow::selectLayer(int id) {
    if (id == active_layer_ || (id && !edits_.findLayer(id)) || !ready_ || crop_active_ || validation_pending_)
        return;
    cancelPhotoPick();
    viewport_->setWhiteBalanceTool(false);
    rectangle_action_->setChecked(false);
    masks_panel_->resetTarget();
    active_layer_ = id;
    if (id)
        mask_mode_->setCurrentIndex(0);
    syncControls();
    requestPreview();
}
void MainWindow::changeStage(const Edits &stage, const QString &label) {
    if (syncing_ || !ready_ || !canEditLayer())
        return;
    if (active_layer_) {
        auto next = edits_;
        next.setStage(active_layer_, stage);
        changeEdits(next, label + tr(" · Layer %1").arg(active_layer_));
    } else {
        auto next = stage;
        next.layers = edits_.layers;
        changeEdits(next, label);
    }
}
void MainWindow::changeEdits(const Edits &proposed, const QString &description) {
    auto edits = proposed;
    adapt_raw_controls(edits, last_.layout);
    auto anchor = [&](std::vector<MaskGroup> &groups) {
        for (auto &group : groups)
            for (auto &shape : group.shapes)
                if (!shape.anchored) {
                    shape.anchored = true;
                    shape.space = {edits.lens, edits.ca, {}, 0};
                    if (ready_)
                        shape.space.sampling_scale = sampling_scale(spatial_frame(last_.metadata));
                }
    };
    anchor(edits.masks);
    for (auto &layer : edits.layers)
        anchor(layer.adjustments.masks);
    for (auto &r : edits.regions)
        if (r.mask.points.empty()) {
            r.mask.id = r.id;
            r.mask.kind = r.polygon.empty() ? "rectangle" : "polygon";
            r.mask.points = r.polygon.empty()
                                ? std::vector<MaskPoint>{{float(r.x), float(r.y)},
                                                         {float(r.x + r.width), float(r.y + r.height)}}
                                : r.polygon;
            r.mask.anchored = true;
            r.mask.space = {edits.lens, edits.ca, {}, 0};
            if (ready_)
                r.mask.space.sampling_scale = sampling_scale(spatial_frame(last_.metadata));
        }
    if (!ready_)
        return;
    ++*validation_generation_;
    validation_pending_ = false;
    if (edits == edits_) {
        syncControls();
        return;
    }
    try {
        validate_edits(edits, last_.metadata.at("width"), last_.metadata.at("height"));

        if (!bracket_sources_.isEmpty()) {
            if (pixel_shift_source_)
                validate_pixel_shift(edits.pixel_shift, bracket_sources_.size());
            else
                validate_bracket(edits.bracket, bracket_sources_.size());
        }
    } catch (const std::exception &e) {
        syncControls();
        showError(QString::fromUtf8(e.what()));
        return;
    }
    const auto needsValidation = [&](const LayerAdjustments &stage, const LayerAdjustments *previous) {
        const auto reservations = mask_reservations(stage.masks);
        return reservations.size() >= 2 && (!previous || reservations != mask_reservations(previous->masks) ||
                                             edits.lens != edits_.lens || edits.ca != edits_.ca);
    };
    bool validateMasks = needsValidation(edits, &edits_);
    for (const auto &layer : edits.layers) {
        const auto *previous = edits_.findLayer(layer.id);
        validateMasks |= needsValidation(layer.adjustments, previous ? &previous->adjustments : nullptr);
    }
    if (validateMasks) {
        const auto token = validation_generation_;
        const int generation = token->load();
        const auto frame = spatial_frame(last_.metadata);
        auto *watcher = new QFutureWatcher<QString>(this);
        validation_pending_ = true;
        layer_panel_->setEnabled(false);
        validation_pool_.setMaxThreadCount(1);
        status_->setText("Checking mask overlap…");
        progress_->setVisible(true);
        cancel_action_->setEnabled(true);
        adjustments_->setEnabled(false);
        save_action_->setEnabled(false);
        export_action_->setEnabled(false);
        connect(watcher, &QFutureWatcher<QString>::finished, this,
                [this, watcher, token, generation, edits, description] {
                    const auto error = watcher->result();
                    watcher->deleteLater();
                    if (token->load() != generation)
                        return;
                    validation_pending_ = false;
                    progress_->setVisible(controller_->busy());
                    cancel_action_->setEnabled(controller_->busy());
                    if (!error.isEmpty()) {
                        syncControls();
                        status_->setText("Overlapping edit rejected");
                        showError(error);
                        return;
                    }
                    undo_->push(new EditCommand(edits_, edits, description,
                                                [this](const Edits &e) { applyEdits(e); }));
                });
        watcher->setFuture(QtConcurrent::run(&validation_pool_, [token, generation, frame, edits] {
            try {
                const auto cancel = [&] { return token->load() != generation; };
                check_cancelled(cancel);
                MaskCoverageCache cache(frame, edits.lens, edits.ca);
                cache.validate(edits.masks, cancel);
                for (const auto &layer : edits.layers)
                    cache.validate(layer.adjustments.masks, cancel);
                return QString();
            } catch (const std::exception &e) {
                return QString::fromUtf8(e.what());
            }
        }));
        return;
    }
    undo_->push(new EditCommand(edits_, edits, description, [this](const Edits &e) { applyEdits(e); }));
}
void MainWindow::updateRegion(const std::function<void(Region &)> &edit, const QString &label) {
    auto e = edits_;
    for (auto &r : e.regions)
        if (r.id == selected_region_)
            edit(r);
    changeEdits(e, label + QString(" %1").arg(selected_region_));
}
void MainWindow::drawMask(const QString &kind) {
    pixel_edit_action_->setChecked(false);
    if (!ready_ || !rectangle_action_->isEnabled())
        return;
    if (mask_mode_->currentIndex() == 1 && kind != "rectangle" && kind != "polygon")
        return;
    cancelPhotoPick();
    overlays_action_->setChecked(true);
    if (mask_mode_->currentIndex() == 0 && masks_panel_->group()) {
        activeOverlays().hidden_sets.erase(masks_panel_->group());
        syncOverlayUi();
        syncMasks();
    }
    mask_kind_ = kind;
    rectangle_action_->setText(kind == "linear" ? "Gradient" : kind.left(1).toUpper() + kind.mid(1));
    {
        const QSignalBlocker block(rectangle_action_);
        rectangle_action_->setChecked(true);
    }
    adjustments_->showLocal();
    viewport_->setMaskTool(kind, masks_panel_->brushRadius(), masks_panel_->brushSoftness());
    status_->setText(kind == "polygon" ? "Click points. Click near the first point or Enter to close; Ctrl+Z "
                                         "removes the last point; Esc cancels."
                                       : "Drag to draw. Middle-drag pans; Esc cancels.");
}
void MainWindow::syncMasks() {
    const bool raw = mask_mode_->currentIndex() == 1;
    const bool pending =
        ready_ &&
        (edits_.lens != last_.request.edits.lens || edits_.ca != last_.request.edits.ca ||
         edits_.geometry != last_.request.edits.geometry ||
         (pixel_shift_source_ && edits_.pixel_shift.scale != last_.request.edits.pixel_shift.scale));
    const bool enabled = ready_ && canEditLayer() && !pending && !bypass_action_->isChecked() && (!raw || edits_.local_enabled);
    if (ready_) {
        const auto &e = last_.request.edits;
        MaskSpace space{e.lens, e.ca, e.geometry, last_.metadata.value("orientation_libraw", 0)};
        space.sampling_scale = sampling_scale(spatial_frame(last_.metadata));
        if (!mask_geometry_ || mask_geometry_->space() != space ||
            mask_geometry_metadata_ != last_.metadata) {
            mask_geometry_ = std::make_shared<MaskGeometry>(spatial_frame(last_.metadata), space);
            mask_geometry_metadata_ = last_.metadata;
        }
        viewport_->setMaskGeometry(mask_geometry_);
    }
    std::vector<CanvasMask> shapes;
    if (raw) {
        for (const auto &r : edits_.regions) {
            auto s = r.mask;
            if (s.points.empty()) {
                s.kind = r.polygon.empty() ? "rectangle" : "polygon";
                s.points = r.polygon.empty()
                               ? std::vector<MaskPoint>{{float(r.x), float(r.y)},
                                                        {float(r.x + r.width), float(r.y + r.height)}}
                               : r.polygon;
            }
            s.id = r.id;
            s.feather = r.feather;
            s.enabled = r.enabled;
            shapes.push_back({0, s, overlays_.region(r.id)});
        }
    } else
        for (const auto &g : activeAdjustments().masks)
            for (auto s : g.shapes) {
                s.enabled = s.enabled && g.enabled;
                shapes.push_back({g.id, s, activeOverlays().mask(g.id, s.id)});
            }
    MaskPreview preview;
    bool available = false;
    if (!raw) {
        for (const auto &group : activeAdjustments().masks)
            if (group.id == masks_panel_->group()) {
                available = true;
                preview = {group.enabled ? group.opacity : 0.f, group.invert,
                           group.whole_image && activeOverlays().mask(group.id, 0),
                           masks_panel_->monochromePreview()};
                break;
            }
    }
    mask_strength_action_->setEnabled(enabled && available);
    mask_strength_action_->setChecked(available && masks_panel_->fill());
    viewport_->setMasks(std::move(shapes), raw ? 0 : masks_panel_->group(),
                        raw ? selected_region_ : masks_panel_->shape(), enabled,
                        available && masks_panel_->fill(), preview);
    rectangle_action_->setEnabled(enabled && !crop_active_);
    select_object_->setEnabled(enabled && !raw && !controller_->busy() && !crop_active_);
    rectangle_action_->setToolTip(
        !ready_                       ? "Open a photograph first."
        : pending                     ? "Waiting for lens / crop geometry to finish updating."
        : bypass_action_->isChecked() ? "Turn off Bypass edits to edit masks."
        : raw && !edits_.local_enabled
            ? "Enable RAW refinement to draw its masks."
            : "Draw a mask; turn drawing off to drag a selected mask or edit its points. Middle-drag pans.");
    if (!enabled)
        rectangle_action_->setChecked(false);
}
void MainWindow::syncOverlayUi() {
    masks_panel_->setOverlayVisibility(activeOverlays());
    const QSignalBlocker list(regions_), selected(outlines_);
    for (int i = 0; i < regions_->count(); ++i) {
        auto *item = regions_->item(i);
        item->setCheckState(overlays_.region(item->data(Qt::UserRole).toInt()) ? Qt::Checked : Qt::Unchecked);
    }
    outlines_->setChecked(selected_region_ && overlays_.region(selected_region_));
}
bool MainWindow::eventFilter(QObject *object, QEvent *event) {
    if (object == inspector_ && event->type() == QEvent::Resize && auto_histogram_ &&
        adjustments_ && adjustments_->grouped())
        histogram_toggle_->setChecked(inspector_->height() >= 790);
    if (event->type() == QEvent::Wheel && adjustments_ && adjustments_->grouped()) {
        auto *widget = qobject_cast<QWidget *>(object);
        // Let two-finger scrolling pass through numeric controls to the panel.
        if (widget && inspector_->isAncestorOf(widget) && widget->window() == this &&
            (qobject_cast<QAbstractSpinBox *>(widget) || qobject_cast<QSlider *>(widget) ||
             qobject_cast<QComboBox *>(widget) || qobject_cast<QTabBar *>(widget))) {
            const auto *wheel = static_cast<QWheelEvent *>(event);
            if (!widget->hasFocus() || !wheel->pixelDelta().isNull() || wheel->phase() != Qt::NoScrollPhase) {
                for (auto *parent = widget->parentWidget(); parent && parent != inspector_;
                     parent = parent->parentWidget()) {
                    auto *area = qobject_cast<QScrollArea *>(parent);
                    if (!area)
                        continue;
                    if (!wheel->pixelDelta().isNull()) {
                        auto *bar = area->verticalScrollBar();
                        bar->setValue(bar->value() - wheel->pixelDelta().y());
                    } else {
                        auto *view = area->viewport();
                        QWheelEvent forwarded(view->mapFromGlobal(wheel->globalPosition()), wheel->globalPosition(),
                                              {}, wheel->angleDelta(), wheel->buttons(), wheel->modifiers(),
                                              wheel->phase(), wheel->inverted(), wheel->source(), wheel->pointingDevice());
                        QCoreApplication::sendEvent(view, &forwarded);
                    }
                    break;
                }
                event->accept();
                return true;
            }
        }
    }
    if (regions_ && object == regions_ && event->type() == QEvent::FontChange)
        regions_->setFixedHeight(3 * (regions_->fontMetrics().height() + 4) + 2 * regions_->frameWidth());
    if (object == viewport_ && grid_action_ &&
        (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride)) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_G && key->modifiers() == Qt::NoModifier) {
            if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
                grid_action_->trigger();
            key->accept();
            return true;
        }
    }
    if (crop_active_ && (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride)) {
        auto *widget = qobject_cast<QWidget *>(object);
        auto *key = static_cast<QKeyEvent *>(event);
        if (widget && widget->window() == this && widget != zoom_control_ && !zoom_control_->isAncestorOf(widget) &&
            !qobject_cast<QAbstractSpinBox *>(widget) && !qobject_cast<QAbstractSpinBox *>(widget->parentWidget()) &&
            (key->key() == Qt::Key_Escape || key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter ||
             key->matches(QKeySequence::Undo) || key->matches(QKeySequence::Redo))) {
            const bool shortcut = event->type() == QEvent::ShortcutOverride;
            if (viewport_->cropping())
                return viewport_->handleCropKey(key, shortcut);
            key->accept();
            if (!shortcut && key->key() == Qt::Key_Escape)
                finishCrop(false);
            return true;
        }
    }
    // A window-modal SAM/edge dialog can block its parent's QAction shortcut.
    // Route the same action for owned widgets before Qt's modal shortcut matching.
    if (overlays_action_ &&
        (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        bool owned = false;
        for (auto *owner = object; owner; owner = owner->parent())
            if (owner == this) {
                owned = true;
                break;
            }
        auto *key = static_cast<QKeyEvent *>(event);
        if (owned && key->key() == Qt::Key_H &&
            (key->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier |
                                 Qt::MetaModifier)) == Qt::ControlModifier) {
            if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
                viewport_->setOverlaysVisible(!viewport_->overlaysVisible());
            key->accept();
            return true;
        }
    }
    return QMainWindow::eventFilter(object, event);
}
void MainWindow::addRawPolygon(const MaskShape &shape, int id) {
    if (!ready_ || !edits_.local_enabled || (shape.kind != "rectangle" && shape.kind != "polygon"))
        return;
    auto e = edits_;
    Region r;
    if (id) {
        auto found =
            std::find_if(e.regions.begin(), e.regions.end(), [id](const auto &v) { return v.id == id; });
        if (found == e.regions.end())
            return;
        r = *found;
    } else {
        for (const auto &v : e.regions)
            r.id = std::max(r.id, v.id + 1);
        r.algorithm = e.algorithm == "lmmse" ? "rcd" : "lmmse";
    }
    r.mask = shape;
    r.mask.id = r.id;
    r.mask.opacity = 1;
    r.feather = shape.feather;
    r.polygon.clear();
    const auto frame = spatial_frame(last_.metadata);
    MaskGeometry native(frame, {e.lens, e.ca, {}, 0});
    double lx = 1e9, ly = 1e9, hx = -1e9, hy = -1e9;
    for (const auto &p : shape.points) {
        const auto q = shape.anchored ? native.outof(shape.space, {p.x, p.y}) : Coordinate{p.x, p.y};
        lx = std::min(lx, q[0]);
        ly = std::min(ly, q[1]);
        hx = std::max(hx, q[0]);
        hy = std::max(hy, q[1]);
        if (shape.kind == "polygon")
            r.polygon.push_back({float(q[0]), float(q[1])});
    }
    r.x = std::clamp(int(std::floor(lx)), 0, frame.width - 1);
    r.y = std::clamp(int(std::floor(ly)), 0, frame.height - 1);
    r.width = std::clamp(int(std::ceil(hx)), r.x + 1, frame.width) - r.x;
    r.height = std::clamp(int(std::ceil(hy)), r.y + 1, frame.height) - r.y;
    if (id)
        for (auto &v : e.regions) {
            if (v.id == id)
                v = r;
        }
    else
        e.regions.push_back(r);
    selected_region_ = r.id;
    changeEdits(e, id ? "Region geometry " + QString::number(id)
                      : "Add RAW " + QString::fromStdString(shape.kind));
}
void MainWindow::syncControls() {
    agent_action_->setEnabled(ready_ && !opening_);
    grid_action_->setChecked(viewport_->gridDivisions(crop_active_) != 0);
    syncing_ = true;
    output_rolloff_->setChecked(edits_.output_rolloff);
    output_rolloff_->setEnabled(ready_);
    output_peak_->setEnabled(ready_ && edits_.output_rolloff);
    output_peak_->setValue(edits_.output_peak_nits);
    overlays_.prune(edits_);
    std::erase_if(layer_overlays_, [this](const auto &entry) { return !edits_.findLayer(entry.first); });
    const bool bayer = last_.layout == RawLayout::Bayer && !pixel_shift_source_;
    const bool linear = last_.layout == RawLayout::Linear;
    const bool modelActive = bayer && edits_.raw_denoising.enabled && edits_.raw_denoising.model;
    algorithm_->setPlaceholderText("Handled by RAW denoising");
    algorithm_->setCurrentIndex(modelActive ? -1 : algorithm_->findData(QString::fromStdString(edits_.algorithm)));
    highlights_->setCurrentIndex(int(edits_.highlights));
    const auto *layer = edits_.findLayer(active_layer_);
    const auto stage = edits_.stage(active_layer_);
    const auto name = layer ? QString::fromStdString(layer->name) : QString{};
    const bool editable = ready_ && canEditLayer() && !validation_pending_ && !crop_active_;
    if (!canEditLayer()) {
        rectangle_action_->setChecked(false);
        viewport_->setWhiteBalanceTool(false);
    }
    raw_box_->setVisible(!layer);
    mask_tabs_->setTabVisible(1, !layer && bayer);
    mask_tabs_->tabBar()->setVisible((!layer && bayer) || !adjustments_->grouped());
    layer_panel_->refresh(edits_, active_layer_, ready_ && !validation_pending_ && !crop_active_);
    adjustments_->setLayerMode(name, layer && layer->locked);
    adjustments_->setEdits(stage, editable, last_.lens, last_.metadata, bayer);
    if (layer)
        activeOverlays().prune(stage);
    masks_panel_->setEdits(stage, editable, last_.metadata);
    masks_panel_->setOverlayVisibility(activeOverlays());
    raw_masks_enabled_->setChecked(edits_.local_enabled);
    if (preview_dialog_ && !editable)
        preview_dialog_->stopPreview();
    if (curve_dialog_) {
        curve_dialog_->setCurves(stage.grade.curves);
        curve_dialog_->setWindowTitle(layer ? tr("%1 — curves").arg(name) : tr("Base — curves and scopes"));
        curve_dialog_->setEnabled(editable);
    }
    for (QWidget *widget : std::array<QWidget *, 2>{algorithm_, highlights_})
        widget->setEnabled(ready_);
    highlights_->setEnabled(ready_ && !linear && bracket_sources_.isEmpty());
    algorithm_->setEnabled(ready_ && !linear && !pixel_shift_source_ && !modelActive);
    raw_box_->findChild<QToolButton *>("rawChoiceHelpButton")->setVisible(bayer);
    algorithm_->setToolTip(
#ifdef Q_OS_WIN
        linear ? "The RAW decoder supplies full-resolution RGB. No Bayer demosaicing is required."
#else
        linear ? "Apple RAW supplies full-resolution RGB. No Bayer demosaicing is required."
#endif
        : last_.layout == RawLayout::XTrans ? "Reconstruct the 6 × 6 X-Trans mosaic."
        : modelActive
            ? "RawNIND Bayer handles global reconstruction. Bypass RAW denoising to use this demosaicer."
            : "Global demosaicing algorithm");
    raw_detail_->setEnabled(ready_ && bayer);
    raw_detail_->setToolTip(bayer ? "Demosaicing refinement and dual demosaicing" : "Requires a Bayer mosaic");
    auto_estimate_->setEnabled(ready_ && bayer && last_.single_raw && !busy() && !crop_active_ && !exporting_ && !bypass_action_->isChecked());
    if (auto *model = qobject_cast<QStandardItemModel *>(mask_mode_->model()))
        if (auto *item = model->item(1))
            item->setEnabled(!layer && bayer);
    highlights_->setToolTip(linear ? "Sensor highlight recovery requires mosaic data." : bracket_sources_.isEmpty()
                                ? "Inpaint estimates color from the surroundings. White ceiling neutralizes blown light cores at the sensor peak."
                                : "Bracket merging uses captured highlights from the other exposures. "
                                  "Single-frame inpainting is disabled.");
    bracket_action_->setEnabled(ready_ && !bracket_sources_.isEmpty() && !pixel_shift_source_);
    bracket_action_->setVisible(!bracket_sources_.isEmpty() && !pixel_shift_source_);
    pixel_shift_action_->setEnabled(ready_ && pixel_shift_source_);
    pixel_shift_action_->setVisible(pixel_shift_source_);
    if (pixel_shift_source_)
        highlights_->setToolTip(
            "Pixel-shift fusion uses original CFA clipping checks and coherent reference fallback.");
    if (pixel_shift_dialog_) {
        pixel_shift_dialog_->setEnabled(ready_ && !crop_active_);
        pixel_shift_dialog_->setData(edits_.pixel_shift,
                                     last_.metadata.is_object()
                                         ? last_.metadata.value("pixel_shift", nlohmann::json{})
                                         : nlohmann::json{});
    }
    if (bracket_dialog_) {
        bracket_dialog_->setEnabled(ready_);
        bracket_dialog_->setData(edits_.bracket, last_.metadata.value("exposure_bracket", nlohmann::json{}));
    }
    while (regions_->count() > int(edits_.regions.size()))
        delete regions_->takeItem(regions_->count() - 1);
    int row = -1;
    const Region *selected = nullptr;
    int index = 0;
    for (const auto &r : edits_.regions) {
        if (index == regions_->count())
            regions_->addItem(QString());
        auto *item = regions_->item(index);
        item->setData(Qt::UserRole, r.id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(overlays_.region(r.id) ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(
            "Checkbox: show/hide this region's overlay. The Enabled control below changes processing.");
        item->setText(QString("%1Region %2  ·  %3")
                          .arg(r.enabled ? "" : "[off] ")
                          .arg(r.id)
                          .arg(r.mode == "cleanup" ? "Chroma cleanup"
                                                   : QString::fromStdString(r.algorithm).toUpper() +
                                                         (r.mode == "chroma" ? " / chroma" : "")));
        if (r.id == selected_region_) {
            row = index;
            selected = &r;
        }
        ++index;
    }
    regions_->setCurrentRow(row);
    for (QWidget *widget : std::array<QWidget *, 8>{region_algorithm_, region_mode_, chroma_scale_, strength_,
                                                    feather_, region_enabled_, delete_region_, outlines_})
        widget->setEnabled(ready_ && selected);
    outlines_->setChecked(selected && overlays_.region(selected_region_));
    if (selected) {
        region_mode_->setCurrentIndex(region_mode_->findData(QString::fromStdString(selected->mode)));
        chroma_scale_->setValue(selected->chroma_scale);
        chroma_scale_->setEnabled(ready_ && selected->mode == "cleanup");
        region_algorithm_->setEnabled(ready_ && selected->mode != "cleanup");
        region_algorithm_->setCurrentIndex(
            region_algorithm_->findData(QString::fromStdString(selected->algorithm)));
        strength_->setValue(selected->strength * 100);
        feather_->setValue(selected->feather);
        region_enabled_->setChecked(selected->enabled);
        if (!selected->mask.points.empty())
            region_bounds_->setText(QString::fromStdString(selected->mask.kind) +
                                    " · follows image geometry");
        else if (ready_) {
            int w = last_.metadata.at("width"), h = last_.metadata.at("height"),
                f = last_.metadata.value("orientation_libraw", 0);
            auto a = sensor_to_display({double(selected->x), double(selected->y)}, w, h, f),
                 b = sensor_to_display(
                     {double(selected->x + selected->width), double(selected->y + selected->height)}, w, h,
                     f);
            region_bounds_->setText(QString("View: (%1, %2)  %3 × %4")
                                        .arg(std::min(a.x, b.x), 0, 'f', 0)
                                        .arg(std::min(a.y, b.y), 0, 'f', 0)
                                        .arg(std::abs(a.x - b.x), 0, 'f', 0)
                                        .arg(std::abs(a.y - b.y), 0, 'f', 0));
        }
    } else
        region_bounds_->setText("No region selected");
    syncMasks();
    adjustments_->setEnabled(editable);
    save_action_->setEnabled(ready_ && !validation_pending_ && !crop_active_);
    crop_action_->setEnabled(ready_ && !validation_pending_ && !exporting_);
    pixel_edit_action_->setEnabled(ready_ && !validation_pending_ && !exporting_ && !crop_active_ && !bypass_action_->isChecked());
    findChild<QAction *>("curvesAction")->setEnabled(editable);
    findChild<QAction *>("layersAction")->setEnabled(ready_ && !validation_pending_ && !crop_active_);
    export_action_->setEnabled(ready_ && !exporting_ && !validation_pending_ && !crop_active_);
    syncing_ = false;
}
void MainWindow::showBracket() {
    if (!ready_ || bracket_sources_.isEmpty() || pixel_shift_source_)
        return;
    if (!bracket_dialog_) {
        bracket_dialog_ = new BracketDialog(bracket_sources_, this);
        if (!interactive_)
            bracket_dialog_->setAttribute(Qt::WA_DontShowOnScreen);
        connect(bracket_dialog_, &BracketDialog::edited, this, [this](const BracketSettings &settings) {
            auto e = edits_;
            e.bracket = settings;
            changeEdits(e, "Exposure bracket");
        });
        connect(bracket_dialog_, &BracketDialog::undoRequested, undo_, &QUndoStack::undo);
        connect(bracket_dialog_, &BracketDialog::redoRequested, undo_, &QUndoStack::redo);
    }
    bracket_dialog_->setData(edits_.bracket, last_.metadata.value("exposure_bracket", nlohmann::json{}));
    bracket_dialog_->show();
    bracket_dialog_->raise();
}
void MainWindow::showModels() {
    if (model_dialog_) {
        model_dialog_->show();
        model_dialog_->raise();
        return;
    }
    model_dialog_ = new ModelDialog(model_store_, this);
    if (!interactive_ && !qEnvironmentVariableIsSet("RAWDEV_VISIBLE_TESTS"))
        model_dialog_->setAttribute(Qt::WA_DontShowOnScreen);
    model_dialog_->setAttribute(Qt::WA_DeleteOnClose);
    connect(model_dialog_, &ModelDialog::useModel, this, &MainWindow::showSegmentation);
    model_dialog_->show();
}
void MainWindow::showSegmentation() {
    openSelection(0, 0);
}
void MainWindow::openSelection(int repairGroup, int repairMask) {
    pixel_edit_action_->setChecked(false);
    if (!ready_ || !canEditLayer() || crop_active_ || exporting_ || bypass_action_->isChecked())
        return;
    disconnect(selection_check_);
    if (!repairGroup && !model_store_->verified()) {
        if (model_store_->state() != ModelStore::State::Error)
            model_store_->verifyIfNeeded();
        if (model_store_->state() == ModelStore::State::Verifying) {
            // A click during startup joins the in-flight check, without opening the installer.
            status_->setText(tr("Preparing object selection…"));
            selection_check_ = connect(model_store_, &ModelStore::changed, this,
                [this, source = source_token_, layer = active_layer_] {
                    if (source != source_token_ || layer != active_layer_)
                        return;
                    if (model_store_->verified())
                        showSegmentation();
                    else if (model_store_->state() == ModelStore::State::Error)
                        showModels();
                }, Qt::SingleShotConnection);
        } else {
            showModels();
        }
        return;
    }
    if (segmentation_dialog_) {
        segmentation_dialog_->show();
        segmentation_dialog_->raise();
        return;
    }
    std::optional<MaskShape> existing;
    if (repairGroup) {
        for (const auto &group : activeAdjustments().masks)
            if (group.id == repairGroup)
                for (const auto &shape : group.shapes)
                    if (shape.id == repairMask && shape.kind == "raster" && shape.source.logits)
                        existing = shape;
        if (!existing)
            return;
    }
    if (busy() || (!last_.gpu_frame && !last_.processed && !last_.selection_image)) {
        selection_pending_ = true;
        pending_repair_group_ = repairGroup;
        pending_repair_mask_ = repairMask;
        pending_repair_layer_ = active_layer_;
        auto r = request();
        r.selection_source = true;
        controller_->submit(r);
        status_->setText("Preparing photograph for object selection…");
        return;
    }
    selection_pending_ = false;
    rectangle_action_->setChecked(false);
    segmentation_dialog_ = new SegmentationDialog(last_, model_store_->weightsPath(), viewport_, this, existing, matte_store_);
    if (!interactive_ && !qEnvironmentVariableIsSet("RAWDEV_VISIBLE_TESTS"))
        segmentation_dialog_->setAttribute(Qt::WA_DontShowOnScreen);
    segmentation_dialog_->setAttribute(Qt::WA_DeleteOnClose);
    const auto source = source_token_;
    connect(segmentation_dialog_, &SegmentationDialog::selectionReady, this,
            [this, source, layer = active_layer_, repairGroup, existing](const auto &shapes) {
                if (source != source_token_ || shapes.empty() || layer != active_layer_ || !canEditLayer())
                    return;
                auto e = edits_.stage(active_layer_);
                if (existing) {
                    for (auto &group : e.masks)
                        if (group.id == repairGroup)
                            for (auto &shape : group.shapes)
                                if (shape.id == existing->id && shape == *existing) {
                                    shape = shapes.front();
                                    changeStage(e, "Repair object selection");
                                    return;
                                }
                    showError(tr("This mask changed. Reopen Repair selection to edit the current version."));
                    return;
                }
                MaskGroup g;
                for (const auto &other : e.masks)
                    g.id = std::max(g.id, other.id + 1);
                g.name = "Object selection " + std::to_string(g.id);
                g.shapes = shapes;
                e.masks.push_back(g);
                changeStage(e, "Add object selection");
                mask_mode_->setCurrentIndex(0);
                adjustments_->showLocal();
                masks_panel_->select(g.id, g.shapes.front().id);
                syncMasks();
            });
    segmentation_dialog_->show();
}
void MainWindow::beginCrop() {
    if (!ready_ || exporting_ || validation_pending_ || crop_active_)
        return;
    pixel_edit_action_->setChecked(false);
    cancelPhotoPick();
    rectangle_action_->setChecked(false);
    if (bypass_action_->isChecked())
        bypass_action_->setChecked(false);
    for (auto *dialog : findChildren<CurveDialog *>())
        if (dialog->isVisible())
            dialog->close();
    crop_saved_view_ = viewport_->requestedView();
    crop_saved_fit_ = viewport_->requestedFit();
    const auto &g = edits_.geometry;
    crop_initial_ = QRectF(QPointF(g.left, g.top), QPointF(g.right, g.bottom));
    crop_active_ = true;
    {
        const QSignalBlocker b(crop_action_);
        crop_action_->setChecked(true);
    }
    {
        const QSignalBlocker b(crop_aspect_);
        crop_aspect_->setCurrentIndex(0);
    }
    crop_apply_->setEnabled(false);
    crop_aspect_->setEnabled(false);
    viewport_->frameNext({}, true);
    crop_toolbar_->show();
    viewport_->setOverlaysVisible(true);
    viewport_->setFocus();
    syncControls();
    requestPreview();
}
void MainWindow::finishCrop(bool apply, bool refresh) {
    if (!crop_active_)
        return;
    if (apply && !viewport_->cropping())
        return;
    const auto rectangle = viewport_->cropRectangle();
    if (apply)
        viewport_->frameNext({}, true);
    else if (refresh)
        viewport_->frameNext(crop_saved_view_, crop_saved_fit_);
    crop_active_ = false;
    viewport_->endCrop();
    crop_toolbar_->hide();
    {
        const QSignalBlocker b(crop_action_);
        crop_action_->setChecked(false);
    }
    if (apply) {
        auto e = edits_;
        e.geometry.enabled = true;
        e.geometry.left = float(rectangle.left());
        e.geometry.top = float(rectangle.top());
        e.geometry.right = float(rectangle.right());
        e.geometry.bottom = float(rectangle.bottom());
        if (e != edits_)
            changeEdits(e, "Crop photograph");
        else
            requestPreview();
    } else if (refresh) {
        requestPreview();
    }
    syncControls();
}
void MainWindow::cancelPhotoPick(bool restore) {
    if (pixel_dialog_) {
        pixel_dialog_->reject();
        pixel_dialog_.clear();
    }
    if (picking_brightness_) {
        masks_panel_->setBrightnessPicking(false);
        picking_brightness_ = false;
        if (restore)
            status_->setText("Brightness picker cancelled");
    }
    if (pick_dialog_) {
        pick_dialog_->setPicking(false);
        if (restore) {
            pick_dialog_->show();
            pick_dialog_->raise();
        }
    }
    pick_dialog_.clear();
    pending_photo_pick_.reset();
    ++pick_token_;
    viewport_->setPhotoPickTool(false);
}
void MainWindow::startCurvePreview(CurveDialog *dialog, int group, int channel) {
    if (channel < 0) {
        if (preview_dialog_ == dialog)
            preview_dialog_.clear();
        return;
    }
    if (preview_dialog_ && preview_dialog_ != dialog)
        preview_dialog_->stopPreview();
    preview_dialog_ = dialog;
    preview_group_ = group;
    requestPreview();
}
void MainWindow::startCurvePick(CurveDialog *dialog, int group, bool active) {
    if (active) pixel_edit_action_->setChecked(false);
    if (!active) {
        if (pick_dialog_ == dialog)
            cancelPhotoPick();
        return;
    }
    cancelPhotoPick();
    if (!ready_ || crop_active_ || bypass_action_->isChecked()) {
        dialog->pickError("Finish opening the photo and turn off Bypass edits first.");
        return;
    }
    pick_dialog_ = dialog;
    pick_group_ = group;
    dialog->setPicking(true);
    dialog->hide();
    activateWindow();
    viewport_->setFocus();
    rectangle_action_->setChecked(false);
    viewport_->setPhotoPickTool(true);
    status_->setText("Click a tone in the photograph to place a curve point · Esc cancels");
}
void MainWindow::showPixelEditor(const PixelNeighborhood &patch) {
    auto *dialog = new PixelEditor(patch, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    if (!interactive_)
        dialog->setAttribute(Qt::WA_DontShowOnScreen);
    pixel_dialog_ = dialog;
    const auto ticket = pick_token_, source = source_token_;
    const auto space = pixel_space(edits_, spatial_frame(last_.metadata));
    connect(dialog, &QDialog::accepted, this, [this, dialog, patch, ticket, source, space] {
        pixel_dialog_.clear();
        if (ticket != pick_token_ || source != source_token_)
            return;
        auto next = edits_;
        if (dialog->removeEdit() && patch.editIndex >= 0)
            next.pixels.erase(next.pixels.begin() + patch.editIndex);
        else {
            const auto rgb = dialog->value();
            if (rgb == *patch.values[12])
                return;
            if (patch.editIndex >= 0)
                next.pixels[patch.editIndex].rgb = rgb;
            else
                next.pixels.push_back({patch.target.x(), patch.target.y(), space, rgb});
        }
        changeEdits(next, QString("Edit pixel (%1, %2)").arg(patch.target.x()).arg(patch.target.y()));
    });
    dialog->open();
}
void MainWindow::showCurves() {
    if (!ready_)
        return;
    if (!curve_dialog_) {
        curve_dialog_ = new CurveDialog(this, false, viewport_);
        if (!interactive_)
            curve_dialog_->setAttribute(Qt::WA_DontShowOnScreen);
        connect(curve_dialog_, &CurveDialog::previewRequested, this,
                [this](int channel) { startCurvePreview(curve_dialog_, 0, channel); });
        connect(curve_dialog_, &CurveDialog::pickRequested, this,
                [this](bool active) { startCurvePick(curve_dialog_, 0, active); });
        connect(curve_dialog_, &CurveDialog::undoRequested, undo_, &QUndoStack::undo);
        connect(curve_dialog_, &CurveDialog::redoRequested, undo_, &QUndoStack::redo);
        connect(curve_dialog_, &CurveDialog::edited, this, [this](const Curves &curves) {
            auto e = edits_.stage(active_layer_);
            e.grade.curves = curves;
            e.grade.curves_enabled = true;
            changeStage(e, curve_dialog_->settingBand() ? "Add curve band" : "Tone curves");
        });
    }
    const auto *layer = edits_.findLayer(active_layer_);
    curve_dialog_->setWindowTitle(layer ? tr("%1 — curves").arg(QString::fromStdString(layer->name))
                                        : tr("Base — curves and scopes"));
    curve_dialog_->setCurves(activeAdjustments().grade.curves);
    curve_dialog_->setScopes(last_.scopes);
    curve_dialog_->show();
    curve_dialog_->raise();
    curve_dialog_->activateWindow();
}
void MainWindow::showScopes() {
    if (!scope_dialog_) {
        scope_dialog_ = new ScopeDialog(this, viewport_);
        scope_dialog_->setDomain(histogram_->domain());
        connect(scope_dialog_, &ScopeDialog::domainChanged, this,
                [this](ScopeDomain domain) { histogram_domain_->setCurrentIndex(int(domain)); });
        if (!interactive_)
            scope_dialog_->setAttribute(Qt::WA_DontShowOnScreen);
    }
    scope_dialog_->setData(last_.scopes);
    scope_dialog_->show();
    scope_dialog_->raise();
    scope_dialog_->activateWindow();
}
void MainWindow::showPixelShift() {
    if (!ready_ || !pixel_shift_source_)
        return;
    if (!pixel_shift_dialog_) {
        pixel_shift_dialog_ = new PixelShiftDialog(bracket_sources_, this);
        if (!interactive_)
            pixel_shift_dialog_->setAttribute(Qt::WA_DontShowOnScreen);
        connect(pixel_shift_dialog_, &PixelShiftDialog::edited, this,
                [this](const PixelShiftSettings &settings) {
                    auto e = edits_;
                    e.pixel_shift = settings;
                    changeEdits(e, "Pixel-shift reconstruction");
                });
        connect(pixel_shift_dialog_, &PixelShiftDialog::undoRequested, undo_, &QUndoStack::undo);
        connect(pixel_shift_dialog_, &PixelShiftDialog::redoRequested, undo_, &QUndoStack::redo);
    }
    pixel_shift_dialog_->setData(edits_.pixel_shift, last_.metadata.at("pixel_shift"));
    pixel_shift_dialog_->show();
    pixel_shift_dialog_->raise();
    pixel_shift_dialog_->activateWindow();
}
void MainWindow::pickWhiteBalance(const QPointF &position) {
    if (!ready_ || !canEditLayer() || !last_.white_balance_source || geometry_active(edits_.geometry))
        return;
    try {
        const auto &source = *last_.white_balance_source;
        const auto point = display_to_sensor({position.x(), position.y()}, source.width, source.height,
                                             last_.metadata.value("orientation_libraw", 0));
        if (point.x < 0 || point.y < 0 || point.x >= source.width || point.y >= source.height)
            return;
        Rgb average{};
        int count = 0;
        for (int y = std::max(0, int(point.y) - 2); y < std::min(source.height, int(point.y) + 3); ++y)
            for (int x = std::max(0, int(point.x) - 2); x < std::min(source.width, int(point.x) + 3); ++x) {
                const auto &pixel = source.pixels[std::size_t(y) * source.width + x];
                for (int c = 0; c < 3; ++c)
                    average[c] += pixel[c];
                ++count;
            }
        for (auto &c : average)
            c /= count;
        RawFrame frame;
        frame.camera_to_srgb = last_.metadata.at("camera_to_linear_srgb").get<Matrix3>();
        if (last_.request.edit_layer != active_layer_)
            throw std::runtime_error("Wait for the selected layer to finish rendering");
        auto e = edits_.stage(active_layer_);
        e.white_balance = {};
        e.white_balance.neutral_gains = neutral_white_balance(average, frame);
        changeStage(e, "Pick neutral white balance");
    } catch (const std::exception &error) {
        showError(QString::fromUtf8(error.what()));
    }
}
QString MainWindow::browseFolder(bool project) const {
    QStringList candidates;
    if (ready_)
        candidates.append(QFileInfo(project && !project_.isEmpty() ? project_ : source_).absolutePath());
    if (interactive_) {
        QSettings settings;
        if (project)
            candidates.append(settings.value("folders/lastOpen").toString());
        candidates.append(settings.value("folders/lastPhoto").toString());
    }
    candidates.append(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));
    for (const auto &path : candidates) {
        const QFileInfo folder(path);
        if (folder.isAbsolute() && folder.isDir() && folder.isReadable())
            return folder.absoluteFilePath();
    }
    return QDir::homePath();
}
void MainWindow::populateFiles(const QString &directory) {
    const QSignalBlocker blocker(files_);
    files_->clear();
    QDir dir(directory);
    for (const auto &file :
         dir.entryInfoList(rawPatterns(), QDir::Files, QDir::Name)) {
        auto *item = new QListWidgetItem(file.fileName(), files_);
        item->setData(Qt::UserRole, file.absoluteFilePath());
        item->setToolTip(file.absoluteFilePath());
        if (file.absoluteFilePath() == source_ && bracket_sources_.isEmpty())
            files_->setCurrentItem(item);
    }
}
bool MainWindow::confirmDiscard() {
    if (undo_->isClean())
        return true;
    if (!interactive_)
        return true;
    auto answer = QMessageBox::question(this, "Unsaved edits", "Save this project's edits before continuing?",
                                        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (answer == QMessageBox::Cancel)
        return false;
    if (answer == QMessageBox::Discard)
        return true;
    saveDialog();
    return undo_->isClean();
}
bool MainWindow::openPath(const QString &path) {
    return openSources(path, {});
}
bool MainWindow::openBracket(const QStringList &paths) {
    if (paths.size() < 2 || paths.size() > 9) {
        showError("Select 2–9 RAW exposures for a bracket.");
        return false;
    }
    QStringList absolute;
    for (const auto &path : paths)
        absolute.append(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    return openSources(absolute.front(), absolute);
}
bool MainWindow::openPixelShift(const QStringList &paths) {
    if (paths.size() != 4 && paths.size() != 16) {
        showError("Select one complete four- or sixteen-frame pixel-shift group.");
        return false;
    }
    QStringList absolute;
    for (const auto &path : paths)
        absolute.append(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    return openSources(absolute.front(), absolute, true);
}
bool MainWindow::openSources(const QString &path, const QStringList &provided, bool pixelShift) {
    if (!confirmDiscard())
        return false;
    try {
        QString raw = QFileInfo(path).absoluteFilePath(), project, hash;
        QStringList sources = provided, hashes;
        defaults_ = EditorDefaults::load();
        auto edits = defaults_.newEdits(int(provided.size()),pixelShift);
        OverlayVisibility savedOverlays;
        std::map<int, OverlayVisibility> layerOverlays;
        int savedLayer = 0;
        View saved;
        bool fit = true;
        auto savedWhiteMode = defaults_.white_mode;
        float savedCustomWhite = float(defaults_.custom_white);
        auto savedExport = defaults_.exports;
        if (path.endsWith(".json", Qt::CaseInsensitive) && !isProjectPath(path))
            throw std::runtime_error("A JSON project must have the full .rawproc.json extension.");
        if (isProjectPath(path)) {
            auto data = readProjectFile(path);
            const auto &j = data.document;
            const auto &version = j.at("version"), &pipeline = j.at("pipeline_version");
            if (j.at("format") != "rawprocessing-project" || !version.is_number_integer() || version < 1 ||
                version > 12 ||
                (pipeline != version &&
                 !(version >= 5 &&
                   (pipeline == 13 || pipeline == 14 || pipeline == 15 || pipeline == 16 || pipeline == 17 ||
                    pipeline == 18 || pipeline == 19 || pipeline == 20 || pipeline == 21 || pipeline == 22 ||
                    pipeline == 23 || pipeline == 24 || pipeline == 25 || pipeline == 26 || pipeline == 27 || pipeline == 28 || pipeline == 29))))
                throw std::runtime_error("Unsupported project format/version");
            project = QFileInfo(path).absoluteFilePath();
            raw = QDir(QFileInfo(project).absolutePath())
                      .absoluteFilePath(QString::fromStdString(j.at("raw").at("path").get<std::string>()));
            hash = QString::fromStdString(j.at("raw").at("sha256").get<std::string>());
            if (!QRegularExpression("^[0-9a-fA-F]{64}$").match(hash).hasMatch())
                throw std::runtime_error("Invalid RAW fingerprint in project");
            edits = edits_from_json(j.at("edits"), data.planes);
            if (j.contains("pixel_shift_sources")) {
                if (j.at("version") != 12 || j.contains("bracket_sources") ||
                    !j.at("pixel_shift_sources").is_array())
                    throw std::runtime_error("Invalid pixel-shift project");
                pixelShift = true;
                sources.clear();
                hashes.clear();
                for (const auto &item : j.at("pixel_shift_sources")) {
                    sources.append(QDir::cleanPath(
                        QDir(QFileInfo(project).absolutePath())
                            .absoluteFilePath(QString::fromStdString(item.at("path").get<std::string>()))));
                    hashes.append(QString::fromStdString(item.at("sha256").get<std::string>()));
                    if (!QRegularExpression("^[0-9a-fA-F]{64}$").match(hashes.back()).hasMatch())
                        throw std::runtime_error("Invalid pixel-shift RAW fingerprint");
                }
                validate_pixel_shift(edits.pixel_shift, sources.size());
                if (sources.isEmpty() ||
                    sources.front().compare(QDir::cleanPath(raw), Qt::CaseInsensitive) != 0 ||
                    hashes.front().compare(hash, Qt::CaseInsensitive) != 0)
                    throw std::runtime_error("Pixel-shift primary source does not match the project");
                if (edits.highlights != HighlightMode::None || !edits.regions.empty())
                    throw std::runtime_error("Pixel-shift projects use fusion settings instead of RAW "
                                             "demosaicing regions/inpainting");
            } else if (j.at("version") == 12)
                throw std::runtime_error("Pixel-shift project has no source group");
            if (j.at("version") == 6 || j.contains("bracket_sources")) {
                if ((j.at("version") != 6 && j.at("version") != 7 && j.at("version") != 8 &&
                     j.at("version") != 9 && j.at("version") != 10 && j.at("version") != 11) ||
                    !j.at("bracket_sources").is_array() || j.at("bracket_sources").size() < 2 ||
                    j.at("bracket_sources").size() > 9)
                    throw std::runtime_error("Invalid exposure-bracket project");
                sources.clear();
                for (const auto &item : j.at("bracket_sources")) {
                    sources.append(QDir::cleanPath(
                        QDir(QFileInfo(project).absolutePath())
                            .absoluteFilePath(QString::fromStdString(item.at("path").get<std::string>()))));
                    hashes.append(QString::fromStdString(item.at("sha256").get<std::string>()));
                    if (!QRegularExpression("^[0-9a-fA-F]{64}$").match(hashes.back()).hasMatch())
                        throw std::runtime_error("Invalid bracket RAW fingerprint");
                }
                if (sources.front().compare(QDir::cleanPath(raw), Qt::CaseInsensitive) != 0 ||
                    hashes.front().compare(hash, Qt::CaseInsensitive) != 0)
                    throw std::runtime_error("Bracket primary source does not match the project");
                validate_bracket(edits.bracket, sources.size());
                if (edits.highlights != HighlightMode::None)
                    throw std::runtime_error("Bracket projects cannot use single-frame highlight inpainting");
            }
            const auto &v = j.at("view");
            saved.center_x = v.at("center_x");
            saved.center_y = v.at("center_y");
            saved.zoom = v.at("zoom");
            fit = v.at("fit");
            if (!std::isfinite(saved.center_x) || !std::isfinite(saved.center_y) ||
                std::abs(saved.center_x) > 60000 || std::abs(saved.center_y) > 60000 ||
                !std::isfinite(saved.zoom) || saved.zoom < 0.005 || saved.zoom > max_pixel_zoom)
                throw std::runtime_error("Invalid project viewport");
            if (j.contains("presentation")) {
                const auto &p = j.at("presentation");
                const auto mode = p.at("white_mode");
                if (!mode.is_number_integer() || mode.get<double>() < 0 || mode.get<double>() > 2)
                    throw std::runtime_error("Invalid preview white mode");
                savedWhiteMode = Viewport::WhiteMode(mode.get<int>());
                savedCustomWhite = p.at("custom_white").get<float>();
                if (!std::isfinite(savedCustomWhite) || savedCustomWhite < 80 || savedCustomWhite > 500)
                    throw std::runtime_error("Invalid custom preview white");
                if (p.contains("overlays"))
                    savedOverlays = OverlayVisibility::parse(p.at("overlays"));
                savedLayer = p.value("active_layer", 0);
                if (savedLayer && !edits.findLayer(savedLayer))
                    savedLayer = 0;
                if (p.contains("layer_overlays"))
                    for (const auto &layer : edits.layers) {
                        const auto id = std::to_string(layer.id);
                        if (p.at("layer_overlays").contains(id))
                            layerOverlays[layer.id] = OverlayVisibility::parse(p.at("layer_overlays").at(id));
                    }
            }
            if (j.contains("export"))
                savedExport = ExportPreferences::fromJson(j.at("export"));
        }
        std::optional<Edits> carry;
        if (interactive_ && ready_ &&
            (QDir::cleanPath(raw) != source_ || sources != bracket_sources_ || project != project_)) {
            auto candidate = carryCorrections(edits_, edits);
            if (candidate != edits) {
                QMessageBox prompt(QMessageBox::Question, "Carry basic corrections?",
                                   QString("Use the current global corrections from %1 on %2?")
                                       .arg(QFileInfo(source_).fileName(), QFileInfo(raw).fileName()),
                                   QMessageBox::Cancel, this);
                prompt.setObjectName("carryCorrectionsDialog");
                prompt.setInformativeText("Crop, masks, RAW reconstruction and capture-specific calibration "
                                          "stay with each photograph. You can undo the carry in one step.");
                auto *apply = prompt.addButton("Carry basic corrections", QMessageBox::AcceptRole);
                auto *normal = prompt.addButton("Open normally", QMessageBox::NoRole);
                prompt.setDefaultButton(normal);
                prompt.exec();
                if (prompt.clickedButton() == apply)
                    carry = std::move(candidate);
                else if (prompt.clickedButton() != normal)
                    return false;
            }
        }
        {
            const QScopedValueRollback opening(opening_, true);
            pixel_edit_action_->setChecked(false);
            selection_pending_ = false;
            if (crop_active_)
                finishCrop(false, false);
            cancelPhotoPick(false);
            ++*validation_generation_;
            validation_pending_ = false;
            pending_carry_.reset();
            controller_->cancel();
            source_ = QDir::cleanPath(raw);
            project_ = project;
            expected_hash_ = hash;
            bracket_sources_ = sources;
            pixel_shift_source_ = pixelShift;
            expected_hashes_ = hashes;
            delete bracket_dialog_;
            bracket_dialog_ = nullptr;
            delete pixel_shift_dialog_;
            pixel_shift_dialog_ = nullptr;
            show_pixel_shift_when_ready_ = false;
            show_bracket_when_ready_ = false;
            agent_action_->setChecked(false);
            ++source_token_;
            ready_ = false;
            exports_ = savedExport;
            viewport_->setCustomWhite(savedCustomWhite);
            viewport_->setExportWhite(exports_.current().reference_white);
            viewport_->setWhiteMode(savedWhiteMode);
            last_ = {};
            masks_panel_->resetTarget();
            edits_ = edits;
            active_layer_ = savedLayer;
            layer_overlays_ = std::move(layerOverlays);
            overlays_ = savedOverlays;
            if (!edits.layers.empty())
                browser_tabs_->setCurrentWidget(layer_panel_);
            mask_mode_->setCurrentIndex(!active_layer_ && !edits.regions.empty() && edits.masks.empty() ? 1 : 0);
            selected_region_ = edits.regions.empty() ? 0 : edits.regions.front().id;
            undo_->clear();
            viewport_->clear();
            zoom_control_->sync(true);
            histogram_->setData({});
            viewport_->setPlaceholder(bracket_sources_.isEmpty()
                                          ? QFileInfo(source_).fileName() + "\n\nOpening photograph…"
                                          : QString(pixel_shift_source_
                                                        ? "Opening %1-frame pixel-shift capture…"
                                                        : "Opening %1-frame exposure bracket…")
                                                .arg(bracket_sources_.size()));
            viewport_->restoreView(saved.center_x, saved.center_y, saved.zoom, fit);
            bypass_action_->setChecked(false);
            rectangle_action_->setChecked(false);
            setWindowTitle((bracket_sources_.isEmpty() ? QFileInfo(source_).fileName()
                                                       : QString(pixel_shift_source_ ? "%1-frame pixel shift"
                                                                                     : "%1-frame HDR bracket")
                                                             .arg(bracket_sources_.size())) +
                           " — " + editorTitle() + "[*]");
            populateFiles(QFileInfo(source_).absolutePath());
            if (carry) {
                // Only changed optics on exclusive sets require checking overlap against the new frame.
                if ((carry->lens != edits.lens || carry->ca != edits.ca) &&
                    mask_reservations(edits.masks).size() >= 2)
                    pending_carry_ = std::move(carry);
                else
                    undo_->push(new EditCommand(edits, std::move(*carry), "Carry basic corrections",
                                                [this](const Edits &e) { applyEdits(e); }));
            }
            syncControls();
        }
        requestPreview();
        return true;
    } catch (const std::exception &e) {
        showError(QString::fromUtf8(e.what()));
        return false;
    }
}
bool MainWindow::saveProject(const QString &path) {
    try {
        if (!ready_ || validation_pending_ || crop_active_)
            throw std::runtime_error("Wait for the photograph to finish opening");
        require_distinct_destination(source_, path);
        for (const auto &source : bracket_sources_)
            require_distinct_destination(source, path);
        if (!isProjectPath(path) ||
            QFileInfo(path).absoluteFilePath() == QFileInfo(source_).absoluteFilePath())
            throw std::runtime_error("Choose a separate .rawproc or .rawproc.json project file");
        const auto view = viewport_->requestedView();
        const auto relative = QDir(QFileInfo(path).absolutePath()).relativeFilePath(source_);
        const bool newMasks =
            !edits_.masks.empty() || std::any_of(edits_.regions.begin(), edits_.regions.end(),
                                                 [](const auto &r) { return !r.polygon.empty(); });
        const auto modern = [](const std::string &a) { return a != "amaze" && a != "rcd" && a != "lmmse"; };
        const bool reconstruction =
            modern(edits_.algorithm) ||
            std::any_of(edits_.regions.begin(), edits_.regions.end(),
                        [&](const auto &r) { return r.mode != "rgb" || modern(r.algorithm); }) ||
            std::any_of(edits_.masks.begin(), edits_.masks.end(),
                        [](const auto &g) { return g.ignore_global || g.exclusive; });
        const bool anchors = std::any_of(edits_.regions.begin(), edits_.regions.end(),
                                         [](const auto &r) { return !r.mask.points.empty(); }) ||
                             std::any_of(edits_.masks.begin(), edits_.masks.end(), [](const auto &g) {
                                 return std::any_of(g.shapes.begin(), g.shapes.end(),
                                                    [](const auto &s) { return s.anchored; });
                             });
        const bool raster = std::any_of(edits_.masks.begin(), edits_.masks.end(), [](const auto &g) {
            return std::any_of(g.shapes.begin(), g.shapes.end(),
                               [](const auto &s) { return s.kind == "raster"; });
        });
        const bool precise = std::any_of(edits_.masks.begin(), edits_.masks.end(), [](const auto &g) {
            return std::any_of(g.shapes.begin(), g.shapes.end(),
                               [](const auto &s) { return s.feathering.enabled || s.feathering.configured; });
        });
        const bool usesRawNind = edits_.algorithm == "rawnind" || edits_.dual.smooth_algorithm == "rawnind" ||
                                 std::any_of(edits_.regions.begin(), edits_.regions.end(),
                                             [](const auto &r) { return r.algorithm == "rawnind"; });
        const int version = pixel_shift_source_          ? 12
                            : (raster || precise)        ? 11
                            : anchors                    ? 9
                            : reconstruction             ? 8
                            : newMasks                   ? 7
                            : bracket_sources_.isEmpty() ? 5
                                                         : 6;
        const auto usesLocalCurve = [](const Grade &grade) {
            return grade.curves.interpolation == CurveInterpolation::LocalSmooth &&
                   std::any_of(
                       grade.curves.channels.begin(), grade.curves.channels.end(), [](const Curve &c) {
                           return std::any_of(c.begin(), c.end(), [](CurvePoint p) { return p.x != p.y; });
                       });
        };
        const bool localCurve = usesLocalCurve(edits_.grade) ||
                                std::any_of(edits_.masks.begin(), edits_.masks.end(),
                                            [&](const MaskGroup &g) { return usesLocalCurve(g.grade); });
        const int format = layerFormat(edits_);
        const bool advancedDetail = edits_.raw_detail != RawDetail{} || (edits_.noise.method == NoiseMethod::Wavelet) || edits_.noise.coarse != NoiseReduction{}.coarse || edits_.noise.chroma_detail != NoiseReduction{}.chroma_detail || edits_.sharpening.halo_limit != 0;
        const bool partialShading = edits_.lens.enabled && edits_.lens.vignetting && edits_.lens.vignetting_strength < 1;
        nlohmann::json j = {
            {"format", "rawprocessing-project"},
            {"version", version},
            {"pipeline_version", format ? format
                                 : (edits_.raw_denoising.enabled ? edits_.raw_denoising.model
                                                               : edits_.raw_detail.mosaic_strength != 0)
                                     ? 22
                                 : usesRawNind                               ? 21
                                 : edits_.noise.method == NoiseMethod::Patch ? 20
                                 : edits_.output_rolloff                     ? 19
                                 : edits_.dual != DualDemosaic{}             ? 18
                                 : edits_.noise.blotches != 0                ? 17
                                 : advancedDetail                            ? 16
                                 : !edits_.pixels.empty() || view.zoom > 16  ? 15
                                 : partialShading                            ? 14
                                 : localCurve                                ? 13
                                                                             : version},
            {"raw", {{"path", relative.toStdString()}, {"sha256", last_.source_hash.toStdString()}}},
            {"presentation",
             {{"white_mode", int(viewport_->whiteMode())},
              {"custom_white", viewport_->customWhite()},
              {"overlays", overlays_.json()}}},
            {"export", exports_.json()},
            {"view",
             {{"center_x", view.center_x},
              {"center_y", view.center_y},
              {"zoom", view.zoom},
              {"fit", viewport_->requestedFit()}}}};
        if (!edits_.layers.empty()) {
            j["presentation"]["active_layer"] = active_layer_;
            for (const auto &layer : edits_.layers)
                if (const auto it = layer_overlays_.find(layer.id); it != layer_overlays_.end())
                    j["presentation"]["layer_overlays"][std::to_string(layer.id)] = it->second.json();
        }
        if (!bracket_sources_.isEmpty()) {
            if (last_.source_hashes.size() != bracket_sources_.size())
                throw std::runtime_error("Bracket source fingerprints are incomplete");
            const auto sourceKey = pixel_shift_source_ ? "pixel_shift_sources" : "bracket_sources";
            j[sourceKey] = nlohmann::json::array();
            for (qsizetype i = 0; i < bracket_sources_.size(); ++i)
                j[sourceKey].push_back({{"path", QDir(QFileInfo(path).absolutePath())
                                                     .relativeFilePath(bracket_sources_[i])
                                                     .toStdString()},
                                        {"sha256", last_.source_hashes[i].toStdString()}});
        }
        writeProjectFile(path, std::move(j), edits_);
        project_ = QFileInfo(path).absoluteFilePath();
        if (interactive_)
            QSettings().setValue("folders/lastOpen", QFileInfo(project_).absolutePath());
        undo_->setClean();
        status_->setText("Project saved");
        return true;
    } catch (const std::exception &e) {
        showError(QString::fromUtf8(e.what()));
        return false;
    }
}
void MainWindow::saveDialog(bool saveAs, bool json) {
    if (!ready_ || validation_pending_ || crop_active_)
        return;
    if (!saveAs && !project_.isEmpty()) {
        saveProject(project_);
        return;
    }
    const auto suggested = projectSavePath(project_.isEmpty() ? source_ : project_, json);
    const auto filter = json ? tr("Raw Processing JSON project (*.rawproc.json)")
                             : tr("Raw Processing binary project (*.rawproc)");
    const auto chosen = QFileDialog::getSaveFileName(this, json ? tr("Save JSON project") : tr("Save binary project"),
                                                      suggested, filter);
    if (chosen.isEmpty())
        return;
    auto path = projectSavePath(chosen, json);
    if (path.compare(chosen, Qt::CaseInsensitive) == 0)
        path = chosen;
    // The native dialog verifies its own destination. If normalizing the
    // compound suffix picked another existing file, confirm that path too.
    if (path != chosen && QFileInfo::exists(path) &&
        QMessageBox::question(this, tr("Replace project?"), tr("Replace %1?").arg(path),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    saveProject(path);
}
bool MainWindow::exportTo(const QString &path, Request::Kind kind, const ExportSettings &settings) {
    if (!ready_ || exporting_ || validation_pending_ || crop_active_ || kind == Request::Kind::Preview)
        return false;
    auto r = request(kind);
    try {
        validate_export_settings(settings);
        exports_.formats.at(kind) = settings;
        exports_.format = kind;
        viewport_->setExportWhite(settings.reference_white);
    } catch (const std::exception &) {
        // The export worker reports validation errors without changing display/export preferences.
    }
    r.destination = path;
    r.export_settings = settings;
    exporting_ = true;
    syncControls();
    controller_->submit(r);
    return true;
}
void MainWindow::exportDialog() {
    ExportDialog dialog(exports_, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto &chosen = dialog.preferences();
    const auto extension = "." + export_extension(chosen.format);
    auto path = QFileDialog::getSaveFileName(this, "Export " + export_extension(chosen.format).toUpper(),
                                             QFileInfo(source_).absolutePath() + "/" +
                                                 QFileInfo(source_).completeBaseName() + extension,
                                             export_filter(chosen.format));
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += extension;
    const auto before = exports_;
    if (exportTo(path, chosen.format, chosen.current())) {
        exports_ = chosen;
        if (!chosen.rememberChanges(before))
            showError("Export started, but The application could not save your export preferences.");
    }
}
#ifdef Q_OS_WIN
bool MainWindow::nativeEvent(const QByteArray &type, void *message, qintptr *result) {
    return handle_menu_caption(menu_caption_, message, result) || QMainWindow::nativeEvent(type, message, result);
}
#endif
void MainWindow::closeEvent(QCloseEvent *event) {
    event->ignore();
#ifdef Q_OS_MACOS
    if (closing_)
        return;
    const QScopedValueRollback closing(closing_, true);
#endif
    if (!confirmDiscard())
        return;
#ifdef Q_OS_MACOS
    // Quitting immediately after a click must include that change. Canceling
    // the save prompt above must leave the display alone.
    preset_change_.waitForFinished();
    if (!preset_session_->confirmQuit(this))
        return;
#elif defined(Q_OS_WIN)
    if (sdr_session_ && !sdr_session_->confirmExit(this))
        return;
#endif
    agent_action_->setChecked(false);
    controller_->cancel();
    event->accept();
}
}
