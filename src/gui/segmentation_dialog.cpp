// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "segmentation_dialog.hpp"
#include "mask_edge_controls.hpp"
#include "model_store.hpp"
#include "vitmatte.hpp"
#include "viewport.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <cmath>
#include <cstring>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
namespace rawdev::gui {
namespace {
const QColor automaticColor(35, 183, 245), addColor(255, 189, 53), eraseColor(255, 94, 112);
struct RepairMap {
    std::shared_ptr<const CoordinateField> field;
    MaskPoint origin{};
    float scaleX{1}, scaleY{1};
    explicit RepairMap(const std::optional<MaskShape> &target, std::shared_ptr<const CoordinateField> map)
        : field(std::move(map)) {
        if (target) {
            origin = target->points.front();
            const auto end = target->points.back();
            scaleX = target->raster.width / (end.x - origin.x);
            scaleY = target->raster.height / (end.y - origin.y);
        }
    }
    MaskPoint operator()(MaskPoint point) const {
        if (field) {
            const auto mapped = field->at(point.x, point.y);
            point = {mapped[0], mapped[1]};
        }
        return {(point.x - origin.x)*scaleX, (point.y - origin.y)*scaleY};
    }
    bool identity() const {
        return !field && origin == MaskPoint{} && scaleX == 1 && scaleY == 1;
    }
};
}
struct SegmentationDialog::State {
    std::optional<MaskShape> existing;
    MaskSpace space;
    std::unique_ptr<MaskGeometry> mapping;
    QString weights;
    Result photo;
    std::unique_ptr<SamEngine> engine;
    std::unique_ptr<VitMatte> matte;
    QString matte_path;
    std::atomic_bool stop_matte{};
    std::atomic_int completed{}, total{};
    bool encoded{};
    std::atomic_bool stopped{};
    std::atomic_int stage{};
    qint64 encode_ms{};
    RasterMask guide;
    std::vector<SamPoint> points;
    SamPrediction prediction;
    MaskRefinement refinement;
    std::atomic<quint64> generation{};
    QImage matteReference(QSize size, QSize authored, cv::Mat &hidden, const CancelCheck &cancel) const {
        auto rgb = segmentation_preview(photo.gpu_frame, photo.processed.get(), photo.orientation, size)
                       .convertToFormat(QImage::Format_RGB888);
        if (rgb.isNull())
            throw std::runtime_error("No photograph for edge refinement.");
        if (!existing)
            return rgb;
        const auto &shape = *existing;
        const auto first = shape.points.front(), last = shape.points.back();
        if (shape.space == space && first == MaskPoint{} && last == MaskPoint{float(size.width()), float(size.height())}
            && size == authored)
            return rgb;
        MaskGeometry inverse(spatial_frame(photo.metadata), shape.space);
        const auto field = inverse.field(space, cancel);
        QImage aligned(authored, QImage::Format_RGB888);
        if (aligned.isNull())
            throw std::bad_alloc();
        hidden.create(authored.height(), authored.width(), CV_8U);
        const cv::Mat source(rgb.height(), rgb.width(), CV_8UC3, rgb.bits(), rgb.bytesPerLine());
        const float stepX = (last.x - first.x) / authored.width();
        const float stepY = (last.y - first.y) / authored.height();
        for (int top = 0; top < authored.height(); top += 64) {
            check_cancelled(cancel);
            const int rows = std::min(64, authored.height()-top);
            cv::Mat coordinates(rows, authored.width(), CV_32FC2);
            for (int row = 0; row < rows; ++row) {
                auto *line = coordinates.ptr<cv::Vec2f>(row);
                auto *skip = hidden.ptr<uchar>(top+row);
                for (int col = 0; col < authored.width(); ++col) {
                    const float px = first.x + (col+.5f)*stepX, py = first.y + (top+row+.5f)*stepY;
                    const auto mapped = field ? field->at(px,py) : std::array<float,2>{px,py};
                    line[col] = {mapped[0]-.5f, mapped[1]-.5f};
                    skip[col] = !(mapped[0] >= 0 && mapped[1] >= 0 && mapped[0] < size.width() &&
                                  mapped[1] < size.height()) ||
                                (field && (px < 0 || py < 0 || px >= field->width || py >= field->height));
                }
            }
            cv::Mat strip(rows, authored.width(), CV_8UC3, aligned.scanLine(top), aligned.bytesPerLine());
            cv::remap(source,strip,coordinates,cv::noArray(),cv::INTER_LINEAR,cv::BORDER_REPLICATE);
        }
        return aligned;
    }
};
SegmentationDialog::SegmentationDialog(const Result &input, const QString &weights, Viewport *presentation,
                                       QWidget *parent, std::optional<MaskShape> existing)
    : QDialog(parent), state_(std::make_shared<State>()) {
    setObjectName("segmentationDialog");
    state_->existing = std::move(existing);
    const bool editing = state_->existing.has_value();
    if (editing) {
        auto &draft = history_.front();
        draft.repairs = state_->existing->source.repairs;
        draft.matte_repairs = state_->existing->source.matte_repairs;
        draft.paint_input = state_->existing->source.paint_input;
        draft.feather = state_->existing->feathering;
        draft.edges = state_->existing->edges;
        draft.matte = state_->existing->source.matte;
        draft.matte_radius = state_->existing->source.matte_radius;
    }
    setWindowTitle(editing ? "Repair object selection" : "Select object · SAM 2.1");
    setWindowModality(Qt::WindowModal);
    resize(1250, 900);
    setMinimumSize(850, 600);
    auto photo = input;
    if (!photo.gpu_frame && photo.selection_image) {
        photo.processed = photo.selection_image;
        photo.orientation = 0;
    }
    state_->weights = weights;
    state_->photo = photo;
    connect(this, &QDialog::finished, this, [this] { state_->stopped = true; });
    const auto &e = photo.request.edits;
    space_ = {e.lens, e.ca, e.geometry, photo.metadata.value("orientation_libraw", 0)};
    space_.sampling_scale=sampling_scale(spatial_frame(photo.metadata));
    state_->space = space_;
    auto *layout = new QVBoxLayout(this);
    auto *controls = new QHBoxLayout;
    layout->addLayout(controls);
    tool_ = new QComboBox(this);
    tool_->setObjectName("selectionTool");
    tool_->setEnabled(!editing);
    if (!editing)
        tool_->addItems({"Include point", "Exclude point"});
    tool_->addItems({"Paint in", "Paint out", "Pan"});
    tool_->setToolTip(tr("Paint edits the selection. With AI edges enabled, only the painted area of the matte changes."));
    controls->addWidget(tool_);
    radius_ = new QSpinBox(this);
    radius_->setObjectName("selectionRadius");
    radius_->setRange(1, 2000);
    radius_->setValue(48);
    radius_->setSuffix(" px");
    controls->addWidget(new QLabel(tr("Paint radius"), this));
    controls->addWidget(radius_);
    candidate_ = new QComboBox(this);
    candidate_->setObjectName("selectionCandidate");
    candidate_->addItems({"Automatic choice", "Alternative 1", "Alternative 2", "Alternative 3"});
    controls->addWidget(candidate_);
    candidate_->setVisible(!editing);
    sam_lock_ = new QLabel(tr("SAM locked · Clear paint to unlock"), this);
    sam_lock_->setObjectName("selectionSamLocked");
    sam_lock_->setProperty("sectionTitle", true);
    sam_lock_->hide();
    controls->addWidget(sam_lock_);
    auto *edges = new QPushButton("Refine edges…", this);
    edge_button_ = edges;
    edges->setObjectName("selectionEdges");
    connect(edges, &QPushButton::clicked, this, [this] {
        if (edge_controls_) {
            edge_controls_->window()->show();
            edge_controls_->window()->raise();
            return;
        }
        auto *dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle("Selection edges");
        dialog->resize(430, 610);
        auto *layout = new QVBoxLayout(dialog);
        auto *editor = new MaskEdgeControls(dialog);
        edge_controls_ = editor;
        layout->addWidget(editor);
        refreshEdgeControls();
        connect(editor, &MaskEdgeControls::changed, this, [this](const auto &f, const auto &e) {
            auto draft = history_[history_index_];
            draft.feather = f;
            draft.edges = e;
            commit(std::move(draft));
        });
        dialog->show();
    });
    controls->addStretch();
    auto *help = new QPushButton("?", this);
    help->setMaximumWidth(32);
    controls->addWidget(help);
    instructions_ = new QLabel(this);
    instructions_->setWordWrap(true);
    auto *instruction_row = new QHBoxLayout;
    instruction_row->addWidget(instructions_, 1);
    instruction_row->addWidget(edges);
    layout->addLayout(instruction_row);
    auto *matting = new QHBoxLayout;
    layout->addLayout(matting);
    const auto package = vitmatte_model_download();
    auto directory = qEnvironmentVariable("RAWDEV_VITMATTE_DIRECTORY");
    if (directory.isEmpty())
        directory = QSettings().value("segmentation/vitmatteDirectory").toString();
    const auto portable = QDir(QCoreApplication::applicationDirPath()).filePath("models/" + package.id);
    if (directory.isEmpty() && QFileInfo::exists(QDir(portable).filePath(package.filename)))
        directory = portable;
    matte_store_ = new ModelStore(directory, package, this);
    run_matte_ = new QPushButton(tr("Refine with ViTMatte"), this);
    run_matte_->setObjectName("runVitMatte");
    run_matte_->setToolTip(tr("Refine the edited mask, including painted edges, at original resolution."));
    matting->addWidget(run_matte_);
    matte_width_ = new QComboBox(this);
    matte_width_->setObjectName("vitMatteWidth");
    matte_width_->addItem(tr("Fine objects · ±16 px"), 16);
    matte_width_->addItem(tr("General · ±64 px"), 64);
    matte_width_->addItem(tr("Hair · ±160 px"), 160);
    const int savedBand = matte_width_->findData(history_.front().matte_radius);
    matte_width_->setCurrentIndex(savedBand >= 0 ? savedBand : 1);
    matte_width_->setToolTip(tr("Search on both sides of the mask. A wider band can recover hair but may lose thin objects."));
    matting->addWidget(matte_width_);
    fill_gaps_ = new QCheckBox(tr("Fill small gaps"), this);
    fill_gaps_->setObjectName("vitMatteFillGaps");
    fill_gaps_->setToolTip(tr("Fill enclosed holes up to 1,600 pixels in area before estimating edges."));
    fill_gaps_->setChecked(true);
    matting->addWidget(fill_gaps_);
    use_matte_ = new QCheckBox(this);
    use_matte_->setObjectName("useVitMatte");
    matting->addWidget(use_matte_);
    matting->addStretch();
    model_button_ = new QPushButton(tr("AI model…"), this);
    model_button_->setObjectName("vitMatteModel");
#ifdef Q_OS_MACOS
    const auto showPrecision = [this] {
        const auto format = matte_store_->halfPrecision() ? tr("FP16") : tr("FP32");
        model_button_->setToolTip(tr("Manage ViTMatte-B and change precision. Current format is %1.").arg(format));
    };
    showPrecision();
    connect(matte_store_, &ModelStore::changed, this, [this, showPrecision] {
        if (!matte_store_->busy())
            showPrecision();
    });
#endif
    matting->addWidget(model_button_);
    connect(model_button_, &QPushButton::clicked, this, &SegmentationDialog::showMatteModel);
    connect(run_matte_, &QPushButton::clicked, this, &SegmentationDialog::requestMatte);
    connect(use_matte_, &QCheckBox::toggled, this, [this](bool enabled) {
        auto draft = history_[history_index_];
        draft.edges.use_matte = enabled;
        commit(std::move(draft));
        refreshEdgeControls();
    });
    connect(matte_store_, &ModelStore::changed, this, [this] {
        if (!verifying_matte_ || matte_store_->busy())
            return;
        verifying_matte_ = false;
        if (matte_store_->state() == ModelStore::State::Ready)
            requestMatte();
        else {
            updateMatteControls();
            updateTool();
            status_->setText(matte_store_->message());
            updateOverlay();
            showMatteModel();
        }
    });
    auto *repairs = new QHBoxLayout;
    show_repairs_ = new QCheckBox("Show paint", this);
    show_repairs_->setObjectName("showSelectionRepairs");
    show_repairs_->setChecked(true);
    show_repairs_->setToolTip(tr("Gold and coral show paint on the current mask. Turn off to see the resulting coverage."));
    repairs->addWidget(show_repairs_);
    auto *key = new QLabel(QString("<font color='%1'>■</font> Selected &nbsp; "
                                    "<font color='%2'>■</font> Painted in &nbsp; "
                                    "<font color='%3'>■</font> Painted out")
                               .arg(automaticColor.name(), addColor.name(), eraseColor.name()), this);
    repairs->addWidget(key);
    connect(show_repairs_, &QCheckBox::toggled, key, &QWidget::setVisible);
    connect(show_repairs_, &QCheckBox::toggled, this, &SegmentationDialog::updateOverlay);
    repairs->addStretch();
    clear_repairs_ = new QPushButton("Clear paint", this);
    clear_repairs_->setObjectName("clearSelectionRepairs");
    connect(clear_repairs_, &QPushButton::clicked, this, [this] {
        auto draft = history_[history_index_];
        draft.activePaint().clear();
        commit(std::move(draft));
    });
    repairs->addWidget(clear_repairs_);
    layout->addLayout(repairs);
    connect(help, &QPushButton::clicked, this, [this, edges] {
        if (!edge_controls_)
            edges->click();
        if (edge_controls_)
            edge_controls_->showHelp();
    });
    canvas_ = new Viewport(this);
    canvas_->setObjectName("segmentationViewport");
    layout->addWidget(canvas_, 1);
    canvas_->setOverlaysVisible(presentation->overlaysVisible());
    connect(presentation, &Viewport::overlaysVisibilityChanged, canvas_, &Viewport::setOverlaysVisible);
    canvas_->setHdrEnabled(presentation->hdrEnabled());
    canvas_->setExportWhite(presentation->exportWhite());
    canvas_->setCustomWhite(presentation->customWhite());
    canvas_->setWhiteMode(presentation->whiteMode());
    if (photo.gpu_frame) {
        canvas_->setGpuFrame(photo.gpu_frame);
        const auto size =
            oriented_size(photo.gpu_frame->width, photo.gpu_frame->height, photo.gpu_frame->orientation);
        photo_size_ = QSizeF(size.width, size.height);
    } else if (photo.processed) {
        const auto &image = *photo.processed;
        View view{1000, 700, image.width * .5, image.height * .5, 1};
        canvas_->setFrame(to_srgb(image), view, image.width, image.height, photo.orientation,
                          to_linear_surface(image));
        const auto size = oriented_size(image.width, image.height, photo.orientation);
        photo_size_ = QSizeF(size.width, size.height);
    }
    canvas_->setMaskGeometry(std::make_shared<MaskGeometry>(spatial_frame(photo.metadata), space_));
    canvas_->setMasks({}, 0, 0, true, false);
    canvas_->installEventFilter(this);
    connect(canvas_, &Viewport::maskCreated, this, [this](MaskShape shape) {
        if (state_->existing && !refined_.pixels)
            return;
        const RepairMap map(state_->existing, projection_);
        const auto center = shape.points.front();
        const auto origin = map(center);
        const auto right = map({center.x + (center.x + 1 > photo_size_.width() ? -1.f : 1.f), center.y});
        const auto below = map({center.x, center.y + (center.y + 1 > photo_size_.height() ? -1.f : 1.f)});
        MaskRepair repair;
        repair.radius_x = shape.radius * std::hypot(right.x - origin.x, below.x - origin.x);
        repair.radius_y = shape.radius * std::hypot(right.y - origin.y, below.y - origin.y);
        repair.erase = toolIndex() == 3;
        repair.softness = 0;
        for (const auto &point : shape.points)
            repair.points.push_back(map(point));
        auto draft = history_[history_index_];
        draft.activePaint().push_back(std::move(repair));
        try {
            validate_repairs(draft.activePaint());
        } catch (const std::exception &error) {
            status_->setText(QString::fromUtf8(error.what()));
            return;
        }
        commit(std::move(draft));
    });
    connect(canvas_, &Viewport::maskToolFinished, this, &SegmentationDialog::updateTool);
    connect(tool_, &QComboBox::currentIndexChanged, this, &SegmentationDialog::updateTool);
    connect(radius_, &QSpinBox::valueChanged, this, &SegmentationDialog::updateTool);
    connect(candidate_, &QComboBox::currentIndexChanged, this, [this](int choice) {
        auto draft = history_[history_index_];
        if (draft.samLocked()) {
            const QSignalBlocker block(candidate_);
            candidate_->setCurrentIndex(draft.candidate + 1);
            return;
        }
        draft.candidate = choice - 1;
        commit(std::move(draft));
    });
    auto *bottom = new QHBoxLayout;
    layout->addLayout(bottom);
    auto *showOverlays = new QCheckBox("Show overlays", this);
    showOverlays->setObjectName("selectionShowOverlays");
    showOverlays->setChecked(canvas_->overlaysVisible());
    showOverlays->setToolTip(tr("Show or hide prompts, brush outlines and the selection fill. "
                                "Enable overlays to edit the selection."));
    instruction_row->insertWidget(1, showOverlays);
    connect(showOverlays, &QCheckBox::toggled, presentation, &Viewport::setOverlaysVisible);
    connect(canvas_, &Viewport::overlaysVisibilityChanged, showOverlays, &QCheckBox::setChecked);
    if (!presentation->window()->findChild<QAction *>("showOverlays")) {
        auto *overlayShortcut = new QShortcut(QKeySequence("Ctrl+H"), this);
        overlayShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(overlayShortcut, &QShortcut::activated, showOverlays, &QCheckBox::toggle);
    }
    connect(canvas_, &Viewport::overlaysVisibilityChanged, this, &SegmentationDialog::updateInstructions);
    undo_ = new QPushButton("Undo", this);
    undo_->setObjectName("selectionUndo");
    bottom->addWidget(undo_);
    redo_ = new QPushButton("Redo", this);
    redo_->setObjectName("selectionRedo");
    bottom->addWidget(redo_);
    connect(undo_, &QPushButton::clicked, this, [this] { undo(-1); });
    connect(redo_, &QPushButton::clicked, this, [this] { undo(1); });
    auto *fit = new QPushButton("Fit", this);
    bottom->addWidget(fit);
    connect(fit, &QPushButton::clicked, canvas_, &Viewport::fit);
    auto *actual = new QPushButton("100%", this);
    bottom->addWidget(actual);
    connect(actual, &QPushButton::clicked, this, [this] { canvas_->setZoom(1); });
    bottom->addWidget(new QLabel("Overlay", this));
    opacity_ = new QSlider(Qt::Horizontal, this);
    opacity_->setObjectName("selectionOpacity");
    opacity_->setRange(0, 80);
    opacity_->setValue(35);
    opacity_->setMaximumWidth(130);
    bottom->addWidget(opacity_);
    connect(opacity_, &QSlider::valueChanged, this, &SegmentationDialog::updateOverlay);
    bottom->addStretch();
    auto *cancel = new QPushButton("Cancel", this);
    bottom->addWidget(cancel);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    apply_ = new QPushButton(editing ? "Apply fixes" : "Create adjustment set", this);
    apply_->setToolTip(editing ? "Update the selected mask in place." : "Save the selection and fixes as one mask.");
    apply_->setObjectName("selectionApply");
    bottom->addWidget(apply_);
    connect(apply_, &QPushButton::clicked, this, [this] {
        if (!busy()) {
            emit selectionReady(selection());
            accept();
        }
    });
    status_ = new QLabel(editing ? tr("Preparing selection…") : tr("Loading local model…"), this);
    status_->setObjectName("selectionStatus");
    status_->setWordWrap(true);
    layout->addWidget(status_);
    connect(&matte_watcher_, &QFutureWatcher<MatteResult>::finished, this, [this, key] {
        const auto result = matte_watcher_.result();
        matting_ = false;
        if (state_->stopped)
            return;
        updateMatteControls();
        updateTool();
        if (state_->stop_matte || !result.alpha.pixels) {
            status_->setText(state_->stop_matte ? tr("Refinement stopped. Selection unchanged.") : result.error);
            updateOverlay();
            return;
        }
        auto draft = history_[history_index_];
        draft.matte = result.alpha;
        draft.paint_input = !draft.repairs.empty();
        // The paint legend is useful during editing, but hides the estimated edge.
        if (!draft.repairs.empty()) {
            const QSignalBlocker block(show_repairs_);
            show_repairs_->setChecked(false);
            key->hide();
        }
        draft.matte_radius = result.radius;
        draft.edges.use_matte = true;
        commit(std::move(draft));
        refreshEdgeControls();
    });
    connect(&watcher_, &QFutureWatcher<Work>::finished, this, [this] {
        const auto work = watcher_.result();
        running_ = false;
        if (work.generation != generation_) {
            start();
            return;
        }
        if (!work.error.isEmpty()) {
            status_->setText(work.error);
            apply_->setEnabled(false);
            updateMatteControls();
            return;
        }
        projection_ = work.projection;
        refined_ = work.raster;
        source_ = work.source;
        prediction_valid_ = true;
        if (!tool_->isEnabled()) {
            tool_->setEnabled(true);
            updateTool();
        }
        status_->setText(state_->existing ? tr("Paint in to fill gaps. Paint out to remove unwanted areas.")
                             : QString("%1 · Image prepared in %2 ms · Selection %3 ms · Edge processing %4 ms")
                             .arg(work.device.section(" · ", 0, 0))
                             .arg(work.encode_ms)
                             .arg(work.predict_ms)
                             .arg(work.refine_ms));
        status_->setToolTip(work.device);
        if (history_[history_index_].edges.use_matte)
            status_->setText(tr("ViTMatte edges · Paint corrects only the pixels you touch."));
        updateOverlay();
    });
    connect(&overlay_watcher_, &QFutureWatcher<OverlayWork>::finished, this, [this] {
        const auto work = overlay_watcher_.result();
        overlay_running_ = false;
        if (state_->stopped)
            return;
        if (work.generation != overlay_generation_->load()) {
            updateOverlay();
            return;
        }
        updateMatteControls();
        if (!work.error.isEmpty()) {
            status_->setText(work.error);
            apply_->setEnabled(false);
            return;
        }
        std::vector<std::pair<QPointF, bool>> points;
        if (!history_[history_index_].samLocked())
            for (const auto &p : history_[history_index_].points)
                points.emplace_back(p.position, p.include);
        displayed_overlay_ = work.image;
        canvas_->setSegmentationOverlay(displayed_overlay_, std::move(points));
        apply_->setEnabled(!busy() && prediction_valid_ && work.covered);
    });
    auto *timer = new QTimer(this);
    timer->setInterval(200);
    connect(timer, &QTimer::timeout, this, [this] {
        if (matting_) {
            if (state_->stop_matte)
                status_->setText(tr("Stopping refinement…"));
            else if (state_->total > 0)
                status_->setText(tr("ViTMatte · Refining tile %1 of %2…")
                    .arg(std::min(state_->completed.load()+1, state_->total.load())).arg(state_->total.load()));
            else
#ifdef Q_OS_MACOS
                status_->setText(tr("Preparing ViTMatte · The first Core ML compilation can take a minute or two."));
#else
                status_->setText(tr("ViTMatte · Preparing image and model…"));
#endif
            return;
        }
        if (!running_)
            return;
        const QStringList labels{
            "Preparing…",           "Loading local model…", "Preparing photograph on GPU…",
            "Encoding photograph…", "Updating selection…",  "Refining mask edges…"};
        status_->setText(labels[std::clamp(state_->stage.load(), 0, 5)]);
    });
    timer->start();
    updateTool();
    updateOverlay();
    QTimer::singleShot(0, this, [this] {
        canvas_->fit();
        requestPrediction();
    });
}
SegmentationDialog::~SegmentationDialog() {
    state_->stopped = true;
    ++*overlay_generation_;
}
bool SegmentationDialog::busy() const {
    return running_ || overlay_running_ || matting_ || verifying_matte_;
}
void SegmentationDialog::refreshEdgeControls() {
    const auto &draft = history_[history_index_];
    if (edge_controls_)
        edge_controls_->setSettings(draft.feather, draft.edges, true, true, draft.matte_radius);
}
void SegmentationDialog::updateMatteControls() {
    const auto &draft = history_[history_index_];
    const bool locked = matting_ || verifying_matte_;
    const bool samLocked = draft.samLocked();
    updateInstructions();
    const bool available = prediction_valid_ && (state_->existing || !draft.points.empty() || !draft.repairs.empty());
    run_matte_->setText(matting_ ? tr("Stop refinement") : tr("Refine with ViTMatte"));
    run_matte_->setEnabled(matting_ ? !state_->stop_matte : (available && !busy()));
    model_button_->setEnabled(!locked);
    opacity_->setEnabled(!locked);
    show_repairs_->setEnabled(!locked);
    matte_width_->setEnabled(!locked);
    fill_gaps_->setEnabled(!locked);
    use_matte_->setVisible(bool(draft.matte.pixels));
    const QSignalBlocker block(use_matte_);
    use_matte_->setText(tr("Use AI edges (±%1 px)").arg(draft.matte_radius));
    use_matte_->setChecked(draft.edges.use_matte);
    use_matte_->setEnabled(!locked);
    if (edge_controls_)
        edge_controls_->setEnabled(!locked);
    edge_button_->setEnabled(!locked);
    candidate_->setEnabled(!locked && !samLocked);
    sam_lock_->setText(draft.edges.use_matte ? tr("Matte locked · Local touch-ups")
                                              : tr("SAM locked · Clear paint to unlock"));
    sam_lock_->setVisible(draft.edges.use_matte || (!state_->existing && samLocked));
    if (!state_->existing) {
        auto *model = qobject_cast<QStandardItemModel *>(tool_->model());
        for (int i : {0, 1})
            model->item(i)->setEnabled(!samLocked);
        if (samLocked && toolIndex() < 2)
            tool_->setCurrentIndex(!draft.activePaint().empty() && draft.activePaint().back().erase ? 3 : 2);
    }
    tool_->setEnabled(!locked && (!state_->existing || bool(refined_.pixels)));
    undo_->setEnabled(!locked && history_index_ > 0);
    redo_->setEnabled(!locked && history_index_ + 1 < history_.size());
    clear_repairs_->setText(draft.edges.use_matte ? tr("Clear touch-ups") : tr("Clear paint"));
    clear_repairs_->setToolTip(draft.edges.use_matte ? tr("Restore the refined matte without changing the SAM mask.")
                                                    : tr("Remove input paint and restore the automatic selection."));
    clear_repairs_->setEnabled(!locked && !draft.activePaint().empty());
    if (locked) {
        apply_->setEnabled(false);
        canvas_->setMaskTool({});
    }
}
void SegmentationDialog::showMatteModel() {
    if (!matte_dialog_) {
        matte_dialog_ = new ModelDialog(matte_store_, this);
        matte_dialog_->setWindowModality(Qt::WindowModal);
        matte_dialog_->setAttribute(Qt::WA_DeleteOnClose);
        connect(matte_dialog_, &ModelDialog::useModel, this, [this] {
            if (!qEnvironmentVariableIsSet("RAWDEV_VITMATTE_DIRECTORY"))
                QSettings().setValue("segmentation/vitmatteDirectory", matte_store_->directory());
            if (!busy() && run_matte_->isEnabled())
                requestMatte();
        });
    }
    matte_dialog_->show();
    matte_dialog_->raise();
}
void SegmentationDialog::requestMatte() {
    if (matting_) {
        state_->stop_matte = true;
        updateMatteControls();
        return;
    }
    if (busy() || !prediction_valid_ || !refined_.pixels)
        return;
    if (matte_store_->state() != ModelStore::State::Ready) {
        if (!QFileInfo::exists(matte_store_->weightsPath()) ||
            matte_store_->state() == ModelStore::State::Error) {
            showMatteModel();
            return;
        }
        verifying_matte_ = true;
        updateMatteControls();
        status_->setText(tr("Verifying ViTMatte-B…"));
        matte_store_->verify();
        return;
    }
    matting_ = true;
    state_->stop_matte = false;
    state_->completed = state_->total = 0;
    updateMatteControls();
    const int radius = matte_width_->currentData().toInt();
    const bool fill = fill_gaps_->isChecked();
    const auto state = state_;
    const auto weights = matte_store_->weightsPath();
    auto source = source_;
    source.matte = {};
    source.matte_radius = 0;
    source.matte_repairs.clear();
    source.paint_input = !source.repairs.empty();
    matte_watcher_.setFuture(QtConcurrent::run(mask_refinement_pool(),
        [state, weights, source, radius, fill, size = photo_size_.toSize(), previous = source_.matte.pixels ? source_.matte : refined_] {
            MatteResult result;
            result.radius = radius;
            const auto cancel = [&] { return state->stopped || state->stop_matte; };
            try {
                check_cancelled(cancel);
                const float holeDiameter = 2.f * std::sqrt(1600.5f / std::acos(-1.f));
                const auto seed = refine_mask(source, {fill,false,holeDiameter,8,0}, {}, cancel);
                cv::Mat hidden;
                const auto photo = state->matteReference(size, {seed.width,seed.height}, hidden, cancel);
                check_cancelled(cancel);
                if (!state->matte || state->matte_path != weights) {
                    state->matte.reset();
                    state->matte = std::make_unique<VitMatte>(weights, cancel);
                    state->matte_path = weights;
                }
                result.alpha = state->matte->refine(photo, seed, radius, cancel, [&](int done, int total) {
                    state->total = total;
                    state->completed = done;
                });
                if (!hidden.empty()) {
                    auto merged = std::make_shared<std::vector<uchar>>(*result.alpha.pixels);
                    for (int row = 0; row < seed.height; ++row) {
                        check_cancelled(cancel);
                        const auto *skip = hidden.ptr<uchar>(row);
                        for (int col = 0; col < seed.width; ++col)
                            if (skip[col]) {
                                const auto index = size_t(row)*seed.width+col;
                                (*merged)[index] = previous.pixels->at(index);
                            }
                    }
                    result.alpha.pixels = std::move(merged);
                }
            } catch (const Cancelled &) {
                result.alpha = {};
            } catch (const std::exception &error) {
                state->matte.reset();
                result.alpha = {};
                result.error = tr("ViTMatte failed: %1").arg(QString::fromUtf8(error.what()));
            }
            return result;
        }));
}
int SegmentationDialog::toolIndex() const {
    return tool_->currentIndex() + (state_->existing ? 2 : 0);
}
void SegmentationDialog::updateInstructions() {
    if (!canvas_->overlaysVisible()) {
        instructions_->setText(tr("Overlays hidden · Enable Show overlays to place points or draw"));
        return;
    }
    const auto &draft = history_[history_index_];
    const bool paint = state_->existing || !draft.repairs.empty() || toolIndex() >= 2;
    if (draft.edges.use_matte) {
        instructions_->setText(tr("Paint in or out to correct the matte locally. Turn off AI edges to see the SAM mask."));
        return;
    }
#ifdef Q_OS_MACOS
    const auto hint = paint ? tr("Paint edits the mask before edge refinement")
                            : tr("Click to include · Option-click to exclude");
    instructions_->setText(hint + tr(" · Pan to move · ⌘Z to undo · ⇧⌘Z to redo"));
#else
    const auto hint = paint ? tr("Paint edits the mask before edge refinement")
                            : tr("Click to include · Alt-click / right-click to exclude");
    instructions_->setText(hint + tr(" · Middle-drag to pan · Ctrl+Z to undo · Ctrl+Y to redo"));
#endif
}
void SegmentationDialog::updateTool() {
    updateInstructions();
    // The viewport supplies a pointer path for the active mask, without creating a brush mask.
    const bool paint = tool_->isEnabled() && (toolIndex() == 2 || toolIndex() == 3);
    radius_->setEnabled(paint);
    canvas_->setRepairColor(paint ? (toolIndex() == 3 ? eraseColor : addColor) : QColor{});
    canvas_->setMaskTool(paint ? "brush" : "", float(radius_->value()), 0);
}
bool SegmentationDialog::eventFilter(QObject *object, QEvent *event) {
    if (object != canvas_ || matting_ || verifying_matte_)
        return QDialog::eventFilter(object, event);
    if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (canvas_->draftMaskPoints() == 0 &&
            (key->matches(QKeySequence::Undo) || key->matches(QKeySequence::Redo))) {
            if (event->type() == QEvent::KeyPress)
                undo(key->matches(QKeySequence::Undo) ? -1 : 1);
            key->accept();
            return true;
        }
    }
    if (canvas_->overlaysVisible() && event->type() == QEvent::MouseButtonPress &&
        toolIndex() < 2) {
        if (history_[history_index_].samLocked())
            return true;
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::LeftButton || mouse->button() == Qt::RightButton) {
            const auto p = canvas_->imageAt(mouse->position());
            if (QRectF(QPointF(), photo_size_).contains(p)) {
                auto draft = history_[history_index_];
                if (draft.points.size() < 128) {
                    draft.points.push_back({p, toolIndex() == 0 &&
                                                   mouse->button() != Qt::RightButton &&
                                                   !(mouse->modifiers() & Qt::AltModifier)});
                    commit(std::move(draft));
                }
            }
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}
void SegmentationDialog::commit(Draft draft) {
    const auto &previous = history_[history_index_];
    const bool newMask = draft.points != previous.points || draft.candidate != previous.candidate;
    if (newMask && previous.samLocked())
        return;
    const bool painting = draft.repairs != previous.repairs;
    if (painting)
        draft.paint_input = !draft.repairs.empty();
    // Input changes invalidate the matte. Touch-ups leave that input and its result intact.
    if (newMask || painting) {
        draft.matte = {};
        draft.matte_radius = 0;
        draft.matte_repairs.clear();
        draft.edges.use_matte = false;
    }
    history_.resize(history_index_ + 1);
    history_.push_back(std::move(draft));
    ++history_index_;
    if (newMask || painting)
        refreshEdgeControls();
    requestPrediction();
    updateOverlay();
}
void SegmentationDialog::undo(int direction) {
    if ((direction < 0 && !history_index_) || (direction > 0 && history_index_ + 1 == history_.size()))
        return;
    const auto &prior = history_[history_index_];
    history_index_ = size_t(int(history_index_) + direction);
    const auto &draft = history_[history_index_];
    {
        const QSignalBlocker block(candidate_);
        candidate_->setCurrentIndex(history_[history_index_].candidate + 1);
    }
    refreshEdgeControls();
    if (prior.repairs != draft.repairs || prior.matte_repairs != draft.matte_repairs ||
        prior.points != draft.points || prior.candidate != draft.candidate ||
        prior.feather != draft.feather || prior.edges != draft.edges || prior.matte.pixels != draft.matte.pixels)
        requestPrediction();
    updateOverlay();
}
void SegmentationDialog::requestPrediction() {
    prediction_valid_ = false;
    ++generation_;
    state_->generation = generation_;
    if (!running_)
        start();
    apply_->setEnabled(false);
}
void SegmentationDialog::start() {
    running_ = true;
    const auto state = state_;
    const auto draft = history_[history_index_];
    const auto points = draft.points;
    const auto size = photo_size_;
    const auto generation = generation_;
    watcher_.setFuture(QtConcurrent::run(mask_refinement_pool(), [state, draft, points, size, generation] {
        Work work;
        work.generation = generation;
        try {
            if (state->stopped)
                return work;
            if (state->existing) {
                state->stage = 5;
                const auto cancel = [&] { return state->stopped || state->generation != generation; };
                const auto &target = *state->existing;
                if (target.space != state->space) {
                    if (!state->mapping)
                        state->mapping = std::make_unique<MaskGeometry>(spatial_frame(state->photo.metadata), state->space);
                    work.projection = state->mapping->field(target.space, cancel);
                }
                work.source = target.source;
                work.source.repairs = draft.repairs;
                work.source.matte_repairs = draft.matte_repairs;
                work.source.paint_input = draft.paint_input;
                work.source.matte = draft.matte;
                work.source.matte_radius = draft.matte_radius;
                if (target.source.repairs == draft.repairs && target.source.matte_repairs == draft.matte_repairs &&
                    target.edges == draft.edges &&
                    target.feathering == draft.feather && target.source.matte.pixels == draft.matte.pixels)
                    work.raster = target.raster;
                else
                    work.raster = state->refinement.refine(work.source, draft.edges, draft.feather, cancel);
                return work;
            }
            if (!state->engine) {
                state->stage = 1;
                state->engine = std::make_unique<SamEngine>(state->weights);
            }
            if (state->stopped)
                return work;
            if (!state->encoded) {
                state->stage = 2;
                QElapsedTimer timing;
                timing.start();
                const auto input = segmentation_preview(state->photo.gpu_frame, state->photo.processed.get(),
                                                        state->photo.orientation);
                if (state->stopped)
                    return work;
                state->stage = 3;
                state->engine->encode(input);
                const auto reference =
                    segmentation_preview(state->photo.gpu_frame, state->photo.processed.get(),
                                         state->photo.orientation, size.toSize())
                        .convertToFormat(QImage::Format_Grayscale8);
                auto pixels = std::make_shared<std::vector<unsigned char>>(size_t(reference.width()) *
                                                                           reference.height());
                for (int y = 0; y < reference.height(); ++y)
                    std::memcpy(pixels->data() + size_t(y) * reference.width(), reference.constScanLine(y),
                                reference.width());
                state->guide = {reference.width(), reference.height(), pixels};
                state->encoded = true;
                state->encode_ms = timing.elapsed();
            }
            if (state->stopped)
                return work;
            state->stage = 4;
            QElapsedTimer timing;
            timing.start();
            if (points != state->points) {
                state->prediction = state->engine->predict(points, size);
                state->points = points;
            }
            work.predict_ms = timing.elapsed();
            timing.restart();
            state->stage = 5;
            const auto &prediction = state->prediction;
            if (!prediction.sources.empty()) {
                int choice = draft.candidate;
                if (choice < 0 || choice >= int(prediction.sources.size()))
                    choice =
                        int(std::max_element(prediction.scores.begin(), prediction.scores.end()) -
                            prediction.scores.begin());
                work.source = prediction.sources[choice];
                work.source.guide = state->guide;
            } else {
                work.source = {1, 1, true, std::make_shared<const std::vector<float>>(1, -10.f), state->guide};
            }
            work.source.matte = draft.matte;
            work.source.matte_radius = draft.matte_radius;
            work.source.repairs = draft.repairs;
            work.source.matte_repairs = draft.matte_repairs;
            work.source.paint_input = draft.paint_input;
            if (points.empty() && draft.repairs.empty())
                work.raster = {};
            else
                work.raster = state->refinement.refine(work.source, draft.edges, draft.feather, [&] {
                    return state->stopped || state->generation != generation;
                });
            work.refine_ms = timing.elapsed();
            work.encode_ms = state->encode_ms;
            work.device = state->engine->device();
        } catch (const std::exception &e) {
            work.error = QString::fromUtf8(e.what());
        }
        return work;
    }));
}
std::vector<MaskShape> SegmentationDialog::selection() const {
    const auto &draft = history_[history_index_];
    if (!prediction_valid_ || busy() || !refined_.pixels ||
        (!state_->existing && draft.points.empty() && draft.repairs.empty()))
        return {};
    MaskShape shape;
    if (state_->existing)
        shape = *state_->existing;
    else {
        shape.kind = "raster";
        shape.feather = 0;
        shape.anchored = true;
        shape.space = space_;
        shape.points = {{0, 0}, {float(photo_size_.width()), float(photo_size_.height())}};
    }
    shape.raster = refined_;
    shape.source = source_;
    shape.feathering = draft.feather;
    shape.edges = draft.edges;
    return {std::move(shape)};
}
void SegmentationDialog::updateOverlay() {
    const auto &draft = history_[history_index_];
    ++*overlay_generation_;
    std::vector<std::pair<QPointF, bool>> points;
    if (!draft.samLocked())
        for (const auto &point : draft.points)
            points.emplace_back(point.position, point.include);
    canvas_->setSegmentationOverlay(displayed_overlay_, std::move(points));
    apply_->setEnabled(false);
    undo_->setEnabled(history_index_ > 0);
    redo_->setEnabled(history_index_ + 1 < history_.size());
    updateMatteControls();
    if (overlay_running_ || !prediction_valid_)
        return;
    if (!state_->existing && draft.points.empty() && draft.repairs.empty()) {
        displayed_overlay_ = {};
        canvas_->setSegmentationOverlay({});
        return;
    }
    const auto token = overlay_generation_;
    const int generation = token->load(), opacity = opacity_->value();
    const bool mark = show_repairs_->isChecked() && !draft.activePaint().empty();
    MaskSource marks;
    if (mark) {
        marks.guide = source_.guide;
        marks.repairs = draft.activePaint();
    }
    const RepairMap mapping(state_->existing, projection_);
    overlay_running_ = true;
    updateMatteControls();
    overlay_watcher_.setFuture(QtConcurrent::run(mask_refinement_pool(),
        [base = refined_, source = std::move(marks), token, generation, opacity, size = photo_size_.toSize(), mark, mapping] {
            OverlayWork work;
            work.generation = generation;
            const auto cancelled = [&] { return token->load() != generation; };
            try {
                if (cancelled())
                    return work;
                const auto &alpha = *base.pixels;
                const auto paint = mark ? paint_stencil(source, cancelled) : RasterMask{};
                work.covered = std::any_of(alpha.begin(), alpha.end(), [](auto value) { return value != 0; });
                work.image = QImage(size, QImage::Format_Indexed8);
                if (work.image.isNull())
                    throw std::runtime_error("Unable to allocate the selection overlay");
                QList<QRgb> palette;
                for (int index = 0; index < 256; ++index) {
                    const auto color = !mark || index < 128 ? automaticColor : index < 192 ? addColor : eraseColor;
                    const int level = !mark ? index : index < 128 ? index * 255 / 127 : (index % 64) * 255 / 63;
                    palette.append(qRgba(color.red(), color.green(), color.blue(), level * opacity / 100));
                }
                work.image.setColorTable(palette);
                auto *dest = work.image.bits();
                const auto stride = work.image.bytesPerLine();
                const bool direct = mapping.identity() && size.width() == base.width && size.height() == base.height;
                cv::parallel_for_(cv::Range(0, size.height()), [&](const cv::Range &rows) {
                    for (int row = rows.start; row < rows.end; ++row) {
                        if (cancelled())
                            return;
                        auto *line = dest + row * stride;
                        if (!mark && direct) {
                            std::memcpy(line, alpha.data() + size_t(row) * base.width, base.width);
                            continue;
                        }
                        for (int col = 0; col < size.width(); ++col) {
                            size_t offset = size_t(row) * base.width + col;
                            if (!direct) {
                                const auto point = mapping({col + .5f, row + .5f});
                                if (!(point.x >= 0 && point.x < base.width && point.y >= 0 && point.y < base.height)) {
                                    line[col] = 0;
                                    continue;
                                }
                                offset = size_t(point.y) * base.width + int(point.x);
                            }
                            const int value = alpha[offset];
                            const int stroke = paint.pixels ? (*paint.pixels)[offset] : 127;
                            line[col] = static_cast<uchar>(!mark ? value : stroke == 127 ? value / 2
                                : stroke == 255 ? 191 : 255);
                        }
                    }
                });
            } catch (const std::exception &error) {
                work.error = QString::fromUtf8(error.what());
            }
            return work;
        }));
}
}
