#include "adjustment_panel.hpp"
#ifdef Q_OS_MACOS
#include "../src/platform/macos/reference_presets.hpp"
#include "../src/platform/macos/preferred_presets.hpp"
#include <QTableWidget>
#endif
#include "bracket_dialog.hpp"
#include "pixelshift_dialog.hpp"
#include "pixel_editor.hpp"
#include <QClipboard>
#include <QProcess>
#include <QLineEdit>
#include "curve_editor.hpp"
#include "export_dialog.hpp"
#include "mask_edge_controls.hpp"
#include "mask_panel.hpp"
#include "gradient_editor.hpp"
#include "model_store.hpp"
#include "project_storage.hpp"
#include "project_codec.hpp"
#include <QCryptographicHash>
#include "scopes.hpp"
#include "segmentation_dialog.hpp"
#include "vitmatte.hpp"
#include "theme.hpp"
#include "export_internal.hpp"
#include "estimate_dialog.hpp"
#include <random>
#include "window.hpp"
#include <QAction>
#include <QAbstractItemView>
#include <QStyleOptionComboBox>
#include <QCheckBox>
#include <QColorSpace>
#include <QColorDialog>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QMenu>
#include <QMenuBar>
#include <QToolBar>
#include <QStyleOptionToolButton>
#include <QOperatingSystemVersion>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QImageReader>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QWindow>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOptionSpinBox>
#include <QElapsedTimer>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QtEndian>
#include <qfloat16.h>
#include <bit>
#include <algorithm>
#include <cmath>
#include <exiv2/exiv2.hpp>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../src/platform/windows/sdr_white.hpp"
#include <dxgi1_6.h>
#include <dwmapi.h>
#include <wrl/client.h>
#undef small
#include <thread>
#endif

using namespace rawdev;
using namespace rawdev::gui;
#ifdef Q_OS_MACOS
bool macDialogHeaderMatches(QWidget &dialog);
bool macProjectPickerFilter();
QString checkMacHeader(QMainWindow &window, QToolBar &toolbar, QWidget &firstTool);
void clickMacHeaderTool(QWidget &tool);
#endif
namespace {
QImage sdrWindowSnapshot(MainWindow &window) {
    auto result = window.grab().toImage();
    QPainter painter(&result);
    painter.drawImage(window.viewport()->mapTo(&window, QPoint()), window.viewport()->sdrSnapshot());
    painter.end();
    return result;
}
float presentationScale(const Viewport &canvas) {
#ifdef Q_OS_MACOS
    const auto white = canvas.displayInfo().white_nits;
    return canvas.hdrActive() && white > 0 ? canvas.photoWhiteNits() / white : 1.f;
#else
    return canvas.photoWhiteNits() / 80.f;
#endif
}
QString workflowPhoto() {
    return qEnvironmentVariable("RAWDEV_TEST_WORKFLOW_RAW",
                                QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/TestImages/Building_In_Sunset.ARW");
}
void prepareTestWindow(QWidget &window) {
    if (!qEnvironmentVariableIsSet("RAWDEV_VISIBLE_TESTS"))
        window.setAttribute(Qt::WA_DontShowOnScreen);
}
void clickComboRow(QComboBox *combo, int row) {
    auto *list = combo->view();
    const auto index = combo->model()->index(row, 0);
    list->scrollTo(index);
    const auto pos = list->visualRect(index).center();
    QVERIFY(list->viewport()->rect().contains(pos));
    QMouseEvent move(QEvent::MouseMove, pos, list->viewport()->mapToGlobal(pos),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &move);
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, pos, QApplication::doubleClickInterval() + 10);
    QTRY_VERIFY(!list->isVisible());
}
std::optional<Rgb> sourceAtPixel(const Viewport &canvas, const Image &image, int orientation, int x, int y) {
    const auto display = canvas.imageAt(QPointF(x + .5, y + .5) / canvas.devicePixelRatioF());
    const auto sensor = display_to_sensor({std::floor(display.x()) + .5, std::floor(display.y()) + .5},
                                          image.width, image.height, orientation);
    const int sx = int(std::floor(sensor.x)), sy = int(std::floor(sensor.y));
    if (sx < 0 || sy < 0 || sx >= image.width || sy >= image.height)
        return {};
    return image.pixels[std::size_t(sy) * image.width + sx];
}
}
class DesktopTests : public QObject {
    Q_OBJECT
  public:
    static void initMain() { configure_ui_font_backend(); }

  private slots:
#ifdef Q_OS_WIN
    void curve_band() {
        CurveCanvas canvas;
        canvas.setCurve({{0, .5f}, {.5f, .7f}, {1, .5f}}, 4, 4 + LumaSat, CurveInterpolation::LocalSmooth);
        QVERIFY(canvas.addPointAt(.5f));
        const auto original = canvas.curve();
        const auto natural = canvas.pointInfluence(0);
        const auto narrow = canvas.pointInfluence(.125f);
        QCOMPARE(canvas.curve(), original);
        QVERIFY(natural[1024] > 0 && narrow[1024] == 0);
        QVERIFY(narrow[2048] > .99f && narrow[1840] > 0 && narrow[1840] < 1);
        QSignalSpy edits(&canvas, &CurveCanvas::changed);
        QVERIFY(canvas.anchorBand(.125f));
        QCOMPARE(edits.count(), 1);
        QCOMPARE(canvas.selectedPoint(), 2);
        QCOMPARE(canvas.curve().at(1), (CurvePoint{.375f, .5f}));
        QCOMPARE(canvas.curve().at(3), (CurvePoint{.625f, .5f}));
        QCOMPARE(canvas.pointInfluence(0), narrow);
        QVERIFY(!canvas.anchorBand(.25f));
        canvas.setCurve({{0, .55f}, {1, .55f}}, 4, 4 + HueSat, CurveInterpolation::LocalSmooth);
        QVERIFY(canvas.addPointAt(0));
        QVERIFY(canvas.anchorBand(.1f));
        const auto seam = canvas.pointInfluence(0);
        QVERIFY(seam.front() > .99f && seam.back() > .99f && seam[2048] == 0);
        QCOMPARE(canvas.curve().front().y, canvas.curve().back().y);
    }
    void curve_influence_preview() {
        RawFrame raw;
        raw.width = 821;
        raw.height = 71;
        raw.metadata = {{"orientation_libraw", 0}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto image = std::make_shared<Image>(raw.width, raw.height);
        const auto orange = srgb_to_rec2020({1.1f, .6f, .22f});
        std::fill(image->pixels.begin(), image->pixels.end(), orange);
        image->pixels[12] = {.5f, .5f, .5f};
        MaskShape box;
        box.points = {{720, 8}, {810, 63}};
        box.feather = 0;
        MaskGroup first;
        first.shapes = {box};
        first.protect = true;
        first.opacity = .3f;
        first.grade.exposure = .6f;
        MaskGroup second = first;
        second.id = 2;
        second.protect = false;
        second.opacity = .5f;
        second.grade.exposure = -.1f;
        Edits edits;
        edits.masks = {first, second};
        edits.grade.exposure = .5f;
        edits.grade.curves_enabled = true;
        edits.grade.curves.channels[0] = {{0, 0}, {.4f, .3f}, {1, 1}};
        GpuProcessor gpu;
        auto frame = gpu.process(image, edits, raw, {500, 300, 400, 35, 1}, false, {}, true);
        QVERIFY(frame.frame);
        for (int channel : {0, 1, 4 + LumaSat, 4 + HueHue, 4 + SatSat}) {
            const auto preview = gpu.curvePreview(edits, raw, frame, 2, channel, {});
            QCOMPARE(preview->photo.size(), QSize(821, 71));
            const auto &point = preview->samples[25 * 821 + 780];
            QVERIFY(std::abs(point.coverage - .35f) < 1e-5);
            QCOMPARE(preview->samples[25 * 821 + 480].coverage, 0.f);
            auto expected = gpu.sampleCurve(edits, raw, 2, channel, 780, 25);
            if (channel <= 4)
                expected = std::log1p(expected) / std::log1p(second.grade.curves.range);
            QVERIFY(std::abs(point.input - expected) < .0001f);
        }
        const auto global = gpu.curvePreview(edits, raw, frame, 0, 4 + HueSat, {});
        QVERIFY(global->samples[12].coverage < .001f);
        QVERIFY(global->samples[13].coverage > .999f);
    }
    void layer_sidebar() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        const auto path = workflowPhoto();
        if (!QFileInfo::exists(path)) QSKIP("A workflow RAW is required");
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto single = directory.filePath("selective.rawproc.json");
        auto *curves = window.findChild<QAction *>("curvesAction");
        QVERIFY(curves);
        curves->trigger();
        auto *dialog = window.findChild<CurveDialog *>("curveDialog");
        QVERIFY(dialog);
        auto *mode = dialog->findChild<QComboBox *>("curveMode");
        auto *preview = dialog->findChild<QCheckBox *>("previewAffectedColors");
        auto *band = dialog->findChild<QDoubleSpinBox *>("curveBandWidth");
        auto *anchor = dialog->findChild<QPushButton *>("curveAnchorBand");
        auto *canvas = dialog->findChild<CurveCanvas *>("curveCanvas");
        QVERIFY(mode && preview && band && anchor && canvas);
        QCOMPARE(mode->count(), 7);
        mode->setCurrentIndex(1 + HueSat);
        QVERIFY(canvas->addPointAt(0));
        canvas->setSelectedPoint(0, .6f);
        const auto initial = window.edits();
        QVERIFY(initial.grade.curves.selective[HueSat].active());
        QVERIFY(!preview->isHidden());
        preview->setChecked(true);
        QCOMPARE(band->value(), 0.);
        band->setValue(18);
        QCOMPARE(initial, window.edits());
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QVERIFY2(window.lastResult().curve_preview, qPrintable(window.lastResult().curve_preview_error));
        const auto thumbnail = window.lastResult().curve_preview->photo.size();
        QCOMPARE(std::max(thumbnail.width(), thumbnail.height()), 1024);
        const int undoBefore = window.undoStack()->index();
        anchor->click();
        QCOMPARE(window.undoStack()->index(), undoBefore + 1);
        const auto bound = window.edits();
        QCOMPARE(bound.grade.curves.selective[HueSat].points.size(), 4u);
        QCOMPARE(band->value(), 0.);
        window.undoStack()->undo();
        QCOMPARE(window.edits(), initial);
        window.undoStack()->redo();
        QCOMPARE(window.edits(), bound);
        dialog->close();
        QVERIFY(window.saveProject(single));
        QFile selectiveFile(single);
        QVERIFY(selectiveFile.open(QIODevice::ReadOnly));
        const auto originalBytes = selectiveFile.readAll();
        QCOMPARE(nlohmann::json::parse(originalBytes.toStdString()).at("pipeline_version").get<int>(), 23);
        selectiveFile.close();
        QVERIFY(window.openPath(single));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QCOMPARE(window.edits(), bound);
        auto *tabs = window.findChild<QTabWidget *>("browserTabs");
        auto *list = window.findChild<QListWidget *>("editLayerList");
        auto *panel = window.findChild<AdjustmentPanel *>();
        auto *masks = window.findChild<MaskPanel *>("maskPanel");
        auto *add = window.findChild<QPushButton *>("addEditLayer");
        auto *lock = window.findChild<QCheckBox *>("editLayerLocked");
        QVERIFY(tabs && list && panel && masks && add && lock);
        window.findChild<QAction *>("layersAction")->trigger();
        QCOMPARE(tabs->currentIndex(), 1);
        auto *exposure = panel->findChild<QDoubleSpinBox *>("exposure");
        auto *contrast = panel->findChild<QDoubleSpinBox *>("contrast");
        QVERIFY(exposure && contrast);
        add->click();
        exposure->setValue(.5);
        contrast->setValue(10);
        MaskShape box;
        box.points = {{100, 120}, {300, 350}};
        masks->addShape(box);
        {
            auto *grouped = window.findChild<QAction *>("groupedInspector");
            const auto beforeSwitch = window.edits();
            auto *groups = panel->findChild<QTabBar *>("inspectorGroups");
            auto *compare = panel->findChild<QCheckBox *>("compareAdjustment3");
            auto *mask = panel->findChild<QCheckBox *>(
                QString("compareMask%1").arg(beforeSwitch.layers.front().adjustments.masks.front().id));
            QVERIFY(groups && compare && mask);
            groups->setCurrentIndex(0);
            QVERIFY(compare->isVisible() && mask->isVisible());
            QSignalSpy changes(panel, &AdjustmentPanel::edited);
            const QPoint indicator(12, compare->height() / 2);
            QTest::mouseClick(compare, Qt::LeftButton, Qt::NoModifier, indicator);
            QCOMPARE(groups->currentIndex(), 0);
            QCOMPARE(changes.count(), 1);
            auto expected = beforeSwitch;
            expected.layers.front().adjustments.grade.contrast_enabled = false;
            QCOMPARE(window.edits(), expected);
            QCOMPARE(contrast->value(), 10.);
            QVERIFY(!panel->findChild<QCheckBox *>("groupEnable3")->isChecked());
            QTest::keyClick(compare, Qt::Key_Space);
            QCOMPARE(window.edits(), beforeSwitch);
            QCOMPARE(changes.count(), 2);
            QTest::mouseClick(mask, Qt::LeftButton, Qt::NoModifier, indicator);
            expected = beforeSwitch;
            expected.layers.front().adjustments.masks.front().enabled = false;
            QCOMPARE(window.edits(), expected);
            QTest::mouseClick(mask, Qt::LeftButton, Qt::NoModifier, indicator);
            QCOMPARE(window.edits(), beforeSwitch);
            const QPoint name(68, mask->height() / 2);
            QTest::mouseClick(mask, Qt::LeftButton, Qt::NoModifier, name);
            QTest::mouseDClick(mask, Qt::LeftButton, Qt::NoModifier, name);
            QCOMPARE(groups->currentIndex(), 6);
            QCOMPARE(masks->group(), beforeSwitch.layers.front().adjustments.masks.front().id);
            QCOMPARE(masks->shape(), 0);
            QCOMPARE(changes.count(), 4);
            grouped->setChecked(false);
            grouped->setChecked(true);
            QCOMPARE(window.edits(), beforeSwitch);
            auto *enable = panel->findChild<QCheckBox *>("groupEnable3");
            auto *options = panel->findChild<QToolButton *>("groupOptions3");
            QVERIFY(enable && options);
            enable->click();
            QVERIFY(!window.edits().layers.at(0).adjustments.grade.contrast_enabled);
            QVERIFY(!compare->isChecked());
            QCOMPARE(contrast->value(), 10.);
            options->menu()->actions().last()->trigger();
            QCOMPARE(contrast->value(), 0.);
            QCOMPARE(exposure->value(), .5);
            contrast->setValue(10.);
        }
        const auto first = window.edits().layers.at(0).adjustments;
        QCOMPARE(first.masks.size(), 1u);
        QCOMPARE(first.grade.exposure, .5f);
        lock->click();
        QVERIFY(!panel->isEnabled());
        add->click();
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(exposure->value(), 0.);
        QCOMPARE(contrast->value(), 0.);
        exposure->setValue(-.25);
        contrast->setValue(-12);
        box.points[0].x = 13;
        masks->addShape(box);
        QCOMPARE(window.edits().layers[0].adjustments, first);
        QCOMPARE(window.edits().layers[1].adjustments.masks.size(), 1u);
        QCOMPARE(window.edits().grade, bound.grade);
        list->setCurrentRow(1);
        QCOMPARE(exposure->value(), .5);
        QCOMPARE(contrast->value(), 10.);
        QVERIFY(lock->isChecked());
        list->setCurrentRow(2);
        QCOMPARE(contrast->value(), -12.);
        const auto saved = window.edits();
        const auto file = directory.filePath("stack.rawproc.json");
        {
            const bool previous = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
            const auto restore = qScopeGuard([previous] {
                QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, previous);
            });
            auto *save = window.findChild<QAction *>("saveProjectBinary");
            QVERIFY(save && save->isEnabled());
            QString proposed;
            QTimer closeDialog;
            connect(&closeDialog, &QTimer::timeout, &window, [&] {
                if (auto *chooser = window.findChild<QFileDialog *>()) {
                    proposed = chooser->selectedFiles().value(0);
                    chooser->reject();
                }
            });
            closeDialog.start(25);
            save->trigger();
            QCOMPARE(QFileInfo(proposed).fileName(), QString("selective.rawproc"));
        }
        QVERIFY(window.saveProject(file));
        QFile stackFile(file);
        QVERIFY(stackFile.open(QIODevice::ReadOnly));
        QCOMPARE(nlohmann::json::parse(stackFile.readAll().toStdString()).at("pipeline_version").get<int>(), 24);
        stackFile.close();
        QVERIFY(selectiveFile.open(QIODevice::ReadOnly));
        QCOMPARE(selectiveFile.readAll(), originalBytes);
        QVERIFY(window.openPath(file));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QCOMPARE(window.edits(), saved);
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(exposure->value(), -.25);
        const auto previousInput = window.lastResult().white_balance_source;
        const auto uploads = window.lastResult().gpu_counters.uploads;
        QElapsedTimer timer;
        timer.start();
        contrast->setValue(12);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        qInfo() << "Masked layer slider (including Qt polling), ms:" << timer.elapsed()
                << window.lastResult().timings;
        QCOMPARE(window.lastResult().white_balance_source, previousInput);
        QCOMPARE(window.lastResult().gpu_counters.uploads, uploads);
        QVERIFY(window.lastResult().gpu_frame || !window.lastResult().linear_image.isNull());
        auto *duplicate = window.findChild<QPushButton *>("duplicateEditLayer");
        auto *move = window.findChild<QPushButton *>("editLayerEarlier");
        auto *remove = window.findChild<QPushButton *>("deleteEditLayer");
        QVERIFY(duplicate && move && remove);
        duplicate->click();
        QCOMPARE(list->count(), 4);
        const int copied = window.edits().layers.back().id;
        QCOMPARE(window.edits().layers.back().adjustments, window.edits().layers[1].adjustments);
        move->click();
        QCOMPARE(window.edits().layers.at(1).id, copied);
        remove->click();
        QCOMPARE(list->count(), 3);
        window.undoStack()->undo();
        QCOMPARE(window.edits().layers.at(1).id, copied);
        window.undoStack()->redo();
        QCOMPARE(list->count(), 3);
        QSignalSpy exported(&window, &MainWindow::exportFinished), errors(&window, &MainWindow::errorOccurred);
        const auto jpeg = directory.filePath("layers.jpg");
        QVERIFY(window.exportTo(jpeg, ExportKind::Jpeg, {false, 85, 203, false}));
        QTRY_VERIFY_WITH_TIMEOUT(!exported.isEmpty() || !errors.isEmpty(), 90000);
        QVERIFY2(errors.isEmpty(), errors.isEmpty() ? "" : qPrintable(errors.front().front().toString()));
        QVERIFY(QImageReader(jpeg).size().width() > 1000);
        QVERIFY(!window.lastResult().curve_preview);
    }
    void layer_preview_geometry() {
        RawFrame raw;
        raw.width = 1097;
        raw.height = 129;
        raw.metadata = {{"orientation_libraw", 5}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto image = std::make_shared<Image>(raw.width, raw.height);
        for (size_t index = 0; index < image->pixels.size(); ++index)
            image->pixels[index] = {.25f + float(index % raw.width) * .0002f, .12f, .03f};
        Edits edits;
        edits.grade.exposure = .5f;
        edits.geometry.enabled = true;
        edits.geometry.left = .25f;
        edits.geometry.flip_vertical = true;
        MaskGroup first;
        first.whole_image = first.protect = true;
        first.opacity = .25f;
        first.grade.exposure = 1;
        auto second = first;
        second.id = 2;
        second.range.luminance = true;
        second.range.low = -8;
        second.opacity = .4f;
        EditLayer selected, finish;
        selected.adjustments.grade.exposure = -.5f;
        selected.adjustments.masks = {first, second};
        finish.id = 2;
        finish.adjustments.grade.exposure = -1;
        finish.adjustments.masks = {first};
        edits.layers = {selected, finish};
        const View view{320, 240, 70, 420, .5};
        for (const bool tiled : {false, true}) {
            if (tiled)
                raw.metadata["pixel_shift"] = true;
            GpuProcessor processor;
            const auto render = [&] { return processor.process(image, edits, raw, view, false, {}, false,
                                                             true, 0, false, true, 1); };
            const auto original = render();
            QVERIFY(original.host_image);
            QCOMPARE(original.orientation, 0);
            const auto stage = edits.stage(1);
            const auto preview = processor.curvePreview(stage, raw, original, 2, 1, {});
            QCOMPARE(preview->photo.height(), 1024);
            MaskGeometry mapping(raw, {edits.lens, edits.ca, edits.geometry, 5});
            const auto expected = to_srgb(*original.host_image, nullptr, edits.output_rolloff);
            for (int row : {0, 218, 733, 1023}) {
                const int col = preview->photo.width() / 2;
                const int px = int((col + .5) * expected.width() / preview->photo.width());
                const int py = int((row + .5) * expected.height() / preview->photo.height());
                const auto point = mapping.into({edits.lens, edits.ca, {}, 0}, {px + .5, py + .5});
                const auto &sample = preview->samples.at(row * preview->photo.width() + col);
                QVERIFY(std::abs(sample.coverage - .3f) < 1e-5f);
                QCOMPARE(preview->photo.pixel(col, row), expected.pixel(px, py));
                for (int channel = 1; channel <= 3; ++channel) {
                    const auto value = processor.sampleCurve(stage, raw, 2, channel, int(point[0]), int(point[1]));
                    const float encoded = std::log1p(value) / std::log1p(second.grade.curves.range);
                    QVERIFY(std::abs(sample.rgb[channel - 1] - encoded) < 1e-5f);
                }
            }
            const auto exported = render();
            QVERIFY(exported.host_image->pixels == original.host_image->pixels);
            edits.layers[0].adjustments.masks[1].range.low = 4;
            const auto limited = render();
            const auto excluded = processor.curvePreview(edits.stage(1), raw, limited, 2, 0, {});
            QVERIFY(std::all_of(excluded->samples.begin(), excluded->samples.end(),
                                [](const auto &sample) { return sample.coverage == 0; }));
            edits.layers[0].adjustments.masks[1].range.low = -8;
        }
    }
    void editing_passes() {
        RawFrame raw;
        raw.width = 801;
        raw.height = 90;
        raw.metadata = {{"orientation_libraw", 5}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto source = std::make_shared<Image>(raw.width, raw.height);
        for (size_t i = 0; i < source->pixels.size(); ++i) {
            const float v = .12f + (i % 127) / 84.f;
            source->pixels[i] = {v + .02f, v * .65f, v * .42f};
        }
        Edits edits;
        edits.grade.exposure = -.35f;
        MaskGroup mask;
        MaskShape box;
        box.points = {{8, 5}, {790, 86}};
        mask.shapes = {box};
        mask.grade.exposure = -.25f;
        edits.masks = {mask};
        EditLayer first, second;
        first.name = "Light";
        first.adjustments.grade.exposure = .6f;
        first.adjustments.grade.contrast = -.08f;
        first.adjustments.grade.curves_enabled = true;
        first.adjustments.grade.curves.selective[HueSat].points = {{0, .55f}, {1, .55f}};
        mask.shapes[0].points[0].x = 650;
        mask.grade.saturation = .3f;
        first.adjustments.masks = {mask};
        second.id = 2;
        second.name = "Finish";
        second.adjustments.grade.contrast = .31f;
        second.adjustments.grade.exposure = -.45f;
        second.adjustments.noise.enabled = true;
        second.adjustments.noise.luminance = .1f;
        second.adjustments.grade.curves_enabled = true;
        second.adjustments.grade.curves.channels[0] = {{0, 0}, {.4f, .36f}, {1, 1}};
        mask.shapes[0].points[0].x = 760;
        mask.grade.exposure = .75f;
        mask.range.luminance = true;
        mask.range.low = 1;
        second.adjustments.masks = {mask};
        edits.layers = {first, second};
        edits.geometry.enabled = true;
        edits.geometry.left = .15f;
        QCOMPARE(edits_from_json(edits_to_json(edits)), edits);
        const View view{320, 240, 30, 30, 1};
        GpuProcessor stack;
        auto render = [&](int selected) {
            return stack.process(source, edits, raw, view, false, {}, false, true, 1, false, true, selected);
        };
        const auto last = render(2);
        QVERIFY(last.layer_input && last.host_image && last.local_scopes);
        auto pass = [&](std::shared_ptr<const Image> input, int id) {
            GpuProcessor fresh;
            auto stage = edits.stage(id);
            if (id != 2)
                stage.geometry = {};
            return fresh.process(input, stage, raw, view, false, {}, false, true, 0, false, true).host_image;
        };
        const auto base = pass(source, 0);
        const auto intermediate = pass(base, 1);
        const auto expected = pass(intermediate, 2);
        QVERIFY(last.layer_input->pixels == intermediate->pixels);
        QVERIFY(last.host_image->pixels == expected->pixels);
        const auto earlier = render(1);
        QVERIFY(earlier.layer_input->pixels == base->pixels);
        QVERIFY(earlier.host_image->pixels == expected->pixels);
        edits.layers[0].enabled = false;
        QVERIFY(render(2).host_image->pixels == pass(base, 2)->pixels);
        edits.layers[0].enabled = true;
        edits.layers[1].adjustments.grade.exposure += .3f;
        QVERIFY(render(2).host_image->pixels == pass(intermediate, 2)->pixels);
        edits.layers[0].adjustments.grade.exposure -= .25f;
        QVERIFY(render(2).host_image->pixels == pass(pass(base, 1), 2)->pixels);
    }
    void selective_layers() {
        RawFrame raw;
        raw.width = 803;
        raw.height = 91;
        raw.metadata = {{"orientation_libraw", 0}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto image = std::make_shared<Image>(raw.width, raw.height);
        for (size_t i = 0; i < image->pixels.size(); ++i) {
            const auto f = float(i % 113) / 100;
            image->pixels[i] = srgb_to_rec2020({f * 1.2f, .65f, 1 - f});
        }
        image->pixels[0] = {1.1e-5f, 1.3e-5f, 1.6e-5f};
        image->pixels[1] = srgb_to_rec2020({.91f, 0.f, .0001f});
        image->pixels[2] = srgb_to_rec2020({.91f, .0001f, 0.f});
        image->pixels[3] = {.18f, .18f, .18f};
        GpuProcessor gpu;
        Edits e;
        e.grade.curves_enabled = true;
        e.grade.contrast = -.4f;
        auto &curves = e.grade.curves;
        curves.channels[0] = {{0, 0}, {.45f, .41f}, {1, 1}};
        curves.channels[1] = curves.channels[2] = curves.channels[3] = {{0, 0}, {.3f, .33f}, {1, 1}};
        for (int i = 0; i < SelectiveCount; ++i) {
            curves.selective[i].points = {{0, .5f}, {.3f, .53f}, {.75f, .44f}, {1, .5f}};
            curves.selective[i].amount = .8f;
        }
        const View view{320, 240, 30, 30, 1};
        auto render = [&] { return gpu.process(image, e, raw, view, false, {}, false, true, 0, false, true); };
        for (auto mode : {CurveInterpolation::Linear, CurveInterpolation::Smooth, CurveInterpolation::LocalSmooth}) {
            curves.interpolation = mode;
            const auto expected = apply_color(*image, e.grade, e.white_balance, {}, raw);
            const auto result = render();
            const auto peakError = difference(*result.host_image, expected).at("max_absolute_error").get<float>();
            qInfo() << "Selective curves max absolute error:" << peakError;
            QVERIFY(peakError < .0005f);
            for (int c = 4; c < 4 + SelectiveCount; ++c) {
                const auto sampled = gpu.sampleCurve(e, raw, 0, c, 68, 4);
                const auto reference = curve_input_at(*image, e.grade, e.white_balance, {}, {}, raw, 68, 4, c);
                QVERIFY(std::abs(sampled - reference) < 1e-4);
            }
        }
        MaskGroup cloud;
        cloud.protect = true;
        cloud.opacity = .8f;
        MaskShape shape;
        shape.points = {{639, 1}, {790, 80}};
        shape.feather = 4;
        cloud.shapes = {shape};
        cloud.grade = e.grade;
        auto second = cloud;
        second.id = 2;
        second.opacity = 1;
        second.shapes.front().points.front().x = 678;
        MaskGroup finish;
        finish.whole_image = true;
        finish.id = 3;
        finish.grade.exposure = 1;
        e.masks = {cloud, second, finish};
        const auto result = render();
        const auto global = apply_color(*image, e.grade, e.white_balance, {}, raw);
        const auto reference = apply_masks(global, e.masks, raw);
        const auto peakError = difference(*result.host_image, reference).at("max_absolute_error").get<float>();
        qInfo() << "Protected stack max absolute error:" << peakError;
        QVERIFY(peakError < .001f);
        const auto probe = gpu.sampleCurve(e, raw, 3, 4 + LumaSat, 749, 27);
        MaskCurveProbe cpu{3, 4 + LumaSat, 749, 27};
        apply_masks(global, e.masks, raw, {}, nullptr, {}, {}, nullptr, &cpu);
        QVERIFY(cpu.sampled && std::abs(cpu.value - probe) < .001f);
    }
    void windows_ellipse_field() {
        // With a constant 0.25 base and +1 stop inside, the green output
        // gives us the shader's coverage directly, including the tile seam.
        RawFrame raw;
        raw.width = 941;
        raw.height = 211;
        raw.metadata = {{"orientation_libraw", 0}};
        raw.camera_to_srgb = {{{1,0,0},{0,1,0},{0,0,1}}};
        auto input = std::make_shared<Image>(raw.width, raw.height);
        std::fill(input->pixels.begin(), input->pixels.end(), Rgb{.25f,.25f,.25f});
        Edits e;
        auto &group = e.masks.emplace_back();
        group.grade.exposure = 1;
        auto &shape = group.shapes.emplace_back();
        shape.kind = "ellipse";
        shape.points = {{683.5f, 83.25f}, {844.75f, 124.5f}};
        const View view{raw.width,raw.height,raw.width*.5,raw.height*.5,1};
        for (bool tiled : {false,true}) {
            GpuProcessor gpu;
            if (tiled)
                raw.metadata["pixel_shift"] = nlohmann::json::object();
            float worst = 0;
            for (float degrees : {0.f,-51.6f,90.f,33.3f}) {
                shape.rotation = degrees;
                for (auto curve : {"linear","smooth","hold","taper"}) {
                    shape.feathering = {true,-2,6,curve,true};
                    auto rendered = gpu.process(input,e,raw,view,false,{},false,true);
                    QCOMPARE(rendered.linear.size(), QSize(raw.width,raw.height));
                    int fractional = 0;
                    for (int y = 0; y < raw.height; ++y) {
                        const auto *row = reinterpret_cast<const float *>(rendered.linear.constScanLine(y));
                        for (int x = 0; x < raw.width; ++x) {
                            const auto weight = mask_weight(shape, x+.5f, y+.5f);
                            const auto actual = row[x*4+1]*4-1;
                            if (!std::isfinite(actual))
                                QFAIL("Non-finite GPU ellipse weight");
                            fractional += weight > .01f && weight < .99f;
                            worst = std::max(worst,std::abs(actual-weight));
                        }
                    }
                    QVERIFY(fractional > 100);
                }
            }
            qInfo() << "Ellipse coverage peak error" << worst << "tiled" << tiled;
            QVERIFY(worst < .0001f);
        }
    }
    void parallel_sam_guide() {
        // Odd-width RGB888 rows have padding. Compare each valid byte to a
        // serial calculation, also with a sparse correction on a rotated frame.
        auto original = std::make_shared<Image>(289, 205);
        for (unsigned i = 0; i < original->pixels.size(); ++i)
            original->pixels[i] = {float(i % 239) / 101 - .1f, float(i % 73) / 47, float(i % 97) / 83};
        auto frame = std::make_shared<GpuFrame>();
        frame->buildLevels(original, {});
        const Rgb correction{.2f, .5f, .8f};
        const unsigned center = unsigned(original->pixels.size() / 2);
        frame->setPatches({{center, correction}}, {});
        for (int flip = 0; flip < 8; ++flip) {
            frame->orientation = flip;
            const auto size = oriented_size(original->width, original->height, flip);
            const QSize target(size.width, size.height);
            for (const bool patched : {false, true}) {
                const auto actual = segmentation_preview(patched ? frame : nullptr, original.get(), flip, target);
                QCOMPARE(actual.size(), target);
                QCOMPARE(actual.format(), QImage::Format_RGB888);
                for (int y = 0; y < size.height; ++y) {
                    auto *pixel = actual.constScanLine(y);
                    for (int x = 0; x < size.width; ++x) {
                        const auto p = display_to_sensor({x + .5, y + .5}, original->width, original->height, flip);
                        const unsigned i = unsigned(p.y) * original->width + unsigned(p.x);
                        const auto rgb = rec2020_to_srgb(patched && i == center ? correction : original->pixels.at(i));
                        const auto luma = std::max(0.f, .2126f*rgb[0] + .7152f*rgb[1] + .0722f*rgb[2]);
                        for (const float channel : rgb) {
                            const float v = std::clamp(channel / (1 + luma), 0.f, 1.f);
                            const float encoded = v <= .0031308f ? 12.92f*v : 1.055f*std::pow(v, 1/2.4f) - .055f;
                            if (*pixel++ != std::lround(encoded * 255))
                                QFAIL("Parallel SAM guide differs from serial RGB");
                        }
                    }
                }
            }
        }
    }
    void windows_white_session() {
        SdrScreen first{"one", "Display A", "a", 1, 2, 3, 1750};
        SdrScreen second{"two", "Display B", "b", 1, 2, 4, 1321};
        QList<SdrScreen> state{first, second};
        bool blocked = false, round = false;
        int writes = 0;
        SdrSession session([&] { return state; }, [&](const SdrScreen &s, unsigned v) {
            ++writes;
            if (blocked || !state.contains(s))
                return false;
            state[state.indexOf(s)].raw = round ? ((v+25)/50)*50 : v;
            return true;
        });
        QVERIFY(session.apply(first, 1750).isEmpty());
        QCOMPARE(writes,0);
        QVERIFY(session.pending().isEmpty());
        blocked = true;
        QVERIFY(!session.apply(first,1250).isEmpty());
        QVERIFY(session.pending().isEmpty());
        blocked = false;
        round = true;
        QVERIFY(session.apply(first,2538).isEmpty());
        QCOMPARE(state.first().raw,2550u);
        const auto stale = session.pending();
        QVERIFY(!session.apply(first,1250).isEmpty());
        round = false;
        QVERIFY(session.apply(state[0],1250).isEmpty());
        QVERIFY(session.restore(stale).isEmpty());
        QCOMPARE(state[0].raw,1250u);
        QCOMPARE(session.pending().first().original,1750u);
        QVERIFY(session.apply(second,2538).isEmpty());
        auto pending = session.pending();
        QCOMPARE(pending.size(),2);
        state[0].raw = 1700;
        QVERIFY(!session.restore(pending).isEmpty());
        QCOMPARE(state[0].raw,1700u);
        QCOMPARE(state[1].raw,1321u);
        QVERIFY(session.pending().isEmpty());
        state[0]=first;
        QVERIFY(session.apply(first,1250).isEmpty());
        pending = session.pending();
        state.removeFirst();
        QVERIFY(session.pending().isEmpty());
        state.prepend({"other","Display C","a",1,2,3,1250});
        QVERIFY(!session.restore(pending).isEmpty());
        QCOMPARE(state[0].raw,1250u);
        state[0]=pending[0].last;
        QVERIFY(session.apply(state[0],1750).isEmpty());
        QVERIFY(session.pending().isEmpty());
        state.append(first);
        QVERIFY(!session.screen("a"));
        state.removeLast();
        QVERIFY(session.apply(first,1250).isEmpty());
        QWidget owner;
        auto respond = [&](const QString &text) {
            QTimer::singleShot(0, &owner, [&, text] {
                auto *box = owner.findChild<QMessageBox *>();
                QVERIFY(box);
                for (auto *b : box->buttons())
                    if (b->text() == text) {
                        b->click();
                        return;
                    }
                box->reject();
                QFAIL("Missing quit choice");
            });
            return session.confirmExit(&owner);
        };
        QVERIFY(!respond("Cancel quit"));
        QCOMPARE(state[0].raw,1250u);
        QVERIFY(respond("Keep current"));
        QCOMPARE(state[0].raw,1250u);
        QVERIFY(respond("Restore"));
        QCOMPARE(state[0].raw,1750u);
        QVERIFY(session.pending().isEmpty());
    }
    void legacy_project_upgrade() {
        const auto file = qEnvironmentVariable("RAWDEV_TEST_OLD_PROJECT");
        if (file.isEmpty())
            QSKIP("Supply a legacy project with its original RAW");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto digest = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256)
                                               : QByteArray();
        };
        const auto before = digest(file);
        QVERIFY(!before.isEmpty());
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        QVERIFY(window.openPath(file));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        const auto edits = window.edits();
        for (const auto *name : {"updated.rawproc", "updated.rawproc.json"}) {
            const auto dest = temp.filePath(name);
            QVERIFY(window.saveProject(dest));
            QVERIFY(window.openPath(dest));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
            QCOMPARE(window.edits(), edits);
        }
        QCOMPARE(digest(file), before);
    }
#endif
    void initTestCase() {
#ifdef Q_OS_WIN
        static QTemporaryDir settings;
        QVERIFY(settings.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
#endif
        apply_theme(*qobject_cast<QApplication *>(QCoreApplication::instance()));
    }
    void pixel_shift_dialog_layout() {
        QStringList paths;for(int i=0;i<16;++i)paths.append(QString("Capture %1.ARW").arg(i+1,2,10,QChar('0')));
        PixelShiftDialog dialog(paths);prepareTestWindow(dialog);dialog.show();
        PixelShiftSettings settings;settings.scale=2;settings.method="detail";
        nlohmann::json report = {
            {"frames", 16}, {"scale", 2}, {"fallback_fraction", .125}, {"clipping_guard_pixels", 42}};
        for (int i = 0; i < 16; ++i)
            report["positions"].push_back({{"dy", -.1 * i},
                                           {"dx", .07 * i},
                                           {"correlation", .998},
                                           {"regional_spread", .08},
                                           {"reliable", true}});
        dialog.setData(settings, report);
        auto *method = dialog.findChild<QComboBox *>("pixelShiftMethod"),
             *scale = dialog.findChild<QComboBox *>("pixelShiftScale");
        auto *reference = dialog.findChild<QCheckBox *>("pixelShiftReferenceOnly");
        QVERIFY(method && scale && reference);
        QCOMPARE(scale->currentData().toInt(), 2);
        QSignalSpy edited(&dialog, &PixelShiftDialog::edited);
        reference->setChecked(true);
        QCOMPARE(edited.size(), 1);
        reference->setChecked(false);
        QCOMPARE(edited.size(), 2);
        const auto output = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/pixelshift-validation";
        QVERIFY(QDir().mkpath(output));
        QTest::qWait(20);
        QVERIFY(dialog.grab().save(output +
                                   (dialog.devicePixelRatioF() >= 1.9 ? "/dialog-200.png" : "/dialog.png")));
        PixelShiftDialog four(paths.mid(0, 4));
        QCOMPARE(four.findChild<QComboBox *>("pixelShiftScale")->count(), 1);
    }
    void real_reconstruction_cache_budget() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_CACHE_BUDGET"))
            QSKIP("Opt-in full-resolution cache measurement");
        Session session;
        session.load(native_path(
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW")));
        Edits e;
        std::vector<std::weak_ptr<const Image>> history;
        size_t bytes = 0;
        for (const char *algorithm : {"mhc", "rcd", "vng4", "lmmse"}) {
            e.algorithm = algorithm;
            for (bool optics : {false, true}) {
                e.lens.enabled = optics;
                const auto image = session.compose(e);
                history.push_back(image);
                bytes = image->pixels.size() * sizeof(Rgb);
            }
        }
        const auto alive =
            std::count_if(history.begin(), history.end(), [](const auto &ref) { return !ref.expired(); });
        qInfo() << "Full-resolution buffers retained from eight observed variants:" << alive << "bytes each"
                << bytes;
        QVERIFY(alive <= 3);
        QVERIFY(size_t(alive) * bytes <= 1152ull * 1024 * 1024);
    }
    void cancelled_mask_export() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        RawFrame frame;
        frame.width = 96;
        frame.height = 80;
        frame.camera_to_srgb = {{ {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }};
        frame.metadata = {{"orientation_libraw", 0}};
        auto input = std::make_shared<Image>(96, 80);
        std::fill(input->pixels.begin(), input->pixels.end(), Rgb{.2f, .18f, .16f});
        Edits a;
        for (int id = 1; id <= 3; ++id) {
            MaskGroup g;
            g.id = id;
            g.grade.exposure = .4f;
            MaskShape s;
            s.id = 1;
            s.points = {{4, 4}, {89, 75}};
            s.feather = 0;
            g.shapes = {s};
            a.masks.push_back(g);
        }
        Edits b = a;
        for (auto &g : b.masks)
            g.grade.exposure = -.55f;
        const View view{96, 80, 48, 40, 1};
        for (bool geometry : {false, true}) {
            a.geometry.enabled = b.geometry.enabled = geometry;
            a.geometry.right = b.geometry.right = geometry ? .875f : 1.f;
            GpuProcessor gpu;
            const auto full = [&](const Edits &e, const CancelCheck &stop = {}) {
                return gpu.process(input, e, frame, view, false, stop, false, true, 1);
            };
            const auto reference = full(a);
            int checkpoints = 0;
            full(b, [&] { ++checkpoints; return false; });
            full(a);
            const int stride = std::max(1, checkpoints / 64);
            int interrupted = 0;
            for (int checkpoint = 1; checkpoint <= checkpoints; checkpoint += stride) {
                int calls = 0;
                try {
                    full(b, [&] { return ++calls == checkpoint; });
                    break;
                } catch (const Cancelled &) {
                    ++interrupted;
                }
                const auto restored = full(a);
                const auto *actual = reinterpret_cast<const float *>(restored.linear.constScanLine(30));
                const auto *expected = reinterpret_cast<const float *>(reference.linear.constScanLine(30));
                QVERIFY2(restored.linear == reference.linear,
                         qPrintable(QString("checkpoint %1 red %2 expected %3")
                                        .arg(checkpoint)
                                        .arg(actual[4 * 30])
                                        .arg(expected[4 * 30])));
                QVERIFY(restored.scopes->hdr.histogram == reference.scopes->hdr.histogram);
                QVERIFY(restored.local_scopes->hdr.histogram == reference.local_scopes->hdr.histogram);
            }
            qInfo() << "Cancelled GPU checkpoints exercised" << interrupted << "geometry enabled" << geometry;
            QVERIFY(interrupted >= 6);
            QVERIFY(full(b).linear != reference.linear);
        }
#else
        QSKIP("D3D11 required");
#endif
    }

    void tiled_gpu_development() {
#ifdef Q_OS_WIN
        RawFrame raw;
        raw.width = 1551;
        raw.height = 847;
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        raw.metadata = {{"orientation_libraw", 5}};
        auto pixels = std::make_shared<Image>(raw.width, raw.height);
        for (int y = 0; y < raw.height; ++y)
            for (int x = 0; x < raw.width; ++x)
                pixels->pixels[size_t(y) * raw.width + x] = {
                    ((x * 11 + y) % 113) / 51.f - .2f, ((x + y * 7) % 103) / 49.f, ((x + y) % 23) / 16.f};
        Edits edits;
        edits.grade.exposure = .3f;
        edits.defringe.enabled = edits.noise.enabled = edits.sharpening.enabled = edits.vignette.enabled =
            true;
        edits.sharpening.clarity = .25f;
        edits.sharpening.halo_limit = .8f;
        edits.noise.method = NoiseMethod::Wavelet;
        edits.noise.chroma_detail = .72f;
        edits.noise.blotches = .75f;
        MaskGroup group;
        group.id = 1;
        group.grade.exposure = .8f;
        group.defringe.enabled = true;
        MaskShape mask;
        mask.id = 1;
        mask.kind = "rectangle";
        mask.points = {{650, 330}, {1273, 798}};
        group.shapes = {mask};
        MaskShape raster = mask;
        raster.id = 2;
        raster.kind = "raster";
        raster.operation = "subtract";
        raster.points = {{700, 365}, {1260, 803}};
        raster.raster = {4097, 4097, std::make_shared<std::vector<unsigned char>>(4097u * 4097u, 91)};
        group.shapes.push_back(raster);
        edits.masks = {group};
        GpuProcessor whole, tiled;
        const View view{365, 279, 512, 768, 1};
        const auto expected = whole.process(pixels, edits, raw, view, false, {}, false, true, 1);
        raw.metadata["pixel_shift"] = nlohmann::json::object();
        const auto actual = tiled.process(pixels, edits, raw, view, false, {}, false, true, 1);
        QVERIFY(actual.host_image);
        QCOMPARE(actual.linear.size(), expected.linear.size());
        float error = 0;
        for (int y = 0; y < actual.linear.height(); ++y) {
            const auto *a = reinterpret_cast<const float *>(actual.linear.constScanLine(y));
            const auto *b = reinterpret_cast<const float *>(expected.linear.constScanLine(y));
            for (int i = 0; i < actual.linear.width() * 4; ++i)
                error = std::max(error, std::abs(a[i] - b[i]));
        }
        QVERIFY2(error < .0001f, qPrintable(QString("Max tile error %1").arg(error)));
        QCOMPARE(actual.local_scopes->samples, expected.local_scopes->samples);
        QCOMPARE(actual.scopes->samples, expected.scopes->samples);
        for (bool rolloff : {true, false}) {
            auto toggled = edits;
            toggled.output_rolloff = rolloff;
            toggled.output_peak_nits = 470;
            auto compareFrame = raw;
            compareFrame.metadata.erase("pixel_shift");
            const auto compare =
                whole.process(pixels, toggled, compareFrame, view, false, {}, false, true, 1);
            const auto reused = tiled.process(pixels, toggled, raw, view, false, {}, false, true, 1);
            QCOMPARE(reused.host_image, actual.host_image);
            QCOMPARE(reused.counters.color_passes, actual.counters.color_passes);
            QCOMPARE(reused.counters.local_passes, actual.counters.local_passes);
            QVERIFY(reused.scopes->sdr.histogram ==
                    calculate_scopes(*actual.host_image, actual.orientation, {}, {}, rolloff)->sdr.histogram);
            QVERIFY(reused.local_scopes && compare.local_scopes);
            QCOMPARE(reused.local_scopes->samples, compare.local_scopes->samples);
            // GPU and CPU may round a value on opposite sides of a bin boundary.
            for (int c = 0; c < 4; ++c) {
                int difference = 0;
                for (int bin = 0; bin < 256; ++bin)
                    difference += std::abs(int(reused.local_scopes->sdr.histogram[c][bin]) -
                                           int(compare.local_scopes->sdr.histogram[c][bin]));
                QVERIFY(difference < 2 + int(compare.local_scopes->samples / 500));
            }
        }
        const auto tileRgb = tiled.sampleGlobal(edits, raw, 768, 769);
        const auto wholeRgb = whole.sampleGlobal(edits, raw, 768, 769);
        for (int c = 0; c < 3; ++c)
            QVERIFY(std::abs(tileRgb[c] - wholeRgb[c]) < .0001f);
        for (int groupId : {0, 1}) {
            const auto measured = tiled.sampleCurve(edits, raw, groupId, 1, 768, 769);
            const auto reference = whole.sampleCurve(edits, raw, groupId, 1, 768, 769);
            QVERIFY(std::abs(measured - reference) < .0001f);
        }
        auto patched = edits;
        const Rgb overrideRgb{-.125f, .625f, 2.5f};
        patched.pixels.push_back({200, 100, pixel_space(edits, raw), overrideRgb});
        const View probe{1, 1, 200.5, 100.5, 1};
        for (auto *processor : {&whole, &tiled}) {
            auto frame = raw;
            if (processor == &whole)
                frame.metadata.erase("pixel_shift");
            const auto sample = [&](const Edits &e) {
                const auto img = processor->process(pixels, e, frame, probe, false).linear;
                const auto *rgb = reinterpret_cast<const float *>(img.constBits());
                return Rgb{rgb[0], rgb[1], rgb[2]};
            };
            const auto old = sample(edits);
            QCOMPARE(sample(patched),overrideRgb);
            QCOMPARE(sample(edits),old);
        }
        const auto restored = tiled.process(pixels, edits, raw, view, false, {}, false, true, 1);
        const auto direct = tiled.process(pixels, edits, raw, view, false, {}, true);
        QVERIFY(direct.frame && !direct.frame->levels.empty());
        QCOMPARE(direct.host_image, restored.host_image);
        QCOMPARE(segmentation_preview(direct.frame, nullptr, 0).size(), QSize(1024, 1024));
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(640, 480);
        canvas.show();
        QTRY_VERIFY_WITH_TIMEOUT(canvas.gpuActive(), 10000);
        canvas.setGpuFrame(direct.frame);
        canvas.setHdrEnabled(false);
        for (double zoom : {.3, .7, 1., 2.}) {
            canvas.setZoom(zoom);
            canvas.centerOn(511.5, 770.25);
            const auto rendered = canvas.hdrReadback();
            const auto linear = direct.frame->renderView(canvas.view(), {});
            for (int y = 0; y < linear.height(); y += 3)
                for (int x = 0; x < linear.width(); x += 3) {
                    const auto *rgb = reinterpret_cast<const float *>(linear.constScanLine(y)) + 4 * x;
                    if (!rgb[3])
                        continue;
                    const auto expected = rec2020_to_srgb({rgb[0], rgb[1], rgb[2]});
                    const auto *got = reinterpret_cast<const float *>(rendered.constScanLine(y)) + 4 * x;
                    for (int c = 0; c < 3; ++c) {
                        const float value = got[c] * 80.f / canvas.photoWhiteNits(),
                                    target = std::clamp(expected[c], 0.f, 1.f);
                        QVERIFY2(std::abs(value - target) < (zoom < 1 ? .009f : .0015f),
                                 qPrintable(QString("Tile %1,%2 channel %3 zoom %4: %5 vs %6")
                                                .arg(x)
                                                .arg(y)
                                                .arg(c)
                                                .arg(zoom)
                                                .arg(value)
                                                .arg(target)));
                    }
                }
        }
#endif
    }
    void persistent_defaults() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto org = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto restore = qScopeGuard([&] {
            QSettings::setDefaultFormat(format);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                               QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
            QCoreApplication::setOrganizationName(org);
        });
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
        QCoreApplication::setOrganizationName("RawProcessingDefaultsTest");
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        auto *action = window.findChild<QAction *>("editDefaults");
        QVERIFY(action);
        QTimer::singleShot(0, &window, [&] {
            auto *d = window.findChild<QDialog *>("defaultsDialog");
            d->findChild<QComboBox *>("defaultAlgorithm")
                ->setCurrentIndex(d->findChild<QComboBox *>("defaultAlgorithm")->findData("rcd"));
            d->findChild<QComboBox *>("defaultHighlights")->setCurrentIndex(1);
            d->findChild<QComboBox *>("defaultSampling")->setCurrentIndex(1);
            d->findChild<QDoubleSpinBox *>("exposure")->setValue(.75);
            auto *fmt = d->findChild<QComboBox *>("exportFormat");
            d->findChild<QSpinBox *>("exportQuality")->setValue(84);
            d->findChild<QComboBox *>("exportRange")->setCurrentIndex(1);
            fmt->setCurrentIndex(fmt->findData(int(ExportKind::Heic)));
            auto *chroma = d->findChild<QComboBox *>("exportChromaSampling");
            chroma->setCurrentIndex(chroma->findData(int(ChromaSampling::S444)));
            QTimer::singleShot(0, d, [d] {
                auto *page = d->findChild<QDialog *>("heicCompressionDialog");
                page->findChild<QRadioButton *>("heicManualCompression")->setChecked(true);
                page->findChild<QSpinBox *>("heicCbOffset")->setValue(-2);
                page->accept();
            });
            d->findChild<QPushButton *>("heicCompressionOptions")->click();
            d->findChild<QSpinBox *>("exportWhite")->setValue(240);
            d->findChild<QCheckBox *>("exportKeepMetadata")->setChecked(false);
            d->findChild<QCheckBox *>("defaultHdr")->setChecked(false);
            d->findChild<QDialogButtonBox *>("defaultButtons")->button(QDialogButtonBox::Save)->click();
        });
        action->trigger();
        auto saved = EditorDefaults::load();
        QCOMPARE(saved.edits.algorithm, std::string("rcd"));
        QCOMPARE(saved.edits.grade.exposure, .75f);
        QCOMPARE(saved.newEdits(0, false).highlights, HighlightMode::Inpaint);
        QCOMPARE(saved.newEdits(3, false).highlights, HighlightMode::None);
        QCOMPARE(saved.newEdits(4, true).pixel_shift.scale, 1);
        QCOMPARE(saved.newEdits(16, true).pixel_shift.scale, 2);
        QCOMPARE(saved.exports.format, ExportKind::Heic);
        QCOMPARE(saved.exports.current().sampling, ChromaSampling::S444);
        QVERIFY(saved.exports.current().heic_compression == (HeicCompression{true, -2, -2, true}));
        QVERIFY(!saved.exports.current().keep_original_metadata);
        QCOMPARE(saved.exports.formats.at(ExportKind::Avif).quality, 84);
        QVERIFY(!saved.exports.formats.at(ExportKind::Avif).hdr);
        MainWindow next(false);
        QVERIFY(!next.viewport()->hdrEnabled());
        QCOMPARE(next.viewport()->exportWhite(), 240.f);
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        const auto raw = workflowPhoto();
        QVERIFY(window.openPath(raw));
        QCOMPARE(window.edits().grade.exposure, .75f);
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 120000);
        const auto project = temp.filePath("saved.rawproc.json");
        QVERIFY(window.saveProject(project));
        QTimer::singleShot(0, &window, [&] {
            auto *d = window.findChild<QDialog *>("defaultsDialog");
            auto *buttons = d->findChild<QDialogButtonBox *>("defaultButtons");
            buttons->button(QDialogButtonBox::RestoreDefaults)->click();
            buttons->button(QDialogButtonBox::Cancel)->click();
        });
        action->trigger();
        QCOMPARE(EditorDefaults::load().edits.grade.exposure, .75f);
        QTimer::singleShot(0, &window, [&] {
            auto *d = window.findChild<QDialog *>("defaultsDialog");
            auto *buttons = d->findChild<QDialogButtonBox *>("defaultButtons");
            buttons->button(QDialogButtonBox::RestoreDefaults)->click();
            buttons->button(QDialogButtonBox::Save)->click();
        });
        action->trigger();
        QCOMPARE(window.edits().grade.exposure, .75f);
        QCOMPARE(EditorDefaults::load().edits.grade.exposure, 0.f);
        QVERIFY(window.openPath(raw));
        QCOMPARE(window.edits().grade.exposure, 0.f);
        QVERIFY(window.openPath(project));
        QCOMPARE(window.edits().grade.exposure, .75f);
        QCOMPARE(window.viewport()->exportWhite(), 240.f);
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 120000);
        const auto restored = temp.filePath("restored.rawproc.json");
        QVERIFY(window.saveProject(restored));
        QFile savedProject(restored);
        QVERIFY(savedProject.open(QIODevice::ReadOnly));
        const auto restoredExport=nlohmann::json::parse(savedProject.readAll().toStdString()).at("export");
        savedProject.close();
        QCOMPARE(restoredExport.at("format").get<std::string>(), std::string("heic"));
        QCOMPARE(restoredExport.at("chroma").at("heic").get<int>(), 444);
        QCOMPARE(restoredExport.at("by_format").at("avif").at("quality").get<int>(), 84);
        QVERIFY(restoredExport.at("heic_compression").get<HeicCompression>() ==
                (HeicCompression{true, -2, -2, true}));

        const bool nativeDisabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restoreDialogs = qScopeGuard([&] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDisabled);
        });
        const auto destination = temp.filePath("memory.jpg");
        QSignalSpy exported(&window, &MainWindow::exportFinished);
        for (bool confirm : {false, true}) {
            QTimer::singleShot(0, &window, [&] {
                auto *options = window.findChild<QDialog *>("exportDialog");
                const auto closeOnFailure = qScopeGuard([&] { if (options->isVisible()) options->reject(); });
                auto *fmt = options->findChild<QComboBox *>("exportFormat");
                auto *quality = options->findChild<QSpinBox *>("exportQuality");
                QCOMPARE(fmt->currentData().toInt(), int(ExportKind::Heic));
                fmt->setCurrentIndex(fmt->findData(int(ExportKind::Jxl)));
                QCOMPARE(quality->value(), 90);
                quality->setValue(98);
                fmt->setCurrentIndex(fmt->findData(int(ExportKind::Jpeg)));
                quality->setValue(92);
                auto *sampling = options->findChild<QComboBox *>("exportChromaSampling");
                sampling->setCurrentIndex(sampling->findData(int(ChromaSampling::S422)));
                options->findChild<QCheckBox *>("exportKeepMetadata")->setChecked(false);
                QTimer::singleShot(0, &window, [&] {
                    auto *file = window.findChild<QFileDialog *>();
                    if (confirm) {
                        file->setDirectory(QFileInfo(destination).absolutePath());
                        auto *name = file->findChild<QLineEdit *>("fileNameEdit");
                        QVERIFY(name);
                        name->setText(QFileInfo(destination).fileName());
                        static_cast<QDialog *>(file)->accept();
                    } else
                        file->reject();
                });
                options->accept();
            });
            window.findChild<QPushButton *>("exportPhoto")->click();
            if (!confirm) {
                QCOMPARE(EditorDefaults::load().exports.format, ExportKind::Avif);
                QCOMPARE(window.viewport()->exportWhite(), 240.f);
                QVERIFY(!QFileInfo::exists(destination));
            }
        }
        QTRY_COMPARE_WITH_TIMEOUT(exported.size(), 1, 120000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY2(QFileInfo(destination).size() > 0, qPrintable(exported.first().first().toString()));
        verify_jpeg_sampling(destination, ChromaSampling::S422);
        const auto memory = EditorDefaults::load().exports;
        QCOMPARE(memory.format, ExportKind::Jpeg);
        QCOMPARE(memory.current().quality, 92);
        QVERIFY(!memory.current().keep_original_metadata);
        QCOMPARE(memory.formats.at(ExportKind::Jxl).quality, 98);
        QCOMPARE(memory.formats.at(ExportKind::Avif).quality, 90); // The old project used 84.
        QCOMPARE(memory.formats.at(ExportKind::Heic).reference_white, 203.f);
        QVERIFY(window.saveProject(restored));
        QVERIFY(window.openPath(raw));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 120000);
        QTimer::singleShot(0, &window, [&] {
            auto *options = window.findChild<QDialog *>("exportDialog");
            const auto close = qScopeGuard([&] { options->reject(); });
            auto *fmt = options->findChild<QComboBox *>("exportFormat");
            QCOMPARE(fmt->currentData().toInt(), int(ExportKind::Jpeg));
            fmt->setCurrentIndex(fmt->findData(int(ExportKind::Jxl)));
            QCOMPARE(options->findChild<QSpinBox *>("exportQuality")->value(), 98);
        });
        window.findChild<QPushButton *>("exportPhoto")->click();
        QCOMPARE(EditorDefaults::load().exports.format, ExportKind::Jpeg);
    }
    void carry_corrections_workflow() {
        const QDir photos(QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/TestImages");
        const auto first = photos.filePath("Building_In_Sunset.ARW");
        const auto second = photos.filePath("Power_Transmission_Tower_With_Clear_Sky.ARW");
        if (!QFileInfo::exists(first) || !QFileInfo::exists(second)) QSKIP("Two original Sony RAWs are required");
        QTemporaryDir temp;
        MainWindow window(true);
        prepareTestWindow(window);
        window.show();
        QVERIFY(window.openPath(first));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        auto e = window.edits();
        e.grade.exposure = .6f;
        e.white_balance.kelvin = 4880;
        e.geometry.enabled = true;
        e.geometry.left = .12f;
        e.lens.focal = 123;
        e.lens.enabled = true;
        e.lens.distortion = false;
        e.lens.vignetting = true;
        window.changeEdits(e, "First grade");
        auto *slider = window.findChild<QSlider *>("lensVignettingStrengthSlider");
        QVERIFY(slider && slider->isEnabled());
        slider->setValue(500);
        QCOMPARE(window.edits().lens.vignetting_strength, .5f);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        const auto saved = temp.filePath("first.rawproc.json");
        QVERIFY(window.saveProject(saved));
        QFile project(saved);
        QVERIFY(project.open(QIODevice::ReadOnly));
        QCOMPARE(nlohmann::json::parse(project.readAll().toStdString()).at("pipeline_version").get<int>(), 14);
        project.close();
        QStringList choices;
        QTimer responses;
        connect(&responses, &QTimer::timeout, &window, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box)
                return;
            if (!choices.isEmpty())
                for (auto *button : box->buttons())
                    if (button->text().remove('&') == choices.front() ||
                        (choices.front() == "Discard" && box->standardButton(button) == QMessageBox::Discard)) {
                        choices.removeFirst();
                        button->click();
                        return;
                    }
            const auto title = box->windowTitle() + " " + box->text();
            box->reject();
            QFAIL(qPrintable(title));
        });
        responses.start(20);
        choices = {"Cancel"};
        QVERIFY(!window.openPath(second));
        QVERIFY(choices.isEmpty());
        QCOMPARE(window.edits().grade.exposure, .6f);
        choices = {"Carry basic corrections"};
        auto *list = window.findChild<QListWidget *>("files");
        const auto items = list->findItems(QFileInfo(second).fileName(), Qt::MatchExactly);
        QCOMPARE(items.size(), 1);
        list->setCurrentItem(items.front());
        QTRY_VERIFY_WITH_TIMEOUT(choices.isEmpty() && window.ready() && !window.busy(), 60000);
        QCOMPARE(window.edits().grade.exposure, .6f);
        QCOMPARE(window.edits().white_balance.kelvin, 4880.f);
        QCOMPARE(window.edits().lens.vignetting_strength, .5f);
        QCOMPARE(window.edits().lens.focal, 0.f);
        QCOMPARE(window.edits().geometry.left, 0.f);
        QCOMPARE(window.undoStack()->count(), 1);
        window.undoStack()->undo();
        QCOMPARE(window.edits().grade.exposure, 0.f);
        QVERIFY(window.undoStack()->isClean());
        window.undoStack()->redo();
        auto next = window.edits();
        next.grade.exposure = -.8f;
        next.white_balance = {};
        next.white_balance.neutral_gains = {.8f, 1.f, 1.15f};
        window.changeEdits(next, "Unsaved grade");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        choices = {"Discard", "Carry basic corrections"};
        QVERIFY(window.openPath(saved));
        QTRY_VERIFY_WITH_TIMEOUT(choices.isEmpty() && window.ready() && !window.busy(), 60000);
        QCOMPARE(window.edits().grade.exposure, -.8f);
        QCOMPARE(window.edits().white_balance.kelvin, 4880.f);
        QCOMPARE(window.edits().geometry.left, .12f);
        QCOMPARE(window.edits().lens.focal, 123.f);
        window.undoStack()->undo();
        QCOMPARE(window.edits().grade.exposure, .6f);
        choices = {"Open normally"};
        QVERIFY(window.openPath(second));
        QTRY_VERIFY_WITH_TIMEOUT(choices.isEmpty() && window.ready() && !window.busy(), 60000);
        QCOMPARE(window.edits().grade.exposure, 0.f);
    }
    void legacy_export_memory() {
        nlohmann::json legacy = {{"format", "jpg"}, {"hdr", false}, {"quality", 94}, {"reference_white", 230},
                                 {"metadata", false}, {"chroma", {{"avif", 422}, {"jpeg", 444}, {"heic", 420}}},
                                 {"heic_compression", HeicCompression{true, -2, 1, true}}};
        const auto profiles = ExportPreferences::fromJson(legacy);
        QCOMPARE(profiles.format, ExportKind::Jpeg);
        for (const auto &[kind, s] : profiles.formats) {
            QCOMPARE(s.hdr, false);
            QCOMPARE(s.quality, 94);
            QCOMPARE(s.reference_white, 230.f);
            QVERIFY(!s.keep_original_metadata);
        }
        QCOMPARE(profiles.current().sampling, ChromaSampling::S444);
        QCOMPARE(profiles.formats.at(ExportKind::Avif).sampling, ChromaSampling::S422);
        QCOMPARE(profiles.formats.at(ExportKind::Heic).sampling, ChromaSampling::S420);
        QVERIFY(profiles.formats.at(ExportKind::Heic).heic_compression == (HeicCompression{true, -2, 1, true}));
        const auto roundtrip = ExportPreferences::fromJson(profiles.json());
        QVERIFY(roundtrip.formats == profiles.formats);
        legacy.erase("metadata");
        QVERIFY(ExportPreferences::fromJson(legacy).current().keep_original_metadata);
    }
    void one_time_settings_migration() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings old(dir.filePath("old.ini"), QSettings::IniFormat);
        QSettings fresh(dir.filePath("new.ini"), QSettings::IniFormat);
        Edits edits;
        edits.grade.exposure = .85f;
        auto defaults = nlohmann::json{{"edits", edits_to_json(edits)}, {"white_mode", 2}, {"custom_white", 225},
                                      {"hdr_preview", true}, {"gpu", false}, {"export", ExportPreferences{}.json()}};
        const auto bytes = QByteArray::fromStdString(defaults.dump());
        const QString jpegKey = "exportMemory/" + export_extension(ExportKind::Jpeg);
        const auto jpeg = QByteArray(R"({"quality":85,"hdr":false,"reference_white":203,"sampling":444})");
        old.setValue("defaults/v1", bytes);
        old.setValue("folders/lastOpen", dir.path());
        old.setValue("view/whiteBackground", true);
        old.setValue("view/cropGrid", false);
        old.setValue("view/photoGrid", true);
        old.setValue("view/gridDivisions", 999);
        old.setValue(jpegKey, jpeg);
        old.setValue("exportMemory/avif", "broken");
        old.setValue("exportMemory/lastFormat", export_extension(ExportKind::Jpeg));
        old.setValue("unknown", 1);
        fresh.setValue("view/photoGrid", false);
        migrateLegacyPreferences(old, fresh);
        QCOMPARE(fresh.value("defaults/v1").toByteArray(), bytes);
        QCOMPARE(fresh.value(jpegKey).toByteArray(), jpeg);
        QCOMPARE(fresh.value("exportMemory/lastFormat").toString(), export_extension(ExportKind::Jpeg));
        QCOMPARE(fresh.value("folders/lastOpen").toString(), dir.path());
        QVERIFY(fresh.value("view/whiteBackground").toBool());
        QVERIFY(!fresh.value("view/photoGrid").toBool());
        QVERIFY(!fresh.contains("view/gridDivisions") && !fresh.contains("exportMemory/avif") && !fresh.contains("unknown"));
        fresh.remove("view/cropGrid");
        migrateLegacyPreferences(old, fresh);
        QVERIFY(!fresh.contains("view/cropGrid"));
        QSettings existing(dir.filePath("existing.ini"), QSettings::IniFormat);
        existing.setValue("defaults/v1", bytes);
        migrateLegacyPreferences(old, existing);
        QVERIFY(!existing.contains(jpegKey));
        QSettings damaged(dir.filePath("damaged.ini"), QSettings::IniFormat);
        old.setValue("defaults/v1", "invalid JSON");
        migrateLegacyPreferences(old, damaged);
        QVERIFY(!damaged.contains("defaults/v1"));
        QCOMPARE(damaged.value(jpegKey).toByteArray(), jpeg);
    }

    void viewer_background_menu() {
        QTemporaryDir settingsDir;
        const auto format = QSettings::defaultFormat();
        const auto org = QCoreApplication::organizationName();
        const auto restoreSettings = qScopeGuard([&] {
            QSettings::setDefaultFormat(format);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                               QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
            QCoreApplication::setOrganizationName(org);
        });
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        QCoreApplication::setOrganizationName("RawProcessingTests");
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(640, 480);
        canvas.show();
        QCOMPARE(canvas.canvasColor(), QColor(Qt::black));
        const auto view = canvas.view();
        Image scene(64, 64);
        for (auto &p : scene.pixels)
            p = {.25f, .25f, .25f};
        canvas.setFrame(to_srgb(scene), {64, 64, 32, 32, 1}, 64, 64, 0, to_linear_surface(scene));
        const auto click = [&](QPoint p) {
            QContextMenuEvent ev(QContextMenuEvent::Mouse, p, canvas.mapToGlobal(p));
            QApplication::sendEvent(&canvas, &ev);
        };
        click(canvas.rect().center());
        QVERIFY(!canvas.findChild<QMenu *>());
        click({2, 2});
        auto *menu = canvas.findChild<QMenu *>();
        QVERIFY(menu);
        for (int black : {0, 25, 50, 75, 100}) {
            auto *action = menu->findChild<QAction *>(QString("backgroundBlack%1").arg(black));
            QVERIFY(action);
            action->trigger();
            const int level = qRound(255 * (100 - black) / 100.);
            QCOMPARE(canvas.canvasColor(), QColor(level, level, level));
            const auto image = canvas.sdrSnapshot();
            QCOMPARE(image.pixelColor(2, 2), canvas.canvasColor());
            QVERIFY(image.pixelColor(view.width / 2, view.height / 2).red() < 180);
        }
        auto *custom = menu->findChild<QAction *>("backgroundCustom");
        QVERIFY(custom);
        custom->trigger();
        auto *picker = canvas.findChild<QColorDialog *>();
        QVERIFY(picker);
        picker->setCurrentColor(QColor("#507386"));
        picker->accept();
        QCOMPARE(canvas.canvasColor(), QColor("#507386"));
        Viewport reopened;
        QCOMPARE(reopened.canvasColor(), canvas.canvasColor());
    }
    void private_tiled_memory() {
#ifdef Q_OS_WIN
        const auto project = qEnvironmentVariable("RAWDEV_TEST_TILED_PROJECT");
        if (project.isEmpty())
            QSKIP("Requires a private 16-shot 2x project");
        Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
        Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
        QVERIFY(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
        QVERIFY(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                              IID_PPV_ARGS(&adapter))));
        const auto usage = [&] {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            return SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))
                       ? info.CurrentUsage
                       : 0ULL;
        };
        std::atomic<quint64> peak{usage()};
        std::jthread meter([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                peak = std::max<quint64>(peak.load(), usage());
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1650, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 600000);
        auto edits = window.edits();
        QCOMPARE(edits.pixel_shift.scale, 2);
        edits.geometry = {};
        window.changeEdits(edits, "Inspect uncut 2x capture");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 180000);
        auto canvas = window.viewport();
        const auto size = canvas->imageSize();
        QVERIFY(size.width * size.height > 120000000);
        QVERIFY(window.lastResult().gpu_frame && !window.lastResult().gpu_frame->levels.empty());
        for (double zoom : {.1, 1., 2.}) {
            canvas->setZoom(zoom);
            canvas->centerOn(size.width * .52, size.height * .64);
            QVERIFY(!canvas->hdrReadback().isNull());
        }
        qInfo() << "Full photo" << size.width << size.height << "current / sampled peak local GPU bytes"
                << usage() << peak.load();
        edits.noise.enabled = edits.sharpening.enabled = true;
        edits.sharpening.clarity = .2f;
        window.changeEdits(edits, "Detail and local mask");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 180000);
        QVERIFY(window.lastResult().gpu && window.lastResult().gpu_frame);
        QVERIFY(!canvas->hdrReadback().isNull());
        qInfo() << "After detail current / peak bytes" << usage() << peak.load();
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QVERIFY(window.exportTo(temp.filePath("uncropped.exr"), ExportKind::Exr));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 300000);
        QCOMPARE(errors.size(), 0);
        QCOMPARE(exports.size(), 1);
        qInfo() << "After verified full EXR current / peak bytes" << usage() << peak.load();
        QVERIFY(peak.load() > 0 && peak.load() < 1000000000ULL);
#endif
    }
    void pixel_shift_private_workflow() {
        const auto folder = qEnvironmentVariable("RAWDEV_TEST_PXS_HANDOFF");
        if (folder.isEmpty())
            QSKIP("Private pixel-shift photos are supplied through RAWDEV_TEST_PXS_HANDOFF");
        QFile manifest(QDir(folder).filePath("datasets.json"));
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        const auto datasets = nlohmann::json::parse(manifest.readAll().toStdString());
        const auto output = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/pixelshift-validation/private-ui";
        QVERIFY(QDir().mkpath(output));
        nlohmann::json evidence = nlohmann::json::array();
        for (int count : {4, 16}) {
            QStringList paths;
            for (const auto &g : datasets.at("groups"))
                if (g.at("kind") == "pixelshift" && g.at("frame_count") == count) {
                    for (const auto &path : g.at("raw_paths"))
                        paths.append(QDir(folder).filePath(QString::fromStdString(path.get<std::string>())));
                    break;
                }
            QCOMPARE(paths.size(), count);
            MainWindow window(false);
            prepareTestWindow(window);
            window.resize(1500, 960);
            window.show();
            QSignalSpy errors(&window, &MainWindow::errorOccurred),
                exports(&window, &MainWindow::exportFinished);
            auto *controller = window.findChild<Controller *>();
            QVERIFY(controller);
            connect(controller, &Controller::progressChanged, &window, [output](const QString &stage) {
                QFile log(output + "/progress.txt");
                if (log.open(QIODevice::Append))
                    log.write(stage.toUtf8() + "\n");
            });
            auto reversed = paths;
            std::reverse(reversed.begin(), reversed.end());
            QVERIFY(!window.openPixelShift(paths.mid(0, count - 1)));
            QCOMPARE(errors.size(), 1);
            errors.clear();
            auto duplicate = paths;
            duplicate.back() = duplicate.front();
            QVERIFY(window.openPixelShift(duplicate));
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
            QCOMPARE(errors.size(), 1);
            errors.clear();
            if (count == 16) {
                QVERIFY(window.openPixelShift(paths.mid(0, 4)));
                QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
                QCOMPARE(errors.size(), 1);
                errors.clear();
            }
            QElapsedTimer timer;
            timer.start();
            QVERIFY(window.openPixelShift(reversed));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 600000);
            QCOMPARE(errors.size(), 0);
            QCOMPARE(window.lastResult().request.sources, paths);
            QCOMPARE(window.counters().decodes, unsigned(count));
            QCOMPARE(window.lastResult().metadata.at("pixel_shift").at("frames").get<int>(), count);
            auto *action = window.findChild<QAction *>("pixelShiftSettings");
            QVERIFY(action && action->isEnabled());
            action->trigger();
            auto *dialog = window.findChild<PixelShiftDialog *>();
            QVERIFY(dialog);
            QVERIFY(dialog->grab().save(output + QString("/settings-%1.png").arg(count)));
            dialog->hide();
            const auto initial = window.lastResult().composed.get();
            const auto hashes = window.lastResult().source_hashes;
            const int nativeWidth = window.lastResult().metadata.at("width"),
                      nativeHeight = window.lastResult().metadata.at("height");
            auto edits = window.edits();
            MaskGroup group;
            group.id = 1;
            group.name = "Sampling regression";
            group.grade.exposure = .3f;
            MaskShape shape;
            shape.id = 1;
            shape.kind = "rectangle";
            shape.points = {{nativeWidth * .35f, nativeHeight * .35f},
                            {nativeWidth * .55f, nativeHeight * .55f}};
            group.shapes.push_back(shape);
            edits.masks.push_back(group);
            window.changeEdits(edits, "Add local mask");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
            const auto originalShape = window.edits().masks.front().shapes.front();
            const auto merges = window.counters().pixel_shift_merges;
            edits = window.edits();
            edits.grade.exposure = 2.55f;
            window.changeEdits(edits, "Exposure after fusion");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
            QCOMPARE(window.counters().pixel_shift_merges, merges);
            QCOMPARE(window.lastResult().composed.get(), initial);
            edits = window.edits();
            edits.geometry.enabled = true;
            edits.geometry.left = .4f;
            edits.geometry.right = .47f;
            edits.geometry.top = .35f;
            edits.geometry.bottom = .42f;
            if (count == 16) {
                edits.pixel_shift.scale = 2;
                edits.pixel_shift.reference = 1;
            }
            window.changeEdits(edits, "Select output sampling and crop");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 600000);
            QCOMPARE(errors.size(), 0);
            QCOMPARE(window.lastResult().metadata.at("width").get<int>(),
                     nativeWidth * (count == 16 ? 2 : 1));
            QVERIFY(window.edits().masks.front().shapes.front() == originalShape);
            const auto frame = spatial_frame(window.lastResult().metadata);
            MaskGeometry geometry(frame, {edits.lens, edits.ca, {}, 0});
            const auto p = originalShape.points.front();
            const auto mapped = geometry.outof(originalShape.space, {p.x, p.y});
            const double ratio = count == 16 ? 2 : 1;
            QVERIFY(std::hypot(mapped[0] - ((p.x - .5) * ratio + .5), mapped[1] - ((p.y - .5) * ratio + .5)) <
                    .01);
            const auto project = output + QString("/group-%1.rawproc.json").arg(count);
            std::vector<std::pair<std::size_t, Rgb>> fusionSamples;
            const auto fusionBefore = window.lastResult().composed.get();
            for (int sy = 1; sy <= 8; ++sy)
                for (int sx = 1; sx <= 8; ++sx) {
                    const auto i = std::size_t(fusionBefore->height * sy / 9) * fusionBefore->width +
                                   fusionBefore->width * sx / 9;
                    fusionSamples.emplace_back(i, fusionBefore->pixels[i]);
                }
            QVERIFY(window.saveProject(project));
            QFile projectFile(project);
            QVERIFY(projectFile.open(QIODevice::ReadOnly));
            const auto saved = nlohmann::json::parse(projectFile.readAll().toStdString());
            projectFile.close();
            QCOMPARE(saved.at("version").get<int>(), 12);
            QCOMPARE(saved.at("pixel_shift_sources").size(), std::size_t(count));
            QVERIFY(window.openPath(project));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 600000);
            QCOMPARE(errors.size(), 0);
            QCOMPARE(window.lastResult().source_hashes, hashes);
            QCOMPARE(window.edits().pixel_shift.scale, count == 16 ? 2 : 1);
            for (const auto &[i, pixel] : fusionSamples)
                for (int c = 0; c < 3; ++c)
                    QVERIFY(std::abs(window.lastResult().composed->pixels[i][c] - pixel[c]) /
                                (1 + std::abs(pixel[c])) <
                            1e-5f);
            QVERIFY(window.edits().masks.front().shapes.front() == originalShape);
            QVERIFY(window.viewport()->sdrSnapshot().save(output + QString("/reopened-%1.png").arg(count)));
            const auto dimensions = window.viewport()->imageSize();
            const QSize expected(dimensions.width, dimensions.height);
            const auto destination = output + QString("/group-%1-hdr.jxl").arg(count);
            QVERIFY(window.exportTo(destination, ExportKind::Jxl, {true, 100, 203}));
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 180000);
            QCOMPARE(exports.size(), 1);
            QCOMPARE(errors.size(), 0);
            QCOMPARE(read_modern_export(destination, ExportKind::Jxl, expected).size, expected);
            verify_export_metadata(destination,
                                   read_export_metadata(paths[count == 16 ? 1 : 0], expected, false));
            const auto exr = output + QString("/group-%1.exr").arg(count);
            QVERIFY(window.exportTo(exr, ExportKind::Exr));
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 180000);
            QCOMPARE(exports.size(), 2);
            QCOMPARE(errors.size(), 0);
            const auto decoded = read_exr(native_path(exr));
            QCOMPARE(QSize(decoded.width, decoded.height), expected);
            for (int i = 0; i < count; ++i)
                QCOMPARE(file_sha256(paths[i]), hashes[i]);
            evidence.push_back({{"frames", count},
                                {"elapsed_ms", timer.elapsed()},
                                {"sampling", count == 16 ? 2 : 1},
                                {"export_dimensions", {expected.width(), expected.height()}},
                                {"pixel_shift", window.lastResult().metadata.at("pixel_shift")},
                                {"originals_unchanged", true},
                                {"mask_snapshot_unchanged", true},
                                {"project_reopen", true}});
            QFile record(output + "/results.json");
            QVERIFY(record.open(QIODevice::WriteOnly));
            record.write(QByteArray::fromStdString(evidence.dump(2)));
        }
    }
    void pixel_shift_private_export_pixels() {
        if (qEnvironmentVariable("RAWDEV_TEST_PXS_HANDOFF").isEmpty())
            QSKIP("Private export checks require explicit private fixture opt-in");
        const auto output = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/pixelshift-validation/private-ui";
        QFile resultFile(output + "/results.json");
        QVERIFY(resultFile.open(QIODevice::ReadOnly));
        const auto results = nlohmann::json::parse(resultFile.readAll().toStdString());
        for (const auto &result : results) {
            const int count = result.at("frames");
            const auto project = output + QString("/group-%1.rawproc.json").arg(count);
            QFile file(project);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto saved = nlohmann::json::parse(file.readAll().toStdString());
            const auto edits = edits_from_json(saved.at("edits"));
            std::vector<std::filesystem::path> paths;
            for (const auto &source : saved.at("pixel_shift_sources"))
                paths.push_back(native_path(QDir(output).absoluteFilePath(
                    QString::fromStdString(source.at("path").get<std::string>()))));
            auto data = PixelShiftData::load(paths, native_path(output + "/verification-cache"));
            const auto &report = result.at("pixel_shift");
            std::vector<PixelShiftPosition> positions;
            for (const auto &p : report.at("positions"))
                positions.push_back(
                    {p.at("dy").get<double>() + report["canvas_origin_in_reference"][0].get<double>(),
                     p.at("dx").get<double>() + report["canvas_origin_in_reference"][1].get<double>(),
                     p.at("correlation"), p.at("regional_spread"), p.at("reliable")});
            const auto noise = report.at("noise_model").get<std::array<std::array<float, 2>, 3>>();
            const auto image = read_exr(native_path(output + QString("/group-%1.exr").arg(count)));
            const int scale = edits.pixel_shift.scale, w = data->source(0).width * scale,
                      h = data->source(0).height * scale;
            QCOMPARE(data->source(0).metadata.value("orientation_libraw", 0), 0);
            const int x0 = int(std::floor(edits.geometry.left * w)),
                      y0 = int(std::floor(edits.geometry.top * h));
            const int px = x0 + image.width / 2, py = y0 + image.height / 2;
            const int rx = px / scale - 8, ry = py / scale - 8;
            const auto base =
                data->reconstruct(edits.pixel_shift, {}, {}, &positions, &noise, {rx, ry, 16, 16});
            const auto pixel =
                base.image->pixels[std::size_t(py - ry * scale) * base.image->width + px - rx * scale];
            const auto actual = image.pixels[std::size_t(image.height / 2) * image.width + image.width / 2];
            const double gain = std::exp2(edits.grade.exposure + edits.masks.front().grade.exposure);
            for (int c = 0; c < 3; ++c)
                QVERIFY2(std::abs(actual[c] - pixel[c] * gain) / (1 + std::abs(actual[c])) < 3e-4,
                         "Exported pixel does not include the mask at the correct native/2x location");
        }
    }
    void pixel_shift_private_reference_metadata() {
        if(qEnvironmentVariable("RAWDEV_TEST_PXS_HANDOFF").isEmpty())QSKIP("Private fixture opt-in required");
        const auto folder=QString::fromUtf8(RAWDEV_SOURCE_DIR)+"/output/pixelshift-validation/private-ui";
        QFile original(folder+"/group-4.rawproc.json");QVERIFY(original.open(QIODevice::ReadOnly));
        auto project=nlohmann::json::parse(original.readAll().toStdString());original.close();
        project["edits"]["pixel_shift"]["reference"]=1;
        const auto path=folder+"/reference-metadata.rawproc.json";
        QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write(QByteArray::fromStdString(project.dump(2)));file.close();
        MainWindow window(false);prepareTestWindow(window);window.resize(1100,750);window.show();
        QSignalSpy errors(&window,&MainWindow::errorOccurred),exports(&window,&MainWindow::exportFinished);
        QVERIFY(window.openPath(path));QTRY_VERIFY_WITH_TIMEOUT(window.ready()&&!window.busy(),300000);QCOMPARE(errors.size(),0);
        const auto destination=folder+"/reference-metadata.exr";
        QVERIFY(window.exportTo(destination,ExportKind::Exr));QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),90000);
        QCOMPARE(errors.size(),0);QCOMPARE(exports.size(),1);
        QFile result(destination);QVERIFY(result.open(QIODevice::ReadOnly));const auto bytes=result.read(2*1024*1024);
        QByteArray marker("rawdev:provenance");marker.append('\0');marker.append("string");marker.append('\0');
        const auto index=bytes.indexOf(marker);QVERIFY(index>=0);const auto offset=index+marker.size();
        QVERIFY(offset+4<=bytes.size());const auto size=qFromLittleEndian<quint32>(bytes.constData()+offset);
        QVERIFY(size<=quint32(bytes.size()-offset-4));const auto metadata=nlohmann::json::parse(bytes.mid(offset+4,size).toStdString());
        const auto sources=window.lastResult().request.sources;const auto hashes=window.lastResult().source_hashes;
        QCOMPARE(QString::fromStdString(metadata.at("source").get<std::string>()),sources[1]);
        QCOMPARE(QString::fromStdString(metadata.at("source_sha256").get<std::string>()),hashes[1]);
        QCOMPARE(QString::fromStdString(metadata.at("coordinate_reference_source").at("path").get<std::string>()),sources[0]);
        QCOMPARE(QString::fromStdString(metadata.at("coordinate_reference_source").at("sha256").get<std::string>()),hashes[0]);
    }
    void gpu_required_and_recovery() {
        const auto path =
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(path))
            QSKIP("RAW fixture unavailable");
        std::atomic_int attempts{};
        std::atomic_bool failNext{};
        Controller controller(nullptr, [&] {
            if (++attempts == 1 || failNext.exchange(false))
                throw std::runtime_error("Injected transient device failure");
        });
        Result last;
        int completed = 0;
        QString failure;
        connect(&controller, &Controller::completed, this, [&](const Result &r) {
            last = r;
            ++completed;
        });
        connect(&controller, &Controller::failed, this, [&](const QString &e) { failure = e; });
        Request r;
        r.path = path;
        r.source_token = 1;
        r.view = {200, 150, 0, 0, 1};
        r.edits.algorithm = "rcd";
        controller.submit(r);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 45000);
        QCOMPARE(completed, 0);
        QVERIFY2(failure.contains("hardware GPU") && failure.contains("Injected"), qPrintable(failure));
        failure.clear();
        r.selection_source = true;
        controller.submit(r);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 45000);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY2(last.gpu, qPrintable(last.processing_device));
        QCOMPARE(attempts.load(), 2);
        QVERIFY(!last.gpu_frame && !last.processed && last.selection_image);
        QCOMPARE(last.white_balance_source, last.composed);
        QCOMPARE(last.selection_image->width, 4688);
        QCOMPARE(last.selection_image->height, 7028);
        QVERIFY(last.timings.size() >= 4);
        const auto preview = segmentation_preview({}, last.selection_image.get(), 0, {256, 256});
        QVERIFY(!preview.isNull());
        // Invalid preview dimensions are request-specific; the next ordinary request can use the GPU.
        r.selection_source = false;
        r.view.width = 0;
        r.view.height = 1;
        controller.submit(r);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 45000);
        QCOMPARE(completed, 1);
        QVERIFY2(failure.contains("dimensions"), qPrintable(failure));
        failure.clear();
        r.view = {200, 150, 0, 0, 1};
        controller.submit(r);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 45000);
        QVERIFY2(last.gpu, qPrintable(last.processing_device));
        QCOMPARE(completed, 2);
        QTemporaryDir dir;
        r.kind = Request::Kind::Exr;
        r.destination = dir.filePath("existing.exr");
        QFile destination(r.destination);
        QVERIFY(destination.open(QIODevice::WriteOnly));
        destination.write("original");
        destination.close();
        failNext = true;
        controller.submit(r);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 45000);
        QCOMPARE(completed, 2);
        QVERIFY(failure.contains("Injected"));
        QVERIFY(destination.open(QIODevice::ReadOnly));
        QCOMPARE(destination.readAll(), QByteArray("original"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files).size(), 1);
        failure.clear();
        r.kind = Request::Kind::Preview;
        controller.submit(r);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.busy(), 45000);
        QCOMPARE(completed, 3);
        QVERIFY2(last.gpu && failure.isEmpty(), qPrintable(failure));
    }
    void wb_bad_metadata() {
        AdjustmentPanel panel(new QWidget);
        nlohmann::json meta{{"width", 128},
                            {"height", 96},
                            {"camera_to_linear_srgb", {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}},
                            {"daylight_white_balance_green_reference", {0, 1, 1}}};
        panel.setEdits({}, true, {}, meta);
        bool found = false;
        for (auto *label : panel.findChildren<QLabel *>())
            found |= label->text().contains("estimate unavailable");
        QVERIFY(found);
        meta["camera_to_linear_srgb"] = "bad";
        panel.setEdits({}, true, {}, meta); // must not escape the UI boundary.
    }
    void destination_identity() {
        const QDir directory(QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/editor-validation");
        QVERIFY(QDir().mkpath(directory.path()));
        QTemporaryFile source(directory.filePath("identity-XXXXXX.ARW"));
        QTemporaryFile other(directory.filePath("other-XXXXXX.json"));
        QVERIFY(source.open());
        QVERIFY(other.open());
        source.write("file-identity fixture");
        source.close();
        other.close();
        require_distinct_destination(source.fileName(), other.fileName());
        require_distinct_destination(source.fileName(), source.fileName() + ".new.exr");
        QVERIFY_EXCEPTION_THROWN(require_distinct_destination(source.fileName(), source.fileName()),
                                 std::runtime_error);
#ifdef Q_OS_WIN
        QVERIFY_EXCEPTION_THROWN(require_distinct_destination(source.fileName(), source.fileName().toUpper()),
                                 std::runtime_error);
#endif
        const auto alias = source.fileName() + ".json";
        std::error_code error;
        std::filesystem::create_hard_link(native_path(source.fileName()), native_path(alias), error);
        if (error == std::errc::permission_denied)
            QSKIP(
                "Sandbox denies hard-link creation; run destination_identity outside it to verify aliases.");
        QVERIFY2(!error, error.message().c_str());
        const auto cleanup = qScopeGuard([&] { QFile::remove(alias); });
        QVERIFY_EXCEPTION_THROWN(require_distinct_destination(source.fileName(), alias), std::runtime_error);
    }
    void scope_reference_and_curve_pick() {
        Image input(64, 64);
        for (size_t i = 0; i < input.pixels.size(); ++i)
            input.pixels[i] = {float(i % 64) / 16, .18f, 1.f};
        auto data = calculate_scopes(input, 0);
        ScopePlot plot;
        prepareTestWindow(plot);
        plot.resize(640, 400);
        plot.show();
        plot.setData(data);
        for (bool hdr : {false, true})
            for (int mode = 0; mode < 3; ++mode) {
                plot.setMode(mode, hdr ? ScopeDomain::HdrEv : ScopeDomain::SdrPercent);
                const auto line = plot.zeroEvLine();
                QVERIFY(mode ? line.y1() == line.y2() : line.x1() == line.x2());
                QVERIFY(QRectF(plot.rect()).contains(line.p1()) && QRectF(plot.rect()).contains(line.p2()));
                const auto image = plot.grab().toImage();
                int gold = 0;
                for (int y = 0; y < image.height(); ++y)
                    for (int x = 0; x < image.width(); ++x) {
                        const auto c = image.pixelColor(x, y);
                        gold += c.red() > 180 && c.green() > 130 && c.green() < 220 && c.blue() < 150;
                    }
                QVERIFY(gold > 50);
            }
        plot.setLuminanceContext(203, 406);
        plot.setMode(0, ScopeDomain::HdrNits);
        const auto white = plot.zeroEvLine();
        const auto oneStop = plot.displayPeakLine().x1() - white.x1();
        QVERIFY(oneStop > 0);
        plot.setLuminanceContext(203, 470);
        const auto previousPeak = plot.displayPeakLine().x1();
        QVERIFY(std::abs((previousPeak - white.x1()) / oneStop -
                         std::log2(470. / 203.)) < 1e-6);
        plot.setLuminanceContext(100, 470);
        QVERIFY(plot.displayPeakLine().x1() > previousPeak);
        plot.setMode(1, ScopeDomain::HdrNits);
        QVERIFY(plot.displayPeakLine().y1() < plot.zeroEvLine().y1());
        plot.setLuminanceContext(203, 0);
        QVERIFY(plot.displayPeakLine().isNull());
        plot.setLuminanceContext(203, std::numeric_limits<double>::quiet_NaN());
        QVERIFY(plot.displayPeakLine().isNull());
        plot.setLuminanceContext(80, 10000);
        QVERIFY(plot.displayPeakLine().isNull());
        plot.setLuminanceContext(203, 470);
        plot.setMode(0, ScopeDomain::HdrNits);
        plot.setCompact(true);
        plot.resize(250, 120);
        const auto scopeEvidence = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/photo-tools";
        QVERIFY(QDir().mkpath(scopeEvidence));
        QVERIFY(plot.grab().save(scopeEvidence + "/histogram-nits-compact.png"));
        CurveDialog dialog;
        prepareTestWindow(dialog);
        dialog.show();
        Curves c;
        c.interpolation = CurveInterpolation::Smooth;
        c.channels[0] = {{0, 0}, {.25f, .12f}, {.75f, .9f}, {1, 1}};
        dialog.setCurves(c);
        auto *canvas = dialog.findChild<CurveCanvas *>();
        QSignalSpy edited(&dialog, &CurveDialog::edited);
        const float x = std::log(2.f) / std::log1p(c.range);
        const auto expected = curve_coordinate(c.channels[0], x, curve_slopes(c.channels[0]));
        dialog.picked(1);
        QCOMPARE(edited.count(), 1);
        QCOMPARE(canvas->curve().size(), size_t(5));
        const auto point = canvas->curve()[canvas->selectedPoint()];
        QVERIFY(std::abs(point.x - x) < 1e-6f && std::abs(point.y - expected) < 1e-6f);
        dialog.picked(1);
        QCOMPARE(edited.count(), 1);
        dialog.picked(8);
        QCOMPARE(edited.count(), 1);
        QVERIFY(dialog.findChild<QLabel *>("curvePickStatus")->text().contains("headroom"));
        auto *output = dialog.findChild<QDoubleSpinBox *>("curvePointOutput");
        output->setValue(output->value() + 1);
        QCOMPARE(canvas->curve()[canvas->selectedPoint()].x, point.x);
    }
    void crop_interaction() {
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(800, 600);
        canvas.show();
        Image image(400, 300);
        std::fill(image.pixels.begin(), image.pixels.end(), Rgb{.18f, .3f, .5f});
        canvas.setFrame(to_srgb(image), {800, 600, 200, 150, 1}, 400, 300, 0, to_linear_surface(image));
        canvas.fit();
        const auto clean = canvas.sdrSnapshot();
        const auto changedAt = [&](const QImage &a, const QImage &b, QPointF imagePoint) {
            const QPoint at = (canvas.widgetAt(imagePoint) * canvas.devicePixelRatioF()).toPoint();
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                    if (a.pixel(at + QPoint(dx, dy)) != b.pixel(at + QPoint(dx, dy)))
                        return true;
            return false;
        };
        canvas.setGridDivisions(false, 3);
        const auto thirds = canvas.sdrSnapshot();
        QVERIFY(changedAt(clean, thirds, {400./3, 141}));
        QVERIFY(!changedAt(clean, thirds, {160, 141}));
        canvas.setOverlaysVisible(false);
        QCOMPARE(canvas.sdrSnapshot(), clean);
        canvas.setOverlaysVisible(true);
        canvas.setGridDivisions(false, 0);
        canvas.beginCrop({.2, .2, .6, .6});
        const auto cropThirds = canvas.sdrSnapshot();
        canvas.setGridDivisions(true, 0);
        const auto cropPlain = canvas.sdrSnapshot();
        QVERIFY(changedAt(cropPlain, cropThirds, {160, 141}));
        QVERIFY(!changedAt(cropPlain, cropThirds, {400./3, 141}));
        canvas.setGridDivisions(true, 6);
        QVERIFY(changedAt(cropPlain, canvas.sdrSnapshot(), {120, 141}));
        canvas.setGridDivisions(true, 24);
        QVERIFY(changedAt(cropPlain, canvas.sdrSnapshot(), {90, 141}));
        const auto untouched = canvas.cropRectangle();
        QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt({80, 60}).toPoint());
        QCOMPARE(canvas.cropRectangle(), untouched);
        QSignalSpy changed(&canvas, &Viewport::cropChanged), accept(&canvas, &Viewport::cropAccepted),
            cancel(&canvas, &Viewport::cropCancelled);
        const auto drag = [&](QPointF from, QPointF to) {
            QTest::mousePress(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt(from).toPoint());
            QTest::mouseMove(&canvas, canvas.widgetAt(to).toPoint());
            QTest::mouseRelease(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt(to).toPoint());
        };
        drag({320, 240}, {280, 200});
        QVERIFY(changed.count() > 0);
        QVERIFY(canvas.cropRectangle().width() < .55);
        const auto resized = canvas.cropRectangle();
        const auto center = QPointF(resized.center().x() * 400, resized.center().y() * 300);
        drag(center, center + QPointF(20, 15));
        QVERIFY(std::abs(canvas.cropRectangle().width() - resized.width()) < 1e-8);
        QVERIFY(canvas.cropRectangle().left() > resized.left());
        QTest::keyClick(&canvas, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(canvas.cropRectangle() == resized);
        canvas.setCropAspect(1.5);
        auto r = canvas.cropRectangle();
        QVERIFY(std::abs(r.width() * 400 / (r.height() * 300) - 1.5) < 1e-8);
        drag({r.right() * 400, r.bottom() * 300}, {380, 270});
        r = canvas.cropRectangle();
        QVERIFY(std::abs(r.width() * 400 / (r.height() * 300) - 1.5) < 1e-8);
        QVERIFY(QRectF(0, 0, 1, 1).contains(r));
        QVERIFY(canvas.sdrSnapshot() != clean);
        canvas.setOverlaysVisible(false);
        QVERIFY(canvas.sdrSnapshot() == clean);
        canvas.setOverlaysVisible(true);
        QTest::keyClick(&canvas, Qt::Key_Return);
        QCOMPARE(accept.count(), 1);
        QTest::keyClick(&canvas, Qt::Key_Escape);
        QCOMPARE(cancel.count(), 1);
        canvas.endCrop();
        QVERIFY(!canvas.cropping());
        canvas.setFrame(to_srgb(image), {800, 600, 4000, 2000, .1}, 8000, 4000, 0);
        canvas.beginCrop({0, 0, 1, 1});
        canvas.setCropRectangle({.99999, .99999, .00001, .00001});
        canvas.setCropAspect(1);
        const auto tiny = canvas.cropRectangle();
        Edits small;
        small.geometry.enabled = true;
        small.geometry.left = float(tiny.left());
        small.geometry.top = float(tiny.top());
        small.geometry.right = float(tiny.right());
        small.geometry.bottom = float(tiny.bottom());
        validate_edits(small, 8000, 4000);
        QVERIFY(std::abs(tiny.width() * 8000 / (tiny.height() * 4000) - 1) < 1e-7);
        canvas.endCrop();
    }
    void curve_probe_pipeline() {
        GpuProcessor gpu;
        auto input = std::make_shared<Image>(128, 96);
        for (int y = 0; y < 96; ++y)
            for (int x = 0; x < 128; ++x)
                input->pixels[y * 128 + x] = {float(x) / 80 - .1f, float(y) / 90 + .1f, float(x + y) / 160};
        RawFrame f;
        f.width = 128;
        f.height = 96;
        f.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        f.metadata = {{"orientation_libraw", 0}};
        Edits e;
        e.grade.exposure = .4f;
        e.grade.contrast = .15f;
        e.grade.saturation = .8f;
        e.grade.curves_enabled = true;
        e.grade.curves.channels[0] = {{0, 0}, {.2f, .1f}, {.5f, .65f}, {1, 1}};
        e.grade.curves.channels[1] = {{0, 0}, {.4f, .6f}, {1, 1}};
        e.vignette.enabled = true;
        e.vignette.amount = -.6f;
        e.defringe.enabled = true;
        e.defringe.purple = .5f;
        e.noise.enabled = true;
        e.noise.radius = 2;
        e.noise.luminance = .1f;
        e.noise.chroma = .2f;
        const auto details = apply_details(*input, e.noise, e.sharpening);
        const auto global = apply_color(details, e.grade, e.white_balance, e.vignette, f, {}, e.defringe);
        MaskShape s;
        s.points = {{0, 0}, {128, 96}};
        s.feather = 0;
        MaskGroup first;
        first.id = 1;
        first.shapes = {s};
        first.grade.exposure = .5f;
        first.opacity = .4f;
        MaskGroup target = first;
        target.id = 2;
        target.grade = e.grade;
        target.grade.exposure = -.7f;
        MaskGroup later = first;
        later.id = 3;
        later.grade.exposure = 1;
        for (bool exclusive : {false, true})
            for (bool ignore : {false, true}) {
                target.exclusive = exclusive;
                target.ignore_global = ignore;
                e.masks = {first, target, later};
                const auto before = gpu.process(input, e, f, {128, 96, 64, 48, 1}, false).linear;
                for (int group : {0, 2})
                    for (int channel = 0; channel < 4; ++channel) {
                        float expected;
                        if (!group)
                            expected = curve_input_at(details, e.grade, e.white_balance, e.vignette,
                                                      e.defringe, f, 51, 39, channel);
                        else {
                            MaskCurveProbe probe{group, channel, 51, 39};
                            apply_masks(global, e.masks, f, {}, input.get(), {}, {}, nullptr, &probe);
                            QVERIFY(probe.sampled);
                            expected = probe.value;
                        }
                        const float value = gpu.sampleCurve(e, f, group, channel, 51, 39);
                        QVERIFY2(std::abs(value - expected) < .001f * (1 + std::abs(expected)),
                                 qPrintable(QString("%1/%2 expected %3 got %4")
                                                .arg(group)
                                                .arg(channel)
                                                .arg(expected)
                                                .arg(value)));
                        const auto after = gpu.process(input, e, f, {128, 96, 64, 48, 1}, false).linear;
                        QVERIFY(after == before); // A probe must never poison cached published pixels.
                    }
            }
    }
    void photo_tools_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto source = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(source))
            QSKIP("RAW fixture unavailable");
        const auto folder = root.filePath("output/photo-tools");
        QVERIFY(QDir().mkpath(folder));
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1550, 1050);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(source));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto *hist = window.findChild<ScopePlot *>("liveHistogram");
        QVERIFY(hist && hist->isVisible());
        QCOMPARE(hist->data(), window.lastResult().scopes);
        auto e = window.edits();
        e.grade.exposure = .8f;
        e.grade.curves_enabled = true;
        e.grade.curves.channels[0] = {{0, 0}, {.3f, .55f}, {.7f, .85f}, {1, 1}};
        window.changeEdits(e, "Curve pick setup");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        window.findChild<QAction *>("curvesAction")->trigger();
        auto *curves = window.findChild<CurveDialog *>("curveDialog");
        QVERIFY(curves);
        auto *canvas = curves->findChild<CurveCanvas *>();
        const auto click = window.viewport()->widgetAt({2500, 3500}).toPoint();
        const auto position = window.viewport()->imageAt(click);
        auto frame = spatial_frame(window.lastResult().metadata);
        const auto sensor = display_to_sensor({position.x(), position.y()}, frame.width, frame.height,
                                              frame.metadata.value("orientation_libraw", 0));
        const auto input = curve_input_at(*window.lastResult().composed, e.grade, e.white_balance, e.vignette,
                                          e.defringe, frame, int(sensor.x), int(sensor.y), 0);
        curves->findChild<QPushButton *>("curvePickFromPhoto")->click();
        QTest::mouseClick(window.viewport(), Qt::LeftButton, Qt::NoModifier, click);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && canvas->curve().size() == 5, 30000);
        QVERIFY(std::abs(canvas->curve()[canvas->selectedPoint()].x -
                         std::log1p(input) / std::log1p(e.grade.curves.range)) < .001f);
        QCOMPARE(hist->data(), window.lastResult().scopes);
        QVERIFY(curves->grab().save(folder + "/curve-picker.png"));
        curves->close();
        MaskShape shape;
        shape.points = {{0, 0}, {float(frame.width), float(frame.height)}};
        shape.feather = 0;
        auto *masks = window.findChild<MaskPanel *>();
        masks->addShape(shape);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        e = window.edits();
        e.masks[0].ignore_global = true;
        e.masks[0].grade.exposure = -1;
        window.changeEdits(e, "Local picker baseline");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        masks->findChild<QPushButton *>("localCurvesButton")->click();
        auto *local = window.findChild<CurveDialog *>("localCurves");
        QVERIFY(local);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        local->findChild<QPushButton *>("curvePickFromPhoto")->click();
        QTest::mouseClick(window.viewport(), Qt::LeftButton, Qt::NoModifier, click);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window.busy() && local->isVisible() &&
                local->findChild<QLabel *>("curvePickStatus")->text().startsWith("Input"),
            30000);
        // This very dark bypassed tone is close enough to select the existing black endpoint.
        QCOMPARE(window.edits().masks[0].grade.curves.channels[0].size(), size_t(2));
        QCOMPARE(local->findChild<CurveCanvas *>()->selectedPoint(), 0);
        e = window.edits();
        e.masks[0].grade.exposure = 1;
        window.changeEdits(e, "Brighter local curve input");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        local->findChild<QPushButton *>("curvePickFromPhoto")->click();
        QVERIFY(!local->isVisible());
        QTest::mouseClick(window.viewport(), Qt::LeftButton, Qt::NoModifier, click);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && local->isVisible() &&
                                     window.edits().masks[0].grade.curves.channels[0].size() == 3,
                                 30000);
        QVERIFY(local->findChild<ScopePlot *>()->data());
        // Escape restores the popup without adding a point.
        local->findChild<QPushButton *>("curvePickFromPhoto")->click();
        QTest::keyClick(window.viewport(), Qt::Key_Escape);
        QVERIFY(local->isVisible());
        QCOMPARE(window.edits().masks[0].grade.curves.channels[0].size(), size_t(3));
        local->close();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto maskBefore = window.edits().masks[0].shapes[0];
        auto *brightness = masks->findChild<QPushButton *>("maskPickBrightness");
        QVERIFY(brightness);
        brightness->click();
        QTest::keyClick(window.viewport(), Qt::Key_Escape);
        QVERIFY(!brightness->isChecked() && !window.edits().masks[0].range.luminance);
        const auto index = size_t(int(sensor.y)) * frame.width + int(sensor.x);
        const auto sceneEv = mask_brightness_ev(window.lastResult().composed->pixels.at(index));
        for (bool ignore : {true, false}) {
            auto grade = window.edits();
            grade.masks[0].ignore_global = ignore;
            grade.grade = {};
            grade.grade.exposure = 1;
            window.changeEdits(grade, "Range reference");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
            brightness->click();
            QTest::mouseClick(window.viewport(), Qt::LeftButton, Qt::NoModifier, click);
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && !brightness->isChecked(), 30000);
            const auto &range = window.edits().masks[0].range;
            QVERIFY(range.luminance);
            const float ev = sceneEv + (ignore ? 0.f : 1.f);
            QVERIFY(std::abs(range.low - (ev - .5f)) < .005f);
            QVERIFY(std::abs(range.high - (ev + .5f)) < .005f);
        }
        auto *crop = window.findChild<QAction *>("cropAction");
        QVERIFY(crop);
        crop->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && window.viewport()->cropping(), 30000);
        const auto full = window.viewport()->imageSize();
        const auto drag = [&](QPointF from, QPointF to) {
            QTest::mousePress(window.viewport(), Qt::LeftButton, Qt::NoModifier,
                              window.viewport()->widgetAt(from).toPoint());
            QTest::mouseMove(window.viewport(), window.viewport()->widgetAt(to).toPoint());
            QTest::mouseRelease(window.viewport(), Qt::LeftButton, Qt::NoModifier,
                                window.viewport()->widgetAt(to).toPoint());
        };
        const auto undoBefore = window.undoStack()->index();
        drag({0, 0}, {900, 1500});
        drag({double(full.width), double(full.height)}, {4000, 6200});
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/crop-editing.png"));
        window.findChild<QPushButton *>("cropApply")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(!window.viewport()->cropping());
        QCOMPARE(window.undoStack()->index(), undoBefore + 1);
        const auto cropped = window.edits();
        QVERIFY(window.viewport()->imageSize().width < full.width &&
                window.viewport()->imageSize().height < full.height);
        QVERIFY(cropped.masks[0].shapes[0] == maskBefore);
        QCOMPARE(hist->data(), window.lastResult().scopes);
        window.viewport()->setZoom(.67);
        window.viewport()->centerOn(1080, 1390);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto beforeReopeningCrop = window.viewport()->view();
        crop->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && window.viewport()->cropping(), 30000);
        QCOMPARE(window.viewport()->imageSize().width, full.width);
        window.findChild<QComboBox *>("cropAspect")->setCurrentIndex(2);
        auto rectangle = window.viewport()->cropRectangle();
        QVERIFY(std::abs(rectangle.width() * full.width / (rectangle.height() * full.height) - 1) < 1e-7);
        QTest::keyClick(window.findChild<QComboBox *>("cropAspect"), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(!window.viewport()->isFit());
        QCOMPARE(window.viewport()->view().zoom, beforeReopeningCrop.zoom);
        QCOMPARE(window.viewport()->view().center_x, beforeReopeningCrop.center_x);
        QCOMPARE(window.viewport()->view().center_y, beforeReopeningCrop.center_y);
        QVERIFY(window.edits() == cropped);
        QCOMPARE(window.undoStack()->index(), undoBefore + 1);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.viewport()->imageSize().width, full.width);
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits() == cropped);
        const auto project = folder + "/cropped.rawproc.json";
        QVERIFY(window.saveProject(project));
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == cropped);
        QCOMPARE(hist->data(), window.lastResult().scopes);
        auto *canvasView = window.viewport();
        canvasView->setZoom(.7);
        canvasView->centerOn(1100, 1500);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto old = canvasView->view();
        auto *leftTrim = window.findChild<QDoubleSpinBox *>("cropLeft");
        leftTrim->stepUp();
        leftTrim->stepUp();
        // Before a replacement frame arrives, the old pixels keep their original transform.
        QCOMPARE(canvasView->view().center_x, old.center_x);
        QCOMPARE(canvasView->view().center_y, old.center_y);
        QCOMPARE(canvasView->view().zoom, old.zoom);
        QVERIFY(canvasView->requestedFit());
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(canvasView->isFit());
        QCOMPARE(canvasView->view().center_x, canvasView->imageSize().width / 2.);
        QCOMPARE(canvasView->view().center_y, canvasView->imageSize().height / 2.);
        auto *histDomain = window.findChild<QComboBox *>("histogramDomain");
        const auto scopeGeneration = window.lastResult().request.generation;
        histDomain->setCurrentIndex(int(ScopeDomain::HdrNits));
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/histogram-editor.png"));
        auto *gridButton = window.findChild<QToolButton *>("compositionGrid");
        QVERIFY(gridButton && gridButton->menu());
        QTest::keyClick(canvasView, Qt::Key_G);
        QCOMPARE(canvasView->gridDivisions(false), 3);
        gridButton->menu()->actions().last()->trigger();
        QCOMPARE(canvasView->gridDivisions(false), 24);
        QCOMPARE(canvasView->gridDivisions(true), 24);
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/composition-grid.png"));
        QTest::keyClick(canvasView, Qt::Key_G);
        QCOMPARE(canvasView->gridDivisions(false), 0);
        QCOMPARE(canvasView->gridDivisions(true), 24);
        window.findChild<QPushButton *>("expandHistogram")->click();
        auto *expanded = window.findChild<ScopeDialog *>("scopeDialog");
        QCOMPARE(expanded->findChild<ScopePlot *>()->domain(), ScopeDomain::HdrNits);
        expanded->findChild<QComboBox *>("scopeDomain")->setCurrentIndex(int(ScopeDomain::HdrEv));
        QCOMPARE(hist->domain(), ScopeDomain::HdrEv);
        QCOMPARE(window.lastResult().request.generation, scopeGeneration);
        QCOMPARE(window.lastResult().scopes, hist->data());
        QVERIFY2(errors.isEmpty(), errors.isEmpty() ? "" : qPrintable(errors.front()[0].toString()));
    }
    void color_transform() {
        Image image(3, 1);
        image.pixels = {Rgb{0.5f, 0.5f, 0.5f}, Rgb{4, 4, 4}, Rgb{-0.1f, -0.1f, -0.1f}};
        auto before = image.pixels;
        auto converted = to_srgb(image);
        QCOMPARE(converted.colorSpace(), QColorSpace(QColorSpace::SRgb));
        QVERIFY(std::abs(qRed(converted.pixel(0, 0)) - 188) <= 1);
        QCOMPARE(qRed(converted.pixel(1, 0)), 255);
        QCOMPARE(qRed(converted.pixel(2, 0)), 0);
        QVERIFY(image.pixels == before);
    }
    void remembered_workspace() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto initialFormat = QSettings::defaultFormat();
        const auto org = QCoreApplication::organizationName();
        const bool nativeDisabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore = qScopeGuard([&] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDisabled);
            QSettings::setDefaultFormat(initialFormat);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                               QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
            QCoreApplication::setOrganizationName(org);
        });
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setOrganizationName("RawProcessingLayoutTest");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        const QFileInfo photo(workflowPhoto());
        const auto dialogFolder = [](MainWindow &window, const char *id) {
            QString chosen;
            QTimer::singleShot(0, &window, [&] {
                auto *d = window.findChild<QFileDialog *>();
                if (d) {
                    chosen = d->directory().absolutePath();
                    d->reject();
                }
            });
            window.findChild<QAction *>(id)->trigger();
            return chosen;
        };
        QSettings().setValue("folders/lastPhoto", temp.filePath("missing"));
        int listHeight = 0;
        {
            MainWindow window(true);
            QVERIFY(window.findChild<QAction *>("groupedInspector")->isChecked());
            QVERIFY(window.findChild<QToolButton *>("toggleHistogram")->isChecked());
            auto *fit = window.findChild<QAction *>("fitHistogram");
            QVERIFY(fit && !fit->isChecked());
            fit->trigger();
            window.findChild<QAction *>("groupedInspector")->setChecked(false);
            prepareTestWindow(window);
            window.resize(1500, 1100);
            window.show();
            auto fallback = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
            if (fallback.isEmpty() || !QFileInfo(fallback).isDir())
                fallback = QDir::homePath();
            QCOMPARE(dialogFolder(window, "openRaw"), QFileInfo(fallback).absoluteFilePath());
            QVERIFY(window.openPath(photo.absoluteFilePath()));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
            QCOMPARE(QSettings().value("folders/lastPhoto").toString(), photo.absolutePath());
            QVERIFY(window.saveProject(temp.filePath("workspace.rawproc.json")));

            auto *split = window.findChild<QSplitter *>("adjustmentListSplit");
            QVERIFY(split && split->count() == 2);
            auto *handle = split->handle(1);
            const int initial = split->sizes().front();
            const auto from = handle->rect().center();
            const auto to = handle->mapToGlobal(from) + QPoint(0, 50);
            QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, from);
            QTest::mouseMove(handle, handle->mapFromGlobal(to));
            QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, handle->mapFromGlobal(to));
            listHeight = split->sizes().front();
            QVERIFY(listHeight > initial + 20);
            QVERIFY(!QSettings().value("view/adjustmentListSplit").toByteArray().isEmpty());
            auto *menu = window.findChild<QToolButton *>("compositionGrid")->menu();
            menu->actions().last()->trigger();
            QCOMPARE(window.viewport()->gridDivisions(false), 24);
        }
        MainWindow reopened(true);
        prepareTestWindow(reopened);
        reopened.resize(1500, 1100);
        reopened.show();
        QTest::qWait(40);
        auto *files = reopened.findChild<QListWidget *>("files");
        QVERIFY(!files->findItems(photo.fileName(), Qt::MatchExactly).isEmpty());
        QCOMPARE(reopened.viewport()->gridDivisions(false), 24);
        QVERIFY(!reopened.findChild<QAction *>("groupedInspector")->isChecked());
        QVERIFY(reopened.findChild<QAction *>("fitHistogram")->isChecked());
        reopened.findChild<QToolButton *>("toggleHistogram")->click();
        QVERIFY(!QSettings().value("view/fitHistogram").toBool());
        QVERIFY(!QSettings().value("view/inspectorHistogram", true).toBool());
        auto *split = reopened.findChild<QSplitter *>("adjustmentListSplit");
        QVERIFY(std::abs(split->sizes().front() - listHeight) < 6);
        for (auto id : {"openRaw", "mergeBracket", "mergePixelShift"})
            QCOMPARE(dialogFolder(reopened, id), photo.absolutePath());
        QCOMPARE(dialogFolder(reopened, "openProject"), temp.path());
        QCOMPARE(QSettings().value("folders/lastPhoto").toString(), photo.absolutePath());
    }
    void pixel_clipboard_roundtrip() {
        // Exercise Qt's isolated clipboard without reading or replacing the user's clipboard.
        if (QGuiApplication::platformName() != "offscreen") {
            QProcess child;
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("QT_QPA_PLATFORM", "offscreen");
            child.setProcessEnvironment(env);
            QTemporaryDir dir;
            const auto log = dir.filePath("clipboard.log");
            child.start(QCoreApplication::applicationFilePath(),
                        {"pixel_clipboard_roundtrip", "-o", log + ",txt"});
            QVERIFY(child.waitForFinished(30000));
            QFile file(log);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
                     file.readAll().constData());
            return;
        }
        PixelNeighborhood patch;
        patch.values[12] = Rgb{.1f, .2f, .3f};
        patch.values[13] = Rgb{-.25f, .12345679f, 3.5f};
        PixelEditor d(patch, nullptr);
        d.show();
        d.findChild<QPushButton *>("pixelSample13")->click();
        d.findChild<QPushButton *>("pixelCopy")->click();
        d.findChild<QPushButton *>("pixelSample12")->click();
        d.findChild<QPushButton *>("pixelPaste")->click();
        QCOMPARE(d.value(), *patch.values[13]);
        QApplication::clipboard()->setText("-.125, 1.75, 0.375");
        QTest::keyClick(d.findChild<QLineEdit *>("pixelChannel0"), Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(d.value(), (Rgb{-.125f, 1.75f, .375f}));
        QApplication::clipboard()->setText("not a color");
        d.findChild<QPushButton *>("pixelPaste")->click();
        QCOMPARE(d.value(), (Rgb{-.125f, 1.75f, .375f}));
        d.findChild<QDoubleSpinBox *>("pixelHue")->setValue(45);
        QVERIFY(d.value() != (Rgb{-.125f, 1.75f, .375f}));
        d.findChild<QDoubleSpinBox *>("pixelSaturation")->setValue(0);
        QCOMPARE(d.value()[0], d.value()[1]);
        QCOMPARE(d.value()[1], d.value()[2]);
        d.findChild<QDoubleSpinBox *>("pixelMix")->setValue(0);
        QCOMPARE(d.value(), *patch.values[12]);
    }
    void pixel_editor_workflow() {
        QTemporaryDir temp;
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        const QString raw = workflowPhoto();
        QVERIFY(temp.isValid());
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1350, 900);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(raw));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        auto e = window.edits();
        e.geometry.enabled = true;
        e.geometry.left = .25f;
        e.geometry.top = .3f;
        e.geometry.right = .29f;
        e.geometry.bottom = .34f;
        e.geometry.straighten = .6f;
        MaskShape raster;
        raster.kind = "raster";
        raster.points = {{10, 10}, {30, 30}};
        raster.raster = {2, 2, std::make_shared<std::vector<unsigned char>>(4, 255)};
        MaskGroup group;
        group.shapes = {raster};
        e.masks = {group};
        window.changeEdits(e, "Pixel test crop");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        auto *canvas = window.viewport();
        auto *action = window.findChild<QAction *>("pixelEditMode");
        QVERIFY(action && action->isEnabled());
        action->setChecked(true);
        const QPointF target(55.5, 67.5);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::ControlModifier, canvas->widgetAt(target).toPoint());
        QCOMPARE(canvas->view().zoom, 32.);
        canvas->setZoom(64);
        canvas->centerOn(target.x(), target.y());
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto pick = [&] {
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->widgetAt(target).toPoint());
        };
        pick();
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<PixelEditor *>() != nullptr, 30000);
        auto *d = window.findChild<PixelEditor *>();
        const auto original = d->value();
        const auto y = [](Rgb v) { return .2627 * v[0] + .6780 * v[1] + .0593 * v[2]; };
        d->findChild<QCheckBox *>("pixelColorOnly")->setChecked(true);
        d->findChild<QPushButton *>("pixelSample13")->click();
        QVERIFY(std::abs(y(d->value()) - y(original)) < 1e-5);
        d->findChild<QCheckBox *>("pixelColorOnly")->setChecked(false);
        d->findChild<QLineEdit *>("pixelChannel0")->setText("-.125");
        d->findChild<QLineEdit *>("pixelChannel1")->setText("1.75");
        d->findChild<QLineEdit *>("pixelChannel2")->setText(".375");
        d->findChild<QDoubleSpinBox *>("pixelExposure")->setValue(1);
        const Rgb desired{-.25f, 3.5f, .75f};
        QCOMPARE(d->value(), desired);
        auto directory = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/photo-tools";
        QVERIFY(QDir().mkpath(directory));
        QVERIFY(d->grab().save(directory + "/pixel-editor.png"));
        const auto before = window.undoStack()->index();
        d->findChild<QPushButton *>("pixelApply")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && !window.findChild<PixelEditor *>(), 30000);
        QCOMPARE(window.undoStack()->index(), before + 1);
        QCOMPARE(window.edits().pixels.size(), size_t(1));
        QCOMPARE(window.edits().pixels.front().rgb, desired);
        QCOMPARE(window.edits().pixels.front().x, 55);
        QCOMPARE(window.edits().pixels.front().y, 67);
        const auto project = temp.filePath("pixel.rawproc.json");
        QVERIFY(window.saveProject(project));
        const auto path = temp.filePath("pixel.exr");
        QVERIFY(window.exportTo(path, ExportKind::Exr));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        auto image = read_exr(native_path(path));
        QCOMPARE(image.pixels.at(67 * image.width + 55), desired);
        pick();
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<PixelEditor *>(), 30000);
        d = window.findChild<PixelEditor *>();
        QCOMPARE(d->value(), desired);
        d->findChild<QPushButton *>("pixelRemove")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && !window.findChild<PixelEditor *>(), 30000);
        QVERIFY(window.edits().pixels.empty());
        window.undoStack()->undo();
        QCOMPARE(window.edits().pixels.front().rgb, desired);
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QCOMPARE(window.viewport()->view().zoom, 64.);
        QCOMPARE(window.edits().pixels.front().rgb, desired);
        QVERIFY2(errors.isEmpty(), errors.isEmpty() ? "" : qPrintable(errors.front()[0].toString()));
    }
    void appearance_preferences() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto org = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto previous = Appearance::load();
        const auto restore = qScopeGuard([&] {
            QSettings::setDefaultFormat(format);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                               QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
            QCoreApplication::setOrganizationName(org);
            apply_appearance(*qApp, previous);
        });
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
        QCoreApplication::setOrganizationName("RawProcessingAppearanceTest");
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        const auto output = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("output/ui-preview");
        QVERIFY(QDir().mkpath(output));
        QString family;
        {
            DefaultsDialog dialog(EditorDefaults::load(), nullptr, &window);
            prepareTestWindow(dialog);
            dialog.show();
            auto *theme = dialog.findChild<QComboBox *>("appearanceTheme");
            auto *fonts = dialog.findChild<QComboBox *>("appearanceFontFamily");
            auto *size = dialog.findChild<QSpinBox *>("appearanceFontPoints");
            auto *raw = dialog.findChild<QSpinBox *>("defaultDeghost");
            auto *tabs = dialog.findChild<QTabWidget *>();
            auto *sample = dialog.findChild<QLabel *>("appearanceFontPreview");
            auto *smoothing = dialog.findChild<QComboBox *>("appearanceFontSmoothing");
            QVERIFY(theme && fonts && size && raw && tabs && sample && smoothing);
            QCOMPARE(size->value(), 11);
            for (int i : {0, 1}) {
                tabs->setCurrentIndex(tabs->count()-1);
                theme->setCurrentIndex(i);
                QTRY_COMPARE(qApp->palette().color(QPalette::Window).lightness() > 128, bool(i));
                tabs->setCurrentIndex(0);
                QCoreApplication::processEvents();
                const auto page = tabs->currentWidget()->grab().toImage();
                QCOMPARE(page.pixelColor(page.width()/2, page.height()-15), qApp->palette().color(QPalette::Window));
                const auto capture = dialog.grab();
                QVERIFY(capture.save(output + (i ? "/preferences-light.png" : "/preferences-dark.png")));
                const auto field = raw->grab().toImage();
                // The enabled stepper contains a visible glyph against its fill.
                const auto ratio = raw->devicePixelRatioF();
                int ink{};
                for (int x = field.width() - qRound(15*ratio); x < field.width() - qRound(2*ratio); ++x)
                    for (int y = qRound(3*ratio); y < field.height() - qRound(3*ratio); ++y)
                        if (std::abs(field.pixelColor(x,y).lightness() - qApp->palette().color(QPalette::Base).lightness()) > 75)
                            ++ink;
                QVERIFY2(ink >= 5, "Unreadable stepper");
            }
            tabs->setCurrentIndex(tabs->count()-1);
            QCoreApplication::processEvents();
            QStyleOptionSpinBox stepper;
            stepper.initFrom(size);
            const auto originalFont = window.menuBar()->font();
            const auto originalStyle = qApp->styleSheet();
            const QPoint originalPosition = size->mapTo(&dialog, QPoint());
            const QSize originalSize = size->size();
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < 6; ++i) {
                stepper.initFrom(size);
                const auto control = i < 3 ? QStyle::SC_SpinBoxUp : QStyle::SC_SpinBoxDown;
                const auto arrow = size->style()->subControlRect(QStyle::CC_SpinBox, &stepper, control, size).center();
                QTest::mouseClick(size, Qt::LeftButton, Qt::NoModifier, arrow);
                QCOMPARE(size->value(), i < 3 ? 12 + i : 16 - i);
                QCoreApplication::processEvents();
                QCOMPARE(size->mapTo(&dialog, QPoint()), originalPosition);
                QCOMPARE(size->size(), originalSize);
                QCOMPARE(sample->font().pointSize(), size->value());
                QCOMPARE(window.menuBar()->font(), originalFont);
            }
            const auto stepTime = timer.elapsed();
            timer.restart();
            for (auto family : {"Arial", "Verdana", "Tahoma", "Arial"}) {
                const int row = fonts->findText(family);
                QVERIFY(row >= 0);
                fonts->setCurrentIndex(row);
                QCoreApplication::processEvents();
            }
            qInfo() << "Six font size clicks:" << stepTime << "ms; four font selections:" << timer.elapsed() << "ms";
#ifdef Q_OS_WIN
            qInfo() << "Per-monitor V2:" << bool(AreDpiAwarenessContextsEqual(
                GetWindowDpiAwarenessContext(reinterpret_cast<HWND>(window.winId())),
                DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) << "DPR:" << window.devicePixelRatioF();
#endif
            stepper.initFrom(size);
            const auto upArrow = size->style()->subControlRect(QStyle::CC_SpinBox, &stepper, QStyle::SC_SpinBoxUp, size).center();
            QTest::mousePress(size, Qt::LeftButton, Qt::NoModifier, upArrow);
            QTest::qWait(1100);
            QTest::mouseRelease(size, Qt::LeftButton, Qt::NoModifier, upArrow);
            QVERIFY(size->value() >= 13);
            QCOMPARE(size->mapTo(&dialog, QPoint()), originalPosition);
            QCOMPARE(window.menuBar()->font(), originalFont);
            const int index = fonts->findText("Arial");
            QVERIFY(index > 0);
            fonts->setCurrentIndex(index);
            family = fonts->currentText();
            size->setValue(16);
            QCOMPARE(sample->font().family(), family);
            QCOMPARE(sample->font().pointSize(), 16);
            QCOMPARE(window.menuBar()->font(), originalFont);
            QCOMPARE(qApp->styleSheet(), originalStyle);
            smoothing->setCurrentIndex(1);
            QVERIFY(sample->font().styleStrategy() & QFont::NoSubpixelAntialias);
#ifdef Q_OS_WIN
            const auto textPixels = [sample] {
                const auto text = sample->grab().toImage().convertToFormat(QImage::Format_RGB32);
                int ink{}, colored{};
                for (int y = 0; y < text.height(); ++y) {
                    const auto line = reinterpret_cast<const QRgb *>(text.constScanLine(y));
                    for (int x = 0; x < text.width(); ++x) {
                        const QRgb px = line[x];
                        if (qGray(px) < 200) {
                            ++ink;
                            if (std::max({qRed(px), qGreen(px), qBlue(px)}) - std::min({qRed(px), qGreen(px), qBlue(px)}) > 5)
                                ++colored;
                        }
                    }
                }
                return std::pair{ink, colored};
            };
            if (qApp->platformName() == "windows") {
                const auto [ink, colored] = textPixels();
                QVERIFY(ink > 50);
                QCOMPARE(colored, 0);
            }
#endif
            smoothing->setCurrentIndex(0);
#ifdef Q_OS_WIN
            BOOL enabled{};
            UINT mode{};
            if (qApp->platformName() == "windows" &&
                SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0, &enabled, 0) && enabled &&
                SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &mode, 0) && mode == FE_FONTSMOOTHINGCLEARTYPE)
                QVERIFY(textPixels().second > 0);
#endif
            QCOMPARE(Appearance::load().points, 11);
            dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
            QCOMPARE(dialog.result(), int(QDialog::Accepted));
            QTRY_COMPARE(window.menuBar()->font().pointSize(), 16);
            QCOMPARE(window.menuBar()->font().family(), family);
            QCOMPARE(qApp->styleSheet(), originalStyle);
        }
        const auto saved = EditorDefaults::load();
        QVERIFY(saved.appearance.light);
        QVERIFY(!saved.appearance.grayscaleText);
        QCOMPARE(saved.appearance.points, 16);
        QCOMPARE(saved.appearance.family, family);
        apply_appearance(*qApp, {});
        apply_appearance(*qApp, Appearance::load());
        QCOMPARE(qApp->font().pointSize(), 16);
        DefaultsDialog reopened(saved, nullptr, &window);
        prepareTestWindow(reopened);
        reopened.show();
        auto *buttons = reopened.findChild<QDialogButtonBox *>("defaultButtons");
        buttons->button(QDialogButtonBox::RestoreDefaults)->click();
        QCOMPARE(reopened.findChild<QLabel *>("appearanceFontPreview")->font().pointSize(), 11);
        QCOMPARE(window.menuBar()->font().pointSize(), 16);
        QTest::keyClick(&reopened, Qt::Key_Escape);
        QTRY_COMPARE(window.menuBar()->font().pointSize(), 16);
        QVERIFY(qApp->palette().color(QPalette::Window).lightness() > 128);
        QVERIFY(Appearance::load() == saved.appearance);
    }
    void toolbar_zoom_control() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1440, 950);
        window.show();
        auto *zoom = window.findChild<QComboBox *>("zoomPercent");
        QVERIFY(zoom && zoom->isEditable() && !zoom->isEnabled());
        auto *editor = zoom->lineEdit();
        auto *canvas = window.viewport();
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        const auto photo = workflowPhoto();
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QVERIFY(zoom->isEnabled());
        const int presetCount = zoom->count();

        const auto pick = [&](int row) {
            QStyleOptionComboBox option;
            option.initFrom(zoom);
            option.editable = true;
            const auto arrow = zoom->style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, zoom);
            QTest::mouseClick(zoom, Qt::LeftButton, Qt::NoModifier, arrow.center());
            QTRY_VERIFY(zoom->view()->isVisible());
            clickComboRow(zoom, row);
        };
        const int twice = zoom->findData(200.);
        QVERIFY(twice > 0);
        pick(twice);
        QCOMPARE(canvas->view().zoom, 2.);
        QCOMPARE(editor->text(), QString("200%"));
        const QPoint start = canvas->rect().center();
        QWheelEvent wheel(start, canvas->mapToGlobal(start), {}, QPoint(0, 120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(canvas, &wheel);
        QCOMPARE(editor->text(), QString("250%"));
        QCOMPARE(zoom->currentIndex(), -1);

        QApplication::setActiveWindow(&window);
        canvas->setFocus();
        QTest::mouseClick(editor, Qt::LeftButton);
        QCOMPARE(editor->selectedText(), QString("250%"));
        QTest::keyClicks(zoom, "137.5%");
        QCOMPARE(canvas->view().zoom, 2.5);
        canvas->setZoom(3.);
        QCOMPARE(editor->text(), QString("137.5%"));
        QTest::keyClick(zoom, Qt::Key_Return);
        QCOMPARE(canvas->view().zoom, 1.375);
        QCOMPARE(zoom->count(), presetCount);
        const auto type = [&](const QString &value) {
            zoom->setFocus();
            editor->selectAll();
            QTest::keyClicks(zoom, value);
        };
        type("44");
        QTest::keyClick(zoom, Qt::Key_Escape);
        QCOMPARE(editor->text(), QString("137.5%"));
        QCOMPARE(canvas->view().zoom, 1.375);
        type("13000");
        QTest::keyClick(zoom, Qt::Key_Return);
        QCOMPARE(editor->text(), QString("137.5%"));
        type("6400");
        QTest::keyClick(zoom, Qt::Key_Tab);
        QCOMPARE(canvas->view().zoom, max_pixel_zoom);
        QCOMPARE(editor->text(), QString("6400%"));
        type("0.5");
        QTest::keyClick(zoom, Qt::Key_Return);
        QCOMPARE(canvas->view().zoom, .005);
        pick(0);
        QVERIFY(canvas->isFit());
        QCOMPARE(zoom->currentIndex(), 0);
        auto fitText = editor->text();
        QVERIFY(fitText.endsWith('%'));
        fitText.chop(1);
        QVERIFY(std::abs(zoom->locale().toDouble(fitText) - canvas->view().zoom * 100.) <= .0051);
        QTest::keyClick(canvas, Qt::Key_1, Qt::ControlModifier);
        QCOMPARE(editor->text(), QString("100%"));
        QVERIFY(!canvas->isFit());
        auto *crop = window.findChild<QAction *>("cropAction");
        QVERIFY(crop);
        crop->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(canvas->cropping() && !window.busy(), 30000);
        type("95");
        QTest::keyClick(zoom, Qt::Key_Return);
        QVERIFY(canvas->cropping());
        QCOMPARE(canvas->view().zoom, .95);
        type("35");
        QTest::keyClick(zoom, Qt::Key_Escape);
        QVERIFY(canvas->cropping());
        QCOMPARE(editor->text(), QString("95%"));
        QTest::keyClick(canvas, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!canvas->cropping() && !window.busy(), 30000);
    }
    void native_workspace_commands() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1440, 950);
        window.show();
        auto *photo = window.findChild<QToolBar *>("photoToolbar");
        auto *display = window.findChild<QToolBar *>("displayToolbar");
        auto *bracket = window.findChild<QAction *>("mergeBracket");
        auto *hdr = window.findChild<QToolButton *>("displaySettings");
        auto *exportButton = window.findChild<QPushButton *>("exportPhoto");
        QVERIFY(photo && display && bracket && hdr && hdr->menu() && exportButton);
        const auto menus = window.menuBar()->actions();
        auto *appMenu = window.findChild<QMenu *>("applicationMenu");
        auto *file = window.findChild<QMenu *>("fileMenu");
        QVERIFY(appMenu && file && menus.size() >= 4);
        QCOMPARE(menus.at(0),appMenu->menuAction());
        QCOMPARE(menus.at(1),file->menuAction());
        QCOMPARE(appMenu->title().remove('&'),QString("Raw Processing"));
        auto *about = window.findChild<QAction *>("aboutApp");
        auto *prefs = window.findChild<QAction *>("editDefaults");
        QVERIFY(about && prefs && appMenu->actions().contains(about) && appMenu->actions().contains(prefs));
        QCOMPARE(about->menuRole(),QAction::AboutRole);
        QCOMPARE(prefs->menuRole(),QAction::PreferencesRole);
        QCOMPARE(prefs->shortcut(),QKeySequence("Ctrl+,"));
        const auto savedVersion = QCoreApplication::applicationVersion();
        const auto restoreVersion = qScopeGuard([&]{ QCoreApplication::setApplicationVersion(savedVersion); });
        QCoreApplication::setApplicationVersion("1.2.3-test");
        about->trigger();
        auto *box = window.findChild<QMessageBox *>("aboutRawProcessing");
        QVERIFY(box && box->isVisible());
#ifdef Q_OS_MACOS
        QCOMPARE(box->text(),QString("Raw Processing"));
#else
        QCOMPARE(box->windowTitle(),QString("About Raw Processing"));
#endif
        QVERIFY(box->informativeText().contains("Version 1.2.3-test"));
        box->accept();
        QVERIFY(file && file->actions().contains(bracket) && !photo->actions().contains(bracket));
        auto *exportCommand = file->actions().last();
        QCOMPARE(exportCommand->shortcut(), QKeySequence("Ctrl+E"));
        QVERIFY(!exportCommand->isEnabled() && !exportButton->isEnabled());
        const auto root = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QVERIFY(exportCommand->isEnabled() && exportButton->isEnabled());
        QCOMPARE(photo->y(), display->y());
#ifdef Q_OS_WIN
        if (qApp->platformName() == "windows" && QOperatingSystemVersion::current().microVersion() >= 22000) {
            HIGHCONTRASTW contrast{};
            contrast.cbSize = sizeof(contrast);
            const bool systemColors = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
                                      && (contrast.dwFlags & HCF_HIGHCONTRASTON);
            const auto captionMatches = [systemColors](QWidget &w) {
                const auto hwnd = reinterpret_cast<HWND>(w.winId());
                // DWM accepts custom caption/text colors with SetWindowAttribute. Some
                // Windows 11 builds expose only immersive dark mode through GetWindowAttribute.
                BOOL dark = FALSE;
                if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION) != WS_CAPTION ||
                    FAILED(DwmGetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))) ||
                    bool(dark) == systemColors)
                    return false;
                COLORREF color{};
                if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &color, sizeof(color))) &&
                    color != (systemColors ? DWMWA_COLOR_DEFAULT : RGB(40,40,40)))
                    return false;
                return FAILED(DwmGetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &color, sizeof(color))) ||
                       color == (systemColors ? DWMWA_COLOR_DEFAULT : RGB(222,222,222));
            };
            QTRY_VERIFY_WITH_TIMEOUT(captionMatches(window), 3000);
            const HWND hwnd = reinterpret_cast<HWND>(window.winId());
            auto *bar = window.menuBar();
            QVERIFY(bar->cornerWidget(Qt::TopLeftCorner) && bar->cornerWidget(Qt::TopRightCorner));
            const auto nativeHit = [&](QPoint p) {
                const auto pos = bar->mapTo(&window,p);
                const auto scale = window.devicePixelRatioF();
                POINT screen{qRound(pos.x()*scale),qRound(pos.y()*scale)};
                ClientToScreen(hwnd,&screen);
                return int(SendMessageW(hwnd,WM_NCHITTEST,0,MAKELPARAM(screen.x,screen.y)));
            };
            RECT outer{};
            POINT clientTop{};
            QVERIFY(GetWindowRect(hwnd,&outer) && ClientToScreen(hwnd,&clientTop));
            QVERIFY2(clientTop.y - outer.top < qRound(12 * window.devicePixelRatioF()), "Extra native title row");
            QCOMPARE(nativeHit(bar->actionGeometry(appMenu->menuAction()).center()), int(HTCLIENT));
            QCOMPARE(nativeHit(bar->actionGeometry(file->menuAction()).center()), int(HTCLIENT));
            QCOMPARE(nativeHit(QPoint(bar->width()/2,bar->height()/2)), int(HTCAPTION));
            if (bar->internalWinId()) {
                const auto child = reinterpret_cast<HWND>(bar->internalWinId());
                const auto center = bar->rect().center();
                POINT screen{qRound(center.x()*bar->devicePixelRatioF()), qRound(center.y()*bar->devicePixelRatioF())};
                ClientToScreen(child, &screen);
                QCOMPARE(int(SendMessageW(child, WM_NCHITTEST, 0, MAKELPARAM(screen.x, screen.y))), int(HTTRANSPARENT));
            }
            auto *maxButton = window.findChild<QToolButton *>("captionMaximize");
            auto *minButton = window.findChild<QToolButton *>("captionMinimize");
            auto *closeButton = window.findChild<QToolButton *>("captionClose");
            auto *systemButton = window.findChild<QToolButton *>("windowSystemMenu");
            QVERIFY(maxButton && minButton && closeButton && systemButton);
            const auto centerOnBar = [bar](QWidget *button) { return button->mapTo(bar,button->rect().center()); };
            QCOMPARE(nativeHit(centerOnBar(systemButton)),int(HTSYSMENU));
            QCOMPARE(nativeHit(centerOnBar(maxButton)),int(HTMAXBUTTON));
            QCOMPARE(nativeHit(centerOnBar(minButton)),int(HTCLIENT));
            QCOMPARE(nativeHit(centerOnBar(closeButton)),int(HTCLIENT));
            const auto oldSize=window.size();
            const auto maxPos=maxButton->mapTo(&window,maxButton->rect().center());
            POINT localMax{qRound(maxPos.x()*window.devicePixelRatioF()),qRound(maxPos.y()*window.devicePixelRatioF())};
            auto globalMax=localMax; ClientToScreen(hwnd,&globalMax);
            SendMessageW(hwnd,WM_NCLBUTTONDOWN,HTMAXBUTTON,MAKELPARAM(globalMax.x,globalMax.y));
            SendMessageW(hwnd,WM_LBUTTONUP,0,MAKELPARAM(localMax.x,localMax.y));
            QTRY_VERIFY_WITH_TIMEOUT(window.isMaximized(),1500);
            QCOMPARE(maxButton->accessibleName(),QString("Restore"));
            maxButton->click();
            QTRY_VERIFY_WITH_TIMEOUT(!window.isMaximized(),1500);
            minButton->click();
            QTRY_VERIFY_WITH_TIMEOUT(window.isMinimized(),1500);
            window.showNormal();
            window.resize(oldSize);
            QTRY_VERIFY_WITH_TIMEOUT(!window.isMinimized() && window.ready() && !window.busy(),30000);
            for (auto *menu : {appMenu, file}) {
                QSignalSpy opened(menu, &QMenu::aboutToShow);
                QTimer::singleShot(80, menu, &QMenu::close);
                QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, bar->actionGeometry(menu->menuAction()).center());
                QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 1500);
                menu->close();
            }
            QDialog dialog(&window);
            prepareTestWindow(dialog);
            dialog.show();
            QTRY_VERIFY_WITH_TIMEOUT(captionMatches(dialog), 3000);
            dialog.close();
        }
#endif
        auto *shape = qobject_cast<QToolButton *>(photo->widgetForAction(window.findChild<QAction *>("rectangleTool")));
        auto *grid = window.findChild<QToolButton *>("compositionGrid");
        for (auto *split : {shape, grid}) {
            QVERIFY(split && split->isEnabled() && split->menu());
            QStyleOptionToolButton opt;
            opt.initFrom(split);
            opt.features = QStyleOptionToolButton::HasMenu | QStyleOptionToolButton::MenuButtonPopup;
            const auto tail = split->style()->subControlRect(QStyle::CC_ToolButton, &opt,
                                                             QStyle::SC_ToolButtonMenu, split);
            QVERIFY(tail.width() >= 18 && tail.width() < split->width());
            const bool checked = split->isChecked();
            const auto before = split->geometry();
            QSignalSpy opened(split->menu(), &QMenu::aboutToShow);
            QTimer::singleShot(80, split->menu(), &QMenu::close);
            QTest::mouseClick(split, Qt::LeftButton, Qt::NoModifier, QPoint(tail.left()+1, tail.center().y()));
            QCOMPARE(opened.count(), 1);
            QCOMPARE(split->isChecked(), checked);
            const QPoint body(5, split->height()/2);
            QTest::mouseClick(split, Qt::LeftButton, Qt::NoModifier, body);
            QCOMPARE(split->isChecked(), !checked);
            QCOMPARE(opened.count(), 1);
            QCOMPARE(split->geometry(), before);
            QTest::mouseClick(split, Qt::LeftButton, Qt::NoModifier, body);
            QCOMPARE(split->isChecked(), checked);
        }
        grid->click();
        const auto marked = grid->grab().toImage().convertToFormat(QImage::Format_RGB32);
        int indicatorPixels = 0;
        for (int y=0; y<marked.height(); ++y)
            for (int x=0; x<marked.width(); ++x) {
                const auto pixel = marked.pixel(x,y);
                if (pixel == qRgb(158,188,203)) {
                    QVERIFY(y >= marked.height()-int(std::ceil(2*grid->devicePixelRatioF())));
                    ++indicatorPixels;
                }
                QVERIFY(pixel != qRgb(53,73,86));
            }
        QVERIFY(indicatorPixels >= grid->width());
        const auto chromeDir = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("output/ui-preview");
        QVERIFY(QDir().mkpath(chromeDir));
        const int barBottom = std::max(photo->geometry().bottom(),display->geometry().bottom());
        QVERIFY(window.grab(QRect(0, 0, window.width(), barBottom+2)).save(
            chromeDir + QString("/toolbar-%1.png").arg(qRound(window.devicePixelRatioF()*100))));
        grid->click();
        auto *modules = window.findChild<QListWidget *>("adjustmentList");
        modules->setCurrentRow(1); // The shape tool selects the local mask inspector.
        const auto openIcon = window.findChild<QAction *>("openRaw")->icon();
        for (qreal scale : {1., 2.}) {
            const auto image = openIcon.pixmap(QSize(16,16), scale).toImage();
            QCOMPARE(image.size(), QSize(16,16)*scale);
            QCOMPARE(image.pixelColor(0,0).alpha(), 0);
            bool ink = false;
            for (int y=0; y<image.height(); ++y)
                for (int x=0; x<image.width(); ++x)
                    ink |= image.pixelColor(x,y).alpha()>100;
            QVERIFY(ink);
        }
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure");
        auto *slider = window.findChild<QSlider *>("exposureSlider");
        QVERIFY(exposure && slider && slider->isVisible());
        exposure->setValue(.25);
        QCOMPARE(window.edits().grade.exposure, .25f);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        auto *units = window.findChild<QComboBox *>("histogramDomain");
        units->setCurrentIndex(int(ScopeDomain::HdrNits));
        const auto output = root.filePath("output/ui-preview");
        QVERIFY(QDir().mkpath(output));
        QVERIFY(sdrWindowSnapshot(window).save(output + "/workspace-" +
                QString::number(qRound(window.devicePixelRatioF()*100)) + ".png"));
    }
#ifdef Q_OS_MACOS
    void mac_preset_session() {
        auto make = [](QString uuid, unsigned id) {
            DisplayInfo d;
            d.name = uuid;
            d.display_uuid = uuid;
            d.display_id = id;
            d.preset_switching = true;
            d.active_preset_slot = 0;
            for (const char *key : {"Desktop", "Photo", "Video", "Manual"}) {
                ReferencePreset p;
                p.slot = int(d.reference_presets.size());
                p.name = key;
                p.uid = key;
                p.adjustable_white = p.slot == 0;
                d.reference_presets << p;
            }
            return d;
        };
        QMap<QString, DisplayInfo> screens;
        auto &d = screens["one"] = make("one", 11);
        auto &second = screens["two"] = make("two", 22);
        int writes = 0, sliders = 0;
        float brightness = .505f;
        bool deny = false;
        PresetSession session([&](const QString &id) { return screens.value(id); },
                              [&](const DisplayInfo &display, const ReferencePreset &target) {
                                  if (deny) return false;
                                  ++writes;
                                  screens[display.display_uuid].active_preset_slot = target.slot;
                                  brightness = 1.f;
                                  return true;
                              },
                              [&](const DisplayInfo &) { return std::optional<float>(brightness); },
                              [&](const DisplayInfo &, float value) {
                                  ++sliders;
                                  brightness = value;
                                  return true;
                              });
        const auto choose = [&](const char *name) {
            QTimer::singleShot(0, qApp, [name] {
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!box) return;
                auto *button = box->findChild<QPushButton *>(name);
                if (!button) { box->reject(); return; }
                button->click();
            });
        };
        QVERIFY(session.confirmQuit(nullptr));
        QVERIFY(session.apply(d, d.reference_presets.at(0)).isEmpty());
        QCOMPARE(writes, 0);
        deny = true;
        QVERIFY(!session.apply(d, d.reference_presets.at(1)).isEmpty());
        QVERIFY(session.pending().isEmpty());
        deny = false;
        QVERIFY(session.apply(d, d.reference_presets.at(1)).isEmpty());
        QVERIFY(session.apply(d, d.reference_presets.at(2)).isEmpty());
        QCOMPARE(session.pending().size(), 1);
        QCOMPARE(session.pending().first().original.uid, QByteArray("Desktop"));
        QCOMPARE(session.pending().first().brightness.value_or(-1.f), .505f);
        choose("cancelQuit");
        QVERIFY(!session.confirmQuit(nullptr));
        choose("keepPreset");
        QVERIFY(session.confirmQuit(nullptr));
        QCOMPARE(writes, 2);
        QCOMPARE(sliders, 0);
        // Slot moved after an edit in Settings. Match the original by ID.
        d.reference_presets[0].slot = 8;
        choose("restorePreset");
        QVERIFY(session.confirmQuit(nullptr));
        QCOMPARE(d.active_preset_slot, 8);
        QCOMPARE(brightness, .505f);
        QCOMPARE(sliders, 1);
        QVERIFY(session.pending().isEmpty());
        QVERIFY(session.apply(d, d.reference_presets.at(2)).isEmpty());
        QVERIFY(session.apply(d, d.reference_presets.at(0)).isEmpty());
        QCOMPARE(sliders, 2);
        QVERIFY(session.pending().isEmpty());
        QVERIFY(session.apply(d, d.reference_presets.at(1)).isEmpty());
        const auto stale = d;
        d.active_preset_slot = 3;
        QVERIFY(session.pending().isEmpty());
        QVERIFY(!session.apply(stale, d.reference_presets.at(2)).isEmpty());
        QVERIFY(session.apply(d, d.reference_presets.at(2)).isEmpty());
        QCOMPARE(session.pending().first().original.uid, QByteArray("Manual"));
        QVERIFY(session.apply(second, second.reference_presets.at(1)).isEmpty());
        QCOMPARE(session.pending().size(), 2);
        second.preset_switching = false;
        QCOMPARE(session.pending().size(), 1);
        choose("restorePreset");
        QVERIFY(session.confirmQuit(nullptr));
        QCOMPARE(sliders, 2);
        QCOMPARE(d.active_preset_slot, 3);
        QCOMPARE(second.active_preset_slot, 1);
    }
    void mac_preferred_presets() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto org = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto restore = qScopeGuard([&] {
            QSettings::setDefaultFormat(format);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                               QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
            QCoreApplication::setOrganizationName(org);
        });
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
        QCoreApplication::setOrganizationName("RawProcessingPresetPreferencesTest");
        const bool live = qEnvironmentVariableIsSet("RAWDEV_TEST_PRESET_PANEL");
        MainWindow window(false);
        auto *picker = window.findChild<QComboBox *>("macReferencePresetChoice");
        auto *filter = window.findChild<QCheckBox *>("macPreferredPresets");
        auto *edit = window.findChild<QPushButton *>("macEditPreferred");
        auto *open = window.findChild<QToolButton *>("displaySettings");
        QVERIFY(picker && edit && filter && open);
        DisplayInfo screen;
        if (live) {
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            QTRY_VERIFY_WITH_TIMEOUT(window.viewport()->displayInfo().activePreset(), 6000);
            screen = window.viewport()->displayInfo();
            open->click();
            QTRY_VERIFY(edit->isVisible() && edit->isEnabled());
            QCOMPARE(picker->count(), 3);
        } else {
            screen.display_uuid = "fake-screen";
            screen.name = "Test screen";
            int id = 1;
            for (const char *name : {"HDR Photography (P3-D65)", "Photography (P3-D65)", "HDR Video (P3-ST 2084)",
                                     "Studio A", "Studio B"}) {
                ReferencePreset p;
                p.slot = id * 3;
                p.uid = QByteArray(16, char(id++));
                p.name = name;
                p.custom = p.slot > 9;
                screen.reference_presets << p;
            }
        }
        QList<ReferencePreset> custom;
        for (const auto &p : screen.reference_presets)
            if (p.custom && !p.uid.isEmpty())
                custom << p;
        if (custom.size() < 2)
            QSKIP("Live test needs two custom reference modes");
        const auto first = custom[0], second = custom[1];
        qInfo() << "Custom presets" << first.name << second.name;
        const auto snaps = qEnvironmentVariable("RAWDEV_PRESET_SCREENSHOTS");
        bool visited = false;
        const auto interact = [&](bool cancel) {
            visited = false;
            QTimer::singleShot(80, &window, [&, cancel] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog) return;
                const auto cleanup = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
                auto *table = dialog->findChild<QTableWidget *>("macPreferredTable");
                auto *buttons = dialog->findChild<QDialogButtonBox *>();
                QVERIFY(table && buttons);
                auto *save = buttons->button(QDialogButtonBox::Save);
                int a = -1, b = -1;
                for (int row = 0; row < table->rowCount(); ++row) {
                    const auto name = table->item(row, 0)->text();
                    if (name == first.name) a = row;
                    if (name == second.name) b = row;
                }
                QVERIFY(a >= 0 && b >= 0);
                auto *radio = table->cellWidget(a, 3)->findChild<QRadioButton *>();
                QVERIFY(radio);
                if (cancel) {
                    QVERIFY(radio->isChecked());
                    buttons->button(QDialogButtonBox::RestoreDefaults)->click();
                    QVERIFY(!radio->isChecked());
                    buttons->button(QDialogButtonBox::Cancel)->click();
                } else {
                    for (int row = 0; row < table->rowCount(); ++row)
                        table->item(row, 0)->setCheckState(Qt::Unchecked);
                    QVERIFY(!save->isEnabled());
                    table->item(b, 0)->setCheckState(Qt::Checked);
                    QVERIFY(save->isEnabled());
                    radio->click();
                    QVERIFY(radio->isChecked());
                    QCOMPARE(table->item(a, 0)->checkState(), Qt::Checked);
                    if (!snaps.isEmpty())
                        QVERIFY(dialog->grab().save(snaps + "/edit-list.png"));
                    save->click();
                }
                visited = true;
            });
            if (live)
                edit->click();
            else
                QCOMPARE(edit_preferred_presets(&window, screen), !cancel);
            QVERIFY(visited);
        };
        interact(false);
        const auto saved = preferred_presets(screen);
        QVERIFY(saved.customized);
        QCOMPARE(saved.choices, QList<int>({first.slot, second.slot}));
        QCOMPARE(saved.defaultSlot, first.slot);
        interact(true);
        QCOMPARE(preferred_presets(screen).choices, saved.choices);
        auto changed = screen;
        changed.display_uuid += "-different";
        QVERIFY(!preferred_presets(changed).customized);
        changed = screen;
        for (auto &p : changed.reference_presets)
            if (p.uid == first.uid) {
                p.name = "Renamed";
                p.slot = 900;
            }
        QCOMPARE(preferred_presets(changed).defaultSlot, 900);
        changed.reference_presets.removeIf([&](const auto &p) { return p.uid == first.uid; });
        QCOMPARE(preferred_presets(changed).defaultSlot, second.slot);
        changed.reference_presets.removeIf([&](const auto &p) { return p.uid == second.uid; });
        QVERIFY(!preferred_presets(changed).customized);
        QCOMPARE(preferred_presets(screen).defaultSlot, first.slot);
        if (live) {
            QCOMPARE(picker->count(), 2);
            QCOMPARE(picker->currentText(), first.name);
            auto *details = window.findChild<QLabel *>("macReferencePresetDetails");
            QVERIFY(details && details->text().contains(first.description));
            picker->setCurrentIndex(1);
            window.viewport()->displayChanged();
            QCOMPARE(picker->currentText(), second.name);
            picker->window()->close();
            open->click();
            QTRY_COMPARE(picker->currentText(), first.name);
            filter->click();
            QCOMPARE(picker->count(), int(screen.reference_presets.size()));
            filter->click();
            QCOMPARE(picker->currentText(), first.name);
            QTest::qWait(100);
            if (!snaps.isEmpty())
                QVERIFY(picker->window()->grab().save(snaps + "/custom-default.png"));
            const auto current = current_mac_presets(screen.display_uuid);
            QVERIFY(current.activePreset() && current.activePreset()->uid == screen.activePreset()->uid);
            picker->window()->close();
            QVERIFY(window.close());
        }
    }
    void mac_preset_controls() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_PRESET_PANEL"))
            QSKIP("Needs a live Apple display with the three photography/video presets.");
        MainWindow window(false);
        window.resize(1200, 840);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *viewport = window.viewport();
        auto *picker = window.findChild<QComboBox *>("macReferencePresetChoice");
        auto *preferred = window.findChild<QCheckBox *>("macPreferredPresets");
        auto *apply = window.findChild<QPushButton *>("macApplyReferencePreset");
        auto *label = window.findChild<QLabel *>("macReferencePreset");
        auto *details = window.findChild<QLabel *>("macReferencePresetDetails");
        QVERIFY(picker && preferred && apply && label && details);
        QTRY_VERIFY_WITH_TIMEOUT(viewport->displayInfo().activePreset(), 6000);
        window.findChild<QToolButton *>("displaySettings")->click();
        QTRY_VERIFY(picker->isVisible() && apply->isVisible());
        const auto start = viewport->displayInfo();
        const auto before = *start.activePreset();
        QVERIFY(preferred->isVisible() && preferred->isChecked());
        QCOMPARE(picker->count(), 3);
        QCOMPARE(picker->itemText(0), QString("HDR Photography (P3-D65)"));
        QCOMPARE(picker->itemText(1), QString("Photography (P3-D65)"));
        QCOMPARE(picker->itemText(2), QString("HDR Video (P3-ST 2084)"));
        QVERIFY(label->text().contains(before.name));
        picker->setCurrentIndex(1);
        QVERIFY(details->text().contains("160 nits"));
        picker->setCurrentIndex(2);
        QVERIFY(details->text().contains("100 nits"));
        auto *dialog = qobject_cast<QDialog *>(picker->window());
        QVERIFY(dialog);
        QTest::qWait(80);
        QVERIFY(details->mapTo(dialog, QPoint()).y() > apply->mapTo(dialog, QPoint()).y() + apply->height());
        QVERIFY(details->height() >= details->heightForWidth(details->width()));
        const auto snaps = qEnvironmentVariable("RAWDEV_PRESET_SCREENSHOTS");
        if (!snaps.isEmpty())
            QVERIFY(dialog->grab().save(snaps + "/preferred.png"));
        preferred->click();
        QCOMPARE(picker->count(), int(start.reference_presets.size()));
        QCOMPARE(picker->currentText(), QString("HDR Video (P3-ST 2084)"));
        for (int i = 0; i < picker->count(); ++i) {
            picker->setCurrentIndex(i);
            const auto *preset = start.presetAtSlot(picker->itemData(i).toInt());
            QVERIFY(preset && preset->name == picker->currentText());
            QTest::qWait(20);
            QVERIFY2(details->visibleRegion().boundingRect().height() >= details->heightForWidth(details->width()),
                     qPrintable(preset->name));
        }
        picker->setCurrentIndex(picker->findData(before.slot));
        QVERIFY(!apply->isEnabled());
        preferred->click();
        picker->setCurrentIndex(2);
        auto live = current_mac_presets(start.display_uuid);
        QVERIFY(live.activePreset() && live.activePreset()->uid == before.uid);
        qInfo() << "Preset controls" << start.reference_presets.size() << before.name;
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_PRESET_SWITCH")) {
            dialog->close();
            QVERIFY(window.close());
            return;
        }

        // Explicit opt-in only. Restore independently if any assertion fails.
        const auto saved = mac_preset_brightness(live);
        QVERIFY(before.adjustable_white && saved && apply->isEnabled());
        const auto requested = *start.presetAtSlot(picker->currentData().toInt());
        auto reset = qScopeGuard([&] {
            auto current = current_mac_presets(start.display_uuid);
            if (!current.activePreset()) return;
            if (current.activePreset()->uid == requested.uid) {
                select_mac_preset(current, before);
                QTest::qWait(400);
                current = current_mac_presets(start.display_uuid);
            }
            if (current.activePreset() && current.activePreset()->uid == before.uid)
                restore_mac_brightness(current, *saved);
        });
        QTimer answer;
        bool prompted = false;
        QString unexpected;
        connect(&answer, &QTimer::timeout, &window, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            if (auto *button = box->findChild<QPushButton *>("restorePreset")) {
                prompted = box->informativeText().contains(before.name) &&
                           box->informativeText().contains(requested.name) &&
                           box->informativeText().contains("brightness");
                if (!snaps.isEmpty()) box->grab().save(snaps + "/restore.png");
                button->click();
            } else {
                unexpected = box->text() + " " + box->informativeText();
                box->reject();
            }
        });
        answer.start(100);
        const auto mode = viewport->whiteMode();
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(viewport->displayInfo().activePreset() &&
                                 viewport->displayInfo().activePreset()->uid == requested.uid, 6000);
        QCOMPARE(viewport->whiteMode(), mode);
        QVERIFY(!apply->isEnabled());
        qInfo() << "Verified switch" << requested.name << "starting slider" << *saved;
        dialog->close();
        QVERIFY2(window.close(), qPrintable(unexpected));
        answer.stop();
        QVERIFY2(unexpected.isEmpty(), qPrintable(unexpected));
        QVERIFY(prompted);
        QTest::qWait(800);
        const auto after = current_mac_presets(start.display_uuid);
        QVERIFY(after.activePreset() && after.activePreset()->uid == before.uid);
        const auto restored = mac_preset_brightness(after);
        QVERIFY(restored && std::abs(*restored - *saved) <= .006f);
        qInfo() << "Verified restore" << after.activePreset()->name << "final slider" << *restored;
        reset.dismiss();
    }
#endif
    void display_white_dropdown() {
        MainWindow window(false);
        const bool cocoa = qApp->platformName() == "cocoa";
        if (!cocoa) prepareTestWindow(window);
        window.show();
        auto *button = window.findChild<QToolButton *>("displaySettings");
        auto *mode = window.findChild<QComboBox *>("previewWhiteMode");
        auto *white = window.findChild<QDoubleSpinBox *>("previewWhiteNits");
        QVERIFY(button && mode && white);
        auto *dialog = qobject_cast<QDialog *>(mode->window());
        QVERIFY(dialog);
        if (!cocoa) prepareTestWindow(*dialog);
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, QPoint(5, button->height()/2));
        QTRY_VERIFY(dialog->isVisible());

        if (cocoa) {
            QVERIFY(QTest::qWaitForWindowActive(dialog));
#ifdef Q_OS_MACOS
            QVERIFY(macDialogHeaderMatches(*dialog));
#endif
        }
        auto *list = mode->view();
#ifdef Q_OS_WIN
        // The popup is a separate top-level. Mixing an invisible test dialog
        // with a native visible popup deactivates it on the next event pump.
        if (dialog->testAttribute(Qt::WA_DontShowOnScreen)) {
            prepareTestWindow(*list->window());
            QApplication::setActiveWindow(dialog);
            QCoreApplication::processEvents();
        }
#endif
        for (auto target : {Viewport::WhiteMode::System, Viewport::WhiteMode::Custom, Viewport::WhiteMode::Export}) {
            QTest::mouseClick(mode, Qt::LeftButton);
            QTRY_VERIFY(list->isVisible());
            // A display poll may finish while the choice list is open.
            window.viewport()->displayChanged();
            QCoreApplication::processEvents();
            QVERIFY(list->isVisible() && dialog->isVisible());
            clickComboRow(mode, int(target));
            QTRY_COMPARE(window.viewport()->whiteMode(), target);
            QVERIFY(dialog->isVisible());
            QCOMPARE(white->isEnabled(), target != Viewport::WhiteMode::System);
        }

        white->setFocus();
        white->selectAll();
        QTest::keyClicks(white, "250");
        window.viewport()->displayChanged();
        QTest::keyClick(white, Qt::Key_Return);
        QCOMPARE(window.viewport()->exportWhite(), 250.f);
        QVERIFY(dialog->isVisible());
        dialog->close();
        QTest::mouseClick(button, Qt::LeftButton, Qt::NoModifier, QPoint(5, button->height()/2));
        QTRY_VERIFY(dialog->isVisible());
        QCOMPARE(white->value(), 250.);
    }
    void fine_adjustment_arrows() {
        AdjustmentPanel panel(new QWidget);
        prepareTestWindow(panel);
        panel.resize(420, 800);
        Edits edits;
        edits.white_balance.kelvin = 5200;
        edits.sharpening.enabled = true;
        panel.setEdits(edits, true);
        connect(&panel, &AdjustmentPanel::edited, &panel, [&](const Edits &next) {
            edits = next;
            panel.setEdits(edits, true);
        });
        panel.show();
        auto *list = panel.findChild<QListWidget *>("adjustmentList");
        QVERIFY(list);
        const auto click = [&](int row, const char *id, QStyle::SubControl arrow, double delta) {
            list->setCurrentRow(row);
            QCoreApplication::processEvents();
            auto *box = panel.findChild<QDoubleSpinBox *>(id);
            QVERIFY(box && box->isVisible());
            const auto before = box->value();
            QStyleOptionSpinBox opt;
            opt.initFrom(box);
            const auto target = box->style()->subControlRect(QStyle::CC_SpinBox, &opt, arrow, box);
            QTest::mouseClick(box, Qt::LeftButton, Qt::NoModifier, target.center());
            QCOMPARE(box->value(), before + delta);
        };
        click(0, "temperature", QStyle::SC_SpinBoxUp, 20);
        QCOMPARE(edits.white_balance.kelvin, 5220.f);
        click(1, "exposure", QStyle::SC_SpinBoxDown, -.05);
        QCOMPARE(edits.grade.exposure, -.05f);
        click(4, "saturation", QStyle::SC_SpinBoxUp, 1);
        QCOMPARE(edits.grade.saturation, 1.01f);
        click(4, "hue", QStyle::SC_SpinBoxUp, .1);
        QCOMPARE(edits.grade.hue, .1f);
        click(8, "sharpAmount", QStyle::SC_SpinBoxDown, -1);
        QCOMPARE(edits.sharpening.amount, .49f);
        for (auto edge : {"cropLeft", "cropRight", "cropTop", "cropBottom"})
            click(13, edge, QStyle::SC_SpinBoxUp, .5);
        QCOMPARE(edits.geometry.left, .005f);
        QCOMPARE(edits.geometry.right, .995f);
        QCOMPARE(edits.geometry.top, .005f);
        QCOMPARE(edits.geometry.bottom, .995f);
        MainWindow window(false);
        auto *button = window.findChild<QPushButton *>("rawDetailSettings");
        auto *scale = window.findChild<QDoubleSpinBox *>("chromaScale");
        QVERIFY(button && scale);
        QCOMPARE(button->text(), QString("RAW detail…"));
        QCOMPARE(scale->minimum(), .5);
        scale->setValue(.5);
        scale->stepUp();
        QCOMPARE(scale->value(), .6);
    }
    void fine_hue_and_mask_shortcuts() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1232,760);
        window.show();
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        auto *panel = window.findChild<AdjustmentPanel *>();
        auto *tabs = panel->findChild<QTabBar *>("inspectorGroups");
        tabs->setCurrentIndex(2);
        auto *hue = panel->findChild<QDoubleSpinBox *>("hue");
        auto *slider = panel->findChild<QSlider *>("hueSlider");
        QVERIFY(hue && slider && hue->isVisible() && slider->isVisible());
        QCOMPARE(hue->decimals(), 2);
        hue->setValue(-.23);
        QCOMPARE(window.edits().grade.hue, -.23f);
        QTest::keyClick(slider, Qt::Key_Right);
        QCOMPARE(window.edits().grade.hue, -.13f);
        const QPoint a = slider->rect().center(), b = a + QPoint(17,0);
        QSignalSpy edits(panel, &AdjustmentPanel::edited);
        QTest::mousePress(slider, Qt::LeftButton, Qt::ShiftModifier, a);
        QTest::mouseMove(slider, b);
        QTest::mouseRelease(slider, Qt::LeftButton, Qt::ShiftModifier, b);
        QCOMPARE(edits.count(), 1);
        QCOMPARE(hue->value(), .04);
        QCOMPARE(window.edits().grade.hue, .04f);
        auto next = window.edits();
        EditLayer layer;
        layer.name = "Portrait";
        layer.adjustments.grade.hue = -.31f;
        MaskGroup skin;
        skin.whole_image = true;
        skin.grade.contrast_enabled = false;
        skin.grade.color_enabled = false;
        skin.grade.highlights = -.16f;
        skin.grade.shadows = .09f;
        auto other = skin;
        other.id = 2;
        other.grade.vibrance = .17f;
        layer.adjustments.masks = {skin, other};
        next.layers = {layer};
        window.changeEdits(next,"Local adjustment fixture");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        window.findChild<QListWidget *>("editLayerList")->setCurrentRow(1);
        QCOMPARE(hue->value(), -.31);
        auto *masks = window.findChild<MaskPanel *>("maskPanel");
        panel->showLocal();
        masks->editSet(1);
        auto *quick = masks->findChild<QTabWidget *>("maskProperties")->widget(0);
        for (auto name : {"maskExposure", "maskContrast", "maskSaturation", "maskVibrance", "maskStrength"}) {
            auto *field = quick->findChild<QDoubleSpinBox *>(name);
            QVERIFY2(field && field->isVisible() && field->isEnabled(),name);
        }
        QVERIFY(!quick->findChild<QDoubleSpinBox *>("maskHighlights"));
        QVERIFY(!quick->findChild<QDoubleSpinBox *>("maskShadows"));
        auto *contrast = quick->findChild<QDoubleSpinBox *>("maskContrast");
        auto *vibrance = quick->findChild<QDoubleSpinBox *>("maskVibrance");
        contrast->setValue(12);
        vibrance->setValue(-8);
        quick->findChild<QDoubleSpinBox *>("maskSaturation")->setValue(107);
        quick->findChild<QDoubleSpinBox *>("maskExposure")->setValue(.15);
        quick->findChild<QDoubleSpinBox *>("maskStrength")->setValue(64);
        auto current = window.edits().layers.at(0).adjustments.masks.at(0);
        QVERIFY(current.grade.contrast_enabled && current.grade.color_enabled);
        QCOMPARE(current.grade.contrast,.12f);
        QCOMPARE(current.grade.vibrance,-.08f);
        QCOMPARE(current.grade.saturation,1.07f);
        QCOMPARE(current.grade.exposure,.15f);
        QCOMPARE(current.opacity,.64f);
        QCOMPARE(current.grade.highlights,-.16f);
        QCOMPARE(current.grade.shadows,.09f);
        QCOMPARE(window.edits().layers.at(0).adjustments.masks.at(1),other);
        masks->editSet(2);
        QCOMPARE(vibrance->value(),17.);
        QCOMPARE(contrast->value(),0.);
        masks->editSet(1);
        QCOMPARE(vibrance->value(),-8.);
        QCOMPARE(contrast->value(),12.);
        if (qEnvironmentVariableIsSet("RAWDEV_INSPECTOR_SHOT"))
            QVERIFY(window.findChild<QWidget *>("inspector")->grab().save(qEnvironmentVariable("RAWDEV_INSPECTOR_SHOT")));
        masks->findChild<QPushButton *>("moreMaskAdjustments")->click();
        auto *advanced = masks->findChild<AdjustmentPanel *>();
        QVERIFY(advanced);
        QCOMPARE(advanced->findChild<QDoubleSpinBox *>("highlightsAmount")->value(),-16.);
        QCOMPARE(advanced->findChild<QDoubleSpinBox *>("shadowsAmount")->value(),9.);
        QCOMPARE(advanced->findChild<QDoubleSpinBox *>("contrast")->value(),12.);
        QCOMPARE(advanced->findChild<QDoubleSpinBox *>("vibrance")->value(),-8.);
        advanced->findChild<QDoubleSpinBox *>("hue")->setValue(-.07);
        advanced->findChild<QDoubleSpinBox *>("vibrance")->setValue(9);
        QCOMPARE(vibrance->value(),9.);
        window.undoStack()->undo();
        QCOMPARE(vibrance->value(),-8.);
        const auto saved = window.edits();
        QCOMPARE(saved.grade.hue,.04f);
        QCOMPARE(saved.layers.front().adjustments.grade.hue,-.31f);
        QCOMPARE(saved.layers.front().adjustments.masks.front().grade.hue,-.07f);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const auto *name : {"portrait.rawproc","portrait.rawproc.json"}) {
            const auto path = dir.filePath(name);
            QVERIFY(window.saveProject(path));
            QVERIFY(window.openPath(path));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
            QCOMPARE(window.edits(),saved);
        }
    }
    void grouped_inspector() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1232, 760);
        window.show();
        auto *mode = window.findChild<QAction *>("groupedInspector");
        auto *panel = window.findChild<AdjustmentPanel *>();
        auto *groups = window.findChild<QTabBar *>("inspectorGroups");
        auto *pages = window.findChild<QStackedWidget *>("groupedPages");
        auto *jump = window.findChild<QToolButton *>("jumpToAdjustment");
        auto *hist = window.findChild<QWidget *>("liveHistogram");
        auto *toggle = window.findChild<QToolButton *>("toggleHistogram");
        auto *list = window.findChild<QListWidget *>("adjustmentList");
        QVERIFY(mode && mode->isChecked() && panel && groups && pages && jump && hist && toggle && list);
        auto *fit = window.findChild<QAction *>("fitHistogram");
        QVERIFY(fit && !fit->isChecked());
        QTRY_VERIFY(hist->isVisible());
        window.resize(1000, 680);
        QTRY_VERIFY(window.height() == 680);
        QVERIFY(hist->isVisible() && toggle->isChecked());
        window.resize(1232, 760);
        QVERIFY(hist->isVisible());
        fit->trigger();
        QTRY_VERIFY(!hist->isVisible());
        QVERIFY(!list->isVisible());
        QCOMPARE(groups->count(), 7);
        QCOMPARE(groups->tabText(0), QString("All"));
        QCOMPARE(groups->currentIndex(), 0);
        QCOMPARE(jump->menu()->actions().size(), 15);
        Edits edits;
        edits.lens.vignetting = true;
        panel->setEdits(edits, true);
        QTRY_VERIFY(pages->height() > 450);
        const auto geometry = pages->geometry();
        QSignalSpy changes(panel, &AdjustmentPanel::edited);
        for (int i = 0; i < groups->count(); ++i) {
            const auto center = groups->tabRect(i).center();
            QVERIFY(groups->rect().contains(center));
            QTest::mouseClick(groups, Qt::LeftButton, Qt::NoModifier, center);
            QCOMPARE(pages->currentIndex(), i);
            QCoreApplication::processEvents();
            QCOMPARE(pages->geometry(), geometry);
        }
        QVERIFY(panel->findChild<QWidget *>("maskWorkspace")->isVisible());
        auto *fold = panel->findChild<QToolButton *>("groupFold2");
        auto *highlights = panel->findChild<QSlider *>("highlightsAmountSlider");
        QVERIFY(fold && highlights);
        groups->setCurrentIndex(1);
        fold->click();
        QVERIFY(!highlights->isVisible());
        groups->setCurrentIndex(0);
        auto *compareTone = panel->findChild<QCheckBox *>("compareAdjustment2");
        QVERIFY(compareTone && compareTone->isVisible());
        const QPoint name(70, compareTone->height() / 2);
        QTest::mouseClick(compareTone, Qt::LeftButton, Qt::NoModifier, name);
        QCOMPARE(groups->currentIndex(), 0);
        QTest::mouseDClick(compareTone, Qt::LeftButton, Qt::NoModifier, name);
        QCOMPARE(groups->currentIndex(), 1);
        QCOMPARE(changes.count(), 0);
        QVERIFY(highlights->isVisible());
        QVERIFY(panel->findChild<QPushButton *>("openCurves")->isVisible());
        jump->menu()->actions().at(9)->trigger();
        panel->findChild<QToolButton *>("groupFold13")->click();
        auto *lens = qobject_cast<QScrollArea *>(pages->currentWidget());
        QVERIFY(lens);
        QTRY_VERIFY(lens->verticalScrollBar()->maximum() > 0);
        for (const auto *name : {"lensVignettingStrengthSlider", "lensVignettingStrength", "lensSource"}) {
            auto *control = panel->findChild<QWidget *>(name);
            QVERIFY(control && control->isVisible() && control->isEnabled());
            control->setFocus();
            lens->verticalScrollBar()->setValue(0);
            const auto here = control->rect().center();
            QWheelEvent swipe(here, control->mapToGlobal(here), {0, -28}, {0, -120}, Qt::NoButton,
                              Qt::NoModifier, Qt::ScrollUpdate, false);
            QCoreApplication::sendEvent(control, &swipe);
            QVERIFY(lens->verticalScrollBar()->value() > 0);
        }
        jump->menu()->actions().at(13)->trigger();
        QTRY_VERIFY(lens->verticalScrollBar()->value() > 28);
        groups->setCurrentIndex(5);
        panel->setEdits(edits, true, {}, {}, false);
        QVERIFY(!panel->findChild<QComboBox *>("rawNoiseMethod")->isEnabled());
        auto *compareRaw = panel->findChild<QCheckBox *>("compareAdjustment6");
        auto *compareRefinement = panel->findChild<QCheckBox *>("compareAdjustment14");
        QVERIFY(compareRaw && !compareRaw->isEnabled());
        QVERIFY(compareRefinement && compareRefinement->isHidden());
        panel->setLayerMode("Sky", false);
        panel->setEdits(edits, true);
        QCOMPARE(groups->currentIndex(), 1);
        QVERIFY(!groups->isTabVisible(4) && !groups->isTabVisible(5));
        QVERIFY(!jump->menu()->actions().at(9)->isVisible());
        QVERIFY(compareRaw->isHidden() && compareRefinement->isHidden());
        panel->showLocal();
        QCOMPARE(groups->currentIndex(), 6);
        panel->setLayerMode({}, false);
        panel->setEdits(edits, true);
        QVERIFY(groups->isTabVisible(4) && groups->isTabVisible(5));
        groups->setCurrentIndex(0);
        QVERIFY(compareRaw->isVisible() && compareRefinement->isVisible());
        QTest::keyClick(compareRefinement, Qt::Key_Return);
        QCOMPARE(groups->currentIndex(), 6);
        QCOMPARE(panel->findChild<QTabWidget *>("maskWorkspace")->currentIndex(), 1);
        window.resize(1500, 1000);
        QTRY_VERIFY(hist->isVisible());
        toggle->click();
        window.resize(1450, 980);
        QTRY_VERIFY(!hist->isVisible());
        QVERIFY(!fit->isChecked());
        fit->trigger();
        QTRY_VERIFY(hist->isVisible());
        auto *contrast = panel->findChild<QDoubleSpinBox *>("contrast");
        for (int i = 0; i < 2; ++i) {
            mode->setChecked(false);
            QVERIFY(list->isVisible() && !groups->isVisible());
            list->setCurrentRow(3);
            QVERIFY(contrast->isVisible());
            mode->setChecked(true);
            QCOMPARE(groups->currentIndex(), 1);
            QVERIFY(contrast->isVisible());
            QCOMPARE(panel->findChildren<QDoubleSpinBox *>("contrast").size(), 1);
        }
        QCOMPARE(changes.count(), 0);
    }
    void inspector_geometry() {
        MainWindow window(false);
        window.findChild<QAction *>("groupedInspector")->setChecked(false);
        prepareTestWindow(window);
        window.resize(1440, 950);
        window.show();
        QTest::qWait(50);
        auto *inspector = window.findChild<QWidget *>("inspector");
        auto *modules = window.findChild<QListWidget *>("adjustmentList");
        auto *pages = window.findChild<QStackedWidget *>("adjustmentPages");
        auto *regions = window.findChild<QListWidget *>("regions");
        auto *adjustments = window.findChild<AdjustmentPanel *>();
        QVERIFY(inspector && modules && pages && regions && adjustments);
        QTRY_VERIFY_WITH_TIMEOUT(window.viewport()->width() > 320, 10000);
        const QRect viewport = window.viewport()->geometry(), sidebar = inspector->geometry();
        const auto pagesRect = pages->geometry();
        const auto exportPos = window.findChild<QPushButton *>("exportPhoto")->mapTo(&window, QPoint());
        const int regionHeight = regions->height();
        QVERIFY(regionHeight <= 3 * (regions->fontMetrics().height() + 4) + 2 * regions->frameWidth());
        LensStatus status;
        status.description = "Embedded RAW corrections at 146 mm, f/8. Distortion, lateral chromatic "
                             "aberration and vignetting are available from this photograph's calibration.";
        for (int repeat = 0; repeat < 3; ++repeat) {
            for (int row = 0; row < modules->count(); ++row) {
                modules->setCurrentRow(row);
                adjustments->setEdits({}, true, repeat % 2 ? status : LensStatus{});
                QTest::qWait(5);
                QCOMPARE(window.viewport()->geometry(), viewport);
                QCOMPARE(inspector->geometry(), sidebar);
                QCOMPARE(pages->geometry(), pagesRect);
                QCOMPARE(window.findChild<QPushButton *>("exportPhoto")->mapTo(&window, QPoint()), exportPos);
                QCOMPARE(regions->height(), regionHeight);
            }
        }
        modules->setCurrentRow(14);
        auto *scroll = qobject_cast<QScrollArea *>(pages->currentWidget());
        QVERIFY(scroll);
        // No vertical stretching of the three-row selector inside a taller page.
        QVERIFY(regions->height() < pages->height());
        window.resize(1000, 680);
        QTest::qWait(30);
        QVERIFY(window.height() <= 680);
        QVERIFY(window.findChild<QPushButton *>("exportPhoto")->isVisible());
        QVERIFY(pages->height() >= 80);
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        QVERIFY(scroll->verticalScrollBar()->maximum() > 0);
    }
    void bracket_dialog_layout() {
        BracketDialog dialog({"Display_Brk_1.ARW", "Display_Brk_2.ARW", "Display_Brk_3.ARW"});
        prepareTestWindow(dialog);
        dialog.setData({}, {});
        dialog.show();
        QTest::qWait(30);
        auto *merge = dialog.findChild<QCheckBox *>("bracketEnabled");
        auto *reference = dialog.findChild<QComboBox *>("bracketReference");
        auto *ghost = dialog.findChild<QSlider *>("bracketDeghost");
        QVERIFY(merge && reference && ghost);
        QCOMPARE(reference->count(), 4);
        QVERIFY(merge->isChecked());
        QCOMPARE(ghost->value(), 50);
        int changes = 0;
        BracketSettings value;
        connect(&dialog, &BracketDialog::edited, &dialog, [&](const BracketSettings &s) {
            value = s;
            ++changes;
            dialog.setData(s, {});
        });
        reference->setCurrentIndex(3);
        QCOMPARE(value.reference, 2);
        QCOMPARE(changes, 1);
        QTest::mouseClick(dialog.findChild<QPushButton *>("bracketHelp"), Qt::LeftButton);
        auto *helper = dialog.findChild<QDialog *>("bracketHelper");
        QVERIFY(helper && helper->isVisible());
        auto *bias = dialog.findChild<QDoubleSpinBox *>("bracketBias1");
        QVERIFY(bias);
        bias->setValue(.25);
        QCOMPARE(value.exposure_bias.size(), std::size_t(3));
        QCOMPARE(value.exposure_bias[1], .25f);
        merge->setChecked(false);
        QVERIFY(!value.enabled);
        const auto folder = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/bracket-validation";
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(dialog.grab().save(folder + "/bracket-controls-empty.png"));
        QVERIFY(helper->grab().save(folder + "/bracket-help.png"));
        helper->findChild<QTabWidget *>()->setCurrentIndex(1);
        QTest::qWait(30);
        QVERIFY(helper->findChild<QScrollArea *>()->horizontalScrollBar()->maximum() == 0);
        QVERIFY(helper->grab().save(folder + "/bracket-details.png"));
    }
    void variable_aperture_bracket_workflow() {
        const auto input = qEnvironmentVariable("RAWDEV_TEST_APERTURE_BRACKET_DIRECTORY");
        if (input.isEmpty())
            QSKIP("Set RAWDEV_TEST_APERTURE_BRACKET_DIRECTORY for the four-shot aperture regression");
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto folder = root.filePath("output/aperture-bracket");
        QVERIFY(QDir().mkpath(folder));
        QStringList paths;
        for (int i = 1; i <= 4; ++i) {
            const auto path = QDir(input).filePath(QString("aperture-%1.ARW").arg(i));
            QVERIFY2(QFile::exists(path), qPrintable(path));
            paths.append(path);
        }
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(window.openBracket(paths));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(window.counters().decodes, 4u);
        const auto hashes = window.lastResult().source_hashes;
        QCOMPARE(hashes.size(), 4);
        nlohmann::json evidence = {{"initial_ready_ms", timer.elapsed()}};
        for (const auto *algorithm : {"amaze", "rcd"}) {
            auto edits = window.edits();
            edits.algorithm = algorithm;
            edits.grade.exposure = -3; // Same diagnostic display exposure for both algorithms.
            window.changeEdits(edits, "Compare bracket demosaicing");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
            QCOMPARE(errors.count(), 0);
            const auto report = window.lastResult().metadata.at("exposure_bracket");
            QCOMPARE(report.at("reference").get<int>(), 2);
            QVERIFY(report.at("varying_aperture").get<bool>());
            QVERIFY(!report.at("iso_bracket").get<bool>());
            QCOMPARE(report.at("sources").size(), std::size_t(4));
            QVERIFY(std::abs(report["sources"][0]["metadata_ev"].get<double>() - std::log2(1. / 20.48)) <
                    .001);
            QVERIFY(report.at("reference_clipped_pixels_replaced").get<std::size_t>() > 0);
            QVERIFY(report.at("raw_clipping_guard_rejections").get<std::size_t>() > 0);
            evidence["merges"][algorithm] = report;
            window.viewport()->fit();
            QVERIFY(window.viewport()->sdrSnapshot().save(folder + "/merge-" + algorithm + ".png"));
        }
        window.findChild<QAction *>("bracketSettings")->trigger();
        auto *dialog = window.findChild<BracketDialog *>();
        QVERIFY(dialog);
        auto *reportText = dialog->findChild<QTextBrowser *>("bracketReport");
        QVERIFY(reportText && reportText->toPlainText().contains("Aperture varies"));
        QVERIFY(dialog->grab().save(folder + "/bracket-controls.png"));
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/merged-editor.png"));
        dialog->hide();
        const auto project = folder + "/aperture-bracket.rawproc.json";
        QVERIFY(window.saveProject(project));
        const auto merged = window.lastResult().composed;
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QCOMPARE(errors.count(), 0);
        QCOMPARE(window.lastResult().source_hashes, hashes);
        QVERIFY(difference(*merged, *window.lastResult().composed).at("max_absolute_error").get<double>() <
                1e-6);
        evidence["project_roundtrip"] = true;
        // Diagnostic comparisons for the reported single-frame purple highlights.
        QVERIFY(window.openPath(paths.back()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        for (const auto *algorithm : {"amaze", "rcd"})
            for (const auto mode : {HighlightMode::None, HighlightMode::Inpaint}) {
                auto edits = window.edits();
                edits.algorithm = algorithm;
                edits.highlights = mode;
                edits.grade.exposure = -3;
                window.changeEdits(edits, "Inspect single-frame clipped highlights");
                QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
                QCOMPARE(errors.count(), 0);
                const auto name = QString("08604-%1-%2")
                                      .arg(algorithm)
                                      .arg(mode == HighlightMode::None ? "none" : "inpaint");
                window.viewport()->fit();
                QVERIFY(window.viewport()->sdrSnapshot().save(folder + "/" + name + ".png"));
                evidence["single_frame"][name.toStdString()] = statistics(*window.lastResult().composed);
            }
        for (int i = 0; i < paths.size(); ++i)
            QCOMPARE(file_sha256(paths[i]), hashes[i]);
        evidence["unchanged_sources"] = true;
        QFile resultFile(folder + "/results.json");
        QVERIFY(resultFile.open(QIODevice::WriteOnly));
        resultFile.write(QByteArray::fromStdString(evidence.dump(2)));
    }
    void exposure_bracket_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        QStringList paths;
        for (int i = 1; i <= 3; ++i) {
            auto path = root.filePath(QString("TestImages/Display_Brk_%1.ARW").arg(i));
            if (!QFile::exists(path))
                path = root.filePath(QString("TestImages/Brk/IsoBrk/Display_Brk_%1.ARW").arg(i));
            if (!QFile::exists(path))
                QSKIP("Local bracket RAW fixtures unavailable");
            paths.append(path);
        }
        const auto folder = root.filePath("output/bracket-validation");
        QVERIFY(QDir().mkpath(folder));
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(window.openBracket(paths));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        const auto initial_ms = timer.elapsed();
        QCOMPARE(errors.count(), 0);
        QVERIFY2(window.lastResult().gpu, qPrintable(window.lastResult().processing_device));
        QCOMPARE(window.counters().decodes, 3u);
        QCOMPARE(window.counters().reconstructions, 3u);
        QCOMPARE(window.counters().bracket_merges, 1u);
        const auto report = window.lastResult().metadata.at("exposure_bracket");
        QCOMPARE(report.at("reference").get<int>(), 0);
        QVERIFY(report.at("iso_bracket").get<bool>());
        QCOMPARE(report.at("sources").size(), std::size_t(3));
        QVERIFY(std::abs(report["sources"][1]["metadata_ev"].get<double>() + 2) < .01);
        QVERIFY(std::abs(report["sources"][2]["metadata_ev"].get<double>() - 1.965784) < .01);
        const auto originalBracket = window.edits().bracket;
        auto resetTest = window.edits();
        resetTest.bracket.deghost = .37f;
        resetTest.grade.exposure = .3f;
        window.changeEdits(resetTest, "Prepare reset check");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto keepBracket = window.edits().bracket;
        const auto mergesBeforeReset = window.counters().bracket_merges;
        window.findChild<QAction *>("resetAllAdjustments")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits().bracket == keepBracket);
        QCOMPARE(window.counters().bracket_merges, mergesBeforeReset);
        resetTest = window.edits();
        resetTest.bracket = originalBracket;
        window.changeEdits(resetTest, "Restore bracket");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto hashes = window.lastResult().source_hashes;
        QCOMPARE(hashes.size(), 3);
        QVERIFY(!window.findChild<QComboBox *>("highlights")->isEnabled());
        auto *settings = window.findChild<QAction *>("bracketSettings");
        QVERIFY(settings && settings->isEnabled());
        settings->trigger();
        auto *dialog = window.findChild<BracketDialog *>();
        QVERIFY(dialog);
        auto *enabled = dialog->findChild<QCheckBox *>("bracketEnabled");
        QVERIFY(enabled);
        enabled->setChecked(false);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(!window.lastResult().metadata.at("exposure_bracket").at("merged").get<bool>());
        QCOMPARE(window.counters().reconstructions, 3u);
        window.viewport()->setZoom(1);
        window.viewport()->centerOn(4400, 2000);
        QVERIFY(window.viewport()->sdrSnapshot().save(folder + "/reference-100.png"));
        enabled->setChecked(true);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto merged = window.lastResult().composed;
        QVERIFY(window.viewport()->sdrSnapshot().save(folder + "/merged-100.png"));
        window.viewport()->fit();
        const auto merge_count = window.counters().bracket_merges;
        auto e = window.edits();
        e.grade.exposure = 2;
        window.changeEdits(e, "Place bracket in HDR");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.counters().bracket_merges, merge_count);
        QCOMPARE(window.counters().reconstructions, 3u);
        QVERIFY(window.lastResult().scopes->above_white_samples > 0);
        window.viewport()->setZoom(1);
        window.viewport()->centerOn(4000, 2000);
        QVERIFY(!window.busy());
        window.viewport()->fit();
        QVERIFY(!window.busy());
        const auto project = folder + "/display-bracket.rawproc.json";
        QVERIFY(window.saveProject(project));
        QFile projectFile(project);
        QVERIFY(projectFile.open(QIODevice::ReadOnly));
        auto saved = nlohmann::json::parse(projectFile.readAll().toStdString());
        projectFile.close();
        QCOMPARE(saved.at("version").get<int>(), 6);
        QCOMPARE(saved.at("bracket_sources").size(), std::size_t(3));
        QVERIFY(dialog->grab().save(folder + "/bracket-controls.png"));
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/merged-editor.png"));
        const auto output = folder + "/display-bracket-hdr.jxl";
        QVERIFY(window.exportTo(output, ExportKind::Jxl, {true, 95, 203}));
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), 1, 150000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(errors.count(), 0);
        auto decoded = read_modern_export(output, ExportKind::Jxl, QSize(7028, 4688));
        QVERIFY(decoded.hdr);
        verify_export_metadata(output, read_export_metadata(paths.at(report.at("reference").get<int>()),
                                                            QSize(7028, 4688), false));
        decoded.rgb.clear();
        decoded.rgb.shrink_to_fit();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QCOMPARE(window.lastResult().source_hashes, hashes);
        QCOMPARE(window.edits().grade.exposure, 2.f);
        QVERIFY(difference(*merged, *window.lastResult().composed).at("max_absolute_error").get<double>() <
                1e-6);
        auto alternate = window.edits();
        alternate.bracket.reference = 2;
        alternate.grade.exposure = 0;
        alternate.geometry.enabled = true;
        alternate.geometry.left = .5f;
        alternate.geometry.right = .6f;
        alternate.geometry.top = .35f;
        alternate.geometry.bottom = .45f;
        window.changeEdits(alternate, "Alternate bracket reference");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(window.lastResult().metadata.at("exposure_bracket").at("reference").get<int>(), 2);
        const auto referenceExr = folder + "/reference-3-crop.exr";
        QVERIFY(window.exportTo(referenceExr, ExportKind::Exr));
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), 2, 45000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QFile exrHeader(referenceExr);
        QVERIFY(exrHeader.open(QIODevice::ReadOnly));
        const auto header = exrHeader.read(2 * 1024 * 1024);
        exrHeader.close();
        QByteArray marker("rawdev:provenance");
        marker.append('\0');
        marker.append("string");
        marker.append('\0');
        const auto offset = header.indexOf(marker);
        QVERIFY(offset >= 0);
        const auto lengthOffset = offset + marker.size();
        QVERIFY(lengthOffset + 4 <= header.size());
        const auto length = qFromLittleEndian<quint32>(header.constData() + lengthOffset);
        QVERIFY(length <= quint32(header.size() - lengthOffset - 4));
        const auto provenance = nlohmann::json::parse(header.mid(lengthOffset + 4, length).toStdString());
        QCOMPARE(QString::fromStdString(provenance.at("source_sha256").get<std::string>()), hashes[2]);
        QCOMPARE(provenance.at("bracket_source_fingerprints").size(), std::size_t(3));
        const auto referencePixels = read_exr(native_path(referenceExr));
        const auto expectedReferenceMetadata = read_export_metadata(
            paths[2], QSize(referencePixels.width, referencePixels.height), false);
        QVERIFY(provenance.at("original_metadata").at("tags") == expectedReferenceMetadata.tags);
        // Every member is protected, not only the first file in the stack.
        QVERIFY(window.exportTo(paths[1], ExportKind::Jxl));
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(exports.count(), 2);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(file_sha256(paths[i]), hashes[i]);
        nlohmann::json evidence = {{"initial_ready_ms", initial_ms},
                                   {"merge", report},
                                   {"source_hashes", nlohmann::json::array()},
                                   {"project_roundtrip", true},
                                   {"hdr_jxl", true},
                                   {"source_protection", true},
                                   {"color_change_reused_merge", true},
                                   {"alternate_reference_exr_provenance", true}};
        for (const auto &hash : hashes)
            evidence["source_hashes"].push_back(hash.toStdString());
        QFile resultFile(folder + "/results.json");
        QVERIFY(resultFile.open(QIODevice::WriteOnly));
        resultFile.write(QByteArray::fromStdString(evidence.dump(2) + "\n"));
        saved["bracket_sources"][1]["sha256"] = std::string(64, '0');
        QFile invalid(folder + "/changed-source.rawproc.json");
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        invalid.write(QByteArray::fromStdString(saved.dump(2)));
        invalid.close();
        QVERIFY(window.openPath(invalid.fileName()));
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 2, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(!window.ready());
    }
    void parallel_export_rows() {
        const int width = 117, height = 131, src_stride = width + 5, dst_stride = width * 3 + 7;
        std::vector<Rgb> input(size_t(src_stride) * height);
        for (size_t i = 0; i < input.size(); ++i)
            input[i] = {float(i % 271) / 37 - .1f, float(i % 47) / 61, float(i % 9) / 3};
        for (bool hdr : {false, true}) {
            ExportSettings settings;
            settings.hdr = hdr;
            for (int depth : {10, 16}) {
                std::vector<uint16_t> serial(size_t(dst_stride) * height, 0xcafe), parallel = serial;
                const float peak = hdr ? 470.f / 203 : 1.f;
                for (int y = 0; y < height; ++y)
                    render_export_row(input.data() + y * src_stride, width, serial.data() + y * dst_stride,
                                      settings, depth, peak);
                render_export_rows(input.data(), src_stride, parallel.data(), dst_stride, width, height,
                                   settings, depth, peak, {});
                QVERIFY(parallel == serial);
            }
        }
    }
    void modern_export_roundtrip() {
        try {
            const auto output = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/export-validation";
            QVERIFY(QDir().mkpath(output));
            QTemporaryDir directory(output + "/roundtrip-XXXXXX");
            QVERIFY(directory.isValid());
            Image image(256, 128);
            // Wide neutral patches exercise black, 100, 1,000 and 10,000 nits.
            const std::array<float, 4> values{-0.1f, 1.f, 10.f, 120.f};
            for (int y = 0; y < image.height; ++y)
                for (int x = 0; x < image.width; ++x) {
                    float value = values[x / 64];
                    image.pixels[std::size_t(y) * image.width + x] = {value, value, value};
                }
            const auto original = image.pixels;
            const std::array<float, 4> pqValues{0.f, .50807842f, .75182710f, 1.f};
            for (auto kind : {ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl}) {
                for (bool hdr : {true, false}) {
                    for (int quality : {90, 100}) {
                        ExportSettings settings{hdr, quality, 100};
                        const auto path = directory.filePath("測試." + export_extension(kind));
                        write_modern_export(path, image, kind, settings);
                        const auto decoded = read_modern_export(path, kind, QSize(image.width, image.height));
                        QCOMPARE(decoded.hdr, hdr);
                        QCOMPARE(decoded.depth, kind == ExportKind::Jxl ? 16 : 10);
                        for (int patch = 0; patch < 4; ++patch) {
                            const std::size_t i = (64 * image.width + 32 + patch * 64) * 3;
                            for (int c = 0; c < 3; ++c) {
                                const float wanted = hdr ? pqValues[patch] : (patch ? 1.f : 0.f);
                                QVERIFY2(std::abs(decoded.rgb[i + c] - wanted) < .012f,
                                         qPrintable(QString("%1 HDR=%2 Q=%3 patch=%4 actual=%5 expected=%6")
                                                        .arg(export_extension(kind))
                                                        .arg(hdr)
                                                        .arg(quality)
                                                        .arg(patch)
                                                        .arg(decoded.rgb[i + c])
                                                        .arg(wanted)));
                            }
                        }
                    }
                }
            }
            QVERIFY(image.pixels == original);
            // Colored patches detect accidentally returning linear/sRGB pixels for a Rec.2020 PQ file.
            for (auto &pixel : image.pixels)
                pixel = {.5f, 1.f, 10.f};
            for (auto kind : {ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl}) {
                const auto path = directory.filePath("color." + export_extension(kind));
                write_modern_export(path, image, kind, {true, 100, 100});
                const auto decoded = read_modern_export(path, kind, QSize(image.width, image.height));
                const std::array<float, 3> expected{.44028157f, .50807842f, .75182710f};
                for (int c = 0; c < 3; ++c)
                    QVERIFY(std::abs(decoded.rgb[300 + c] - expected[c]) < .004f);
            }
            const auto cancelledPath = directory.filePath("cancel.avif");
            QVERIFY_EXCEPTION_THROWN(
                write_modern_export(cancelledPath, image, ExportKind::Avif, {}, [] { return true; }),
                Cancelled);
            QVERIFY(!QFile::exists(cancelledPath));
            QVERIFY_EXCEPTION_THROWN(validate_export_settings({true, 0, 203}), std::invalid_argument);
            QVERIFY_EXCEPTION_THROWN(validate_export_settings({true, 90, 10000}), std::invalid_argument);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }
    void heic_grid_and_white() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Image interrupted(1043, 64);
        int checks = 0;
        const auto stopped = directory.filePath("stopped.heic");
        QVERIFY_EXCEPTION_THROWN(
            write_modern_export(stopped, interrupted, ExportKind::Heic, {}, [&] { return ++checks >= 70; }),
            Cancelled);
        QVERIFY(!QFile::exists(stopped));
        for (const auto size : {QSize(1, 1), QSize(1043, 1031)}) {
            Image image(size.width(), size.height());
            for (int y = 0; y < image.height; ++y)
                for (int x = 0; x < image.width; ++x)
                    image.pixels[size_t(y) * image.width + x] = x < 576 && y < 576 ? Rgb{1, 1, 1}
                                                                : x >= 576 && y >= 576
                                                                    ? Rgb{4, 4, 4}
                                                                    : srgb_to_rec2020({.18f, .5f, .04f});
            for (bool hdr : {false, true}) {
                const auto path = directory.filePath("edge.heic");
                write_modern_export(path, image, ExportKind::Heic, {hdr, 100, 203});
                const auto result = read_modern_export(path, ExportKind::Heic, size);
                QCOMPARE(result.depth, 10);
                auto expect = [&](int x, int y, Rgb value) {
                    const size_t index = (size_t(y) * size.width() + x) * 3;
                    for (int c = 0; c < 3; ++c)
                        QVERIFY2(std::abs(result.rgb[index + c] - value[c]) < .012f,
                                 "Unexpected encoded HEIC patch");
                };
                const float white = hdr ? .580689f : 1.f; // PQ(203 nits)
                expect(0, 0, {white, white, white});
                if (size.width() > 1) {
                    const float high = hdr ? .7293f : 1.f; // PQ(812 nits)
                    expect(size.width() - 1, size.height() - 1, {high, high, high});
                    if (!hdr)
                        expect(700, 30, {.46136f, .73536f, .22092f});
                }
            }
        }
    }
    void chroma_sampling_exports() {
        const auto dir = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/export-validation/chroma";
        QVERIFY(QDir().mkpath(dir));
        Image image(1043, 79);
        for (int y = 0; y < image.height; ++y)
            for (int x = 0; x < image.width; ++x)
                image.pixels[size_t(y) * image.width + x] =
                    (x < 512 ? y % 2 : x % 2) ? Rgb{.75f, .12f, .08f} : Rgb{.08f, .14f, .75f};
        for (auto s : {ChromaSampling::S420, ChromaSampling::S422, ChromaSampling::S444}) {
            ExportSettings settings{true, 100, 203};
            settings.sampling = s;
            const auto prefix = dir + "/" + QString::number(int(s));
            const auto jpeg = prefix + ".jpg";
            write_sampled_jpeg(jpeg, to_srgb(image), settings);
            verify_jpeg_sampling(jpeg, s);
            QImage opened(jpeg);
            QCOMPARE(opened.size(), QSize(image.width, image.height));
            QCOMPARE(opened.colorSpace(), QColorSpace(QColorSpace::SRgb));
            for (auto kind : {ExportKind::Heic, ExportKind::Avif})
                for (bool hdr : {false, true}) {
                    settings.hdr = hdr;
                    const auto path = prefix + (hdr ? "-hdr." : "-sdr.") + export_extension(kind);
                    write_modern_export(path, image, kind, settings);
                    const auto out = read_modern_export(path, kind, opened.size());
                    QCOMPARE(out.sampling, s);
                    QCOMPARE(out.hdr, hdr);
                    const auto color = [&](int x, int y) {
                        const size_t i = 3 * (size_t(y) * image.width + x);
                        return out.rgb[i] - out.rgb[i + 2];
                    };
                    const float rows = std::abs(color(320, 20) - color(320, 21));
                    const float cols = std::abs(color(801, 40) - color(802, 40));
                    QVERIFY2((rows > .1f) == (s != ChromaSampling::S420),
                             "Incorrect vertical color resolution");
                    QVERIFY2((cols > .1f) == (s == ChromaSampling::S444),
                             "Incorrect horizontal color resolution");
                }
        }
    }
    void heic_qp_controls() {
        ExportPreferences preferences;
        preferences.format = ExportKind::Heic;
        ExportDialog dialog(preferences);
        prepareTestWindow(dialog);
        dialog.show();
        auto *advanced = dialog.findChild<QPushButton *>("heicCompressionOptions");
        QVERIFY(advanced->isVisible());
        QImage splitPage;
        for (bool commit : {false, true}) {
            QTimer::singleShot(0, &dialog, [&] {
                auto *p = dialog.findChild<QDialog *>("heicCompressionDialog");
                p->findChild<QRadioButton *>("heicManualCompression")->setChecked(true);
                auto *cb = p->findChild<QSpinBox *>("heicCbOffset");
                cb->setValue(-2);
                p->findChild<QCheckBox *>("heicSplitOffsets")->setChecked(true);
                p->findChild<QSpinBox *>("heicCrOffset")->setValue(1);
                p->findChild<QCheckBox *>("heicPsyRd")->setChecked(false);
                if (commit) {
                    splitPage = p->grab().toImage();
                    p->accept();
                } else
                    p->reject();
            });
            advanced->click();
            const HeicCompression expected = commit ? HeicCompression{true, -2, 1, false} : HeicCompression{};
            QVERIFY(dialog.preferences().current().heic_compression == expected);
        }
        auto *format = dialog.findChild<QComboBox *>("exportFormat");
        format->setCurrentIndex(format->findData(int(ExportKind::Avif)));
        QVERIFY(!advanced->isVisible());
        format->setCurrentIndex(format->findData(int(ExportKind::Heic)));
        QVERIFY(dialog.preferences().current().heic_compression == (HeicCompression{true, -2, 1, false}));
        auto settings = dialog.preferences().current();
        settings.heic_compression.cr_offset = 13;
        QVERIFY_EXCEPTION_THROWN(validate_export_settings(settings), std::invalid_argument);
        const auto dir = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/export-validation/heic-qp";
        QVERIFY(QDir().mkpath(dir));
        QVERIFY(splitPage.save(dir + "/controls.png"));
        Image image(256, 128);
        for (size_t i = 0; i < image.pixels.size(); ++i)
            image.pixels[i] = {float((i * 13) % 97) / 83.f, float((i * 7) % 107) / 87.f,
                               float(i % 59) / 47.f};
        settings.quality = 95;
        settings.sampling = ChromaSampling::S444;
        std::vector<float> baseline;
        for (auto [name, h] :
             std::initializer_list<std::pair<QString, HeicCompression>>{{"auto", {}},
                                                                        {"plus6", {true, 6, 6, true}},
                                                                        {"zero", {true, 0, 0, true}},
                                                                        {"split", {true, -2, 1, false}}}) {
            settings.heic_compression = h;
            auto path = dir + "/" + name + ".heic";
            write_modern_export(path, image, ExportKind::Heic, settings);
            auto decoded = read_modern_export(path, ExportKind::Heic, {image.width, image.height});
            if (name == "auto")
                baseline = std::move(decoded.rgb);
            else if (name == "plus6")
                QVERIFY(decoded.rgb == baseline);
            else
                QVERIFY(decoded.rgb != baseline);
        }
    }
    void export_dialog_options() {
        ExportDialog dialog(ExportPreferences{});
        prepareTestWindow(dialog);
        dialog.show();
        auto *format = dialog.findChild<QComboBox *>("exportFormat");
        auto *range = dialog.findChild<QComboBox *>("exportRange");
        auto *quality = dialog.findChild<QSpinBox *>("exportQuality");
        auto *white = dialog.findChild<QSpinBox *>("exportWhite");
        auto *metadata = dialog.findChild<QCheckBox *>("exportKeepMetadata");
        QVERIFY(metadata && metadata->isChecked());
        QVERIFY(dialog.preferences().current().keep_original_metadata);
        metadata->setChecked(false);
        QCOMPARE(dialog.preferences().format, ExportKind::Avif);
        QVERIFY(dialog.preferences().current().hdr);
        QCOMPARE(dialog.preferences().current().reference_white, 203.f);
        quality->setValue(92);
        white->setValue(215);
        QVERIFY(range->isEnabled() && white->isEnabled() && quality->isEnabled());
        format->setCurrentIndex(format->findData(int(ExportKind::Heic)));
        QCOMPARE(dialog.preferences().format, ExportKind::Heic);
        QCOMPARE(quality->value(), 90);
        QCOMPARE(white->value(), 203);
        QVERIFY(metadata->isChecked());
        auto *chroma = dialog.findChild<QComboBox *>("exportChromaSampling");
        QVERIFY(chroma && chroma->isEnabled());
        chroma->setCurrentIndex(chroma->findData(int(ChromaSampling::S422)));
        format->setCurrentIndex(format->findData(int(ExportKind::Avif)));
        QCOMPARE(chroma->currentData().toInt(),int(ChromaSampling::Auto));
        QCOMPARE(quality->value(), 92);
        QCOMPARE(white->value(), 215);
        QVERIFY(!metadata->isChecked());
        format->setCurrentIndex(format->findData(int(ExportKind::Heic)));
        QCOMPARE(chroma->currentData().toInt(),int(ChromaSampling::S422));
        QVERIFY(range->isEnabled() && white->isEnabled());
        quality->setValue(100);
        QCOMPARE(dialog.preferences().current().quality, 100);
        range->setCurrentIndex(1);
        QVERIFY(!white->isEnabled());
        format->setCurrentIndex(format->findData(int(ExportKind::Png)));
        QVERIFY(!chroma->isEnabled());
        QVERIFY(!range->isEnabled() && !quality->isEnabled());
        format->setCurrentIndex(format->findData(int(ExportKind::Jpeg)));
        QVERIFY(chroma->isEnabled());
        QVERIFY(quality->isEnabled());
        format->setCurrentIndex(format->findData(int(ExportKind::Exr)));
        QVERIFY(!chroma->isEnabled());
        QVERIFY(!white->isEnabled() && !quality->isEnabled());
        format->setCurrentIndex(format->findData(int(ExportKind::Jxl)));
        QVERIFY(!chroma->isEnabled());
        QCOMPARE(range->currentIndex(), 0);
        QCOMPARE(quality->value(), 90);
        QVERIFY(metadata->isChecked());
        format->setCurrentIndex(format->findData(int(ExportKind::Heic)));
        QCOMPARE(range->currentIndex(), 1);
        QCOMPARE(quality->value(), 100);
        format->setCurrentIndex(format->findData(int(ExportKind::Jxl)));
        const auto directory = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/export-validation";
        QVERIFY(QDir().mkpath(directory));
        QTest::qWait(30);
        QVERIFY(dialog.grab().save(directory + "/export-dialog.png"));
        const auto metadataEvidence = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/export-metadata";
        QVERIFY(QDir().mkpath(metadataEvidence));
        QVERIFY(dialog.grab().save(metadataEvidence +
            (dialog.devicePixelRatioF() >= 1.9 ? "/export-dialog-200.png" : "/export-dialog.png")));
    }
    void capture_metadata_exports() {
        try {
            const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
            const auto output = root.filePath("output/export-metadata/native-tests");
            QVERIFY(QDir().mkpath(output));
            const auto source = output + "/原始照片.jpg";
            QImage original(80, 120, QImage::Format_RGB32);
            original.fill(Qt::yellow);
            original.setColorSpace(QColorSpace(QColorSpace::SRgb));
            QVERIFY(original.save(source));
            QFile fixture(source);
            QVERIFY(fixture.open(QIODevice::ReadOnly));
            const auto originalBytes = fixture.readAll();
            fixture.close();
            QVERIFY(Exiv2::XmpParser::initialize());
            auto sourceImage = Exiv2::ImageFactory::open(
                reinterpret_cast<const Exiv2::byte *>(originalBytes.constData()), originalBytes.size());
            sourceImage->readMetadata();
            Exiv2::ExifData exif;
            exif["Exif.Image.Make"] = "Test camera maker";
            exif["Exif.Image.Model"] = "Capture metadata fixture";
            exif["Exif.Image.Artist"] = "Photographer";
            exif["Exif.Image.Copyright"] = "Copyright 2026 Photographer";
            exif["Exif.Image.Orientation"] = uint16_t(6);
            exif["Exif.Photo.PixelXDimension"] = uint32_t(80);
            exif["Exif.Photo.PixelYDimension"] = uint32_t(120);
            exif["Exif.Photo.ColorSpace"] = uint16_t(1);
            exif["Exif.Photo.DateTimeOriginal"] = "2026:10:24 21:20:09";
            exif["Exif.Photo.OffsetTimeOriginal"] = "+08:00";
            exif["Exif.Photo.SubSecTimeOriginal"] = "123";
            exif["Exif.Photo.ExposureTime"] = Exiv2::URational(1, 60);
            exif["Exif.Photo.FNumber"] = Exiv2::URational(63, 10);
            exif["Exif.Photo.ISOSpeedRatings"] = uint16_t(2000);
            exif["Exif.Photo.FocalLength"] = Exiv2::URational(81, 1);
            exif["Exif.Photo.LensModel"] = "Test zoom 25-200mm";
            exif["Exif.Photo.BodySerialNumber"] = "test-123";
            exif["Exif.Photo.UserComment"] = "charset=Unicode 旅行";
            exif["Exif.GPSInfo.GPSLatitudeRef"] = "N";
            exif["Exif.GPSInfo.GPSLatitude"] = "25/1 3/1 0/1";
            exif["Exif.GPSInfo.GPSLongitudeRef"] = "E";
            exif["Exif.GPSInfo.GPSLongitude"] = "121/1 30/1 0/1";
            Exiv2::ExifThumb(exif).setJpegThumbnail(
                reinterpret_cast<const Exiv2::byte *>(originalBytes.constData()), originalBytes.size());
            sourceImage->setExifData(exif);
            Exiv2::XmpData xmp;
            xmp["Xmp.xmp.Rating"] = "4";
            xmp["Xmp.dc.description"] = "Caption with Unicode: 旅行";
            sourceImage->setXmpData(xmp);
            Exiv2::IptcData iptc;
            iptc["Iptc.Application2.Keywords"] = "sky";
            sourceImage->setIptcData(iptc);
            sourceImage->writeMetadata();
            QVERIFY(fixture.open(QIODevice::WriteOnly));
            QCOMPARE(fixture.write(reinterpret_cast<const char *>(sourceImage->io().mmap()),
                                   qint64(sourceImage->io().size())), qint64(sourceImage->io().size()));
            fixture.close();
            const auto sourceHash = file_sha256(source);
            Image pixels(64, 32);
            for (int y = 0; y < pixels.height; ++y)
                for (int x = 0; x < pixels.width; ++x)
                    pixels.pixels[std::size_t(y)*pixels.width+x] = {x/64.f, y/32.f, .2f};
            for (auto kind : {ExportKind::Jpeg, ExportKind::Png, ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl}) {
                const bool modern = supports_hdr_sdr(kind);
                const auto capture = read_export_metadata(source, QSize(64, 32), !modern);
                QCOMPARE(capture.tags.at("Exif.Image.Orientation").get<std::string>(), "1");
                QCOMPARE(capture.tags.at("Exif.Photo.PixelXDimension").get<std::string>(), "64");
                QCOMPARE(capture.tags.at("Exif.Photo.PixelYDimension").get<std::string>(), "32");
                QCOMPARE(capture.tags.at("Exif.Photo.ColorSpace").get<std::string>(), modern ? "65535" : "1");
                QVERIFY(!capture.tags.contains("Exif.Thumbnail.JPEGInterchangeFormat"));
                const auto path = output + "/保留." + export_extension(kind);
                if (modern) {
                    write_modern_export(path, pixels, kind, {true, 100, 203}, {}, capture);
                    const auto withMetadata = read_modern_export(path, kind, QSize(64, 32));
                    const auto without = output + "/去除." + export_extension(kind);
                    write_modern_export(without, pixels, kind, {true, 100, 203, false}, {}, capture);
                    QCOMPARE(read_modern_export(without, kind, QSize(64, 32)).rgb, withMetadata.rgb);
                    QFile omitted(without);
                    QVERIFY(omitted.open(QIODevice::ReadOnly));
                    const auto omittedBytes = omitted.readAll();
                    // libjxl may select a container even without capture metadata.
                    // A bare codestream has no metadata boxes; otherwise inspect
                    // the container independently with Exiv2.
                    if (kind != ExportKind::Jxl || !omittedBytes.startsWith(QByteArray::fromHex("ff0a"))) {
                        const auto noExif = Exiv2::ImageFactory::open(
                            reinterpret_cast<const Exiv2::byte *>(omittedBytes.constData()), omittedBytes.size());
                        noExif->readMetadata();
                        QVERIFY(noExif->exifData().empty() && noExif->xmpData().empty());
                    }
                } else {
                    QImage encoded(64, 32, QImage::Format_RGB32);
                    encoded.fill(Qt::cyan);
                    encoded.setColorSpace(QColorSpace(QColorSpace::SRgb));
                    QVERIFY(encoded.save(path, kind == ExportKind::Jpeg ? "JPEG" : "PNG"));
                    const auto before = QImage(path);
                    attach_export_metadata(path, capture);
                    const auto after = QImage(path);
                    QCOMPARE(after, before);
                    QCOMPARE(after.colorSpace(), QColorSpace(QColorSpace::SRgb));
                }
                verify_export_metadata(path, capture);
            }
            QCOMPARE(file_sha256(source), sourceHash);
            // Real Sony maker-note serialization, in addition to the synthetic GPS/XMP fixture.
            const auto raw = qEnvironmentVariable("RAWDEV_TEST_SONY_METADATA_ARW");
            if (QFile::exists(raw)) {
                const auto capture = read_export_metadata(raw, QSize(64, 32), false);
                const auto focal = QString::fromStdString(
                    capture.tags.at("Exif.Photo.FocalLength").get<std::string>()).split('/');
                QCOMPARE(focal.size(), 2);
                QVERIFY(std::abs(focal[0].toDouble()/focal[1].toDouble()-200) < .0001);
                for (auto kind : {ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl})
                    write_modern_export(output + "/sony." + export_extension(kind), pixels, kind,
                                         {true, 100, 203}, {}, capture);
            }
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }
    void capture_metadata_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("Local RAW fixture unavailable");
        const auto output = root.filePath("output/export-metadata/workflow");
        QVERIFY(QDir().mkpath(output));
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1100, 750);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto edits = window.edits();
        edits.geometry.enabled = true;
        edits.geometry.left = .45f;
        edits.geometry.top = .45f;
        edits.geometry.right = .47f;
        edits.geometry.bottom = .47f;
        window.changeEdits(edits, "Small metadata test crop");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto project = output + "/metadata.rawproc.json";
        auto readProject = [&] {
            QFile file(project);
            if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot read test project");
            return nlohmann::json::parse(file.readAll().toStdString());
        };
        for (bool keep : {true, false}) {
            const auto path = output + (keep ? "/retained.png" : "/omitted.png");
            const int before = exports.size();
            QVERIFY(window.exportTo(path, ExportKind::Png, {true, 90, 203, keep}));
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
            QCOMPARE(errors.size(), 0);
            QCOMPARE(exports.size(), before+1);
            QImage rendered(path);
            QVERIFY(!rendered.isNull());
            if (keep) {
                const auto expected = read_export_metadata(photo, rendered.size(), true);
                verify_export_metadata(path, expected);
            } else {
                QFile encoded(path);
                QVERIFY(encoded.open(QIODevice::ReadOnly));
                const auto data = encoded.readAll();
                auto image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(data.constData()),
                                                      data.size());
                image->readMetadata();
                QVERIFY(image->exifData().empty() && image->xmpData().empty());
            }
            const auto exr = output + (keep ? "/retained.exr" : "/omitted.exr");
            QVERIFY(window.exportTo(exr, ExportKind::Exr, {true, 90, 203, keep}));
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
            QCOMPARE(errors.size(), 0);
            QCOMPARE(exports.size(), before+2);
            const auto decoded = read_exr(native_path(exr));
            QCOMPARE(QSize(decoded.width, decoded.height), rendered.size());
            QFile exrFile(exr);
            QVERIFY(exrFile.open(QIODevice::ReadOnly));
            const auto header = exrFile.readAll();
            QByteArray marker("rawdev:provenance");
            marker.append('\0');
            marker.append("string");
            marker.append('\0');
            const auto markerOffset = header.indexOf(marker);
            QVERIFY(markerOffset >= 0);
            const auto lengthOffset = markerOffset + marker.size();
            QVERIFY(lengthOffset + 4 <= header.size());
            const auto length = qFromLittleEndian<quint32>(header.constData()+lengthOffset);
            QVERIFY(length <= quint32(header.size()-lengthOffset-4));
            const auto provenance = nlohmann::json::parse(header.mid(lengthOffset+4, length).toStdString());
            QCOMPARE(provenance.contains("original_metadata"), keep);
            QCOMPARE(provenance.contains("source_sha256"), keep);
            QCOMPARE(provenance.contains("camera_make"), keep);
            QVERIFY(provenance.at("editor_edits").at("provenance_only").get<bool>());
            QVERIFY(window.saveProject(project));
            QCOMPARE(readProject().at("export").at("keep_original_metadata").get<bool>(), keep);
            QVERIFY(window.openPath(project));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
            QVERIFY(window.saveProject(project));
            QCOMPARE(readProject().at("export").at("keep_original_metadata").get<bool>(), keep);
        }
        auto oldProject = readProject();
        oldProject.at("export").erase("keep_original_metadata");
        QFile legacy(project);
        QVERIFY(legacy.open(QIODevice::WriteOnly));
        legacy.write(QByteArray::fromStdString(oldProject.dump()));
        legacy.close();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.saveProject(project));
        QVERIFY(readProject().at("export").at("keep_original_metadata").get<bool>());
        const auto finalPath = output + "/failure-preserves-destination.avif";
        QFile existing(finalPath);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.write("unchanged destination");
        existing.close();
        QVERIFY(window.exportTo(finalPath, ExportKind::Avif, {true, 101, 203, true}));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(errors.size(), 1);
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), QByteArray("unchanged destination"));
    }
    void modern_photo_exports() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("Local RAW fixture unavailable");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto edits = window.edits();
        edits.regions.push_back({1, 4528, 2300, 500, 700, "lmmse", .7f, 24, true});
        edits.regions.push_back({2, 1200, 900, 200, 200, "rcd", .5f, 10, true});
        window.changeEdits(edits, "Local regions");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        auto *modules = window.findChild<QListWidget *>("adjustmentList");
        auto *regions = window.findChild<QListWidget *>("regions");
        modules->setCurrentRow(14);
        QTest::qWait(30);
        const auto geometry = window.viewport()->geometry();
        const auto listGeometry = regions->geometry();
        for (int i = 0; i < 8; ++i) {
            regions->setCurrentRow(i % 2);
            QTest::qWait(5);
            QCOMPARE(regions->geometry(), listGeometry);
            QCOMPARE(window.viewport()->geometry(), geometry);
        }
        const auto directory = root.filePath("output/export-validation");
        QVERIFY(QDir().mkpath(directory));
        QVERIFY(sdrWindowSnapshot(window).save(directory + "/local-refinement.png"));
        int count = 0;
        // Exercise real 33 MP dimensions/tiling and full-resolution processing, not just small codec
        // fixtures.
        for (auto kind : {ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl}) {
            const auto path = directory + "/building-hdr." + export_extension(kind);
            QVERIFY(window.exportTo(path, kind, {true, 90, 203}));
            ++count;
            QTRY_COMPARE_WITH_TIMEOUT(exports.count(), count, 150000);
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
            QVERIFY(QFileInfo(path).size() > 0);
        }
        // Match the reference grille region in oriented image coordinates, with all edits baked in.
        edits.geometry.enabled = true;
        edits.geometry.left = 2300.f / 4688;
        edits.geometry.right = 3000.f / 4688;
        edits.geometry.top = 2000.f / 7028;
        edits.geometry.bottom = 2500.f / 7028;
        window.changeEdits(edits, "Export test crop");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        for (auto kind : {ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl, ExportKind::Jpeg}) {
            const auto path = directory + (kind == ExportKind::Jpeg ? "/grille-sdr." : "/grille-hdr.") +
                              export_extension(kind);
            QVERIFY(window.exportTo(path, kind, {true, 90, 203}));
            ++count;
            QTRY_COMPARE_WITH_TIMEOUT(exports.count(), count, 90000);
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
            QVERIFY(QFileInfo(path).size() > 0);
            if (kind != ExportKind::Jpeg) {
                const auto size = window.viewport()->imageSize();
                const auto decoded = read_modern_export(path, kind, QSize(size.width, size.height));
                QVERIFY(decoded.hdr);
            }
        }
        const auto heicSdr = directory + "/grille-sdr.heif";
        ExportSettings detailed{false,90,203};
        detailed.sampling = ChromaSampling::S444;
        QVERIFY(window.exportTo(heicSdr, ExportKind::Heic, detailed));
        ++count;
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), count, 90000);
        const auto cropSize=window.viewport()->imageSize();
        QVERIFY(!read_modern_export(heicSdr, ExportKind::Heic, QSize(cropSize.width,cropSize.height)).hdr);
        detailed.sampling = ChromaSampling::S422;
        const auto jpeg422 = directory + "/grille-422.jpg";
        QVERIFY(window.exportTo(jpeg422, ExportKind::Jpeg, detailed));
        ++count;
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), count, 90000);
        verify_jpeg_sampling(jpeg422, ChromaSampling::S422);
        QCOMPARE(errors.count(), 0);
        const auto protectedPath = directory + "/existing.jxl";
        QFile preserved(protectedPath);
        QVERIFY(preserved.open(QIODevice::WriteOnly));
        preserved.write("existing file must survive");
        preserved.close();
        // A failed validation must leave an existing destination untouched.
        QVERIFY(window.exportTo(protectedPath, ExportKind::Jxl, {true, 101, 203}));
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 45000);
        QVERIFY(preserved.open(QIODevice::ReadOnly));
        QCOMPARE(preserved.readAll(), QByteArray("existing file must survive"));
        QCOMPARE(QDir(directory).entryList({"*.partial-*"}, QDir::Files).size(), 0);
    }
    void viewport_geometry() {
        Viewport canvas;
        canvas.setHdrEnabled(false);
        canvas.setAttribute(Qt::WA_DontShowOnScreen);
        canvas.resize(501, 401);
        canvas.show();
        RawFrame frame;
        frame.width = 4;
        frame.height = 3;
        frame.metadata = {{"orientation_libraw", 5}};
        Session session(frame);
        Image image(4, 3);
        for (int i = 0; i < 12; ++i)
            image.pixels[i] = {float(i % 3) / 2, float((i + 1) % 3) / 2, float((i + 2) % 3) / 2};
        auto view = canvas.view();
        view.center_x = 1.5;
        view.center_y = 2;
        view.zoom = 1;
        auto preview = session.preview(image, {}, view);
        QCOMPARE(std::count(preview.alpha.begin(), preview.alpha.end(), 255), std::ptrdiff_t(12));
        auto srgb = to_srgb(preview.image, &preview.alpha);
        canvas.restoreView(view.center_x, view.center_y, 1, false);
        canvas.setFrame(srgb, view, 4, 3, 5);
        const QPointF probe(1.25, 2.75);
        const auto roundtrip = canvas.imageAt(canvas.widgetAt(probe));
        QVERIFY(std::abs(roundtrip.x() - probe.x()) < 1e-10 && std::abs(roundtrip.y() - probe.y()) < 1e-10);
        auto grab = canvas.sdrSnapshot().convertToFormat(QImage::Format_ARGB32);
        QCOMPARE(grab.size(), srgb.size());
        for (int y = 0; y < view.height; ++y)
            for (int x = 0; x < view.width; ++x)
                if (preview.alpha[std::size_t(y) * view.width + x] == 255)
                    QCOMPARE(grab.pixel(x, y), srgb.pixel(x, y));
    }
    void hdr_rendering() {
        if (QGuiApplication::platformName() != "windows")
            QSKIP("Native Windows HDR renderer test");
        QWidget native;
        native.setAttribute(Qt::WA_DontShowOnScreen);
        native.resize(320, 240);
        native.show();
        HdrRenderer renderer(std::uintptr_t(native.winId()));
        Image scene(8, 2);
        const std::array<Rgb, 8> values = {Rgb{0.25f, 0.25f, 0.25f},
                                           Rgb{1, 1, 1},
                                           Rgb{4, 4, 4},
                                           Rgb{-0.1f, -0.1f, -0.1f},
                                           Rgb{1, 0, 0},
                                           Rgb{0, 1, 0},
                                           Rgb{0, 0, 1},
                                           Rgb{2, 0.5f, 0.1f}};
        for (int i = 0; i < 16; ++i)
            scene.pixels[i] = values[i % 8];
        std::vector<unsigned char> alpha(16, 255);
        alpha[8] = 0;
        alpha[9] = 128;
        const auto linear = to_linear_surface(scene, &alpha);
        QImage overlay(8, 2, QImage::Format_RGBA8888);
        overlay.fill(Qt::transparent);
        overlay.setPixelColor(7, 1, QColor(180, 100, 30, 128));
        const auto decode = [](float x) {
            return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        };
        for (const float white : {80.0f, 200.0f}) {
            renderer.render(linear, overlay, QRectF(0, 0, 8, 2), white, false);
            const auto output = renderer.readback();
            QCOMPARE(output.size(), QSize(8, 2));
            for (int y = 0; y < 2; ++y) {
                const auto *row = reinterpret_cast<const float *>(output.constScanLine(y));
                for (int x = 0; x < 8; ++x) {
                    const auto rgb = rec2020_to_srgb(scene.pixels[y * 8 + x]);
                    const auto ui = overlay.pixelColor(x, y);
                    const float ua = ui.alpha() / 255.0f, a = alpha[y * 8 + x] / 255.0f;
                    const int bg[] = {0, 0, 0}, u[] = {ui.red(), ui.green(), ui.blue()};
                    for (int c = 0; c < 3; ++c) {
                        const float base = std::lerp(decode(bg[c] / 255.0f), rgb[c], a);
                        const float expected = std::lerp(base, decode(u[c] / 255.0f), ua) * white / 80;
                        QVERIFY2(std::abs(row[4 * x + c] - expected) <
                                     std::max(0.001f, std::abs(expected) * 0.001f),
                                 qPrintable(QString("FP16 mismatch at %1,%2 channel %3: %4 / %5")
                                                .arg(x)
                                                .arg(y)
                                                .arg(c)
                                                .arg(row[4 * x + c])
                                                .arg(expected)));
                    }
                    QCOMPARE(row[4 * x + 3], 1.0f);
                }
            }
        }
        // Resize and nearest-neighbour 200% must retain each distinct source pixel.
        QImage larger(16, 4, QImage::Format_RGBA8888);
        larger.fill(Qt::transparent);
        renderer.render(linear, larger, QRectF(0, 0, 16, 4), 80, false);
        const auto enlarged = renderer.readback();
        QCOMPARE(enlarged.size(), QSize(16, 4));
        const auto *row = reinterpret_cast<const float *>(enlarged.constScanLine(0));
        for (int x = 0; x < 16; ++x) {
            const auto expected = rec2020_to_srgb(values[x / 2]);
            for (int c = 0; c < 3; ++c)
                QVERIFY(std::abs(row[4 * x + c] - expected[c]) < 0.003f);
        }
        // The photo follows export white while overlays/background follow System SDR white.
        renderer.render(linear, overlay, QRectF(0, 0, 8, 2), 203, false, true, 140);
        const auto separate = renderer.readback();
        const auto *photo = reinterpret_cast<const float *>(separate.constScanLine(0)) + 4;
        QVERIFY(std::abs(photo[0] * 80 - 203) < .2f);
        const auto *background = reinterpret_cast<const float *>(separate.constScanLine(1));
        QVERIFY(std::abs(background[0]) < .001f);
        const auto *mixed = background + 7 * 4;
        const auto base = rec2020_to_srgb(values[7]);
        const auto ui = overlay.pixelColor(7, 1);
        const float expected =
            std::lerp(base[0] * 203 / 80, decode(ui.red() / 255.f) * 140 / 80, ui.alpha() / 255.f);
        QVERIFY(std::abs(mixed[0] - expected) < std::abs(expected) * .001f);
        QCOMPARE(renderer.frames(), std::uint64_t(4));
        for (bool hdr : {false, true}) {
            for (const QColor color : {QColor(Qt::white), QColor(191,191,191), QColor(128,128,128),
                                       QColor(64,64,64), QColor(Qt::black), QColor("#507386")}) {
                renderer.render(linear, overlay, QRectF(0, 0, 8, 2), 300, false, hdr, 140, 0, false, {}, color);
                const auto output = renderer.readback();
                const auto *row = reinterpret_cast<const float *>(output.constScanLine(1));
                const std::array levels{color.redF(),color.greenF(),color.blueF()};
                for (int c = 0; c < 3; ++c)
                    QVERIFY(std::abs(row[c] * 80 - decode(levels[c]) * (hdr ? 203.f : 140.f)) < .2f);
            }
        }
    }
    void hdr_viewport() {
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(501, 401);
        canvas.show();
        canvas.refreshDisplay();
        QTRY_VERIFY_WITH_TIMEOUT(canvas.displayChecked(), 10000);
        QVERIFY(canvas.hdrEnabled());
        if (!canvas.displayInfo().hdr) {
            QVERIFY(!canvas.hdrActive());
            QVERIFY(canvas.displayStatus().contains("SDR fallback"));
            QSKIP("HDR is not active on this monitor; SDR fallback verified");
        }
        QVERIFY2(canvas.hdrActive(), qPrintable(canvas.displayDetails()));
        auto view = canvas.view();
        view.center_x = view.width / 2.0;
        view.center_y = view.height / 2.0;
        view.zoom = 1;
        Image scene(view.width, view.height);
        std::fill(scene.pixels.begin(), scene.pixels.end(), Rgb{4, 4, 4});
        canvas.setFrame(to_srgb(scene), view, scene.width, scene.height, 0, to_linear_surface(scene));
        const auto output = canvas.hdrReadback();
        QCOMPARE(output.size(), QSize(view.width, view.height));
        const auto *center =
            reinterpret_cast<const float *>(output.constScanLine(view.height / 2)) + 4 * (view.width / 2);
#ifdef Q_OS_MACOS
        const float uiScale = 1.f;
        const float hdrScale = canvas.displayInfo().white_known ? canvas.photoWhiteNits() / canvas.displayInfo().white_nits : 1.f;
#else
        const float uiScale = canvas.displayInfo().white_nits / 80;
        const float hdrScale = uiScale;
#endif
        const float expected = 4 * hdrScale;
        QVERIFY(std::abs(center[0] - expected) < expected * 0.001f);
        canvas.setHdrEnabled(false);
        QVERIFY(!canvas.hdrActive());
        QVERIFY(canvas.gpuActive());
#ifndef Q_OS_MACOS
        QVERIFY(canvas.testAttribute(Qt::WA_PaintOnScreen));
#endif
        const auto clipped = canvas.hdrReadback();
        const auto *clippedCenter =
            reinterpret_cast<const float *>(clipped.constScanLine(view.height / 2)) + 4 * (view.width / 2);
        QVERIFY(std::abs(clippedCenter[0] - uiScale) < 0.001f);
        const auto sdr = canvas.sdrSnapshot();
        QCOMPARE(sdr.pixelColor(sdr.width() / 2, sdr.height() / 2), QColor(Qt::white));
        canvas.setHdrEnabled(true);
        QVERIFY2(canvas.hdrActive(), qPrintable(canvas.displayDetails()));
        QVERIFY(!canvas.hdrReadback().isNull());
        const auto creations = canvas.rendererCreations();
        qint64 worstToggle = 0;
        for (int i = 0; i < 16; ++i) {
            QElapsedTimer elapsed;
            elapsed.start();
            canvas.setHdrEnabled(i % 2 == 0);
            worstToggle = std::max(worstToggle, elapsed.elapsed());
            const float level = 2.0f + i / 8.0f;
            std::fill(scene.pixels.begin(), scene.pixels.end(), Rgb{level, level, level});
            canvas.setFrame(to_srgb(scene), view, scene.width, scene.height, 0, to_linear_surface(scene));
            QTest::qWait(20);
            const auto presented = canvas.hdrReadback();
            const auto *pixel = reinterpret_cast<const float *>(presented.constScanLine(view.height / 2)) +
                                4 * (view.width / 2);
            const float expectedLevel =
                (canvas.hdrActive() ? level * hdrScale : uiScale);
            QVERIFY(std::abs(pixel[0] - expectedLevel) < expectedLevel * 0.001f);
            QCOMPARE(canvas.rendererCreations(), creations);
        }
        QVERIFY2(worstToggle < 100, "Display mode switches must not wait for drivers or image processing");
        canvas.setHdrEnabled(true);
        canvas.resize(601, 451);
        const auto resized = canvas.hdrReadback();
        QCOMPARE(resized.size(), QSize(canvas.view().width, canvas.view().height));
        const auto point = canvas.imageAt(canvas.widgetAt({13.25, 15.75}));
        QCOMPARE(point, QPointF(13.25, 15.75));
    }
    void native_pinch_zoom() {
        QWidget host;
        host.resize(860, 360);
        Viewport photo(&host);
        photo.setGeometry(0, 0, 410, 360);
        CurveCanvas curves(&host);
        curves.setGeometry(425, 0, 430, 360);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        // Deliver through the window, as the platform plugin does. Child widgets
        // need their own local anchor even when the event carries window coordinates.
        const auto send = [&](QWidget &widget, QPointF anchor, Qt::NativeGestureType type, double delta) {
            const QPointF global = widget.mapToGlobal(anchor);
            const QPointF scene = host.mapFromGlobal(global);
            QNativeGestureEvent gesture(type, QPointingDevice::primaryPointingDevice(), 2,
                                        scene, scene, global, delta, {});
            QCoreApplication::sendEvent(host.windowHandle(), &gesture);
        };
        const QPointF anchor(121, 93);
        send(photo, anchor, Qt::ZoomNativeGesture, .25);
        QVERIFY(photo.isFit());
        photo.setFrame(QImage(410, 360, QImage::Format_RGB32), {410, 360, 2000, 1500, 1.}, 4000, 3000, 0);
        const auto point = photo.imageAt(anchor);
        send(photo, anchor, Qt::BeginNativeGesture, 0.);
        send(photo, anchor, Qt::ZoomNativeGesture, .5);
        QCOMPARE(photo.view().zoom, 1.5);
        QVERIFY(!photo.isFit());
        send(photo, anchor, Qt::RotateNativeGesture, 5.);
        QCOMPARE(photo.view().zoom, 1.5);
        send(photo, anchor, Qt::ZoomNativeGesture, -.2);
        send(photo, anchor, Qt::EndNativeGesture, 0.);
        QVERIFY(qFuzzyCompare(photo.view().zoom, 1.2));
        QVERIFY(QLineF(point, photo.imageAt(anchor)).length() < 1e-7);

        curves.setCurve({{0, 0}, {.25f, .375f}, {1, 1}}, 1.f, 0, CurveInterpolation::LocalSmooth);
        const QPointF knot = curves.pointPosition(1);
        QSignalSpy edits(&curves, &CurveCanvas::changed);
        send(curves, knot, Qt::ZoomNativeGesture, .5);
        QCOMPARE(curves.zoom(), 1.5);
        QVERIFY(QLineF(knot, curves.pointPosition(1)).length() < 1e-7);
        send(curves, knot, Qt::ZoomNativeGesture, -.5);
        QCOMPARE(curves.zoom(), 1.);
        QCOMPARE(edits.size(), 0);
    }
    void curve_pan_mode() {
        CurveDialog dialog;
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        auto *canvas = dialog.findChild<CurveCanvas *>("curveCanvas");
        auto *pan = dialog.findChild<QToolButton *>("curvePanMode");
        auto *zoom = dialog.findChild<QToolButton *>("curveZoomIn");
        auto *fit = dialog.findChild<QToolButton *>("curveFit");
        QVERIFY(canvas && pan && zoom && fit);
        const Curve original = {{0, 0}, {.5f, .5f}, {1, 1}};
        canvas->setCurve(original, 1.f, 0, CurveInterpolation::LocalSmooth);
        QVERIFY(!pan->isEnabled());
        zoom->click();
        QVERIFY(pan->isEnabled());
        pan->click();
        const auto knot = canvas->pointPosition(1);
        const auto start = knot.toPoint();
        const QPoint offset(30, -24);
        QSignalSpy edits(canvas, &CurveCanvas::changed);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, start + offset);
        QVERIFY(QLineF(canvas->pointPosition(1), knot + QPointF(offset)).length() < 0.001);
        QVERIFY(canvas->curve() == original);
        QCOMPARE(edits.size(), 0);
        fit->click();
        QVERIFY(!pan->isChecked() && !pan->isEnabled());
        QCOMPARE(canvas->zoom(), 1.);
    }
    void zoom_then_pan() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1600, 980);
        window.show();
        auto *canvas = window.viewport();
        QTRY_VERIFY_WITH_TIMEOUT(canvas->gpuActive(), 10000);
        const auto path = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW");
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy() && canvas->directGpuActive(), 90000);
        const QPoint start = canvas->rect().center();
        const auto mouse = [&](QEvent::Type type, QPoint at, Qt::MouseButton button, Qt::MouseButtons held) {
            QMouseEvent event(type, at, canvas->mapToGlobal(at), button, held, Qt::NoModifier);
            QCoreApplication::sendEvent(canvas, &event);
        };
        const auto wheel = [&](int delta, Qt::ScrollPhase phase, Qt::MouseButtons buttons = Qt::NoButton) {
            QWheelEvent event(start, canvas->mapToGlobal(start), {}, QPoint(0, delta), buttons,
                              Qt::NoModifier, phase, false);
            QCoreApplication::sendEvent(canvas, &event);
        };
        QSignalSpy developed(&window, &MainWindow::imageReady);
        std::vector<qint64> hoverTimes, firstFrames, nextFrames;
        for (int i = 0; i < 8; ++i) {
            canvas->setZoom(1.);
            QTest::qWait(65);
            wheel(i % 2 ? -120 : 120, Qt::NoScrollPhase);
            QCoreApplication::processEvents();
            QElapsedTimer timer;
            timer.start();
            mouse(QEvent::MouseMove, start, Qt::NoButton, Qt::NoButton);
            hoverTimes.push_back(timer.nsecsElapsed()/1000);
            for (int pass = 0; pass < 2; ++pass) {
                const auto anchor = canvas->imageAt(start);
                const auto dx = pass ? -26 : 26;
                const auto frames = canvas->hdrFrames();
                timer.restart();
                mouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
                mouse(QEvent::MouseMove, start + QPoint(dx, 0), Qt::NoButton, Qt::LeftButton);
                if (!window.testAttribute(Qt::WA_DontShowOnScreen)) {
                    while (canvas->hdrFrames() == frames && timer.elapsed() < 250)
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                    QVERIFY(canvas->hdrFrames() > frames);
                    (pass ? nextFrames : firstFrames).push_back(timer.nsecsElapsed()/1000);
                }
                QVERIFY(QLineF(canvas->widgetAt(anchor), start + QPoint(dx, 0)).length() < .01);
                mouse(QEvent::MouseButtonRelease, start + QPoint(dx, 0), Qt::LeftButton, Qt::NoButton);
                QCoreApplication::processEvents();
            }
        }
        qInfo() << "GPU zoom/pan, microseconds. Hover" << hoverTimes << "first frame" << firstFrames << "second" << nextFrames;
        QCOMPARE(developed.count(), 0);
        wheel(120, Qt::ScrollUpdate);
        const auto anchor = canvas->imageAt(start);
        mouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        mouse(QEvent::MouseMove, start + QPoint(4, 0), Qt::NoButton, Qt::LeftButton);
        const auto zoom = canvas->view().zoom;
        wheel(-120, Qt::ScrollMomentum, Qt::LeftButton);
        wheel(0, Qt::ScrollEnd, Qt::LeftButton);
        QCOMPARE(canvas->view().zoom, zoom);
        mouse(QEvent::MouseMove, start + QPoint(12, 0), Qt::NoButton, Qt::LeftButton);
        QVERIFY(QLineF(canvas->widgetAt(anchor), start + QPoint(12, 0)).length() < .01);
        mouse(QEvent::MouseButtonRelease, start + QPoint(15, 0), Qt::LeftButton, Qt::NoButton);
        QVERIFY(QLineF(canvas->widgetAt(anchor), start + QPoint(15, 0)).length() < .01);
#else
        QSKIP("Uses the Windows GPU presenter");
#endif
    }
    void idle_then_pan() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1800, 1100);
        window.show();
        auto *canvas = window.viewport();
        QTRY_VERIFY_WITH_TIMEOUT(canvas->gpuActive(), 10000);
        const auto path = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW");
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy() && canvas->directGpuActive(), 90000);
        auto edits = window.edits();
        edits.noise = NoiseReduction::high_quality(true);
        QSignalSpy grade(&window, &MainWindow::imageReady);
        window.changeEdits(edits, "High quality denoise");
        QTRY_VERIFY_WITH_TIMEOUT(grade.count() && !window.busy(), 30000);
        canvas->setZoom(.5);
        const QPoint start = canvas->rect().center();
        const bool visible = !window.testAttribute(Qt::WA_DontShowOnScreen);
        auto send = [&](QEvent::Type type, QPoint at, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent event(type, at, canvas->mapToGlobal(at), button, buttons, Qt::NoModifier);
            QCoreApplication::sendEvent(canvas, &event);
        };
        QSignalSpy developed(&window, &MainWindow::imageReady);
        QSignalSpy displayChanges(canvas, &Viewport::displayChanged);
        const auto creations = canvas->rendererCreations();
        auto *contrast = window.findChild<QDoubleSpinBox *>("contrast");
        QVERIFY(contrast);
        int editedFrames = 0;
        int deferredBursts = 0;
        for (const int pause : {1000, 5500, 950, 6500}) {
            if (pause == 950) {
                contrast->setValue(contrast->value() + 1);
                QTRY_VERIFY_WITH_TIMEOUT(developed.count() > 0 && !window.busy(), 15000);
                editedFrames = developed.count();
            }
            // Exercise both restarting a drag and leaving the button down during the pause.
            const bool held = pause == 6500;
            const auto button = held ? Qt::MiddleButton : Qt::LeftButton;
            if (held)
                send(QEvent::MouseButtonPress, start, button, button);
            QEventLoop idle;
            QTimer::singleShot(pause, &idle, &QEventLoop::quit);
            idle.exec();
            const auto anchor = canvas->imageAt(start);
            const auto before = canvas->hdrFrames();
            QElapsedTimer clock;
            clock.start();
            if (!held)
                send(QEvent::MouseButtonPress, start, button, button);
            // A batch of coalesced or back-to-back input must be able to present before
            // control returns to the outer event loop for lower-priority paint events.
            for (int x = 1; x <= 20; ++x)
                send(QEvent::MouseMove, start + QPoint(x, 3), Qt::NoButton, button);
            deferredBursts += canvas->hdrFrames() == before;
            const auto inputUs = clock.nsecsElapsed() / 1000;
            if (visible) {
                while (canvas->hdrFrames() == before && clock.elapsed() < 500)
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                QVERIFY(canvas->hdrFrames() > before);
                const auto submitUs = clock.nsecsElapsed() / 1000;
                qInfo() << "Idle ms" << pause << "dispatch / first present (us)" << inputUs << submitUs;
#ifdef Q_OS_WIN
                DwmFlush();
                qInfo() << "DWM flush (us)" << clock.nsecsElapsed() / 1000;
#endif
            }
            QVERIFY(QLineF(canvas->widgetAt(anchor), start + QPoint(20, 3)).length() < .01);
            const auto beforeRelease = canvas->hdrFrames();
            send(QEvent::MouseButtonRelease, start + QPoint(24, 3), button, {});
            QVERIFY(QLineF(canvas->widgetAt(anchor), start + QPoint(24, 3)).length() < .01);
            if (visible)
                QTRY_VERIFY_WITH_TIMEOUT(canvas->hdrFrames() > beforeRelease, 1000);
        }
        qInfo() << "Pan bursts waiting for the outer event loop" << deferredBursts
                << "display notifications" << displayChanges.count();
        if (visible)
            QCOMPARE(deferredBursts, 0);
        QCOMPARE(canvas->rendererCreations(), creations);
        QCOMPARE(developed.count(), editedFrames);
#else
        QSKIP("Uses the Windows GPU presenter");
#endif
    }
    void pan_surface_pixels() {
#ifdef Q_OS_WIN
        try {
            QWidget native;
            prepareTestWindow(native);
            native.show();
            HdrRenderer renderer(std::uintptr_t(native.winId()));
            GpuProcessor gpu;
            RawFrame raw;
            raw.width = 240;
            raw.height = 192;
            raw.metadata = {{"orientation_libraw", 0}};
            raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            auto photo = std::make_shared<Image>(raw.width, raw.height);
            for (int y = 0; y < raw.height; ++y)
                for (int x = 0; x < raw.width; ++x)
                    photo->pixels[size_t(y) * raw.width + x] = {.02f * x, .01f * y, .5f};
            const QSize output(117, 105);
            const auto result = gpu.process(photo, {}, raw, {117, 105, 120, 96, 1}, false, {}, true);
            QVERIFY(renderer.setGpuFrame(result.frame, 1000));
            QImage overlay(output + QSize(512, 512), QImage::Format_RGBA8888);
            overlay.fill(Qt::transparent);
            {
                QPainter p(&overlay);
                p.setPen(QColor(30, 200, 90, 180));
                p.drawLine(200, 250, 360, 370);
            }
            for (const auto hdr : {false, true}) {
                for (const double zoom : {.6935, 1.}) {
                    const QRectF base(-13.25, -41.75, raw.width * zoom, raw.height * zoom);
                    auto render = [&](QPoint move, bool cache) {
                        return renderer.render({}, overlay, base.translated(-move), 203, zoom < 1, hdr, 140,
                                               float(std::log2(1 / zoom)), true, output, Qt::darkGray,
                                               false, hdr ? 2.3f : 1.f, move + QPoint(256, 256), cache ? PanReuse::Exact : PanReuse::Off);
                    };
                    for (QPoint shift : {QPoint(0, 0), QPoint(9, -7), QPoint(223, 11)}) {
                        QVERIFY(render({}, true));
                        const auto previous = renderer.readback();
                        QVERIFY(render(shift, true));
                        const auto cached = renderer.readback();
                        if (shift == QPoint(9, -7)) {
                            const auto common = cached.rect().intersected(previous.rect().translated(-shift));
                            QCOMPARE(cached.copy(common), previous.copy(common.translated(shift)));
                        }
                        QVERIFY(render(shift, false));
                        const auto fresh = renderer.readback();
                        // A fresh shader invocation may round a channel to an adjacent FP16 value.
                        // The copied overlap itself was checked bit-for-bit above.
                        const auto halfIndex = [](float v) {
                            const int bits = std::bit_cast<quint16>(qfloat16(v));
                            return bits & 0x8000 ? -(bits & 0x7fff) : bits;
                        };
                        int maxSteps = 0;
                        for (int y = 0; y < output.height(); ++y) {
                            const auto *a = reinterpret_cast<const float *>(cached.constScanLine(y));
                            const auto *b = reinterpret_cast<const float *>(fresh.constScanLine(y));
                            for (int i = 0; i < 4 * output.width(); ++i) {
                                maxSteps = std::max(maxSteps, std::abs(halfIndex(a[i]) - halfIndex(b[i])));
                            }
                        }
                        QVERIFY2(maxSteps <= 1, qPrintable(QString("Fresh pan differs by %1 FP16 steps").arg(maxSteps)));
                    }
                }
            }
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
#else
        QSKIP("Uses the Windows GPU presenter");
#endif
    }
    void fullscreen_pan_cadence() {
#ifdef Q_OS_WIN
        const auto path = qEnvironmentVariable("RAWDEV_PAN_PROJECT");
        if (path.isEmpty() || !qEnvironmentVariableIsSet("RAWDEV_VISIBLE_TESTS"))
            QSKIP("Requires a project and visible Windows presentation");
        MainWindow window(false);
        const bool longSweep = qEnvironmentVariableIsSet("RAWDEV_PAN_FULLSCREEN");
        if (longSweep) window.showFullScreen();
        else window.showMaximized();
        auto *canvas = window.viewport();
        QTRY_VERIFY_WITH_TIMEOUT(canvas->gpuActive(), 10000);
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy() && canvas->directGpuActive(), 90000);
        QSignalSpy developed(&window, &MainWindow::imageReady);
        const auto saved = canvas->view();
        const QPoint start = canvas->rect().center();
        auto send = [&](QEvent::Type type, QPoint at, Qt::MouseButton button, Qt::MouseButtons held) {
            QMouseEvent event(type, at, canvas->mapToGlobal(at), button, held, Qt::NoModifier);
            QCoreApplication::sendEvent(canvas, &event);
        };
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        qInfo() << "Physical viewport" << saved.width << saved.height << "QPC Hz" << frequency.QuadPart;
        for (auto zoom : {0., .6935, 1., 1.}) {
            if (zoom == 0.)
                canvas->fit();
            else
                canvas->restoreView(saved.center_x, saved.center_y, zoom, false);
            QEventLoop idle;
            QTimer::singleShot(6000, &idle, &QEventLoop::quit);
            idle.exec();
            const auto anchor = canvas->imageAt(start);
            // Stay inside the photograph's allowed center range even at portrait Fit.
            const auto amplitude = std::min(longSweep ? 410. : 80.,
                .35 * canvas->imageSize().width * canvas->view().zoom / canvas->devicePixelRatioF());
            const auto first = canvas->hdrFrames();
            LARGE_INTEGER stamp;
            QueryPerformanceCounter(&stamp);
            QElapsedTimer drag;
            drag.start();
            send(QEvent::MouseButtonPress, start, Qt::MiddleButton, Qt::MiddleButton);
            QEventLoop movement;
            QTimer input;
            input.setTimerType(Qt::PreciseTimer);
            int moves = 0;
            std::array<std::vector<qint64>, 2> submitted, displayed;
            auto lastFrame = first;
            auto lastRefresh = canvas->displayedRefresh();
            bool discardFirstRefresh = true;
            QPoint last = start;
            QObject::connect(&input, &QTimer::timeout, &movement, [&] {
                const auto ms = drag.elapsed();
                last = start + QPoint(qRound(amplitude * std::sin(ms * .005)),
                                      qRound(40 * std::sin(ms * .008)));
                send(QEvent::MouseMove, last, Qt::NoButton, Qt::MiddleButton);
                ++moves;
                const int phase = ms < 300 ? 0 : 1;
                if (const auto frame = canvas->hdrFrames(); frame != lastFrame) {
                    submitted[phase].push_back(drag.nsecsElapsed() / 1000);
                    lastFrame = frame;
                }
                if (auto refresh = canvas->displayedRefresh(); refresh && refresh != lastRefresh) {
                    // The first counter can still describe the stationary image before the pause.
                    if (!discardFirstRefresh)
                        displayed[phase].push_back(*refresh);
                    discardFirstRefresh = false;
                    lastRefresh = refresh;
                }
                if (ms >= 1400)
                    movement.quit();
            });
            input.start(4);
            movement.exec();
            input.stop();
            send(QEvent::MouseButtonRelease, last, Qt::MiddleButton, {});
            qInfo() << "PAN" << zoom << canvas->overlaysVisible() << stamp.QuadPart << drag.elapsed()
                    << moves << (canvas->hdrFrames() - first);
            for (int phase = 0; phase < 2; ++phase) {
                const auto quantiles = [](const std::vector<qint64> &events) {
                    std::vector<qint64> gaps;
                    for (size_t i = 1; i < events.size(); ++i)
                        gaps.push_back(events[i] - events[i - 1]);
                    if (gaps.empty()) return std::vector<qint64>{};
                    std::sort(gaps.begin(), gaps.end());
                    return std::vector<qint64>{gaps[gaps.size()/2], gaps[(gaps.size()*95+99)/100-1], gaps.back()};
                };
                qInfo() << (phase ? "Steady" : "First 300 ms") << "submission gaps us, median/p95/max"
                        << quantiles(submitted[phase]) << "observed display gaps in refreshes" << quantiles(displayed[phase]);
            }
            QVERIFY(QLineF(canvas->widgetAt(anchor), last).length() < .01);
            QVERIFY(canvas->hdrFrames() > first);
            if (zoom == 1.)
                canvas->setOverlaysVisible(false);
        }
        QCOMPARE(developed.count(), 0);
#else
        QSKIP("Uses the Windows GPU presenter");
#endif
    }
    void direct_gpu_viewport() {
#ifdef Q_OS_WIN
        try {
            Viewport canvas;
            prepareTestWindow(canvas);
            canvas.resize(640, 480);
            canvas.show();
            QTRY_VERIFY_WITH_TIMEOUT(canvas.displayChecked() && canvas.gpuActive(), 10000);
            GpuProcessor processor;
            auto pixels = std::make_shared<Image>(512, 384);
            for (int y = 0; y < 384; ++y)
                for (int x = 0; x < 512; ++x)
                    pixels->pixels[y * 512 + x] =
                        Rgb{.25f + x / 1024.f, .3f + y / 768.f, .4f + .2f * ((x + y) % 3)};
            RawFrame raw;
            raw.width = 512;
            raw.height = 384;
            raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            raw.metadata = {{"orientation_libraw", 5}};
            Edits edits;
            auto result = processor.process(pixels, edits, raw, canvas.view(), true, {}, true);
            QVERIFY(result.linear.isNull());
            QVERIFY(result.frame && result.frame->native);
            canvas.setGpuFrame(result.frame);
            QTRY_VERIFY_WITH_TIMEOUT(!canvas.hdrReadback().isNull(), 5000);
            QVERIFY(canvas.directGpuActive());
            canvas.setZoom(1);
            canvas.centerOn(192, 256);
            const auto position = canvas.view();
            const auto first = canvas.sdrSnapshot();
            QVERIFY(!first.isNull());
            // No processing request is needed to reveal the rest of the image.
            canvas.setZoom(.5);
            const auto zoomed = canvas.sdrSnapshot();
            const auto samplePosition = canvas.widgetAt(QPointF(20, 20)) * canvas.devicePixelRatioF();
            const auto sample = zoomed.pixelColor(samplePosition.toPoint());
            QVERIFY(sample.red() > 40 && sample.green() > 40 && sample.blue() > 40);
            canvas.setZoom(1.25);
            canvas.centerOn(160, 220);
            const auto navigated = canvas.view();
            edits.grade.exposure = .5f;
            result = processor.process(pixels, edits, raw, position, false, {}, true);
            canvas.setGpuFrame(result.frame);
            QCOMPARE(canvas.view().zoom, navigated.zoom);
            QCOMPARE(canvas.view().center_x, navigated.center_x);
            QCOMPARE(canvas.view().center_y, navigated.center_y);
            canvas.resize(641, 481);
            for (int flip = 0; flip < 8; ++flip) {
                raw.metadata["orientation_libraw"] = flip;
                const auto next = processor.process(pixels, {}, raw, canvas.view(), false, {}, true);
                canvas.setGpuFrame(next.frame);
                const auto size = canvas.imageSize();
                canvas.centerOn(size.width / 2.0, size.height / 2.0);
                for (double zoom : {1., 2.}) {
                    canvas.setZoom(zoom);
                    const auto shown = canvas.hdrReadback();
                    for (int y = 0; y < shown.height(); y += 17)
                        for (int x = 0; x < shown.width(); x += 19) {
                            const auto pixel = sourceAtPixel(canvas, *pixels, flip, x, y);
                            if (!pixel)
                                continue;
                            auto expected = rec2020_to_srgb(*pixel);
                            const auto *actual =
                                reinterpret_cast<const float *>(shown.constScanLine(y)) + 4 * x;
                            for (int c = 0; c < 3; ++c) {
                                if (!canvas.hdrActive())
                                    expected[c] = std::clamp(expected[c], 0.f, 1.f);
                                expected[c] *= canvas.photoWhiteNits() / 80;
                                QVERIFY2(
                                    std::abs(actual[c] - expected[c]) <
                                        std::max(.001f, std::abs(expected[c]) * .001f),
                                    qPrintable(QString("Orientation %1 zoom %2 at %3,%4 channel %5: %6 vs %7")
                                                   .arg(flip)
                                                   .arg(zoom)
                                                   .arg(x)
                                                   .arg(y)
                                                   .arg(c)
                                                   .arg(actual[c])
                                                   .arg(expected[c])));
                            }
                        }
                }
            }
            QSignalSpy sampled(&canvas, &Viewport::gpuPixelSampled);
            canvas.requestPixelValue({3.5, 4.5});
            canvas.requestPixelValue({28.5, 42.5});
            QTRY_COMPARE_WITH_TIMEOUT(sampled.count(), 1, 2000);
            const auto reading = sampled.takeFirst();
            QCOMPARE(reading[0].toPoint(), QPoint(28, 42));
            const auto probe = reading[1].value<Rgb>();
            const auto sensor = display_to_sensor({28.5, 42.5}, pixels->width, pixels->height, 7);
            const auto expectedProbe = pixels->pixels[std::size_t(sensor.y) * pixels->width + int(sensor.x)];
            for (int c = 0; c < 3; ++c)
                QVERIFY(std::abs(probe[c] - expectedProbe[c]) < 1e-6f);
            raw.metadata["orientation_libraw"] = 5;
            if (canvas.hdrActive()) {
                auto uniform = std::make_shared<Image>(512, 384);
                std::fill(uniform->pixels.begin(), uniform->pixels.end(), Rgb{1, 1, 1});
                auto white = processor.process(uniform, {}, raw, canvas.view(), true, {}, true);
                canvas.setGpuFrame(white.frame);
                canvas.fit();
                canvas.setWhiteMode(Viewport::WhiteMode::Export);
                const auto exported =
                    processor.process(uniform, {}, raw, canvas.view(), false, {}, false, true);
                QCOMPARE(exported.linear.size(), QSize(384, 512));
                Image exportPixels(384, 512);
                for (int y = 0; y < exportPixels.height; ++y) {
                    const auto *row = reinterpret_cast<const float *>(exported.linear.constScanLine(y));
                    for (int x = 0; x < exportPixels.width; ++x)
                        exportPixels.pixels[std::size_t(y) * exportPixels.width + x] = {
                            row[4 * x], row[4 * x + 1], row[4 * x + 2]};
                }
                const auto folder = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/direct-gpu-validation";
                QVERIFY(QDir().mkpath(folder));
                QTemporaryDir directory(folder + "/white-XXXXXX");
                QVERIFY(directory.isValid());
                for (float nits : {140.f, 203.f, 219.f}) {
                    canvas.setExportWhite(nits);
                    const auto preview = canvas.hdrReadback();
                    const float shownNits = reinterpret_cast<const float *>(preview.constScanLine(
                                                preview.height() / 2))[preview.width() / 2 * 4] *
                                            80;
                    const auto path = directory.filePath("white.jxl");
                    write_modern_export(path, exportPixels, ExportKind::Jxl, {true, 100, nits});
                    const auto encoded = read_modern_export(path, ExportKind::Jxl, QSize(384, 512));
                    QVERIFY(encoded.hdr);
                    const double p = std::pow(encoded.rgb[(256 * 384 + 192) * 3], 1.0 / 78.84375);
                    const double exportNits =
                        10000 * std::pow(std::max(p - .8359375, 0.0) / (18.8515625 - 18.6875 * p),
                                         1.0 / .1593017578125);
                    QVERIFY(std::abs(exportNits - nits) < .05);
                    QVERIFY(std::abs(exportNits - shownNits) < .25);
                }
                canvas.setExportWhite(203);
                auto shown = canvas.hdrReadback();
                QTRY_VERIFY_WITH_TIMEOUT(!canvas.hdrReadback().isNull(), 5000);
                shown = canvas.hdrReadback();
                const auto *p = reinterpret_cast<const float *>(shown.constScanLine(shown.height() / 2)) +
                                shown.width() / 2 * 4;
                QVERIFY(std::abs(p[0] - 203.f / 80) < .003f);
                canvas.setWhiteMode(Viewport::WhiteMode::Custom);
                canvas.setCustomWhite(160);
                shown = canvas.hdrReadback();
                p = reinterpret_cast<const float *>(shown.constScanLine(shown.height() / 2)) +
                    shown.width() / 2 * 4;
                QVERIFY(std::abs(p[0] - 2.f) < .003f);
                canvas.setWhiteMode(Viewport::WhiteMode::System);
                QCOMPARE(canvas.photoWhiteNits(), canvas.displayInfo().white_nits);
            }
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
#endif
    }
    void overlay_rendering() {
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(640, 480);
        canvas.show();
        QImage backdrop(320, 240, QImage::Format_ARGB32);
        backdrop.fill(QColor(75, 80, 85));
        canvas.setFrame(backdrop, canvas.view(), 320, 240, 0);
        canvas.fit();
        const auto clean = canvas.sdrSnapshot();
        MaskShape a;
        a.id = 1;
        a.points = {{25, 30}, {100, 125}};
        MaskShape b;
        b.id = 2;
        b.kind = "ellipse";
        b.points = {{190, 80}, {275, 180}};
        canvas.setMasks({{1, a}, {1, b}}, 1, 1, true, true);
        QVERIFY(canvas.sdrSnapshot() != clean);
        canvas.setMasks({{1, a, true}, {1, b, false}}, 1, 1, true, true);
        const auto onlyA = canvas.sdrSnapshot();
        canvas.setMasks({{1, a}}, 1, 1, true, true);
        QVERIFY(canvas.sdrSnapshot() == onlyA);
        canvas.setMasks({{1, a, true}, {1, b, false}}, 1, 1, true, true);
        QSignalSpy maskSelection(&canvas, &Viewport::maskSelected),
            maskGeometry(&canvas, &Viewport::maskGeometryChanged);
        QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt({230, 130}).toPoint());
        QCOMPARE(maskSelection.count(), 0);
        QCOMPARE(maskGeometry.count(), 0);
        MaskShape rawShape;
        rawShape.id=4; rawShape.points={{110,25},{175,95}};
        canvas.setMasks({{0,rawShape}},0,4,true,false);
        QImage segmentation(320, 240, QImage::Format_ARGB32);
        segmentation.fill(qRgba(30, 180, 240, 70));
        canvas.setSegmentationOverlay(segmentation, {{{140, 60}, true}});
        const auto decorated = canvas.sdrSnapshot();
        QVERIFY(decorated != clean);
        canvas.setOverlaysVisible(false);
        QVERIFY(canvas.sdrSnapshot() == clean);
        QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt({140, 60}).toPoint());
        QCOMPARE(maskSelection.count(), 0);
        canvas.setOverlaysVisible(true);
        QVERIFY(canvas.sdrSnapshot() == decorated);
        canvas.setSegmentationOverlay({});
        canvas.setMasks({}, 0, 0, true, false);
        canvas.setMaskTool("polygon");
        QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt({30, 30}).toPoint());
        QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt({80, 40}).toPoint());
        QCOMPARE(canvas.draftMaskPoints(), 2);
        canvas.setOverlaysVisible(false);
        QVERIFY(canvas.sdrSnapshot() == clean);
        QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, canvas.widgetAt({90, 90}).toPoint());
        QCOMPARE(canvas.draftMaskPoints(), 2);
        canvas.setOverlaysVisible(true);
        QCOMPARE(canvas.draftMaskPoints(), 2);
        QTest::keyClick(&canvas, Qt::Key_Escape);
        canvas.setMaskTool({});
        try {
            auto pixels = std::make_shared<Image>(320, 240);
            std::fill(pixels->pixels.begin(), pixels->pixels.end(), Rgb{.3f, .4f, 2.f});
            RawFrame raw;
            raw.width = 320;
            raw.height = 240;
            raw.metadata = {{"orientation_libraw", 0}};
            raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            GpuProcessor gpu;
            const auto preview = gpu.process(pixels, {}, raw, canvas.view(), true, {}, true);
            canvas.setGpuFrame(preview.frame);
            canvas.fit();
            const auto hdrClean = canvas.sdrSnapshot();
            canvas.setMasks({{1, a}}, 1, 1, true, true);
            QVERIFY(canvas.sdrSnapshot() != hdrClean);
            canvas.setGridDivisions(false, 6);
            const auto origin = canvas.view();
            const auto checkPan = [&](double physicalShift) {
                canvas.restoreView(origin.center_x + physicalShift / origin.zoom, origin.center_y,
                                   origin.zoom, false);
                const auto moved = canvas.sdrSnapshot();
                canvas.setMasks({{1, a}}, 1, 1, true, true); // redraw at the new center
                QVERIFY(moved == canvas.sdrSnapshot());
            };
            checkPan(33);
            checkPan(70.5);
            checkPan(310);
            canvas.restoreView(origin.center_x, origin.center_y, origin.zoom, false);
            canvas.setGridDivisions(false, 0);
            canvas.setOverlaysVisible(false);
            QVERIFY(canvas.sdrSnapshot() == hdrClean);
        } catch (const std::exception &e) {
            QFAIL(e.what());
        }
    }
    void overlay_shortcuts() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        auto *action = window.findChild<QAction *>("showOverlays");
        QVERIFY(action);
        for (const bool modal : {false, true}) {
            QDialog child(&window);
            prepareTestWindow(child);
            child.setWindowModality(modal ? Qt::WindowModal : Qt::NonModal);
            QDoubleSpinBox input(&child);
            child.show();
            QApplication::setActiveWindow(&child);
            action->setChecked(false);
            QVERIFY(!window.viewport()->overlaysVisible());
            QTest::keyClick(&input, Qt::Key_H, Qt::ControlModifier);
            QTRY_VERIFY_WITH_TIMEOUT(window.viewport()->overlaysVisible(), 1000);
            QTest::keyClick(&input, Qt::Key_H, Qt::ControlModifier);
            QTRY_VERIFY_WITH_TIMEOUT(!window.viewport()->overlaysVisible(), 1000);
            child.close();
        }
    }
    void overlay_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("Photo fixture unavailable");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1440, 950);
        window.show();
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto edits = window.edits();
        MaskGroup group;
        MaskShape a;
        a.id = 1;
        a.points = {{1900, 1800}, {2400, 2300}};
        a.feather = 0;
        MaskShape b = a;
        b.id = 2;
        b.kind = "ellipse";
        b.points = {{2700, 2000}, {3400, 2700}};
        group.shapes = {a, b};
        group.grade.exposure = -1;
        edits.masks = {group};
        Region r;
        r.id = 1;
        r.x = 2000;
        r.y = 2000;
        r.width = 200;
        r.height = 200;
        r.algorithm = edits.algorithm;
        edits.regions = {r};
        r.id = 2;
        r.x = 2600;
        edits.regions.push_back(r);
        edits.local_enabled = true;
        window.changeEdits(edits, "Overlay fixtures");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        auto *action = window.findChild<QAction *>("showOverlays");
        auto *panel = window.findChild<MaskPanel *>();
        auto *tree = panel->findChild<QTreeWidget *>("maskTree");
        auto *mode = window.findChild<QComboBox *>("maskMode");
        QVERIFY(action && tree && mode);
        mode->setCurrentIndex(0);
        const auto frame = window.lastResult().gpu_frame;
        const auto expected = window.edits();
        const int undoIndex = window.undoStack()->index();
        QSignalSpy progress(window.findChild<Controller *>(), &Controller::progressChanged);
        action->setChecked(false);
        const auto clean = window.viewport()->sdrSnapshot();
        QTest::keyClick(window.viewport(), Qt::Key_H, Qt::ControlModifier);
        QVERIFY(action->isChecked());
        QVERIFY(window.viewport()->sdrSnapshot() != clean);
        tree->topLevelItem(0)->child(1)->setCheckState(1, Qt::Unchecked);
        QTest::qWait(30);
        const auto one = window.viewport()->sdrSnapshot();
        QVERIFY(one != clean);
        tree->topLevelItem(0)->setCheckState(1, Qt::Unchecked);
        QTest::qWait(30);
        QVERIFY(window.viewport()->sdrSnapshot() == clean);
        action->setChecked(false);
        action->setChecked(true);
        QVERIFY(window.viewport()->sdrSnapshot() == clean);
        tree->topLevelItem(0)->setCheckState(1, Qt::Checked);
        QTest::qWait(30);
        QVERIFY(window.viewport()->sdrSnapshot() == one);
        QCOMPARE(tree->topLevelItem(0)->child(1)->checkState(1), Qt::Unchecked);
        mode->setCurrentIndex(1);
        auto *regions = window.findChild<QListWidget *>("regions");
        regions->setCurrentRow(0);
        regions->item(0)->setCheckState(Qt::Unchecked);
        QCOMPARE(window.findChild<QCheckBox *>("regionOverlay")->isChecked(), false);
        QVERIFY(window.viewport()->sdrSnapshot() != clean);
        regions->item(1)->setCheckState(Qt::Unchecked);
        QVERIFY(window.viewport()->sdrSnapshot() == clean);
        window.findChild<QCheckBox *>("regionOverlay")->setChecked(true);
        QCOMPARE(regions->item(0)->checkState(), Qt::Checked);
        QTest::qWait(100);
        QVERIFY(!window.busy());
        QVERIFY(window.edits() == expected);
        QCOMPARE(window.undoStack()->index(), undoIndex);
        QCOMPARE(progress.count(), 0);
        QVERIFY(window.lastResult().gpu_frame == frame);
        action->setChecked(false);
        QDir().mkpath(root.filePath("output/overlay-validation"));
        const auto path = root.filePath("output/overlay-validation/visibility.rawproc.json");
        QVERIFY(window.saveProject(path));
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == expected);
        QVERIFY(!action->isChecked());
        QCOMPARE(tree->topLevelItem(0)->child(1)->checkState(1), Qt::Unchecked);
        QCOMPARE(regions->item(0)->checkState(), Qt::Checked);
        QCOMPARE(regions->item(1)->checkState(), Qt::Unchecked);
        mode->setCurrentIndex(0);
        action->setChecked(true);
        panel->select(1, 1);
        window.findChild<AdjustmentPanel *>()->showLocal();
        QTest::qWait(50);
        QVERIFY(sdrWindowSnapshot(window).save(root.filePath("output/overlay-validation/controls.png")));
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        window.changeEdits(expected, "Fresh-photo overlays");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(tree->topLevelItem(0)->child(1)->checkState(1), Qt::Checked);
        QCOMPARE(regions->item(1)->checkState(), Qt::Checked);
        action->setChecked(false);
        window.findChild<QAction *>("rectangleTool")->setChecked(true);
        QVERIFY(action->isChecked());
        window.findChild<QAction *>("rectangleTool")->setChecked(false);
    }
    void region_manipulation() {
        Viewport canvas;
        canvas.setAttribute(Qt::WA_DontShowOnScreen);
        canvas.resize(640, 560);
        canvas.show();
        QSignalSpy changed(&canvas, &Viewport::maskGeometryChanged);
        QSignalSpy selected(&canvas, &Viewport::maskSelected);
        QSignalSpy panned(&canvas, &Viewport::viewChanged);
        const auto drag = [&canvas](QPoint from, QPoint to, Qt::MouseButton button = Qt::LeftButton) {
            QTest::mousePress(&canvas, button, Qt::NoModifier, from);
            QTest::mouseMove(&canvas, to, 5);
            QTest::mouseRelease(&canvas, button, Qt::NoModifier, to);
        };
        for (int flip = 0; flip < 8; ++flip) {
            const auto size = oriented_size(400, 300, flip);
            auto view = canvas.view();
            view.center_x = size.width / 2.0;
            view.center_y = size.height / 2.0;
            view.zoom = canvas.devicePixelRatioF();
            QImage backdrop(view.width, view.height, QImage::Format_ARGB32);
            backdrop.fill(Qt::darkGray);
            canvas.restoreView(view.center_x, view.center_y, view.zoom, false);
            canvas.setFrame(backdrop, view, 400, 300, flip);
            MaskShape shape;
            shape.id = 1;
            shape.points = {{50, 80}, {150, 200}};
            canvas.setMasks({{0, shape}}, 0, 1, true, false);
            const auto movedBounds = [&] {
                const auto moved = qvariant_cast<MaskShape>(changed.last()[2]);
                auto a = sensor_to_display({moved.points.front().x, moved.points.front().y}, 400, 300, flip);
                auto b = sensor_to_display({moved.points.back().x, moved.points.back().y}, 400, 300, flip);
                return QRectF(QPointF(a.x, a.y), QPointF(b.x, b.y)).normalized();
            };
            const auto a = sensor_to_display({50, 80}, 400, 300, flip);
            const auto b = sensor_to_display({150, 200}, 400, 300, flip);
            const auto bounds = QRectF(QPointF(a.x, a.y), QPointF(b.x, b.y)).normalized();
            const auto center = canvas.widgetAt(bounds.center()).toPoint();
            changed.clear();
            drag(center, center + QPoint(20, 30));
            QCOMPARE(changed.count(), 1);
            QCOMPARE(changed.last()[0].toInt(), 0);
            QCOMPARE(changed.last()[1].toInt(), 1);
            QCOMPARE(movedBounds(), bounds.translated(20, 30));
            QVERIFY(!selected.isEmpty());

            changed.clear();
            const auto corner = canvas.widgetAt(bounds.bottomRight()).toPoint();
            drag(corner, corner + QPoint(25, 35));
            QCOMPARE(changed.count(), 1);
            QCOMPARE(movedBounds(), bounds.adjusted(0, 0, 25, 35));

            changed.clear();
            drag(center, QPoint(1, 1)); // QtTest treats the null point as the widget center.
            QCOMPARE(changed.count(), 1);
            QCOMPARE(movedBounds(), QRectF(QPointF(0, 0), bounds.size()));

            changed.clear();
            QTest::mousePress(&canvas, Qt::LeftButton, Qt::NoModifier, center);
            QTest::mouseMove(&canvas, center + QPoint(25, 25), 5);
            QTest::keyClick(&canvas, Qt::Key_Escape);
            QTest::mouseRelease(&canvas, Qt::LeftButton, Qt::NoModifier, center + QPoint(25, 25));
            QCOMPARE(changed.count(), 0);

            panned.clear();
            drag(center, center + QPoint(15, 15), Qt::MiddleButton);
            QVERIFY(!panned.isEmpty());
            QCOMPARE(changed.count(), 0);
        }
    }
    void ellipse_coverage_and_storage() {
        MaskShape s;
        s.kind = "ellipse";
        s.points = {{20, 70}, {180, 110}};
        s.feather = 0;
        QCOMPARE(mask_weight(s, 160, 90), 1.f);
        QCOMPARE(mask_weight(s, 100, 150), 0.f);
        auto legacy = nlohmann::json(s);
        legacy.erase("rotation");
        QCOMPARE(legacy.get<MaskShape>(), s);
        s.rotation = 90;
        QCOMPARE(mask_weight(s, 160, 90), 0.f);
        QCOMPARE(mask_weight(s, 100, 150), 1.f);
        s.rotation = 45;
        QCOMPARE(mask_weight(s, 145, 135), 1.f);
        QCOMPARE(mask_weight(s, 145, 45), 0.f);
        RawFrame frame;
        frame.width = 200;
        frame.height = 180;
        frame.metadata = {{"orientation_libraw", 0}};
        MaskCoverageCache cache(frame);
        MaskGroup group;
        s.feathering = {true, -1, 4, "smooth", true};
        group.shapes = {s};
        for (const float angle : {0.f, 90.f, -32.5f, 45.f, -180.f}) {
            auto &shape = group.shapes.front();
            shape.rotation = angle;
            const auto field = cache.coverage(group);
            const auto [l,t,r,b] = field->bounds;
            for (int y = 0; y < frame.height; ++y)
                for (int x = 0; x < frame.width; ++x) {
                    const float pixel = x >= l && x < r && y >= t && y < b
                        ? field->weights[(y-t)*(r-l)+x-l] : 0.f;
                    QCOMPARE(pixel, mask_weight(shape,x+.5f,y+.5f));
                }
        }
        group.shapes.front().rotation = -32.5f;
        Edits edits;
        edits.layers.emplace_back().adjustments.masks = {group};
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const nlohmann::json header = {{"format","rawprocessing-project"},{"version",11},{"pipeline_version",24}};
        for (bool raster : {false,true}) {
            if (raster) {
                MaskShape object;
                object.kind = "raster";
                object.points = {{0,0},{16,16}};
                object.raster = {16,16,std::make_shared<const std::vector<unsigned char>>(256,149)};
                edits.masks.emplace_back().shapes = {object};
            }
            for (const auto file : {"ellipse.rawproc", "ellipse.rawproc.json"}) {
                const auto path = temp.filePath(file);
                writeProjectFile(path,header,edits);
                const auto read = readProjectFile(path);
                QCOMPARE(read.document.at("pipeline_version"),27);
                QCOMPARE(edits_from_json(read.document.at("edits"), read.planes), edits);
            }
        }
        s.rotation = 181.f;
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, validate_mask(s,200,180));
        s.rotation = 15.f;
        s.kind = "rectangle";
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, validate_mask(s,200,180));
    }
    void gradient_points_and_within() {
        MaskShape s;
        s.id=2;
        s.kind="linear";
        s.points={{0,20},{100,20}};
        s.gradient_stops={{0,0},{.25f,1},{.5f,0},{.75f,.6f},{1,0}};
        s.within=1;
        MaskShape gate;
        gate.kind="rectangle";
        gate.points={{10,5},{60,70}};
        gate.opacity=.5f;
        gate.feather=0;
        MaskGroup g;
        g.shapes={gate,s};
        validate_masks({g},120,90);
        QCOMPARE(mask_group_weight(g,25,20,{}),.5f);
        QCOMPARE(mask_group_weight(g,50,20,{}),0.f);
        QCOMPARE(mask_group_weight(g,75,20,{}),0.f);
        QCOMPARE(mask_weight(s,75,20),.6f);
        std::reverse(g.shapes.begin(),g.shapes.end());
        QCOMPARE(mask_group_weight(g,25,20,{}),.5f);
        g.shapes[1].enabled=false;
        QCOMPARE(mask_group_weight(g,25,20,{}),0.f);
        g.shapes[1].enabled=true;
        auto invalid=g;
        invalid.shapes[1].within=2;
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,validate_masks({invalid},120,90));
        invalid=g;
        invalid.shapes[0].within=4;
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,validate_masks({invalid},120,90));
        invalid=g;
        invalid.shapes[0].gradient_stops[1].x=.5f;
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,validate_masks({invalid},120,90));
        Edits e;
        e.masks={g};
        e.highlights=HighlightMode::WhiteCeiling;
        QTemporaryDir dir;
        const auto header=nlohmann::json{{"format","rawprocessing-project"},{"version",11},{"pipeline_version",24}};
        for(auto name:{"gradient.rawproc","gradient.rawproc.json"}) {
            const auto file=dir.filePath(name);
            writeProjectFile(file,header,e);
            const auto project=readProjectFile(file);
            QCOMPARE(project.document.at("pipeline_version"),29);
            QCOMPARE(edits_from_json(project.document.at("edits"),project.planes),e);
        }
        MaskPanel panel;
        panel.setEdits(e,true,{});
        panel.select(1,2);
        auto *within=panel.findChild<QComboBox *>("maskWithin");
        QCOMPARE(within->currentData().toInt(),1);
        panel.select(1,1);
        QVERIFY(!panel.findChild<QPushButton *>("deleteMask")->isEnabled());
        panel.select(1,2);
        GradientEditor graph(s,&panel);
        graph.resize(420,240);
        graph.setAttribute(Qt::WA_DontShowOnScreen);
        graph.show();
        QTest::mouseClick(&graph,Qt::LeftButton,{},QPoint(185,102));
        QCOMPARE(graph.shape().gradient_stops.size(),6u);
        graph.setPoint(.4,.84);
        QCOMPARE(graph.shape().gradient_stops[2].y,.84f);
        graph.removePoint();
        QCOMPARE(graph.shape().gradient_stops,s.gradient_stops);
        for (int i=0;i<=1000;++i) {
            const auto value=gradient_strength(s,float(i)/1000);
            QVERIFY(value>=0 && value<=1);
        }
    }
    void gradient_strength_preview() {
        MaskShape s;
        s.kind = "linear";
        s.points = {{100, 150}, {300, 150}};
        QCOMPARE(mask_weight(s, 150, 150), .15625f);
        auto legacy = nlohmann::json(s);
        legacy.erase("gradient_midpoint");
        legacy.erase("gradient_linear");
        QCOMPARE(legacy.get<MaskShape>(), s);
        s.gradient_linear = true;
        QCOMPARE(mask_weight(s, 150, 150), .25f);
        s.gradient_midpoint = .25f;
        QCOMPARE(mask_weight(s, 150, 150), .5f);
        s.opacity = .8f;
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(640, 540);
        canvas.show();
        auto view = canvas.view();
        view.center_x = 200;
        view.center_y = 150;
        view.zoom = canvas.devicePixelRatioF();
        QImage backdrop(view.width, view.height, QImage::Format_ARGB32);
        backdrop.fill(Qt::darkGray);
        canvas.restoreView(200, 150, view.zoom, false);
        canvas.setFrame(backdrop, view, 400, 300, 0);
        const auto wp = [&](double x, double y) { return canvas.widgetAt({x, y}).toPoint(); };
        canvas.setMasks({{1,s}}, 1, 1, true, true, {.5f, false, false, true});
        const auto at = [&](double x) { return canvas.maskStrengthAt(wp(x, 88)).value_or(-1.f); };
        QCOMPARE(at(50), 0.f);
        QCOMPARE(at(150), .2f);
        QCOMPARE(at(350), .4f);
        const auto shot = canvas.sdrSnapshot();
        const auto pixel = [&](double x) {
            return shot.pixelColor(wp(x, 88) * canvas.devicePixelRatioF());
        };
        if (qEnvironmentVariableIsSet("RAWDEV_GRADIENT_SHOT")) {
            QVERIFY(shot.save(qEnvironmentVariable("RAWDEV_GRADIENT_SHOT")));
            qInfo() << shot.size() << shot.devicePixelRatio() << pixel(50) << pixel(350);
        }
        QVERIFY(pixel(50).red() < 2);
        QVERIFY(std::abs(pixel(350).green() - 102) <= 2);
        QSignalSpy changed(&canvas, &Viewport::maskGeometryChanged);
        auto drag = [&](QPoint from, QPoint to, Qt::KeyboardModifiers mods = {}) {
            QTest::mousePress(&canvas, Qt::LeftButton, mods, from);
            QTest::mouseMove(&canvas, to, 5);
            QTest::mouseRelease(&canvas, Qt::LeftButton, mods, to);
        };
        drag(wp(150,150), wp(250,150));
        QCOMPARE(changed.count(), 1);
        auto moved = qvariant_cast<MaskShape>(changed.last()[2]);
        QCOMPARE(moved.gradient_midpoint, .75f);
        QVERIFY(moved.points == s.points);
        canvas.setMasks({{1,moved}}, 1, 1, true, true);
        drag(wp(300,150), wp(300,164), Qt::ShiftModifier);
        QVERIFY(changed.count() == 2);
        QCOMPARE(qvariant_cast<MaskShape>(changed.last()[2]).points[1].y, 150.f);
        canvas.setOverlaysVisible(false);
        QCOMPARE(at(250), -1.f);
        canvas.setOverlaysVisible(true);
        MaskShape brush;
        brush.id = 2;
        brush.kind = "brush";
        brush.points = {{350,88}};
        brush.opacity = .5f;
        brush.operation = "subtract";
        canvas.setMasks({{1,s},{1,brush}}, 1, 0, true, true, {.5f});
        QCOMPARE(at(350), .2f);
        canvas.setMasks({{1,s},{1,brush,false}}, 1, 0, true, true, {.5f});
        QCOMPARE(at(350), .4f);
        canvas.setMasks({{1,s,false}}, 1, 1, true, true);
        QCOMPARE(at(150), -1.f);
        MaskShape object;
        object.kind = "raster";
        object.points = {{0,0},{400,300}};
        object.raster = {2,2,std::make_shared<const std::vector<unsigned char>>(4,128)};
        canvas.setMasks({{1,object}}, 1, 1, true, true, {.5f});
        QVERIFY(std::abs(at(150) - 64.f/255) < .0001f);
        Edits e;
        auto &group = e.layers.emplace_back().adjustments.masks.emplace_back();
        group.shapes = {moved};
        e.masks.emplace_back().shapes = {object};
        QTemporaryDir dir;
        const auto header = nlohmann::json{{"format","rawprocessing-project"},{"version",11},{"pipeline_version",24}};
        for (auto name : {"gradient.rawproc", "gradient.rawproc.json"}) {
            const auto file = dir.filePath(name);
            writeProjectFile(file, header, e);
            const auto project = readProjectFile(file);
            QCOMPARE(project.document.at("pipeline_version"), 28);
            QCOMPARE(edits_from_json(project.document.at("edits"),project.planes), e);
        }
        s.gradient_midpoint = 0;
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, validate_mask(s,400,300));
        MaskPanel panel;
        Edits plain;
        plain.masks.emplace_back().shapes = {moved};
        panel.setEdits(plain, true, {});
        panel.select(1, 1);
        QVERIFY(!panel.fill());
        panel.togglePreview();
        QVERIFY(panel.fill());
        QCOMPARE(panel.findChild<QDoubleSpinBox *>("gradientMidpoint")->value(), 75.);
        QCOMPARE(panel.findChild<QDoubleSpinBox *>("shapeStrength")->value(), 80.);
        QCOMPARE(panel.findChild<QComboBox *>("gradientCurve")->currentIndex(), 1);
        QSignalSpy edited(&panel, &MaskPanel::edited);
        panel.findChild<QDoubleSpinBox *>("gradientMidpoint")->setValue(37.);
        QCOMPARE(edited.count(), 1);
        QCOMPARE(qvariant_cast<Edits>(edited.last()[0]).masks.front().shapes.front().gradient_midpoint, .37f);
    }
    void ellipse_interaction() {
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(640, 560);
        canvas.show();
        auto view = canvas.view();
        view.center_x = 200;
        view.center_y = 150;
        view.zoom = canvas.devicePixelRatioF();
        QImage backdrop(view.width, view.height, QImage::Format_ARGB32);
        backdrop.fill(Qt::darkGray);
        canvas.restoreView(200,150,view.zoom,false);
        canvas.setFrame(backdrop,view,400,300,0);
        auto wp = [&](double x, double y) { return canvas.widgetAt({x,y}).toPoint(); };
        MaskShape shape;
        shape.kind = "ellipse";
        shape.points = {{120,110},{280,190}};
        QSignalSpy changed(&canvas, &Viewport::maskGeometryChanged);
        auto drag = [&](QPoint from, QPoint to, Qt::KeyboardModifiers modifiers = {}) {
            QTest::mousePress(&canvas, Qt::LeftButton, modifiers, from);
            QTest::mouseMove(&canvas, to, 5);
            QTest::mouseRelease(&canvas, Qt::LeftButton, modifiers, to);
        };
        canvas.setMasks({{1,shape}},1,1,true,true);
        drag(wp(200,82),wp(268,150));
        QCOMPARE(changed.count(),1);
        auto turned = qvariant_cast<MaskShape>(changed.last()[2]);
        QCOMPARE(turned.rotation,90.f);
        QCOMPARE(turned.points,shape.points);
        canvas.setMasks({{1,turned}},1,1,true,true);
        drag(wp(240,70),wp(260,60));
        QCOMPARE(changed.count(),2);
        const auto resized = qvariant_cast<MaskShape>(changed.last()[2]);
        QCOMPARE(resized.rotation,90.f);
        QCOMPARE(resized.points[0],(MaskPoint{125,95}));
        QCOMPARE(resized.points[1],(MaskPoint{295,195}));
        drag(wp(200,150),wp(214,156));
        QCOMPARE(changed.count(),3);
        const auto moved = qvariant_cast<MaskShape>(changed.last()[2]);
        QCOMPARE(moved.rotation,90.f);
        QCOMPARE(moved.points[0],(MaskPoint{134,116}));
        canvas.setMasks({{1,shape}},1,1,true,true);
        drag(wp(200,82),wp(231,90),Qt::ShiftModifier);
        QCOMPARE(changed.count(),4);
        const auto snapped = qvariant_cast<MaskShape>(changed.last()[2]);
        QCOMPARE(snapped.rotation,30.f);
        canvas.setMasks({{1,snapped}},1,1,true,true);
        if (qEnvironmentVariableIsSet("RAWDEV_ELLIPSE_SHOT"))
            QVERIFY(canvas.sdrSnapshot().save(qEnvironmentVariable("RAWDEV_ELLIPSE_SHOT")));
        QTest::mousePress(&canvas,Qt::LeftButton,Qt::NoModifier,wp(234,91));
        QTest::mouseMove(&canvas,wp(268,150));
        QTest::keyClick(&canvas,Qt::Key_Escape);
        QTest::mouseRelease(&canvas,Qt::LeftButton,Qt::NoModifier,wp(268,150));
        QCOMPARE(changed.count(),4);
    }
    void agent_workflow() {
        const auto binary=qEnvironmentVariable("RAWDEV_MCP_TEST_EXE");
        if (binary.isEmpty() || !QFileInfo::exists(workflowPhoto()))
            QSKIP("Set RAWDEV_MCP_TEST_EXE and RAWDEV_TEST_WORKFLOW_RAW for an isolated MCP test");
        using J=nlohmann::json;
        const auto old=qgetenv("RAWDEV_AGENT_NAMESPACE");
        const auto restore=qScopeGuard([&]{
            if (old.isNull()) qunsetenv("RAWDEV_AGENT_NAMESPACE"); else qputenv("RAWDEV_AGENT_NAMESPACE",old);
        });
        qputenv("RAWDEV_AGENT_NAMESPACE",QByteArray::number(QCoreApplication::applicationPid()));
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1200,800);
        window.show();
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),60000);
        auto *allow=window.findChild<QAction *>("agentAccess");
        auto *stop=window.findChild<QAction *>("stopAgent");
        QVERIFY(allow && stop && allow->isEnabled() && !allow->isChecked());
        QProcess agent;
        agent.start(binary,{"--mcp"});
        QVERIFY(agent.waitForStarted(10000));
        int id=0;
        auto invoke=[&](std::string method,J params,J &response) {
            J message={{"jsonrpc","2.0"},{"id",++id},{"method",method},{"params",params}};
            agent.write(QByteArray::fromStdString(message.dump())+'\n');
            QTRY_VERIFY_WITH_TIMEOUT(agent.canReadLine() || agent.state()==QProcess::NotRunning,40000);
            QVERIFY2(agent.canReadLine(),agent.readAllStandardError().constData());
            const auto reply=J::parse(agent.readLine().toStdString());
            QCOMPARE(reply.at("id"),id);
            QVERIFY2(reply.contains("result"),reply.dump().c_str());
            response=reply.at("result");
        };
        J reply;
        invoke("initialize",{{"protocolVersion","2025-06-18"}},reply);
        QCOMPARE(reply.at("protocolVersion"),"2025-06-18");
        agent.write("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n");
        invoke("tools/list",J::object(),reply);
        QVERIFY(reply.at("tools").size()>=9);
        J result;
        auto call=[&](std::string name,J args,bool error=false) {
            invoke("tools/call",{{"name",name},{"arguments",args}},reply);
            const auto body=reply.at("content").at(0).at("text").get<std::string>();
            QVERIFY2(reply.value("isError",false)==error,body.c_str());
            if (!error) result=J::parse(body);
        };
        call("photo_state",J::object(),true);
        allow->trigger();
        QVERIFY(stop->isVisible());
        call("photo_state",J::object());
        const auto token=result.at("photo");
        QVERIFY(!result.contains("path"));
        const auto initial=window.edits();
        auto request=J{{"photo",token},{"revision",result.at("revision")}};
        auto read=J{{"photo",token}};
        call("read_controls",read);
        QVERIFY(result.at("controls").contains("grade"));
        call("preview",read);
        auto png=QByteArray::fromBase64(QByteArray::fromStdString(reply["content"][1]["data"].get<std::string>()));
        QVERIFY(!QImage::fromData(png,"PNG").isNull());
        call("sample_pixel",{{"photo",token},{"x",100},{"y",100}});
        QCOMPARE(result["linear_rec2020"].size(),3u);
        auto edit=request;
        edit["changes"]={{"grade",{{"exposure",99}}}};
        call("adjust",edit,true);
        edit["changes"]={{"unexpected",0}};
        call("adjust",edit,true);
        call("open_file",read,true);
        QCOMPARE(window.edits(),initial);
        edit["changes"]={{"grade",{{"exposure",.35}}},{"highlights","white"}};
        call("adjust",edit);
        QCOMPARE(window.edits().grade.exposure,.35f);
        QCOMPARE(window.edits().highlights,HighlightMode::WhiteCeiling);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        call("adjust",edit,true);
        request["revision"]=result.at("revision");
        call("undo_edit",request);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        QCOMPARE(window.edits(),initial);
        request["revision"]=result.at("revision");
        auto layer=request;
        layer["name"]="Agent example";
        call("add_layer",layer);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        request["revision"]=result.at("revision");
        auto gradient=request;
        gradient["layer"]=result.at("layer");
        gradient["start"]={50,50};
        gradient["end"]={500,300};
        gradient["stops"]={{0,0},{.4,1},{1,.2}};
        call("gradient",gradient);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        QCOMPARE(window.edits().layers.back().adjustments.masks.front().shapes.front().gradient_stops.size(),3u);
        request["revision"]=result.at("revision");
        auto pixel=request;
        pixel["x"]=55; pixel["y"]=68; pixel["rgb"]={1.5,.8,.1};
        call("set_pixel",pixel);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        call("sample_pixel",{{"photo",token},{"x",55},{"y",68}});
        QVERIFY(std::abs(result.at("linear_rec2020")[0].get<float>()-1.5f)<.001f);
        call("set_view",{{"photo",token},{"x",55},{"y",68},{"zoom",2.}});
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        auto manual=window.edits();
        manual.grade.exposure=.15;
        window.changeEdits(manual,"Manual");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        call("photo_state",J::object());
        QVERIFY(!result.at("can_undo_agent").get<bool>());
        stop->trigger();
        call("photo_state",J::object(),true);
        allow->trigger();
        call("preview",read,true);
        QTemporaryDir tmp;
        QVERIFY(window.saveProject(tmp.filePath("check.rawproc")));
        QVERIFY(window.openPath(tmp.filePath("check.rawproc")));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),60000);
        QVERIFY(!allow->isChecked());
        call("photo_state",J::object(),true);
        agent.closeWriteChannel();
        QVERIFY(agent.waitForFinished(10000));
        QCOMPARE(agent.exitCode(),0);
    }
    void gradient_editor_workflow() {
        if (!QFileInfo::exists(workflowPhoto()))
            QSKIP("Requires a local RAW");
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1350,870);
        window.show();
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        auto *panel = window.findChild<MaskPanel *>("maskPanel");
        auto *action = window.findChild<QAction *>("toggleMaskStrength");
        auto *inspector = window.findChild<AdjustmentPanel *>();
        QVERIFY(panel && action && inspector);
        inspector->showLocal();
        auto *canvas = window.viewport();
        const auto size = canvas->imageSize();
        MaskShape shape;
        shape.kind = "linear";
        shape.points = {{size.width * .24f, size.height * .68f}, {size.width * .66f, size.height * .21f}};
        panel->addShape(shape);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        panel->findChild<QTabWidget *>("maskProperties")->setCurrentIndex(1);
        auto *mid = panel->findChild<QDoubleSpinBox *>("gradientMidpoint");
        auto *strength = panel->findChild<QDoubleSpinBox *>("shapeStrength");
        QVERIFY(mid && strength && mid->isVisible() && strength->isVisible());
        mid->setValue(36);
        strength->setValue(80);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto saved = window.edits();
        QCOMPARE(saved.masks.front().shapes.front().gradient_midpoint, .36f);
        QCOMPARE(saved.masks.front().shapes.front().opacity, .8f);
        const int undo = window.undoStack()->index();
        QVERIFY(action->isEnabled());
        action->trigger();
        QVERIFY(panel->fill());
        QVERIFY(action->isChecked());
        const auto a = shape.points.front(), b = shape.points.back();
        const auto point = canvas->widgetAt({std::lerp(a.x,b.x,.36f),std::lerp(a.y,b.y,.36f)});
        auto amount = canvas->maskStrengthAt(point);
        QVERIFY(amount && std::abs(*amount - .4f) < .0001f);
        QMouseEvent move(QEvent::MouseMove, point, canvas->mapToGlobal(point), Qt::NoButton,
                         Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &move);
        QCoreApplication::processEvents();
        QCOMPARE(panel->findChild<QLabel *>("maskStrengthReadout")->text(), QString("40%"));
        if (qEnvironmentVariableIsSet("RAWDEV_GRADIENT_EDITOR_SHOT"))
            QVERIFY(sdrWindowSnapshot(window).scaledToWidth(1350,Qt::SmoothTransformation)
                    .save(qEnvironmentVariable("RAWDEV_GRADIENT_EDITOR_SHOT")));
        panel->findChild<QComboBox *>("maskPreviewStyle")->setCurrentIndex(1);
        QCOMPARE(window.undoStack()->index(), undo);
        QCOMPARE(window.edits(), saved);
        action->trigger();
        QVERIFY(!canvas->maskStrengthAt(point));
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits().masks.front().shapes.front().opacity, 1.f);
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        for (const auto file : {"gradient.rawproc", "gradient.rawproc.json"}) {
            const auto path = tmp.filePath(file);
            QVERIFY(window.saveProject(path));
            QVERIFY(window.openPath(path));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
            QCOMPARE(window.edits(), saved);
        }
        inspector->showLocal();
        panel->select(1,1);
        panel->findChild<QTabWidget *>("maskProperties")->setCurrentIndex(1);
        auto *points = panel->findChild<QPushButton *>("gradientPoints");
        QVERIFY(points && points->isVisible());
        const auto afterSimple = window.edits();
        QTimer::singleShot(0,panel,[&] {
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dlg) return;
            auto *plot = dlg->findChild<GradientEditor *>("gradientPlot");
            if (!plot) { dlg->reject(); return; }
            const int ww=plot->width()-59, hh=plot->height()-44;
            QTest::mouseClick(plot,Qt::LeftButton,{},QPoint(44+ww*.2,13+hh*.1));
            QTest::mouseClick(plot,Qt::LeftButton,{},QPoint(44+ww*.57,13+hh*.93));
            QTest::mouseClick(plot,Qt::LeftButton,{},QPoint(44+ww*.82,13+hh*.25));
            QCoreApplication::processEvents();
            if (qEnvironmentVariableIsSet("RAWDEV_CURVE_SHOT"))
                dlg->grab().save(qEnvironmentVariable("RAWDEV_CURVE_SHOT"));
            dlg->accept();
        });
        points->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits().masks.front().shapes.front().gradient_stops.size(),6u);
        const auto custom=window.edits();
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits(),afterSimple);
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits(),custom);
        MaskShape boundary;
        boundary.kind="ellipse";
        boundary.points={{size.width*.1f,size.height*.2f},{size.width*.8f,size.height*.9f}};
        panel->addShape(boundary);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        panel->select(1,1);
        auto *within=panel->findChild<QComboBox *>("maskWithin");
        QVERIFY(within && within->isVisible());
        within->setCurrentIndex(within->findData(2));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits().masks.front().shapes.front().within,2);
        const auto linked=window.edits();
        const auto linkedPath=tmp.filePath("linked.rawproc");
        QVERIFY(window.saveProject(linkedPath));
        QVERIFY(window.openPath(linkedPath));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),60000);
        QCOMPARE(window.edits(),linked);
        inspector->showLocal();
        panel->select(1,1);
        panel->findChild<QTabWidget *>("maskProperties")->setCurrentIndex(1);
        panel->findChild<QComboBox *>("maskPreviewStyle")->setCurrentIndex(0);
        if (!panel->fill()) panel->togglePreview();
        QCoreApplication::processEvents();
        if(qEnvironmentVariableIsSet("RAWDEV_LINKED_SHOT"))
            QVERIFY(sdrWindowSnapshot(window).scaledToWidth(1350,Qt::SmoothTransformation)
                    .save(qEnvironmentVariable("RAWDEV_LINKED_SHOT")));
    }
    void ellipse_editor() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1350,870);
        window.show();
        auto *panel = window.findChild<MaskPanel *>("maskPanel");
        auto *angle = window.findChild<QDoubleSpinBox *>("maskRotation");
        QVERIFY(panel && angle);
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        MaskShape shape;
        shape.kind = "ellipse";
        shape.points = {{800,600},{2300,980}};
        panel->addShape(shape);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QVERIFY(!angle->isHidden());
        const auto base = window.edits();
        shape.rotation = 39.5f;
        panel->geometry(panel->group(),panel->shape(),shape);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits().masks.front().shapes.front().rotation,39.5f);
        QCOMPARE(angle->value(),39.5);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits(),base);
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(angle->value(),39.5);
        angle->selectAll();
        QTest::keyClicks(angle,"-21.7");
        QTest::keyClick(angle,Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits().masks.front().shapes.front().rotation,-21.7f);
        const auto saved = window.edits();
        for (const auto file : {"ellipse.rawproc", "ellipse.rawproc.json"}) {
            const auto path = temp.filePath(file);
            QVERIFY(window.saveProject(path));
            QVERIFY(window.openPath(path));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),60000);
            QCOMPARE(window.edits(),saved);
        }
    }
    void mask_drawing() {
        Viewport canvas;
        prepareTestWindow(canvas);
        canvas.resize(640, 560);
        canvas.show();
        QSignalSpy created(&canvas, &Viewport::maskCreated), changed(&canvas, &Viewport::maskGeometryChanged);
        QAction undo(&canvas);
        undo.setShortcut(QKeySequence::Undo);
        canvas.addAction(&undo);
        int globalUndo = 0;
        connect(&undo, &QAction::triggered, &canvas, [&] { ++globalUndo; });
        for (int flip = 0; flip < 8; ++flip) {
            const auto size = oriented_size(400, 300, flip);
            auto view = canvas.view();
            view.center_x = size.width * .5;
            view.center_y = size.height * .5;
            view.zoom = canvas.devicePixelRatioF();
            QImage backdrop(view.width, view.height, QImage::Format_ARGB32);
            backdrop.fill(Qt::darkGray);
            canvas.restoreView(view.center_x, view.center_y, view.zoom, false);
            canvas.setFrame(backdrop, view, 400, 300, flip);
            canvas.setMasks({}, 1, 0, true, false);
            canvas.setMaskTool("polygon");
            auto wp = [&](float x, float y) {
                const auto p = sensor_to_display({x, y}, 400, 300, flip);
                return canvas.widgetAt({p.x, p.y}).toPoint();
            };
            for (auto p : {wp(50, 50), wp(200, 50), wp(200, 200)})
                QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, p);
            QCOMPARE(canvas.draftMaskPoints(), 3);
            QKeyEvent protect(QEvent::ShortcutOverride, Qt::Key_Z, Qt::ControlModifier);
            protect.setAccepted(false);
            QCoreApplication::sendEvent(&canvas, &protect);
            QVERIFY(protect.isAccepted());
            QTest::keyClick(&canvas, Qt::Key_Z, Qt::ControlModifier);
            QCOMPARE(canvas.draftMaskPoints(), 2);
            QCOMPARE(globalUndo, 0);
            QTest::keySequence(&canvas, QKeySequence(QKeySequence::Redo));
            QCOMPARE(canvas.draftMaskPoints(), 3);
            QTest::keyClick(&canvas, Qt::Key_Z, Qt::ControlModifier);
            QCOMPARE(canvas.draftMaskPoints(), 2);
            QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, wp(200, 200));
            QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, wp(50, 50) + QPoint(8, 4));
            QCOMPARE(created.count(), flip + 1);
            QCOMPARE(canvas.draftMaskPoints(), 0);
            const auto s = qvariant_cast<MaskShape>(created.last()[0]);
            QCOMPARE(s.points.size(), size_t(3));
            QVERIFY(std::abs(s.points[0].x - 50) < .01f && std::abs(s.points[0].y - 50) < .01f);
            canvas.setMasks({{1, s}}, 1, s.id, true, false);
            canvas.setMaskTool({});
            const auto from = wp(50, 50), to = wp(70, 65);
            // Hidden test windows do not receive native cursor-only hover events.
            QMouseEvent hover(QEvent::MouseMove, QPointF(from), QPointF(canvas.mapToGlobal(from)),
                              Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(&canvas, &hover);
            QCOMPARE(canvas.cursor().shape(), Qt::CrossCursor);
            QTest::mousePress(&canvas, Qt::LeftButton, Qt::NoModifier, from);
            QTest::mouseMove(&canvas, to, 5);
            QTest::mouseRelease(&canvas, Qt::LeftButton, Qt::NoModifier, to);
            QCOMPARE(changed.count(), flip + 1);
            const auto moved = qvariant_cast<MaskShape>(changed.last()[2]);
            QVERIFY(std::abs(moved.points[0].x - 70) < .01f && std::abs(moved.points[0].y - 65) < .01f);
            canvas.setMaskTool("polygon");
            QTest::mouseClick(&canvas, Qt::LeftButton, Qt::NoModifier, wp(70, 70));
            QTest::keyClick(&canvas, Qt::Key_Z, Qt::ControlModifier);
            QCOMPARE(canvas.draftMaskPoints(), 0);
            QKeyEvent emptyDraftUndo(QEvent::ShortcutOverride, Qt::Key_Z, Qt::ControlModifier);
            emptyDraftUndo.setAccepted(false);
            QCoreApplication::sendEvent(&canvas, &emptyDraftUndo);
            QVERIFY(emptyDraftUndo.isAccepted());
            QTest::keyClick(&canvas, Qt::Key_Escape);
            QCOMPARE(canvas.draftMaskPoints(), 0);
        }
        canvas.setMaskTool({});
        QKeyEvent propagate(QEvent::ShortcutOverride, Qt::Key_Z, Qt::ControlModifier);
        propagate.setAccepted(false);
        QCoreApplication::sendEvent(&canvas, &propagate);
        QVERIFY(!propagate.isAccepted());
        // Drawing a RAW rectangle over an existing polygon must not grab that polygon.
        const auto existing = qvariant_cast<MaskShape>(created.last()[0]);
        canvas.setMasks({{0, existing}}, 0, existing.id, true, false);
        canvas.setMaskTool("rectangle");
        QSignalSpy rectangles(&canvas, &Viewport::maskCreated);
        const auto q = sensor_to_display({50, 50}, 400, 300, 7);
        const auto from = canvas.widgetAt({q.x, q.y}).toPoint();
        const auto changes = changed.count();
        QTest::mousePress(&canvas, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(&canvas, from + QPoint(-25, -30), 5);
        QTest::mouseRelease(&canvas, Qt::LeftButton, Qt::NoModifier, from + QPoint(-25, -30));
        QCOMPARE(rectangles.count(), 1);
        QCOMPARE(qvariant_cast<MaskShape>(rectangles.first().first()).kind, std::string("rectangle"));
        QCOMPARE(changed.count(), changes);
    }
    void brush_duplicate_delete() {
        MaskPanel panel;
        prepareTestWindow(panel);
        panel.resize(420, 850);
        panel.show();
        Edits e;
        MaskShape stroke;
        stroke.kind = "brush";
        stroke.points = {{10, 10}, {30, 35}, {70, 20}};
        stroke.radius = 20;
        stroke.feather = 10;
        MaskGroup group;
        group.shapes = {stroke};
        e.masks = {group};
        const nlohmann::json metadata = {{"width", 128}, {"height", 96}};
        panel.setEdits(e, true, metadata);
        connect(&panel, &MaskPanel::edited, &panel, [&](const Edits &next, const QString &) {
            e = next;
            panel.setEdits(e, true, metadata);
        });
        auto *tree = panel.findChild<QTreeWidget *>("maskTree");
        auto *duplicate = panel.findChild<QPushButton *>("duplicateMask");
        auto *remove = panel.findChild<QPushButton *>("deleteMask");
        auto *soft = panel.findChild<QDoubleSpinBox *>("brushSoftness");
        QVERIFY(tree && duplicate && remove && soft);
        for (int repeat = 0; repeat < 20; ++repeat) {
            auto *item = tree->topLevelItem(0)->child(0);
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                              tree->visualItemRect(item).center());
            QCOMPARE(panel.shape(), 1);
            duplicate->click();
            QCOMPARE(e.masks[0].shapes.size(), size_t(2));
            item = tree->topLevelItem(0)->child(0);
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                              tree->visualItemRect(item).center());
            item = tree->topLevelItem(0)->child(1);
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                              tree->visualItemRect(item).center());
            QCOMPARE(panel.shape(), 2);
            remove->click();
            QCOMPARE(e.masks[0].shapes.size(), size_t(1));
            QCOMPARE(panel.shape(), 0);
        }
        panel.select(1, 1);
        soft->setValue(75);
        QCOMPARE(e.masks[0].shapes[0].feather, 15.f);
        panel.findChild<QDoubleSpinBox *>("maskBrushRadius")->setValue(40);
        QCOMPARE(e.masks[0].shapes[0].feather, 30.f);
        tree->topLevelItem(0)->child(0)->setCheckState(0, Qt::Unchecked);
        QTRY_VERIFY(!e.masks[0].shapes[0].enabled);
        tree->topLevelItem(0)->setText(0, "Brush test");
        QTRY_COMPARE(e.masks[0].name, std::string("Brush test"));
    }
    void mask_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto project = root.filePath("TestImages/bracket.rawproc.json");
        if (!QFile::exists(project))
            QSKIP("Manual bracket fixture unavailable");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1440, 950);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), ready(&window, &MainWindow::imageReady);
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 120000);
        QVERIFY2(window.lastResult().gpu, qPrintable(window.lastResult().processing_device));
        const auto before = window.counters();
        const auto uploads = window.lastResult().gpu_counters.uploads;
        auto *mode = window.findChild<QComboBox *>("maskMode");
        auto *panel = window.findChild<MaskPanel *>("maskPanel");
        QVERIFY(mode && panel);
        mode->setCurrentIndex(0);
        MaskShape monitor;
        monitor.kind = "polygon";
        monitor.feather = 12;
        monitor.points = {{3500, 1950}, {6150, 2050}, {6140, 3240}, {3490, 3240}};
        panel->addShape(monitor);
        QCOMPARE(window.edits().masks.size(), size_t(1));
        auto *ev = window.findChild<QDoubleSpinBox *>("maskExposure");
        QVERIFY(ev);
        ev->setValue(-1.25);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits().masks[0].grade.exposure, -1.25f);
        QCOMPARE(window.counters().reconstructions, before.reconstructions);
        QCOMPARE(window.counters().bracket_merges, before.bracket_merges);
        QCOMPARE(window.lastResult().gpu_counters.uploads, uploads);
        const auto raster = window.lastResult().gpu_counters.mask_passes;
        ev->setValue(-1.5);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.lastResult().gpu_counters.mask_passes, raster);
        MaskShape second;
        second.points = {{4800, 3450}, {6050, 3900}};
        panel->addShape(second);
        QCOMPARE(window.edits().masks[0].shapes.size(), size_t(2));
        const auto selected = window.edits().masks[0].shapes.back();
        auto moved = selected;
        for (auto &p : moved.points)
            p.x -= 50;
        panel->geometry(window.edits().masks[0].id, selected.id, moved);
        QVERIFY(window.edits().masks[0].shapes.back().points == moved.points);
        window.undoStack()->undo();
        QVERIFY(window.edits().masks[0].shapes.back() == selected);
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits().regions.size(), size_t(1)); // Existing RAW refinement is independent.
        QAction *brushTool = nullptr;
        for (auto *action : window.findChildren<QAction *>())
            if (action->text() == "Brush")
                brushTool = action;
        QVERIFY(brushTool);
        brushTool->trigger();
        window.findChild<QDoubleSpinBox *>("maskBrushRadius")->setValue(80);
        QTest::mouseClick(window.viewport(), Qt::LeftButton, Qt::NoModifier,
                          window.viewport()->widgetAt({4000, 2500}).toPoint());
        QCOMPARE(window.edits().masks[0].shapes.size(), size_t(3));
        QCOMPARE(window.edits().masks[0].shapes.back().radius, 80.f);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits().masks[0].shapes.size(), size_t(2));
        QCOMPARE(panel->shape(), 0);
        const auto expected = window.edits();
        QTemporaryDir dir(root.filePath("output/masks-XXXXXX"));
        QVERIFY(dir.isValid());
        const auto saved = dir.filePath("local.rawproc.json");
        QVERIFY(window.saveProject(saved));
        QVERIFY(window.openPath(saved));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 120000);
        QVERIFY(window.edits() == expected);
        const auto reopenedMerges = window.counters().bracket_merges;
        QVERIFY(errors.isEmpty());
        window.findChild<AdjustmentPanel *>()->showLocal();
        mode->setCurrentIndex(0);
        const auto evidence = root.filePath("output/mask-validation");
        QVERIFY(QDir().mkpath(evidence));
        QTest::qWait(40);
        QVERIFY(sdrWindowSnapshot(window).save(evidence + "/mask-workspace.png"));
        QVERIFY(window.saveProject(evidence + "/monitor-local-adjustments.rawproc.json"));
        const auto hdr = dir.filePath("masked.exr");
        QSignalSpy exported(&window, &MainWindow::exportFinished);
        QVERIFY(window.exportTo(hdr, ExportKind::Exr));
        QTRY_VERIFY_WITH_TIMEOUT(exported.count() == 1, 90000);
        const auto exr = read_exr(native_path(hdr));
        QVERIFY(statistics(exr).at("samples_above_one").get<size_t>() > 0);
        QCOMPARE(window.counters().bracket_merges, reopenedMerges);
        QVERIFY(errors.isEmpty());
    }
    void isolation_histogram_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto source = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(source))
            QSKIP("RAW fixture unavailable");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1500, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(source));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto *panel = window.findChild<MaskPanel *>("maskPanel");
        window.findChild<AdjustmentPanel *>()->showLocal();
        MaskShape shape;
        shape.points = {{4528, 2300}, {5028, 3000}};
        shape.feather = 0;
        panel->addShape(shape);
        auto *ignore = window.findChild<QCheckBox *>("maskIgnoreGlobal");
        auto *exclusive = window.findChild<QCheckBox *>("maskExclusive");
        QVERIFY(ignore && exclusive);
        ignore->setChecked(true);
        exclusive->setChecked(true);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits().masks[0].ignore_global && window.edits().masks[0].exclusive);
        auto e = window.edits();
        auto second = e.masks[0];
        second.id = 2;
        second.name = "Second";
        second.exclusive = false;
        e.masks.push_back(second);
        window.changeEdits(e, "Second mask");
        panel->select(2, 0);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto undoCount = window.undoStack()->count();
        exclusive->setChecked(true);
        QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 30000);
        QVERIFY(errors.front()[0].toString().contains("overlap"));
        QVERIFY(!exclusive->isChecked() && !window.edits().masks[1].exclusive);
        QCOMPARE(window.undoStack()->count(), undoCount);
        const auto accepted = window.edits();
        auto candidate = accepted;
        candidate.masks[1].exclusive = true;
        candidate.masks[1].shapes[0].points = {{300, 300}, {700, 600}};
        window.changeEdits(candidate, "Pending validation");
        QVERIFY(window.busy());
        window.undoStack()->undo();
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits() == accepted); // stale validation must not resurrect the proposal.
        QCOMPARE(errors.count(), 1);
        panel->select(1, 0);
        window.findChild<QPushButton *>("localCurvesButton")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && window.lastResult().local_scopes, 30000);
        QVERIFY2(window.lastResult().gpu, qPrintable(window.lastResult().processing_device));
        auto scope = window.lastResult().local_scopes;
        QVERIFY(scope->samples > 500 && scope->samples < window.lastResult().scopes->samples / 10);
        const auto uploads = window.lastResult().gpu_counters.uploads;
        auto *dialog = window.findChild<CurveDialog *>("localCurves");
        QVERIFY(dialog);
        prepareTestWindow(*dialog);
        dialog->findChild<QPushButton *>("curvePresetContrast")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.lastResult().local_scopes != scope);
        QCOMPARE(window.lastResult().gpu_counters.uploads, uploads);
        const auto output = root.filePath("output/reconstruction-validation");
        QDir().mkpath(output);
        QTest::qWait(50);
        QVERIFY(dialog->grab().save(output + "/local-curves-histogram.png"));
        QVERIFY(sdrWindowSnapshot(window).save(output + "/isolation-controls.png"));
        e = window.edits();
        e.regions.push_back({1, 4528, 2300, 500, 700, "dcb", .7f, 12, true});
        e.regions.back().mode = "chroma";
        window.changeEdits(e, "Chroma refinement");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(window.edits().regions.back().mode == "chroma");
        e = window.edits();
        const auto saved = output + "/isolation.rawproc.json";
        QVERIFY(window.saveProject(saved));
        QFile file(saved);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto projectJson = nlohmann::json::parse(file.readAll().toStdString());
        QCOMPARE(projectJson.at("version").get<int>(), 9);
        QCOMPARE(projectJson.at("pipeline_version").get<int>(), 13);
        dialog->close();
        QVERIFY(window.openPath(saved));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == e);
        window.findChild<QComboBox *>("maskMode")->setCurrentIndex(1);
        auto *mode = window.findChild<QComboBox *>("regionMode");
        mode->setCurrentIndex(mode->findData("cleanup"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(!window.findChild<QComboBox *>("regionAlgorithm")->isEnabled());
        QVERIFY(window.findChild<QDoubleSpinBox *>("chromaScale")->isEnabled());
        QTest::qWait(40);
        QVERIFY(sdrWindowSnapshot(window).save(output + "/raw-chroma-controls.png"));
        QCOMPARE(errors.count(), 1);
    }
    void mask_geometry_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("RAW fixture unavailable");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1500, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto *panel = window.findChild<MaskPanel *>("maskPanel");
        auto *canvas = window.viewport();
        window.findChild<AdjustmentPanel *>()->showLocal();
        window.findChild<QComboBox *>("maskMode")->setCurrentIndex(0);
        panel->findChild<QDoubleSpinBox *>("maskBrushRadius")->setValue(120);
        panel->findChild<QDoubleSpinBox *>("brushSoftness")->setValue(75);
        QAction *brush = nullptr;
        for (auto *a : window.findChildren<QAction *>())
            if (a->text() == "Brush")
                brush = a;
        QVERIFY(brush);
        brush->trigger();
        auto a = canvas->widgetAt({1800, 2600}).toPoint(), b = canvas->widgetAt({2400, 2700}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, a);
        QTest::mouseMove(canvas, b);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, b);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits().masks.size(), size_t(1));
        auto e = window.edits();
        e.masks[0].grade.exposure = -1;
        window.changeEdits(e, "Darken brush");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto truth = window.edits().masks[0].shapes[0];
        QVERIFY(truth.anchored);
        QCOMPARE(truth.space.orientation, 5);
        QCOMPARE(truth.feather, 90.f);
        const Coordinate center{(truth.points.front().x + truth.points.back().x) * .5,
                                (truth.points.front().y + truth.points.back().y) * .5};
        e = window.edits();
        e.lens.enabled = true;
        window.changeEdits(e, "Lens geometry");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(window.lastResult().gpu);
        QVERIFY(window.edits().masks[0].shapes[0] == truth);
        auto frame = spatial_frame(window.lastResult().metadata);
        MaskGeometry mapping(frame, {e.lens, e.ca, e.geometry, 5});
        const auto projected = mapping.outof(truth.space, center);
        QVERIFY(std::hypot(projected[0] - center[0], projected[1] - center[1]) > .25);
        canvas->setZoom(1);
        canvas->centerOn(projected[0], projected[1]);
        panel->select(1, 1);
        const auto start = canvas->widgetAt({projected[0], projected[1]}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(canvas, start + QPoint(40, 25));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, start + QPoint(40, 25));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits().masks[0].shapes[0].points != truth.points);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits().masks[0].shapes[0] == truth);
        // Duplicate/delete while the preview worker may still be processing.
        panel->findChild<QPushButton *>("duplicateMask")->click();
        panel->findChild<QPushButton *>("deleteMask")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits().masks[0].shapes.size(), size_t(1));
        window.undoStack()->undo();
        QCOMPARE(window.edits().masks[0].shapes.size(), size_t(2));
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        e = window.edits();
        e.geometry.enabled = true;
        e.geometry.quarter_turns = 1;
        e.geometry.straighten = 7;
        e.geometry.left = .1f;
        e.geometry.right = .9f;
        e.geometry.top = .05f;
        e.geometry.bottom = .9f;
        window.changeEdits(e, "Crop and rotate");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        auto *draw = window.findChild<QAction *>("rectangleTool");
        QVERIFY(draw->isEnabled());
        QVERIFY(window.edits().masks[0].shapes[0] == truth);
        MaskGeometry cropped(frame, {e.lens, e.ca, e.geometry, 5});
        const auto position = cropped.outof(truth.space, center);
        canvas->setZoom(.7);
        canvas->centerOn(position[0], position[1]);
        window.findChild<QComboBox *>("maskMode")->setCurrentIndex(1);
        draw->setChecked(true);
        a = canvas->widgetAt({position[0] - 150, position[1] - 100}).toPoint();
        b = canvas->widgetAt({position[0] + 150, position[1] + 100}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, a);
        QTest::mouseMove(canvas, b);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, b);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(window.edits().regions.size(), size_t(1));
        const auto region = window.edits().regions[0];
        QVERIFY(region.mask.anchored);
        QVERIFY(region.mask.space.geometry == e.geometry);
        auto c = canvas->widgetAt({position[0], position[1]}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, c);
        QTest::mouseMove(canvas, c + QPoint(30, 20));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, c + QPoint(30, 20));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits().regions[0].mask.points != region.mask.points);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits().regions[0] == region);
        const auto before = window.edits();
        e = before;
        e.lens.enabled = false;
        e.geometry.enabled = false;
        window.changeEdits(e, "Restore original geometry");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(window.edits().masks == before.masks && window.edits().regions == before.regions);
        const auto output = root.filePath("output/mask-geometry-validation");
        QDir().mkpath(output);
        const auto saved = output + "/authored-masks.rawproc.json";
        QVERIFY(window.saveProject(saved));
        const auto expected = window.edits();
        QVERIFY(window.openPath(saved));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == expected);
        window.findChild<AdjustmentPanel *>()->showLocal();
        window.findChild<QComboBox *>("maskMode")->setCurrentIndex(0);
        panel->select(1, 1);
        panel->findChild<QTabWidget *>("maskProperties")->setCurrentIndex(1);
        canvas->fit();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QTest::qWait(40);
        QVERIFY(sdrWindowSnapshot(window).save(output + "/brush-softness.png"));
        QVERIFY(errors.isEmpty());
    }
    void sam_hardware_inference() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_SAM"))
            QSKIP("Opt-in model inference test");
        try {
            const auto weights =
                QDir(qEnvironmentVariable("RAWDEV_TEST_MODEL_DIRECTORY",
                                          QString::fromUtf8(RAWDEV_SOURCE_DIR) +
                                              "/output/segmentation-validation/first-install"))
                    .filePath("model.safetensors");
            QImage image(1024, 1024, QImage::Format_RGB888);
            image.fill(QColor("#c5dfec"));
            {
                QPainter p(&image);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor("#bd5b31"));
                p.drawEllipse(QPoint(520, 510), 210, 190);
                p.setBrush(QColor("#558654"));
                p.drawRect(70, 650, 200, 200);
            }
            SamEngine gpu(weights);
#ifdef Q_OS_MACOS
            QVERIFY2(gpu.device().contains("Apple GPU"), qPrintable(gpu.device()));
#else
            QVERIFY2(gpu.device().startsWith("DirectML GPU"), qPrintable(gpu.device()));
#endif
            gpu.encode(image);
            for (const auto points :
                 {std::vector<SamPoint>{{{520, 510}, true}},
                  std::vector<SamPoint>{{{520, 510}, true}, {{80, 80}, false}, {{500, 600}, true}}}) {
                const auto prediction = gpu.predict(points, {1024, 1024});
                QVERIFY(!prediction.masks.empty());
                QCOMPARE(prediction.scores.size(), prediction.masks.size());
                const auto best = std::max_element(prediction.scores.begin(), prediction.scores.end()) - prediction.scores.begin();
                const auto &mask = *prediction.masks[best].pixels;
                QCOMPARE(mask.size(), size_t(1024 * 1024));
                QVERIFY(mask[510 * 1024 + 520] != 0);
                QVERIFY(mask[80 * 1024 + 80] == 0);
            }
        } catch (const std::exception &e) {
            QFAIL(e.what());
        }
    }
    void camera_formats_data() {
        QTest::addColumn<QString>("photo");
        const auto dir = qEnvironmentVariable("RAWDEV_TEST_CAMERAS");
        if (dir.isEmpty())
            QSKIP("Set RAWDEV_TEST_CAMERAS to a fixture directory containing only camera RAW files");
        const auto entries = QDir(dir).entryInfoList(QDir::Files, QDir::Name);
        QVERIFY(!entries.empty());
        for (const auto &entry : entries)
            QTest::newRow(qPrintable(entry.fileName())) << entry.absoluteFilePath();
    }
    void camera_formats() {
        QFETCH(QString, photo);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1280, 850);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        const auto error = [&] { return errors.isEmpty() ? QByteArray() : errors.first().first().toString().toUtf8(); };
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || (window.ready() && !window.busy()), 90000);
        QVERIFY2(errors.isEmpty(), error().constData());
        auto *files = window.findChild<QListWidget *>("files");
        QVERIFY(files && files->currentItem());
        QCOMPARE(files->currentItem()->text(), QFileInfo(photo).fileName());
        const auto &out = window.lastResult();
        QVERIFY(out.gpu && out.composed && out.single_raw);
        const auto layout = out.layout;
        const auto size = window.viewport()->imageSize();
        const auto w = out.single_raw->width, h = out.single_raw->height;
        const bool swapped = out.metadata.value("orientation_libraw", 0) & 4;
        QCOMPARE(size.width, swapped ? h : w);
        QCOMPARE(size.height, swapped ? w : h);
        QCOMPARE(out.composed->pixels.size(), pixel_count(w, h));
        validate_finite(*out.composed);
        auto *algorithm = window.findChild<QComboBox *>("algorithm");
        auto *highlights = window.findChild<QComboBox *>("highlights");
        const auto bayer = layout == RawLayout::Bayer;
        QVERIFY(algorithm && highlights);
        QVERIFY(algorithm_valid(window.edits().algorithm, layout));
        QCOMPARE(algorithm->isEnabled(), layout != RawLayout::Linear);
        QCOMPARE(highlights->isEnabled(), layout != RawLayout::Linear);
        QCOMPARE(window.findChild<QPushButton *>("rawDetailSettings")->isEnabled(), bayer);
        const auto rows = window.findChild<QListWidget *>("adjustmentList")->findItems("RAW denoising", Qt::MatchExactly);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first()->flags().testFlag(Qt::ItemIsEnabled), bayer);
        qInfo() << "Camera" << out.metadata.at("camera_model").get<std::string>().c_str()
                << size.width << size.height << algorithm->currentText() << out.processing_device;
        if (layout == RawLayout::Linear) {
            QVERIFY(out.single_raw->mosaic.empty());
            QVERIFY(out.single_raw->linear);
            QCOMPARE(out.single_raw->linear.get(), out.composed.get());
        } else if (layout == RawLayout::XTrans) {
            QCOMPARE(algorithm->count(), 3);
            QCOMPARE(window.edits().algorithm, std::string("markesteijn3"));
            for (int index : {2, 1}) {
                algorithm->setCurrentIndex(index);
                QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
                QVERIFY2(errors.isEmpty(), error().constData());
                QCOMPARE(window.edits().algorithm, algorithm->currentData().toString().toStdString());
                validate_finite(*window.lastResult().composed);
            }
        }
        const auto decodes = window.counters().decodes;
        auto e = window.edits();
        e.grade.exposure = .25f;
        if (!bayer) {
            e.raw_denoising.enabled = true;
            e.dual.enabled = true;
            if (layout == RawLayout::Linear)
                e.highlights = HighlightMode::Inpaint;
        }
        window.changeEdits(e, "Exposure");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QVERIFY2(errors.isEmpty(), error().constData());
        QCOMPARE(window.counters().decodes, decodes);
        QCOMPARE(window.edits().grade.exposure, .25f);
        if (!bayer)
            QVERIFY(!window.edits().raw_denoising.enabled && !window.edits().dual.enabled);
        const bool hdr = qEnvironmentVariableIsSet("RAWDEV_TEST_CAMERA_HDR");
        if (hdr) {
            EditLayer layer;
            layer.name = "Masked contrast";
            MaskGroup mask;
            mask.grade.exposure = .35f;
            MaskShape shape;
            shape.points = {{64, 64}, {w / 2.f, h / 2.f}};
            mask.shapes.push_back(shape);
            layer.adjustments.masks.push_back(mask);
            auto layered = window.edits();
            layered.layers.push_back(layer);
            window.changeEdits(layered, "Add masked layer");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
            QVERIFY2(errors.isEmpty(), error().constData());
            QCOMPARE(window.edits().layers.size(), 1u);
        }
        const auto saved = window.edits();
        const auto project = tmp.filePath("camera.rawproc");
        QVERIFY(window.saveProject(project));
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || (window.ready() && !window.busy()), 90000);
        QVERIFY2(errors.isEmpty(), error().constData());
        QCOMPARE(window.lastResult().layout, layout);
        QVERIFY(window.edits() == saved);
        const auto dest = tmp.filePath("output.jpg");
        QVERIFY(window.exportTo(dest, ExportKind::Jpeg, {false, 90, 203, true}));
        QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || !exports.isEmpty(), 90000);
        QVERIFY2(errors.isEmpty(), error().constData());
        QCOMPARE(QImageReader(dest).size(), QSize(size.width, size.height));
        if (hdr) {
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
            exports.clear();
            const auto file = tmp.filePath("output.heic");
            QVERIFY(window.exportTo(file, ExportKind::Heic, {true, 90, 203, true}));
            QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || !exports.isEmpty(), 120000);
            QVERIFY2(errors.isEmpty(), error().constData());
            const auto decoded = read_modern_export(file, ExportKind::Heic, QSize(size.width, size.height));
            QVERIFY(decoded.hdr && decoded.depth >= 10);
        }
    }
    void project_names() {
#ifdef Q_OS_MACOS
        QVERIFY(macProjectPickerFilter());
#endif
        QVERIFY(isProjectPath("photo.rawproc"));
        QVERIFY(isProjectPath("a/pretty.RAWPROC.JSON"));
        QVERIFY(!isProjectPath("photo.json"));
        QVERIFY(!isProjectPath("photo.rawproc.json.bak"));
        QVERIFY(!isProjectPath("otherrawproc.json"));
        QCOMPARE(projectSavePath("DSC.one.ARW", false), QString("DSC.one.ARW.rawproc"));
        QCOMPARE(projectSavePath("DSC.ARW.rawproc.json", false), QString("DSC.ARW.rawproc"));
        QCOMPARE(projectSavePath("DSC.ARW.rawproc", true), QString("DSC.ARW.rawproc.json"));
        QCOMPARE(projectSavePath("DSC.ARW.json", true), QString("DSC.ARW.rawproc.json"));
        const bool disabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore = qScopeGuard([&] { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, disabled); });
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto raw = temp.filePath("plain.ARW");
        QVERIFY(QFile::copy(workflowPhoto(), raw));
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        QVERIFY(window.openPath(raw));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        const auto proposed = [&](const char *action) {
            QString name;
            QTimer::singleShot(0, &window, [&] {
                if (auto *d = window.findChild<QFileDialog *>()) {
                    name = QFileInfo(d->selectedFiles().value(0)).fileName();
                    d->reject();
                }
            });
            window.findChild<QAction *>(action)->trigger();
            return name;
        };
        QCOMPARE(proposed("saveProject"), QString("plain.ARW.rawproc"));
        QCOMPARE(proposed("saveProjectJson"), QString("plain.ARW.rawproc.json"));
        const auto json = temp.filePath("edit.rawproc.json");
        QVERIFY(window.saveProject(json));
        QVERIFY(window.openPath(json));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QCOMPARE(proposed("saveProjectBinary"), QString("edit.rawproc"));
        const auto binary = temp.filePath("edit.rawproc");
        for (const auto &path : {json, binary}) {
            if (path == binary) {
                QVERIFY(window.saveProject(binary));
                QVERIFY(window.openPath(binary));
                QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
                QCOMPARE(proposed("saveProjectJson"), QString("edit.rawproc.json"));
            }
            auto edited = window.edits();
            EditLayer layer;
            layer.id = int(edited.layers.size()) + 1;
            layer.name = "Keep file type";
            edited.layers.push_back(layer);
            window.changeEdits(edited, "Layer upgrade");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
            QTimer watchdog;
            watchdog.setSingleShot(true);
            connect(&watchdog,&QTimer::timeout,&window,[&] {
                if (auto *d = window.findChild<QFileDialog *>())
                    d->reject();
            });
            watchdog.start(500);
            window.findChild<QAction *>("saveProject")->trigger();
            watchdog.stop();
            const auto loaded = readProjectFile(path);
            QCOMPARE(edits_from_json(loaded.document.at("edits"),loaded.planes), edited);
            QVERIFY(window.undoStack()->isClean());
            if (path == json)
                QVERIFY(!QFileInfo::exists(binary));
        }
        QFile unrelated(temp.filePath("unrelated.json"));
        QVERIFY(unrelated.open(QIODevice::WriteOnly));
        unrelated.write("{}");
        unrelated.close();
        QVERIFY(!window.openPath(unrelated.fileName()));
        QVERIFY(!window.saveProject(unrelated.fileName()));
        QVERIFY(unrelated.open(QIODevice::ReadOnly));
        QCOMPARE(unrelated.readAll(), QByteArray("{}"));
    }

    void z85_blocks() {
        const auto vector = QByteArray::fromHex("864fd26fb559f75b");
        QCOMPARE(encodeZ85(vector), QByteArray("HelloWorld"));
        QCOMPARE(decodeZ85("HelloWorld",8),vector);
        for (int n = 0; n < 512; ++n) {
            QByteArray bytes;
            for (int i = 0; i < n; ++i)
                bytes.append(char(i));
            if (n)
                bytes[n-1] = 0;
            const auto text = encodeZ85(bytes);
            QVERIFY(!text.contains('"') && !text.contains('\\'));
            QCOMPARE(text.size(), ((n+3)/4)*5);
            QCOMPARE(decodeZ85(text,n),bytes);
        }
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, decodeZ85("#####",4));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, decodeZ85("00001",1));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, decodeZ85("0 001",4));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, decodeZ85("0000",4));
        RasterMask tiny{1,1,std::make_shared<const std::vector<unsigned char>>(1,42)};
        const auto bytes = encodeMaskPlane(tiny, nullptr);
        QCOMPARE(bytes, QByteArray::fromHex("002a"));
        QCOMPARE(decodeMaskPlane(bytes, 1, 1, nullptr), tiny);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, decodeMaskPlane(bytes, 2, 1, nullptr));
    }
    void compact_project_storage() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Edits edits;
        MaskShape object;
        object.kind = "raster";
        object.points = {{0,0},{128,96}};
        object.anchored = true;
        object.source = {2, 1, true, std::make_shared<const std::vector<float>>(
                            std::initializer_list<float>{3.25f,-4.5f}),
                         {128,96,std::make_shared<const std::vector<unsigned char>>(128*96,153)}};
        object.source.repairs = {{{{52.5f,40.5f}},5,5,0,true}};
        object.source.paint_input = true;
        auto alpha = std::make_shared<std::vector<unsigned char>>(128*96);
        for (size_t i = 0; i < alpha->size(); ++i)
            (*alpha)[i] = static_cast<unsigned char>(i*73);
        object.source.matte = {128,96,alpha};
        object.source.matte_radius = 64;
        object.edges.use_matte = true;
        object.raster = {128,96,std::make_shared<const std::vector<unsigned char>>(*alpha)};
        MaskGroup group;
        group.shapes = {object};
        edits.masks = {group};
        EditLayer other;
        other.name = "Same mask, different adjustments";
        other.adjustments.masks = {group};
        other.adjustments.masks.front().grade.exposure = -.25f;
        edits.layers = {other};
        nlohmann::json header = {{"format","rawprocessing-project"},{"version",11},{"pipeline_version",24}};
        auto legacy = header;
        legacy["edits"] = edits_to_json(edits);
        QFile old(temp.filePath("old.rawproc.json"));
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.write(QByteArray::fromStdString(legacy.dump()));
        old.close();
        auto classic = readProjectFile(old.fileName());
        QVERIFY(classic.planes.empty());
        QCOMPARE(edits_from_json(classic.document.at("edits")), edits);
        for (const auto file : {"shared.rawproc", "shared.rawproc.json"}) {
            const auto path = temp.filePath(file);
            writeProjectFile(path, header, edits);
            auto data = readProjectFile(path);
            QCOMPARE(data.planes.size(), 2u);
            QCOMPARE(data.document.at("pipeline_version").get<int>(), 26);
            QCOMPARE(data.document.at("mask_codec").get<std::string>(),
                     std::string(path.endsWith(".json") ? "jxl-z85" : "jxl"));
            // Make a v25 fixture, with horizontal residuals and zlib, using the
            // same metadata to check the old binary and JSON readers.
            auto v25 = data.document;
            v25.erase("mask_codec");
            v25["pipeline_version"] = 25;
            const auto oldPath = temp.filePath(QString("old-") + file);
            QFile previous(oldPath);
            QVERIFY(previous.open(QIODevice::WriteOnly));
            const auto writeLength = [&](int length) {
                auto le = qToLittleEndian(quint32(length));
                previous.write(reinterpret_cast<const char *>(&le),4);
            };
            if (!path.endsWith(".json")) {
                const auto bytes = QByteArray::fromStdString(v25.dump());
                previous.write("RPROC\x01\r\n",8);
                writeLength(bytes.size());
                previous.write(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256));
                previous.write(bytes);
            }
            for (const auto &plane : data.planes) {
                QByteArray residual(qsizetype(plane.pixels->size()),Qt::Uninitialized);
                for (size_t i=0; i<plane.pixels->size(); ++i)
                    residual[qsizetype(i)] = char((*plane.pixels)[i]-(i%plane.width ? (*plane.pixels)[i-1] : 0));
                const auto z = qCompress(residual,3).mid(4);
                if (path.endsWith(".json"))
                    v25["mask_payloads"].push_back(z.toBase64().toStdString());
                else {
                    writeLength(z.size());
                    previous.write(z);
                }
            }
            if (path.endsWith(".json"))
                previous.write(QByteArray::fromStdString(v25.dump()));
            previous.close();
            const auto reopened = readProjectFile(oldPath);
            QCOMPARE(edits_from_json(reopened.document.at("edits"),reopened.planes),edits);
            auto loaded = edits_from_json(data.document.at("edits"), data.planes);
            QCOMPARE(loaded, edits);
            const auto &base = loaded.masks.at(0).shapes.at(0);
            const auto &layer = loaded.layers.at(0).adjustments.masks.at(0).shapes.at(0);
            QVERIFY(base.raster.pixels == layer.raster.pixels);
            QVERIFY(base.raster.pixels == base.source.matte.pixels);
            QVERIFY(base.source.guide.pixels == layer.source.guide.pixels);
            auto &ref = data.document["edits"]["masks"][0]["shapes"][0]["planes"]["coverage"];
            ref = 99u;
            QVERIFY_THROWS_EXCEPTION(std::invalid_argument, edits_from_json(data.document.at("edits"),data.planes));
            auto invalid = edits;
            invalid.masks.front().shapes.front().raster.width = 0;
            QVERIFY_THROWS_EXCEPTION(std::exception, writeProjectFile(path, header, invalid));
            auto kept = readProjectFile(path);
            QCOMPARE(edits_from_json(kept.document.at("edits"), kept.planes), edits);
            QFile damaged(path);
            QVERIFY(damaged.open(QIODevice::ReadWrite));
            const auto bytes = damaged.readAll();
            QVERIFY(damaged.resize(bytes.size()-9));
            damaged.close();
            QVERIFY_THROWS_EXCEPTION(std::exception, readProjectFile(path));
            if (path.endsWith(".json")) {
                auto json = nlohmann::json::parse(bytes.constData(), bytes.constData()+bytes.size());
                QVERIFY(json["mask_payloads"][0].at("z85").is_string());
                QVERIFY(json["edits"]["masks"][0]["shapes"][0]["source"].contains("scores_f32_zlib85"));
                std::swap(json["mask_payloads"][0], json["mask_payloads"][1]);
                QVERIFY(damaged.open(QIODevice::WriteOnly));
                const auto exchanged = QByteArray::fromStdString(json.dump());
                QCOMPARE(damaged.write(exchanged), exchanged.size());
                damaged.close();
                QVERIFY_THROWS_EXCEPTION(std::exception, readProjectFile(path));
            } else {
                for (auto offset : {qsizetype(8),qsizetype(12),bytes.size()-1}) {
                    auto bad = bytes;
                    bad[offset] = char(bad[offset] ^ 0x42);
                    QVERIFY(damaged.open(QIODevice::WriteOnly));
                    QCOMPARE(damaged.write(bad), bad.size());
                    damaged.close();
                    QVERIFY_THROWS_EXCEPTION(std::exception, readProjectFile(path));
                }
            }
        }
    }
    void three_sam_selections() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_LARGE_PROJECT") || !qEnvironmentVariableIsSet("RAWDEV_TEST_SAM"))
            QSKIP("Opt-in three-selection test with the installed SAM model");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1300, 850);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        const auto weights = QDir(qEnvironmentVariable("RAWDEV_TEST_MODEL_DIRECTORY")).filePath("model.safetensors");
        QVERIFY(QFileInfo::exists(weights));
        const QPointF prompts[] = {{2500,3500}, {1250,3500}, {2840,4240}};
        for (int i = 0; i < 3; ++i) {
            SegmentationDialog select(window.lastResult(), weights, window.viewport());
            prepareTestWindow(select);
            select.show();
            QTest::qWait(100);
            QTRY_VERIFY_WITH_TIMEOUT(!select.busy(), 120000);
            auto *canvas = select.viewport();
            const auto click = canvas->widgetAt(prompts[i]).toPoint();
            QVERIFY(canvas->rect().contains(click));
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, click);
            QTRY_VERIFY_WITH_TIMEOUT(!select.busy(), 45000);
            auto shapes = select.selection();
            QCOMPARE(shapes.size(), 1u);
            QVERIFY(shapes.front().source.guide.pixels);
            QVERIFY(shapes.front().source.guide.pixels->size() > 30u*1024*1024);
            select.reject();
            auto edits = window.edits();
            MaskGroup group;
            group.id = i+1;
            group.name = "Object " + std::to_string(i+1);
            group.shapes = std::move(shapes);
            group.grade.exposure_enabled = true;
            group.grade.exposure = .5f;
            edits.masks.push_back(group);
            window.changeEdits(edits,"Local exposure");
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
            QCOMPARE(window.edits().masks.size(), size_t(i+1));
        }
        const auto original = window.edits();
        const auto old = edits_to_json(original).dump().size();
        qInfo() << "Three SAM selections legacy edits bytes" << old;
        for (const auto file : {"selections.rawproc", "selections.rawproc.json"}) {
            const auto path = temp.filePath(file);
            QElapsedTimer timer;
            timer.start();
            QVERIFY(window.saveProject(path));
            const auto bytes = QFileInfo(path).size();
            qInfo() << file << "bytes" << bytes << "save ms" << timer.restart();
            if (path.endsWith(".rawproc"))
                QVERIFY(size_t(bytes) < old);
            QVERIFY(window.openPath(path));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
            QCOMPARE(window.edits(), original);
            qInfo() << file << "reopen with preview ms" << timer.elapsed();
            for (const auto &group : window.edits().masks) {
                const auto &mask = group.shapes.at(0);
                QCOMPARE(refine_mask(mask.source, mask.edges, mask.feathering), mask.raster);
            }
        }
        QCOMPARE(errors.count(),0);
    }
    void large_mask_project() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_LARGE_PROJECT"))
            QSKIP("Opt-in full-resolution three-selection storage stress test");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),60000);
        auto edits = window.edits();
        const auto size = window.viewport()->imageSize();
        const int w = size.width, h = size.height;
        const size_t count = size_t(w)*h;
        QVERIFY(count > 30u*1024*1024);
        std::mt19937 rng(20261213);
        for (int n=0; n<3; ++n) {
            auto guide = std::make_shared<std::vector<unsigned char>>(count);
            auto alpha = std::make_shared<std::vector<unsigned char>>(count);
            // Independent high-entropy guides force even the binary file above
            // the old limit. Shared matte and coverage must be stored only once.
            for (size_t i=0; i<count; ++i) {
                (*guide)[i] = static_cast<unsigned char>(rng());
                const int x = int(i%w);
                (*alpha)[i] = static_cast<unsigned char>(std::clamp(x-w*(n+1)/4+128,0,255));
            }
            MaskShape mask;
            mask.kind = "raster";
            mask.anchored = true;
            mask.points = {{0,0},{float(w),float(h)}};
            mask.space = {edits.lens,edits.ca,edits.geometry,window.lastResult().metadata.value("orientation_libraw",0)};
            mask.source = {256,256,true,std::make_shared<const std::vector<float>>(65536,2.f),{w,h,guide}};
            mask.source.matte = {w,h,alpha};
            mask.source.matte_radius = 16;
            mask.edges.use_matte = true;
            mask.source.repairs = {{{{50,50}},10,10,0,true}};
            mask.source.paint_input = true;
            mask.raster = mask.source.matte;
            MaskGroup group;
            group.id=n+1;
            group.shapes={mask};
            group.grade.exposure = .1f*(n+1);
            edits.masks.push_back(group);
        }
        window.changeEdits(edits, "Three full-resolution masks");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        QCOMPARE(window.edits(), edits);
        const auto legacyBytes = edits_to_json(edits).dump().size();
        qInfo() << "Three-selection legacy JSON edit payload" << legacyBytes;
        for (const auto file : {"three.rawproc", "three.rawproc.json"}) {
            const auto path = temp.filePath(file);
            QElapsedTimer timer;
            timer.start();
            QVERIFY(window.saveProject(path));
            const auto bytes = QFileInfo(path).size();
            qInfo() << file << "bytes" << bytes << "save ms" << timer.restart();
            QVERIFY(bytes > 64LL*1024*1024);
            if (path.endsWith(".rawproc"))
                QVERIFY(size_t(bytes) < legacyBytes);
            QVERIFY(window.openPath(path));
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),90000);
            QCOMPARE(window.edits(), edits);
            for (const auto &group : window.edits().masks)
                QVERIFY(group.shapes[0].raster.pixels == group.shapes[0].source.matte.pixels);
            qInfo() << file << "reopen with preview ms" << timer.elapsed();
        }
        QCOMPARE(errors.count(),0);
    }
    void repair_overlay_geometry() {
        Viewport presentation;
        presentation.setOverlaysVisible(true);
        Result photo;
        photo.metadata = {{"width", 200}, {"height", 120}, {"orientation_libraw", 0}};
        auto &geometry = photo.request.edits.geometry;
        geometry.enabled = true;
        geometry.quarter_turns = 1;
        geometry.top = .25f;
        auto image = std::make_shared<Image>(120, 150);
        std::fill(image->pixels.begin(), image->pixels.end(), Rgb{.12f, .12f, .12f});
        photo.processed = image;
        MaskShape shape;
        shape.kind = "raster";
        shape.anchored = true;
        shape.points = {{0,0}, {200,120}};
        shape.source = {2, 1, true, std::make_shared<const std::vector<float>>(std::initializer_list<float>{10,-10}),
                        {200,120,std::make_shared<const std::vector<unsigned char>>(24000,128)}};
        shape.raster = refine_mask(shape.source, {}, {});
        SegmentationDialog dialog(photo, {}, &presentation, nullptr, shape);
        prepareTestWindow(dialog);
        dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.busy() && dialog.selection().size()==1, 10000);
        auto *canvas = dialog.viewport();
        auto *mode = dialog.findChild<QComboBox *>("selectionTool");
        auto *marks = dialog.findChild<QCheckBox *>("showSelectionRepairs");
        QVERIFY(mode && marks && marks->isChecked());
        dialog.findChild<QSpinBox *>("selectionRadius")->setValue(9);
        dialog.findChild<QSlider *>("selectionOpacity")->setValue(70);
        const auto add = canvas->widgetAt({60.5,105.5}).toPoint();
        const auto remove = canvas->widgetAt({60.5,25.5}).toPoint();
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, add);
        mode->setCurrentIndex(1);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, remove);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.busy(), 10000);
        const auto selection = dialog.selection();
        QCOMPARE(selection.size(), 1u);
        const auto &painted = selection.front();
        QCOMPARE(painted.source.repairs.size(), 2u);
        QVERIFY(!dialog.findChild<QSpinBox *>("selectionSoftness"));
        QVERIFY(painted.source.paint_input);
        for (const auto &stroke : painted.source.repairs)
            QCOMPARE(stroke.softness, 0.f);
        QCOMPARE(painted.raster, refine_mask(painted.source, painted.edges, painted.feathering));
        QCOMPARE(painted.points, shape.points);
        QCOMPARE(painted.space, shape.space);
        QCOMPARE(painted.raster.pixels->at(60*200+155), 255);
        QCOMPARE(painted.raster.pixels->at(60*200+75), 0);
        QCOMPARE(painted.raster.pixels->at(60*200+25), 255);
        mode->setCurrentIndex(2);
        const auto tint = [canvas](QPoint location) {
            return canvas->sdrSnapshot().pixelColor(location * canvas->devicePixelRatioF());
        };
        const auto gold = tint(add), coral = tint(remove);
        QVERIFY(gold.red() > gold.green() && gold.green() > gold.blue());
        QVERIFY(coral.red() > coral.blue() && coral.blue() > coral.green());
        marks->setChecked(false);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.busy(), 10000);
        const auto blue = tint(add), clear = tint(remove);
        QVERIFY(blue.blue() > blue.red());
        QVERIFY(std::abs(clear.red()-clear.blue()) < 3);
        QCOMPARE(dialog.selection(), selection);
        dialog.findChild<QPushButton *>("selectionUndo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.busy(), 10000);
        QCOMPARE(dialog.selection().front().raster.pixels->at(60*200+75), 255);
        dialog.findChild<QPushButton *>("selectionRedo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.busy(), 10000);
        QCOMPARE(dialog.selection(), selection);
    }
    void repair_layer_roundtrip() {
        if (!QFileInfo::exists(workflowPhoto()))
            QSKIP("A local workflow RAW is required");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1232, 760);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        auto edits = window.edits();
        const auto size = window.viewport()->imageSize();
        const auto frame = spatial_frame(window.lastResult().metadata);
        const int orientation = window.lastResult().metadata.value("orientation_libraw", 0);
        MaskShape object;
        object.kind = "raster";
        object.anchored = true;
        object.space = {edits.lens, edits.ca, edits.geometry, orientation};
        object.points = {{0,0}, {float(size.width),float(size.height)}};
        object.source = {2, 1, true, std::make_shared<const std::vector<float>>(std::initializer_list<float>{10,-10}),
                        {200,120,std::make_shared<const std::vector<unsigned char>>(24000,128)}};
        object.source.matte = {200,120,std::make_shared<const std::vector<unsigned char>>(24000,110)};
        object.source.matte_radius = 64;
        object.edges.use_matte = true;
        object.raster = refine_mask(object.source, object.edges, object.feathering);
        MaskGroup group;
        group.shapes = {object};
        edits.masks = {group};
        EditLayer layer;
        layer.name = "Independent repair";
        layer.adjustments.masks = {group};
        edits.layers = {layer};
        edits.geometry.enabled = true;
        edits.geometry.quarter_turns = 1;
        edits.geometry.top = .1f;
        edits.geometry.bottom = .9f;
        window.changeEdits(edits, "Crop and rotate layer test");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        window.findChild<QListWidget *>("editLayerList")->setCurrentRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        window.findChild<AdjustmentPanel *>()->showLocal();
        auto *panel = window.findChild<MaskPanel *>();
        panel->select(group.id, object.id);
        panel->findChild<QTabWidget *>("maskProperties")->setCurrentIndex(1);
        auto *repair = panel->findChild<QPushButton *>("repairSelection");
        QVERIFY(repair && repair->isEnabled() && repair->isVisible());
        repair->click();
        auto *dialog = window.findChild<SegmentationDialog *>();
        QVERIFY(dialog && !dialog->findChild<ModelDialog *>());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy() && dialog->selection().size() == 1, 30000);
        auto *canvas = dialog->viewport();
        dialog->findChild<QSpinBox *>("selectionRadius")->setValue(180);
        MaskGeometry cropped(frame, {edits.lens, edits.ca, edits.geometry, orientation});
        const auto center = cropped.outof(object.space, {size.width * .7f, size.height * .5f});
        const auto point = canvas->widgetAt({center[0], center[1]}).toPoint();
        QVERIFY(canvas->rect().contains(point));
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, point);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        const auto draft = dialog->selection();
        QCOMPARE(draft.size(), 1u);
        const auto &adjusted = draft.front();
        QVERIFY(adjusted.source.repairs.empty());
        QCOMPARE(adjusted.source.matte_repairs.size(), 1u);
        QCOMPARE(adjusted.raster.pixels->at(60*200+140), 255);
        QVERIFY(adjusted.edges.use_matte);
        QCOMPARE(adjusted.source.matte, object.source.matte);
        const auto &stroke = adjusted.source.matte_repairs.front();
        // Independently verify every outside pixel, including partial coverage.
        for (int y=0; y<120; ++y)
            for (int x=0; x<200; ++x) {
                const auto dx = (x + .5 - stroke.points[0].x) / stroke.radius_x;
                const auto dy = (y + .5 - stroke.points[0].y) / stroke.radius_y;
                QCOMPARE(adjusted.raster.pixels->at(y*200+x), dx*dx+dy*dy <= 1. ? 255 : 110);
            }
        dialog->findChild<QPushButton *>("selectionUndo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QCOMPARE(dialog->selection().front().source.matte, object.source.matte);
        QVERIFY(dialog->selection().front().edges.use_matte);
        dialog->findChild<QPushButton *>("selectionRedo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QCOMPARE(dialog->selection(), draft);
        dialog->findChild<QPushButton *>("selectionApply")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        const auto after = window.edits();
        QCOMPARE(after.masks, edits.masks);
        QCOMPARE(after.layers.front().adjustments.masks.front().shapes, draft);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QCOMPARE(window.edits(), edits);
        window.undoStack()->redo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("repaired.rawproc.json");
        QVERIFY(window.saveProject(path));
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QCOMPARE(window.edits(), after);
        QCOMPARE(errors.count(), 0);
    }
    void matte_consent_on_repair() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto previous = qgetenv("RAWDEV_VITMATTE_DIRECTORY");
        const auto restore = qScopeGuard([&] {
            if (previous.isNull())
                qunsetenv("RAWDEV_VITMATTE_DIRECTORY");
            else
                qputenv("RAWDEV_VITMATTE_DIRECTORY", previous);
        });
        qputenv("RAWDEV_VITMATTE_DIRECTORY", tmp.path().toUtf8());
        Viewport presentation;
        Result photo;
        photo.metadata = {{"width", 200}, {"height", 120}, {"orientation_libraw", 0}};
        photo.processed = std::make_shared<Image>(200, 120);
        MaskShape shape;
        shape.kind = "raster";
        shape.anchored = true;
        shape.points = {{0,0}, {200,120}};
        shape.source = {2, 1, true, std::make_shared<const std::vector<float>>(std::initializer_list<float>{10,-10}),
                        {200,120,std::make_shared<const std::vector<unsigned char>>(24000,128)}};
        shape.raster = refine_mask(shape.source, {}, {});
        SegmentationDialog dialog(photo, {}, &presentation, nullptr, shape);
        prepareTestWindow(dialog);
        dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.busy() && dialog.selection().size() == 1, 10000);
        const auto saved = dialog.selection();
        QVERIFY(!dialog.findChild<ModelDialog *>());
        auto *run = dialog.findChild<QPushButton *>("runVitMatte");
        QVERIFY(run && run->isEnabled());
        run->click();
        auto *install = dialog.findChild<ModelDialog *>();
        auto *store = dialog.findChild<ModelStore *>();
        QVERIFY(install && store && install->isVisible());
        QCOMPARE(store->package().id, vitmatte_model_download().id);
        QCOMPARE(store->state(), ModelStore::State::Missing);
        QCOMPARE(store->received(), 0);
        QVERIFY(!QFile::exists(store->weightsPath()));
        install->reject();
        QTRY_VERIFY(!dialog.busy());
        QCOMPARE(dialog.selection(), saved);
        QVERIFY(dialog.findChild<QPushButton *>("selectionApply")->isEnabled());
    }
    void vitmatte_bands() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_VITMATTE"))
            QSKIP("Opt-in verified local ViTMatte test");
        const auto directory = QDir(qEnvironmentVariable("RAWDEV_VITMATTE_DIRECTORY"));
        const auto path = ModelStore(directory.path(), vitmatte_model_download()).weightsPath();
        QElapsedTimer timer;
        timer.start();
        VitMatte model(path);
        qInfo() << "Verified ViTMatte session ms" << timer.restart();
        constexpr int w = 1180, h = 320;
        QImage image(w, h, QImage::Format_RGB888);
        auto data = std::make_shared<std::vector<unsigned char>>(w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int red = std::clamp((x - w / 2 + 10) * 12, 0, 255);
                image.setPixelColor(x, y, QColor(red, 80, 255 - red));
                (*data)[y*w+x] = x >= w / 2 ? 255 : 0;
            }
        const RasterMask seed{w, h, data};
        for (int band : {16, 64, 160}) {
            int complete = 0;
            auto result = model.refine(image, seed, band, {}, [&](int done, int) { complete = done; });
            QCOMPARE(complete, 2);
            int soft = 0;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const auto value = result.pixels->at(y*w+x);
                    if (std::abs(x-w/2) > band)
                        QCOMPARE(value, data->at(y*w+x));
                    soft += value > 0 && value < 255;
                }
            QVERIFY(soft > 0);
            qInfo() << "Band" << band << "soft pixels" << soft << "two tiles ms" << timer.restart();
        }
        bool stop = false;
        QVERIFY_THROWS_EXCEPTION(Cancelled, model.refine(image, seed, 16, [&] { return stop; },
            [&](int done, int) { stop = done == 1; }));
        auto thin = std::make_shared<std::vector<unsigned char>>(310*245, 0);
        for (int y = 10; y < 210; ++y)
            std::fill_n(thin->data() + y*310 + 110, 18, 255);
        const auto result = model.refine(image.copy(0,0,310,245), {310,245,thin}, 160, {}, {});
        QCOMPARE(result.pixels->at(100*310+119), 255);
        QCOMPARE(result.pixels->at(100*310+300), 0);
    }
    void vitmatte_tiles() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_MATTE_REFERENCE"))
            QSKIP("Requires the separate ViTMatte lab reference");
        const QDir folder(qEnvironmentVariable("RAWDEV_TEST_MATTE_REFERENCE"));
        QImage rgb(folder.filePath("image.png"));
        const auto binary = QImage(folder.filePath("sam.png")).convertToFormat(QImage::Format_Grayscale8);
        const auto expected = QImage(folder.filePath("ref160.png")).convertToFormat(QImage::Format_Grayscale16);
        QVERIFY(!rgb.isNull() && expected.size() == rgb.size() && binary.size() == rgb.size());
        auto pixels = std::make_shared<std::vector<unsigned char>>(size_t(rgb.width())*rgb.height());
        for (int row = 0; row < rgb.height(); ++row)
            std::copy_n(binary.constScanLine(row), rgb.width(), pixels->data()+size_t(row)*rgb.width());
        const RasterMask seed{rgb.width(),rgb.height(),pixels};
        const QDir models(qEnvironmentVariable("RAWDEV_VITMATTE_DIRECTORY"));
        VitMatte engine(ModelStore(models.path(), vitmatte_model_download()).weightsPath());
        int complete = 0, total = 0;
        QElapsedTimer clock;
        clock.start();
        const auto answer = engine.refine(rgb, seed, 160, {}, [&](int done,int count) {
            complete = done;
            total = count;
        });
        QVERIFY(total > 2 && complete == total);
        double error = 0;
        size_t samples = 0;
        for (int row = 0; row < rgb.height(); ++row) {
            const auto *truth = reinterpret_cast<const quint16 *>(expected.constScanLine(row));
            for (int col = 0; col < rgb.width(); ++col) {
                const double alpha = answer.pixels->at(size_t(row)*rgb.width()+col)/255.;
                if ((truth[col] > 0 && truth[col] < 65535) || (alpha > 0 && alpha < 1)) {
                    error += std::abs(alpha-truth[col]/65535.);
                    ++samples;
                }
            }
        }
        QVERIFY(samples > 20000);
        qInfo() << "ViTMatte tiles" << total << "ms" << clock.elapsed() << "soft pixels" << samples
                << "MAE vs lab BF16" << error/samples;
        QVERIFY(error/samples < .025);
        auto thin = std::make_shared<std::vector<unsigned char>>(310*245, 0);
        for (int row = 12; row < 206; ++row)
            std::fill_n(thin->data() + row*310 + 110, 18, 255);
        const auto narrow = engine.refine(rgb.copy(0,0,310,245), {310,245,thin}, 160, {}, [](int,int) {});
        QCOMPARE(narrow.pixels->at(100*310+119), 255);
        QCOMPARE(narrow.pixels->at(100*310+300), 0);
    }
    void segmentation_workflow() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_SAM"))
            QSKIP("Opt-in model inference test");
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto model = qEnvironmentVariable(
            "RAWDEV_TEST_MODEL_DIRECTORY", root.filePath("output/segmentation-validation/first-install"));
        QVERIFY(QFile::exists(model + "/model.safetensors"));
        const auto previous = qgetenv("RAWDEV_MODEL_DIRECTORY");
        const auto restore = qScopeGuard([&] { qputenv("RAWDEV_MODEL_DIRECTORY", previous); });
        qputenv("RAWDEV_MODEL_DIRECTORY", model.toUtf8());
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1500, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto initial = window.edits();
        MaskGroup original;
        MaskShape originalShape;
        originalShape.points = {{100, 100}, {400, 400}};
        original.shapes = {originalShape};
        initial.masks = {original};
        window.changeEdits(initial, "Existing mask");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        original = window.edits().masks.front();
        auto *action = window.findChild<QAction *>("selectObject");
        QVERIFY(action && action->isEnabled());
        action->trigger();
        QVERIFY(!window.findChild<ModelDialog *>());
        SegmentationDialog *dialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((dialog = window.findChild<SegmentationDialog *>()), 30000);
        if (!native_presentation_available()) {
            QVERIFY(!window.lastResult().gpu_frame);
            QVERIFY(window.lastResult().selection_image);
        }
        auto *canvas = dialog->viewport();
        int ticks = 0;
        QTimer heartbeat;
        heartbeat.setInterval(20);
        connect(&heartbeat, &QTimer::timeout, this, [&] { ++ticks; });
        heartbeat.start();
        QTest::qWait(100);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 120000);
        auto *status = dialog->findChild<QLabel *>("selectionStatus");
        QVERIFY2(status->text().contains("GPU"), qPrintable(status->text() + status->toolTip()));
        QVERIFY(ticks > 5);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->widgetAt({2500, 3500}).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        auto shapes = dialog->selection();
        QVERIFY(!shapes.empty());
        QCOMPARE(shapes[0].kind, std::string("raster"));
        QVERIFY(std::count(shapes[0].raster.pixels->begin(), shapes[0].raster.pixels->end(), 255) > 1000);
        // Exercise the real selection and its modeless edge editor. Editing
        // a numeric cell must not accept the selection or invoke Help.
        dialog->findChild<QPushButton *>("selectionEdges")->click();
        auto *settings = dialog->findChild<MaskEdgeControls *>();
        QVERIFY(settings && settings->isVisible());
        auto *edgeWindow = settings->window();
        auto *diameter = settings->findChild<QDoubleSpinBox *>("edgeHoleSize");
        QVERIFY(diameter && diameter->isEnabled());
        QApplication::setActiveWindow(edgeWindow);
        diameter->setFocus();
        QTRY_VERIFY(diameter->hasFocus());
        diameter->selectAll();
        QTest::keyClicks(diameter, "137.5");
        QTest::keyClick(diameter, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QVERIFY(!settings->findChild<QDialog *>("maskEdgeHelp"));
        QVERIFY(edgeWindow->isVisible() && dialog->isVisible());
        QVERIFY(!dialog->selection().empty());
        QCOMPARE(dialog->selection().front().edges.hole_size, 137.5f);
        diameter->selectAll();
        QTest::keyClicks(diameter, "86");
        QTest::mouseClick(settings, Qt::LeftButton, Qt::NoModifier, QPoint(2,2));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
        QVERIFY(!dialog->selection().empty());
        QCOMPARE(dialog->selection().front().edges.hole_size,86.f);
        settings->findChild<QPushButton *>("edgeHelp")->click();
        auto *helper = settings->findChild<QDialog *>("maskEdgeHelp");
        QVERIFY(helper);
        helper->close();
        QVERIFY(edgeWindow->isVisible() && dialog->isVisible());
        edgeWindow->close();
        QApplication::setActiveWindow(dialog);
        for (int i = 0; i < 2; ++i) {
            dialog->findChild<QPushButton *>("selectionUndo")->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
        }
        QCOMPARE(dialog->selection(),shapes);
        auto *showOverlays = dialog->findChild<QCheckBox *>("selectionShowOverlays");
        QVERIFY(showOverlays);
        const auto maskBeforeHide = shapes;
        showOverlays->setChecked(false);
        QVERIFY(!canvas->overlaysVisible() && !window.viewport()->overlaysVisible());
        QVERIFY(!window.findChild<QAction *>("showOverlays")->isChecked());
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->widgetAt({2500, 3500}).toPoint());
        QVERIFY(!dialog->busy());
        QVERIFY(dialog->selection() == maskBeforeHide);
        QApplication::setActiveWindow(dialog);
        QTest::keyClick(canvas, Qt::Key_H, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(canvas->overlaysVisible(), 1000);
        QVERIFY(showOverlays->isChecked() && window.viewport()->overlaysVisible());
        auto *tool = dialog->findChild<QComboBox *>("selectionTool");
        auto *candidate = dialog->findChild<QComboBox *>("selectionCandidate");
        auto *lock = dialog->findChild<QLabel *>("selectionSamLocked");
        QVERIFY(candidate && lock);
        const auto pointToolEnabled = [&](int index) {
            return tool->model()->flags(tool->model()->index(index, 0)).testFlag(Qt::ItemIsEnabled);
        };
        QVERIFY(candidate->isEnabled() && pointToolEnabled(0) && pointToolEnabled(1));
        tool->setCurrentIndex(3);
        dialog->findChild<QSpinBox *>("selectionRadius")->setValue(100);
        const auto a = canvas->widgetAt({2200, 3200}).toPoint(), b = canvas->widgetAt({2400, 3200}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, a);
        QTest::mouseMove(canvas, b);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, b);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        shapes = dialog->selection();
        QCOMPARE(shapes.size(), size_t(1));
        QCOMPARE(shapes.front().source.repairs.size(), 1u);
        QVERIFY(shapes.front().source.repairs.front().erase);
        QVERIFY(shapes.front().source.paint_input && lock->isVisible() && !candidate->isEnabled());
        QVERIFY(!pointToolEnabled(0) && !pointToolEnabled(1) && pointToolEnabled(2) && pointToolEnabled(3));
        dialog->findChild<QPushButton *>("selectionUndo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QVERIFY(candidate->isEnabled() && pointToolEnabled(0) && pointToolEnabled(1));
        QCOMPARE(dialog->selection(),maskBeforeHide);
        dialog->findChild<QPushButton *>("selectionRedo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QVERIFY(!candidate->isEnabled() && !pointToolEnabled(0));
        QCOMPARE(dialog->selection(),shapes);
        const auto at = [](const MaskShape &mask, int col, int row) {
            return mask.raster.pixels->at(size_t(row)*mask.raster.width+col);
        };
        QCOMPARE(at(shapes.front(), 2300, 3200), 0);
        tool->setCurrentIndex(2);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->widgetAt({500, 700}).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        shapes = dialog->selection();
        QCOMPARE(shapes.size(), 1u);
        const auto repairs = shapes.front().source.repairs;
        QCOMPARE(repairs.size(), 2u);
        QCOMPARE(at(shapes.front(), 500, 700), 255);
        dialog->findChild<QPushButton *>("clearSelectionRepairs")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QCOMPARE(dialog->selection(), maskBeforeHide);
        QVERIFY(!lock->isVisible() && candidate->isEnabled() && pointToolEnabled(0) && pointToolEnabled(1));
        dialog->findChild<QPushButton *>("selectionUndo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QCOMPARE(dialog->selection(), shapes);
        QVERIFY(lock->isVisible() && !candidate->isEnabled());
        const int originalChoice = candidate->currentIndex();
        candidate->setCurrentIndex((originalChoice + 1) % 4);
        QCOMPARE(candidate->currentIndex(), originalChoice);
        tool->setCurrentIndex(0);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::AltModifier, canvas->widgetAt({1500, 1000}).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QCOMPARE(dialog->selection(), shapes);
        QVERIFY(dialog->selection().front().source.repairs == repairs);
        QCOMPARE(at(dialog->selection().front(), 500, 700), 255);
        QCOMPARE(at(dialog->selection().front(), 2300, 3200), 0);
        dialog->findChild<QPushButton *>("selectionUndo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        dialog->findChild<QPushButton *>("selectionRedo")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        const bool testMatte = qEnvironmentVariableIsSet("RAWDEV_TEST_VITMATTE");
        if (testMatte) {
            const auto before = dialog->selection();
            auto *run = dialog->findChild<QPushButton *>("runVitMatte");
            auto *band = dialog->findChild<QComboBox *>("vitMatteWidth");
            auto *toggle = dialog->findChild<QCheckBox *>("useVitMatte");
            QVERIFY(run && run->isEnabled() && band && toggle);
            band->setCurrentIndex(band->findData(160));
            run->click();
            // A cold Core ML compilation can precede the full-resolution tiles.
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 240000);
            QVERIFY2(toggle->isChecked(),qPrintable(status->text()));
            const auto refined = dialog->selection();
            QCOMPARE(refined.size(),1u);
            const auto &shape = refined.front();
            QCOMPARE(shape.source.matte_radius,160);
            QVERIFY(shape.source.matte.pixels && shape.edges.use_matte);
            QCOMPARE(shape.source.repairs,repairs);
            QVERIFY(shape.source.paint_input);
            QCOMPARE(shape.raster, shape.source.matte);
            const auto seed = refine_mask(shape.source, {}, {});
            QCOMPARE(seed.pixels->at(size_t(700)*seed.width + 500), 255);
            QCOMPARE(seed.pixels->at(size_t(3200)*seed.width + 2300), 0);
            QVERIFY(!candidate->isEnabled() && !pointToolEnabled(0));
            auto *clear = dialog->findChild<QPushButton *>("clearSelectionRepairs");
            QVERIFY(!clear->isEnabled());
            tool->setCurrentIndex(3);
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->widgetAt({500,700}).toPoint());
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            tool->setCurrentIndex(2);
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->widgetAt({2300,3200}).toPoint());
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            const auto touched = dialog->selection();
            QCOMPARE(touched.size(),1u);
            const auto &touch = touched.front();
            QVERIFY(toggle->isChecked() && touch.edges.use_matte && clear->isEnabled());
            QCOMPARE(touch.source.repairs, repairs);
            QCOMPARE(touch.source.matte, shape.source.matte);
            QCOMPARE(touch.source.matte_repairs.size(),2u);
            QCOMPARE(at(touch,500,700),0);
            QCOMPARE(at(touch,2300,3200),255);
            QCOMPARE(touch.raster,apply_repairs(shape.raster,touch.source.matte_repairs));
            clear->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            QCOMPARE(dialog->selection(),refined);
            dialog->findChild<QPushButton *>("selectionUndo")->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            QCOMPARE(dialog->selection(),touched);
            QVERIFY(!candidate->isEnabled() && !pointToolEnabled(0));
            toggle->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            QCOMPARE(dialog->selection().front().raster,before.front().raster);
            dialog->findChild<QPushButton *>("selectionUndo")->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            QCOMPARE(dialog->selection(),touched);
            run->click();
            QVERIFY(dialog->busy());
            run->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(),30000);
            QCOMPARE(dialog->selection(),touched);
        }
        QImage shot = dialog->grab().toImage();
        {
            QPainter p(&shot);
            p.drawImage(canvas->mapTo(dialog, QPoint()), canvas->sdrSnapshot());
        }
        QTemporaryDir projectFolder;
        QVERIFY(projectFolder.isValid());
        QVERIFY(shot.save(qEnvironmentVariable("RAWDEV_REPAIR_SHOT", projectFolder.filePath("selection-workspace.png"))));
        qInfo() << status->text();
        auto *apply = dialog->findChild<QPushButton *>("selectionApply");
        QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), 30000);
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT((window.edits().masks.size() == 2 && !window.busy()) || !errors.isEmpty(), 30000);
        QVERIFY(errors.isEmpty());
        QCOMPARE(window.edits().masks.size(), size_t(2));
        QVERIFY(window.edits().masks.front() == original);
        QCOMPARE(window.edits().masks.back().shapes.size(), size_t(1));
        const auto expected = window.edits();
        const auto project = projectFolder.filePath("segmented.rawproc.json");
        QVERIFY(window.saveProject(project));
        const auto compact = projectFolder.filePath("segmented.rawproc");
        QVERIFY(window.saveProject(compact));
        auto packed = readProjectFile(compact);
        QCOMPARE(edits_from_json(packed.document.at("edits"), packed.planes), expected);
        qInfo() << "Real selection legacy edit bytes" << edits_to_json(expected).dump().size()
                << "compact project" << QFileInfo(compact).size() << "JSON project" << QFileInfo(project).size();
        const auto modelDir = qgetenv("RAWDEV_VITMATTE_DIRECTORY");
        const auto resetDir = qScopeGuard([&] {
            if (modelDir.isNull())
                qunsetenv("RAWDEV_VITMATTE_DIRECTORY");
            else
                qputenv("RAWDEV_VITMATTE_DIRECTORY",modelDir);
        });
        if (testMatte)
            qputenv("RAWDEV_VITMATTE_DIRECTORY",projectFolder.path().toUtf8());
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == expected);
        auto *masks = window.findChild<MaskPanel *>();
        QVERIFY(masks);
        masks->select(expected.masks.back().id, expected.masks.back().shapes.front().id);
        auto *repair = masks->findChild<QPushButton *>("repairSelection");
        QVERIFY(repair && !repair->isHidden());
        repair->click();
        QTRY_VERIFY_WITH_TIMEOUT((dialog = window.findChild<SegmentationDialog *>()), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy() && !dialog->selection().empty(), 30000);
        QCOMPARE(dialog->selection().front().source.repairs, repairs);
        auto *repairCanvas = dialog->viewport();
        if (testMatte) {
            QCOMPARE(dialog->selection().front().source.matte_repairs.size(),2u);
            QCOMPARE(at(dialog->selection().front(),500,700),0);
            QVERIFY(dialog->selection().front().edges.use_matte);
        }
        const QPointF fill = testMatte ? QPointF(500,700) : QPointF(2300,3200);
        QTest::mouseClick(repairCanvas, Qt::LeftButton, Qt::NoModifier, repairCanvas->widgetAt(fill).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->busy(), 30000);
        QCOMPARE(at(dialog->selection().front(), int(fill.x()), int(fill.y())), 255);
        if (testMatte)
            QVERIFY(dialog->selection().front().edges.use_matte);
        dialog->findChild<QPushButton *>("selectionApply")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits().masks.size(), 2u);
        QCOMPARE(window.edits().masks.front(), original);
        QCOMPARE(window.edits().masks.back().shapes.size(), 1u);
        QCOMPARE(at(window.edits().masks.back().shapes.front(), 2300, 3200), 255);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
        QCOMPARE(window.edits(), expected);
        masks->findChild<QPushButton *>("maskEdges")->click();
        auto *edgeDialog = window.findChild<MaskEdgeDialog *>("maskEdgeDialog");
        QVERIFY(edgeDialog);
        auto *edgeWidth = edgeDialog->findChild<QDoubleSpinBox *>("edgeFeatherWidth");
        QVERIFY(edgeWidth);
        if (testMatte) {
            auto *matte = edgeDialog->findChild<QCheckBox *>("edgeUseMatte");
            QVERIFY(matte && matte->isChecked() && !edgeWidth->isEnabled());
            matte->click();
            QTRY_VERIFY_WITH_TIMEOUT(!edgeDialog->busy() && !window.busy(),30000);
            QVERIFY(edgeWidth->isEnabled());
            QVERIFY(!window.edits().masks.back().shapes.front().edges.use_matte);
            window.undoStack()->undo();
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),30000);
            QCOMPARE(window.edits(),expected);
            return;
        }
        QTest::keyClick(edgeWidth, Qt::Key_H, Qt::ControlModifier);
        QVERIFY(!window.viewport()->overlaysVisible());
        QTest::keyClick(edgeWidth, Qt::Key_H, Qt::ControlModifier);
        QVERIFY(window.viewport()->overlaysVisible());
        QElapsedTimer edgeTime;
        edgeTime.start();
        edgeWidth->setValue(9);
        QTRY_VERIFY_WITH_TIMEOUT(!edgeDialog->busy() && !window.busy() &&
                                     window.edits().masks.back().shapes.front().feathering.end == 9,
                                 30000);
        qInfo() << "Reopened edge adjustment ms" << edgeTime.elapsed();
        const auto adjusted = window.edits();
        QVERIFY(adjusted.masks.back().shapes.front().source == expected.masks.back().shapes.front().source);
        QCOMPARE(at(adjusted.masks.back().shapes.front(), 2300, 3200), 0);
        QCOMPARE(at(adjusted.masks.back().shapes.front(), 500, 700), 255);
        QVERIFY(window.saveProject(projectFolder.filePath("refined.rawproc.json")));
        edgeWidth->setValue(11);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!edgeDialog->busy() && !window.busy(), 30000);
        QTest::qWait(250);
        QVERIFY(window.edits() == expected); // Undo cancels a pending edge change instead of reviving it.
        edgeDialog->close();
        auto edits = expected;
        edits.masks.back().grade.exposure = -1;
        window.changeEdits(edits, "Selected exposure");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.lastResult().gpu);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
        QVERIFY(window.edits() == expected);
    }
    void numeric_commit_data() {
        QTest::addColumn<int>("action");
        QTest::newRow("Return") << 0;
        QTest::newRow("keypad Enter") << 1;
        QTest::newRow("click on label") << 2;
        QTest::newRow("Tab") << 3;
    }
    void numeric_commit() {
        QFETCH(int, action);
        QDialog dialog;
        prepareTestWindow(dialog);
        auto *layout = new QVBoxLayout(&dialog);
        auto *edges = new MaskEdgeControls(&dialog);
        layout->addWidget(edges);
        edges->setSettings({}, {true, true, 12, 8, .7f}, true);
        auto *hole = edges->findChild<QDoubleSpinBox *>("edgeHoleSize");
        auto *help = edges->findChild<QPushButton *>("edgeHelp");
        auto *label = new QLabel("Blank area", &dialog);
        label->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(label);
        dialog.show();
        QApplication::setActiveWindow(&dialog);
        hole->setFocus();
        QTRY_VERIFY(hole->hasFocus());
        int edits = 0, helps = 0;
        connect(edges, &MaskEdgeControls::changed, &dialog, [&](const auto &, const auto &) { ++edits; });
        connect(help, &QPushButton::clicked, &dialog, [&] { ++helps; });
        hole->selectAll();
        QTest::keyClicks(hole, "137.5");
        QCOMPARE(edits, 0);
        if (action == 2)
            QTest::mouseClick(label, Qt::LeftButton);
        else
            QTest::keyClick(hole, action == 0 ? Qt::Key_Return : action == 1 ? Qt::Key_Enter : Qt::Key_Tab);
        QApplication::processEvents();
        QCOMPARE(edges->edges().hole_size, 137.5f);
        QCOMPARE(edits, 1);
        QCOMPARE(helps, 0);
        QVERIFY(dialog.isVisible() && !edges->findChild<QDialog *>("maskEdgeHelp"));
    }
    void edge_commit_on_close() {
        MaskShape shape;
        shape.points = {{10, 10}, {80, 80}};
        auto *dialog = new MaskEdgeDialog(shape);
        prepareTestWindow(*dialog);
        dialog->show();
        QApplication::setActiveWindow(dialog);
        auto *width = dialog->findChild<QDoubleSpinBox *>("edgeFeatherWidth");
        width->setFocus();
        QTRY_VERIFY(width->hasFocus());
        auto committed = std::make_shared<std::vector<MaskShape>>();
        connect(dialog, &MaskEdgeDialog::edited, this, [committed](const auto &s) { committed->push_back(s); });
        width->selectAll();
        QTest::keyClicks(width, "19");
        QPointer<MaskEdgeDialog> alive = dialog;
        dialog->close();
        QTRY_COMPARE_WITH_TIMEOUT(committed->size(), 1u, 3000);
        QTRY_VERIFY(!alive);
        QCOMPARE(committed->front().feathering.start, -19.f);
    }
    void edge_controls() {
        MaskEdgeControls controls;
        prepareTestWindow(controls);
        controls.resize(440, 640);
        controls.setSettings({true, -6, 2, "smooth", true}, {true, true, 12, 8, .7f}, true);
        controls.show();
        auto *width = controls.findChild<QDoubleSpinBox *>("edgeFeatherWidth");
        auto *placement = controls.findChild<QComboBox *>("edgeFeatherPlacement");
        auto *start = controls.findChild<QDoubleSpinBox *>("edgeFeatherStart"),
             *end = controls.findChild<QDoubleSpinBox *>("edgeFeatherEnd");
        QCOMPARE(width->value(), 8.);
        QCOMPARE(placement->currentIndex(), 3);
        controls.findChild<QToolButton *>("edgeAdvanced")->click();
        placement->setCurrentIndex(2);
        QCOMPARE(start->value(), 0.);
        QCOMPARE(end->value(), 8.);
        width->setValue(10);
        QCOMPARE(end->value(), 10.);
        placement->setCurrentIndex(1);
        QCOMPARE(start->value(), -5.);
        QCOMPARE(end->value(), 5.);
        start->setValue(-6);
        end->setValue(2);
        QCOMPARE(width->value(), 8.);
        QCOMPARE(placement->currentIndex(), 3);
        controls.showHelp();
        auto *helper = controls.findChild<QDialog *>("maskEdgeHelp");
        QVERIFY(helper);
        auto *curve = controls.findChild<QComboBox *>("edgeFeatherCurve");
        curve->setCurrentIndex(1);
        QVERIFY(helper->findChild<QLabel *>("featherCurveDetail")->text().contains("25.0%"));
        QCOMPARE(controls.feather().start, -6.f);
        QCOMPARE(controls.feather().end, 2.f);
        curve->setCurrentIndex(0);
        start->setValue(0);
        end->setValue(7);
        QTest::qWait(100);
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        QDir().mkpath(root.filePath("output/edge-validation"));
        QVERIFY(helper->grab().save(root.filePath("output/edge-validation/helper.png")));
        QVERIFY(controls.grab().save(root.filePath("output/edge-validation/controls.png")));
        for (auto *n : controls.findChildren<QDoubleSpinBox *>())
            if (n->isVisible())
                QVERIFY(controls.rect().contains(QRect(n->mapTo(&controls, QPoint()), n->size())));
        helper->close();
        MaskShape shape;
        shape.points = {{10, 10}, {80, 80}};
        auto *dialog = new MaskEdgeDialog(shape);
        prepareTestWindow(*dialog);
        dialog->show();
        bool emitted = false;
        MaskShape latest;
        connect(dialog, &MaskEdgeDialog::edited, this, [&](const auto &s) {
            latest = s;
            emitted = true;
        });
        dialog->findChild<QComboBox *>("edgeFeatherPlacement")->setCurrentIndex(2);
        dialog->findChild<QDoubleSpinBox *>("edgeFeatherWidth")->setValue(7);
        QTRY_VERIFY_WITH_TIMEOUT(emitted && !dialog->busy(), 5000);
        QCOMPARE(latest.feathering.start, 0.f);
        QCOMPARE(latest.feathering.end, 7.f);
        emitted = false;
        dialog->findChild<QCheckBox *>("edgeFeatherEnabled")->setChecked(false);
        QTRY_VERIFY_WITH_TIMEOUT(emitted && !dialog->busy(), 5000);
        QCOMPARE(mask_weight(latest, 20, 20), 1.f);
        QVERIFY(!latest.feathering.enabled && latest.feathering.configured);
        dialog->close();
        MaskPanel panel;
        MaskShape brush;
        brush.kind = "brush";
        brush.points = {{20, 20}};
        brush.radius = 20;
        brush.feather = 5;
        brush.feathering = {true, 0, 7, "smooth", true};
        MaskGroup group;
        group.shapes = {brush};
        Edits edits;
        edits.masks = {group};
        panel.setEdits(edits, true, nlohmann::json::object());
        panel.select(1, 1);
        connect(&panel, &MaskPanel::edited, this, [&](const Edits &e, const QString &) {
            edits = e;
            panel.setEdits(e, true, nlohmann::json::object());
        });
        panel.findChild<QDoubleSpinBox *>("brushSoftness")->setValue(50);
        QCOMPARE(edits.masks[0].shapes[0].feather, 10.f);
        QVERIFY(!edits.masks[0].shapes[0].feathering.enabled &&
                !edits.masks[0].shapes[0].feathering.configured);
        panel.findChild<QPushButton *>("maskEdges")->click();
        auto *brushEdges = panel.findChild<MaskEdgeDialog *>("maskEdgeDialog");
        QVERIFY(brushEdges);
        QCOMPARE(brushEdges->controls()->feather().start, -10.f);
        QCOMPARE(brushEdges->controls()->feather().end, 0.f);
        QVERIFY(brushEdges->controls()->feather().enabled);
        brushEdges->close();
    }
    void raster_gpu() {
        try {
            auto input = std::make_shared<Image>(128, 96);
            std::fill(input->pixels.begin(), input->pixels.end(), Rgb{.3f, .4f, 2.f});
            RawFrame f;
            f.width = 128;
            f.height = 96;
            f.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            f.metadata = {{"orientation_libraw", 0}};
            MaskShape mask;
            mask.kind = "raster";
            mask.points = {{10, 12}, {110, 82}};
            mask.raster.width = 13;
            mask.raster.height = 9;
            auto pixels = std::make_shared<std::vector<unsigned char>>(13 * 9);
            for (size_t i = 0; i < pixels->size(); ++i)
                (*pixels)[i] = uchar((i * 97) % 256);
            mask.raster.pixels = pixels;
            Edits edits;
            MaskGroup group;
            group.shapes = {mask};
            auto second = mask;
            second.id = 2;
            second.operation = "subtract";
            second.points = {{20, 25}, {95, 91}};
            auto extra = std::make_shared<std::vector<unsigned char>>(7 * 5);
            for (size_t i = 0; i < extra->size(); ++i)
                (*extra)[i] = uchar((i * 73) % 256);
            second.raster = {7, 5, extra};
            group.shapes.push_back(second);
            MaskShape vector;
            vector.id = 3;
            vector.kind = "polygon";
            vector.points = {{5, 5}, {70, 12}, {20, 60}};
            vector.feathering = {true, -3, 8, "hold", true};
            group.shapes.push_back(vector);
            vector.id = 4;
            vector.kind = "rectangle";
            vector.operation = "subtract";
            vector.points = {{40, 30}, {78, 62}};
            vector.feathering = {true, 0, 6, "taper", true};
            group.shapes.push_back(vector);
            group.grade.exposure = -2;
            edits.masks = {group};
            GpuProcessor gpu;
            const auto result = gpu.process(input, edits, f, {128, 96, 64, 48, 1}, false, {}, false, true);
            const auto cpu = apply_masks(*input, edits.masks, f);
            float error = 0;
            for (int y = 0; y < 96; ++y) {
                const auto *p = reinterpret_cast<const float *>(result.linear.constScanLine(y));
                for (int x = 0; x < 128; ++x)
                    for (int c = 0; c < 3; ++c)
                        error = std::max(error, std::abs(p[4 * x + c] - cpu.pixels[y * 128 + x][c]));
            }
            QVERIFY2(error < 3e-4, qPrintable(QString("Raster GPU mismatch %1").arg(error)));
        } catch (const std::exception &e) {
            QFAIL(e.what());
        }
    }
    void photo_switching() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const QStringList names{"Building_In_Sunset.ARW", "Lightbulb_In_A_Room.ARW",
                                "Power_Transmission_Tower_With_Clear_Sky.ARW"};
        for (const auto &name : names)
            if (!QFile::exists(root.filePath("TestImages/" + name)))
                QSKIP("Local photo fixtures are unavailable");
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1440, 950);
        window.show();
        auto *files = window.findChild<QListWidget *>("files");
        auto *displayMode = window.findChild<QAction *>("displayMode");
        auto *controller = window.findChild<Controller *>();
        QVERIFY(files && displayMode && controller);
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QSignalSpy stages(controller, &Controller::progressChanged);
        QElapsedTimer eventClock;
        eventClock.start();
        qint64 worstGap = 0, worstToggle = 0;
        QTimer heartbeat;
        heartbeat.setInterval(20);
        connect(&heartbeat, &QTimer::timeout, this,
                [&] { worstGap = std::max(worstGap, eventClock.restart()); });
        heartbeat.start();
        // CTest starts in the build directory. Explicit Open populates the
        // browser before testing click navigation, independent of the cwd.
        QVERIFY(window.openPath(root.filePath("TestImages/" + names[0])));
        nlohmann::json timings = nlohmann::json::array();
        // Return to the first photo as well; photo dimensions and orientation change.
        for (int index : {0, 1, 2, 0}) {
            QListWidgetItem *target = nullptr;
            for (int row = 0; row < files->count(); ++row)
                if (files->item(row)->text() == names[index])
                    target = files->item(row);
            QVERIFY(target);
            QElapsedTimer loading;
            loading.start();
            QTest::mouseClick(files->viewport(), Qt::LeftButton, Qt::NoModifier,
                              files->visualItemRect(target).center());
            QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy() &&
                                         QFileInfo(window.lastResult().request.path).fileName() ==
                                             names[index],
                                     45000);
            timings.push_back({{"photo", names[index].toStdString()}, {"ready_ms", loading.elapsed()}});
            QCOMPARE(errors.count(), 0);
            auto *canvas = window.viewport();
            QTRY_VERIFY_WITH_TIMEOUT(canvas->displayChecked(), 10000);
            QVERIFY2(canvas->gpuActive(), qPrintable(canvas->displayDetails()));
            const auto creations = canvas->rendererCreations();
            canvas->setZoom(1);
            canvas->centerOn(canvas->imageSize().width / 2.0, canvas->imageSize().height / 2.0);
            for (int mode = 0; mode < 4; ++mode) {
                QElapsedTimer toggle;
                toggle.start();
                // Check the new photo before any toggle, then switch three
                // times: the next photo opens in the other display mode.
                if (mode > 0)
                    displayMode->trigger();
                worstToggle = std::max(worstToggle, toggle.elapsed());
                QTest::qWait(25);
                const auto presented = canvas->hdrReadback();
                QCOMPARE(presented.size(), QSize(canvas->view().width, canvas->view().height));
                const int x = presented.width() / 2, y = presented.height() / 2;
                const auto sample = sourceAtPixel(*canvas, *window.lastResult().composed,
                                                  window.lastResult().orientation, x, y);
                QVERIFY(sample.has_value());
                const auto rgb = *sample;
                const auto *out = reinterpret_cast<const float *>(presented.constScanLine(y)) + 4 * x;
                auto expected = rec2020_to_srgb(rgb);
                for (int c = 0; c < 3; ++c) {
                    if (!canvas->hdrActive())
                        expected[c] = std::clamp(expected[c], 0.0f, 1.0f);
                    const float scale = presentationScale(*canvas);
                    // FP16 spacing increases with HDR brightness. Match the
                    // relative precision contract used by the HDR fixture test.
                    QVERIFY2(
                        std::abs(out[c] - expected[c] * scale) <
                            std::max(.001f, std::abs(expected[c] * scale) * .001f),
                        qPrintable(
                            QString(
                                "%1 mode %2 channel %3: actual %4 expected %5; input %6/%7/%8 white scale %9")
                                .arg(names[index])
                                .arg(mode)
                                .arg(c)
                                .arg(out[c], 0, 'g', 9)
                                .arg(expected[c] * scale, 0, 'g', 9)
                                .arg(rgb[0])
                                .arg(rgb[1])
                                .arg(rgb[2])
                                .arg(scale)));
                }
                QCOMPARE(canvas->rendererCreations(), creations);
            }
        }
        QVERIFY(stages.count() >= 4);
        QVERIFY2(worstToggle < 100, qPrintable(QString("Mode click blocked for %1 ms").arg(worstToggle)));
        QVERIFY2(worstGap < 2000, qPrintable(QString("Event loop stalled for %1 ms").arg(worstGap)));
        nlohmann::json result = {{"photos", timings},
                                 {"worst_mode_click_ms", worstToggle},
                                 {"worst_event_loop_gap_ms", worstGap},
                                 {"renderer_creations", window.viewport()->rendererCreations()},
                                 {"single_click_navigation", true},
                                 {"new_pixels_verified_in_both_modes", true},
                                 {"visible_window", !window.testAttribute(Qt::WA_DontShowOnScreen)}};
        QFile record(root.filePath("output/editor-validation/photo-switching.json"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        record.write(QByteArray::fromStdString(result.dump(2) + "\n"));
    }
    void embedded_lens_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        QVERIFY(root.mkpath("output/embedded-optics"));
        const auto building = root.filePath("TestImages/Building_In_Sunset.ARW");
        const auto tower = root.filePath("TestImages/Power_Transmission_Tower_With_Clear_Sky.ARW");
        if (!QFile::exists(building) || !QFile::exists(tower))
            QSKIP("Local RAW fixtures unavailable");
        MainWindow window(false);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1600, 1100);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        QVERIFY(window.openPath(building));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QCOMPARE(window.edits().lens.source, std::string("auto"));
        QCOMPARE(window.lastResult().lens.distortion_source, std::string("Embedded RAW"));
        QCOMPARE(window.lastResult().lens.vignetting_source, std::string("Embedded RAW"));
        QCOMPARE(window.lastResult().lens.ca_source, std::string("Embedded RAW"));
        QVERIFY(window.lastResult().lens.profile_id.empty());
        const auto baseline = window.lastResult().composed;
        auto edits = window.edits();
        edits.lens.enabled = true;
        edits.lens.vignetting = true;
        edits.ca.enabled = true;
        window.changeEdits(edits, "Embedded optical correction");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QVERIFY2(window.lastResult().gpu, qPrintable(window.lastResult().processing_device));
        auto corrected = window.lastResult().composed;
        QVERIFY(difference(*baseline, *corrected)["max_absolute_error"].get<double>() > .01);
        QCOMPARE(corrected->width, 7028);
        QCOMPARE(corrected->height, 4688);
        QVERIFY(window.lastResult().timings.join("\\n").contains("Optics: " + QString::fromStdString(edits.algorithm) + " · GPU"));
        if (qEnvironmentVariableIsSet("RAWDEV_TEST_OPTICS_PHOTO")) {
            auto *slider=window.findChild<QSlider *>("lensVignettingStrengthSlider");
            QVERIFY(slider);
            const int original=slider->value();
            for (int value : {70,50,70,50}) {
                const int position = qRound(slider->maximum() * (value / 100.0));
                if (position == slider->value()) continue;
                QElapsedTimer timer;
                timer.start();
                slider->setValue(position);
                QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
                QCOMPARE(window.edits().lens.vignetting_strength,float(value)/100);
                qInfo() << "UI vignette" << value << "wall / worker ms" << timer.elapsed() << window.lastResult().elapsed_ms;
            }
            slider->setValue(original);
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
            corrected = window.lastResult().composed;
        }
        const auto opticalPasses = window.counters().optical_corrections;
        edits.grade.exposure = .5f;
        window.changeEdits(edits, "Exposure after lens correction");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.counters().optical_corrections, opticalPasses);
        QCOMPARE(window.lastResult().composed, corrected);
        const auto project = root.filePath("output/embedded-optics/embedded-lens.rawproc.json");
        QVERIFY(window.saveProject(project));
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QVERIFY(window.edits() == edits);
        QVERIFY(window.lastResult().composed->pixels == corrected->pixels);
        window.findChild<QListWidget *>("adjustmentList")->setCurrentRow(9);
        // Let the newly shown page lay out its multi-line status before capture.
        QTest::qWait(50);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.findChild<QLabel *>("lensStatus")->text().contains("146 mm"));
        auto *lensLabel = window.findChild<QLabel *>("lensStatus");
        QTRY_VERIFY_WITH_TIMEOUT(lensLabel->height() >= lensLabel->heightForWidth(lensLabel->width()), 5000);
        auto *fallback = window.findChild<QComboBox *>("lensProfile");
        QVERIFY(lensLabel->mapTo(&window, QPoint(0, lensLabel->height())).y() <=
                fallback->mapTo(&window, QPoint()).y());
        QVERIFY(
            sdrWindowSnapshot(window).save(root.filePath("output/embedded-optics/editor-embedded-lens.png")));
        // A small native crop keeps the verified export inexpensive while still
        // exercising embedded optics -> GPU preview -> CPU export equivalence.
        edits.geometry.enabled = true;
        edits.geometry.left = .45f;
        edits.geometry.right = .55f;
        edits.geometry.top = .3f;
        edits.geometry.bottom = .4f;
        window.changeEdits(edits, "Crop corrected export");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(
            window.exportTo(root.filePath("output/embedded-optics/corrected-crop.exr"), Request::Kind::Exr));
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), 1, 90000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        const auto exported =
            read_exr(native_path(root.filePath("output/embedded-optics/corrected-crop.exr")));
        QCOMPARE(exported.width, window.viewport()->imageSize().width);
        const auto firstTables = window.lastResult().metadata.at("embedded_lens").at("distortion");
        QVERIFY(window.openPath(tower));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.lastResult().lens.description.find("200 mm") != std::string::npos);
        QCOMPARE(window.lastResult().lens.distortion_source, std::string("Embedded RAW"));
        QVERIFY(window.lastResult().metadata.at("embedded_lens").at("distortion") != firstTables);
        QCOMPARE(errors.count(), 0);
    }
    void gpu_lens_correction() {
        GpuProcessor gpu;
        RawFrame frame;
        frame.width = 514;
        frame.height = 770;
        frame.camera_to_srgb = {{{1.2, -.1, -.1}, {-.15, 1.25, -.1}, {.03, -.12, 1.09}}};
        frame.metadata = {{"camera_make", "Sony"},
                          {"camera_model", "ILCE-7M2"},
                          {"lens_model", "FE 24-105mm f/4 G OSS"},
                          {"focal_length_mm", 24.},
                          {"aperture", 4.}};
        auto source = std::make_shared<Image>(frame.width, frame.height);
        for (int y = 0; y < frame.height; ++y)
            for (int x = 0; x < frame.width; ++x)
                source->pixels[size_t(y) * frame.width + x] = {
                    float(x) / 154 - .4f + float((x / 5 + y / 7) % 2) * .25f, float(y) / 249 - .2f,
                    float((x + 3 * y) % 67) / 83};
        auto &m = frame.embedded_lens;
        m.make = "SONY";
        m.width = m.raw_width = frame.width;
        m.height = m.raw_height = frame.height;
        const std::vector<float> knots{0, .3f, .58f, 1.25f};
        m.distortion = {knots, {1, .98f, .93f, 1.06f}};
        m.red = {knots, {1, 1.002f, 1.007f, 1.013f}};
        m.blue = {knots, {1, .999f, .997f, .989f}};
        m.transmission = {knots, {1, .95f, .85f, .61f}};
        LensCorrection lens;
        ChromaticAberration ca;
        {
            OpticalMap empty(lens, ca, frame);
            QVERIFY(gpu.correctOptics(source, empty, frame, 1) == source);
        }
        lens.enabled = lens.vignetting = ca.enabled = true;
        lens.auto_scale = false;
        const auto compare = [&](const char *name, float strength, double rmsLimit, double maxLimit) {
            OpticalMap map(lens, ca, frame);
            auto expected = map.correct(*source, frame, strength, false);
            const auto actual = gpu.correctOptics(source, map, frame, strength);
            const auto diff = difference(expected, *actual);
            const double rms = diff.at("rmse"), max = diff.at("max_absolute_error");
            qInfo() << name << "RMS / max" << rms << max;
            QVERIFY2(rms < rmsLimit && max < maxLimit, name);
        };
        for (float strength : {0.f, .5f, 1.f})
            compare("embedded", strength, 2e-4, .035);
        lens.auto_scale = true;
        lens.manual_distortion = .035f;
        compare("mixed embedded and manual", .65f, 5e-6, 8e-5);
        lens.manual_distortion = 0;
        lens.source = "profiles";
        compare("Lensfun profile including shading", .4f, 5e-6, 8e-5);
        lens.source = "manual";
        lens.manual_distortion = -.12f;
        ca.profile = false;
        ca.red_scale = 1.016f;
        ca.blue_scale = .987f;
        lens.auto_scale = false;
        compare("constant borders and manual CA", 0.f, 5e-6, 8e-5);
        lens.source = "embedded";
        lens.manual_distortion = 0;
        ca = {};
        ca.enabled = true;
        frame.metadata["pixel_shift_sampling"]["scale"] = 2;
        m.width = m.raw_width = frame.width / 2;
        m.height = m.raw_height = frame.height / 2;
        compare("2x sensor coordinates", .7f, 2e-4, .035);
        OpticalMap map(lens, ca, frame);
        int polls = 0;
        QVERIFY_EXCEPTION_THROWN(gpu.correctOptics(source, map, frame, .7f, [&] { return ++polls == 5; }),
                                 Cancelled);
        compare("retry after cancellation", .7f, 2e-4, .035);
    }

    void gpu_optics_streamed_slabs() {
        // The radial bounds for an outer band span more than the 24 MiB source slab.
        RawFrame frame;
        frame.width = 8192;
        frame.height = 1024;
        frame.metadata = {{"orientation_libraw", 0}, {"pixel_shift_sampling", {{"scale", 2}}}};
        auto &lensData = frame.embedded_lens;
        lensData.make = "SONY";
        lensData.raw_width = lensData.width = frame.width / 2;
        lensData.raw_height = lensData.height = frame.height / 2;
        lensData.distortion = {{0, .3f, .75f, 1.2f}, {.3f, .6f, 1.65f, 1.8f}};
        LensCorrection lens;
        lens.enabled = true;
        lens.auto_scale = false;
        OpticalMap map(lens, {}, frame);
        QVERIFY(map.sampling_calibration(frame).warp);
        auto source = std::make_shared<Image>(frame.width, frame.height);
        for (int y = 0; y < frame.height; ++y)
            for (int x = 0; x < frame.width; ++x)
                source->pixels[size_t(y) * frame.width + x] = {.2f + x * .0001f, -.1f + y * .001f, 1.5f};
        const auto reference = map.correct(*source, frame, 0, false);
        GpuProcessor gpu;
        const auto actual = gpu.correctOptics(source, map, frame, 0);
        const auto diff = difference(reference, *actual);
        qInfo() << "2x multi-slab RMS / max" << diff.at("rmse").get<double>()
                << diff.at("max_absolute_error").get<double>();
        QVERIFY(diff.at("rmse").get<double>() < 5e-5);
        QVERIFY(diff.at("max_absolute_error").get<double>() < .001);
    }

    void gpu_optics_dual_and_region() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_OPTICS_PHOTO"))
            QSKIP("Opt-in full-resolution RAW composition test");
        const auto path = native_path(
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW"));
        Edits e;
        e.algorithm = "mhc";
        e.dual = {true, "lmmse", .03f};
        e.lens.enabled = e.lens.vignetting = e.ca.enabled = true;
        e.lens.vignetting_strength = .5f;
        Region patch;
        patch.x = 2300;
        patch.y = 2000;
        patch.width = 700;
        patch.height = 500;
        patch.algorithm = "vng4";
        e.regions.push_back(patch);
        std::shared_ptr<const Image> reference;
        {
            Session cpu;
            cpu.load(path);
            reference = cpu.compose(e);
        }
        GpuProcessor gpu;
        int passes = 0;
        Session accelerated([&](auto source, const OpticalMap &map, const RawFrame &f, float strength,
                                const CancelCheck &cancel) {
            ++passes;
            return gpu.correctOptics(std::move(source), map, f, strength, cancel);
        });
        accelerated.load(path);
        const auto result = accelerated.compose(e);
        QCOMPARE(passes, 3);
        const double rms = difference(*reference, *result).at("rmse");
        double patchError = 0;
        for (int y = patch.y; y < patch.y + patch.height; ++y)
            for (int x = patch.x; x < patch.x + patch.width; ++x) {
                const auto i = size_t(y) * result->width + x;
                for (int c = 0; c < 3; ++c) {
                    const double delta = double(result->pixels[i][c]) - reference->pixels[i][c];
                    patchError += delta * delta;
                }
            }
        const double localRms = std::sqrt(patchError / (3. * patch.width * patch.height));
        qInfo() << "Dual base and VNG4 patch RMS, full / patch" << rms << localRms;
        QVERIFY(rms < 2e-4 && localRms < 2e-4);
        e.grade.exposure = .25f;
        QCOMPARE(accelerated.compose(e), result);
        QCOMPARE(passes, 3);
    }

    void gpu_optics_full_photo() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_OPTICS_PHOTO"))
            QSKIP("Opt-in full-resolution GPU lens measurement");
        const auto path =
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW");
        auto frame = decode(native_path(path));
        auto source = std::make_shared<const Image>(reconstruct(frame, "mhc"));
        LensCorrection lens;
        ChromaticAberration ca;
        lens.enabled = lens.vignetting = ca.enabled = true;
        OpticalMap map(lens, ca, frame);
        GpuProcessor gpu;
        for (float strength : {.7f, .5f, 0.f, 1.f, .5f}) {
            QElapsedTimer clock;
            clock.start();
            const auto expected = map.correct(*source, frame, strength, true);
            const auto cpuMs = clock.restart();
            const auto actual = gpu.correctOptics(source, map, frame, strength);
            const auto gpuMs = clock.elapsed();
            const auto diff = difference(expected, *actual);
            const double rms = diff.at("rmse"), max = diff.at("max_absolute_error");
            size_t above = 0;
            for (size_t i = 0; i < actual->pixels.size(); ++i)
                for (int c = 0; c < 3; ++c)
                    above += std::abs(actual->pixels[i][c] - expected.pixels[i][c]) > .0001f;
            qInfo() << gpu.adapter() << strength << "CPU / GPU ms" << cpuMs << gpuMs << "RMS / max" << rms
                    << max << "channels > 1e-4" << above;
            QVERIFY(rms < .0003 && max < .1);
            QVERIFY(above < actual->pixels.size() * 3 / 100);
        }
    }

    void gpu_processing() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        try {
            GpuProcessor gpu;
            auto input = std::make_shared<Image>(128, 96);
            for (int y = 0; y < input->height; ++y)
                for (int x = 0; x < input->width; ++x)
                    input->pixels[y * input->width + x] = {float(x) / 29 - .2f, float(y) / 36 - .1f,
                                                           float(x + y) / 81};
            RawFrame frame;
            frame.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            frame.width = 128;
            frame.height = 96;
            frame.metadata = {{"orientation_libraw", 0}};
            Session cpu(frame);
            Edits e;
            const auto compare = [&](const Edits &edits, int flip) {
                frame.metadata["orientation_libraw"] = flip;
                auto details = apply_details(*input, edits.noise, edits.sharpening);
                auto expected = apply_color(details, edits.grade, edits.white_balance, edits.vignette, frame,
                                            {}, edits.defringe);
                expected = apply_masks(expected, edits.masks, frame, {}, input.get(), edits.lens, edits.ca);
                int orientation = flip;
                if (geometry_active(edits.geometry)) {
                    expected = apply_geometry(expected, edits.geometry, flip);
                    orientation = 0;
                }
                const auto size = oriented_size(expected.width, expected.height, orientation);
                View view{size.width, size.height, size.width * .5, size.height * .5, 1};
                const auto result = gpu.process(input, edits, frame, view, false);
                const auto reference = cpu.preview(expected, {}, view, {}, orientation);
                float error = 0;
                for (int y = 0; y < view.height; ++y) {
                    const auto *row = reinterpret_cast<const float *>(result.linear.constScanLine(y));
                    for (int x = 0; x < view.width; ++x)
                        for (int c = 0; c < 3; ++c) {
                            const float target = reference.image.pixels[y * view.width + x][c];
                            error =
                                std::max(error, std::abs(row[x * 4 + c] - target) / (1 + std::abs(target)));
                        }
                }
                return error;
            };
            for (int flip = 0; flip < 8; ++flip)
                QVERIFY2(compare(e, flip) < 2e-5f, "GPU camera orientation/identity mismatch");
            e.grade.exposure = 1.2f;
            e.grade.shadows = .25f;
            e.grade.highlights = -.3f;
            e.grade.blacks = .15f;
            e.grade.whites = -.1f;
            e.grade.contrast = .2f;
            e.grade.saturation = 1.1f;
            e.grade.vibrance = .25f;
            e.grade.hue = 13;
            e.grade.curves_enabled = true;
            e.grade.curves.channels[0] = {{0, .01f}, {.4f, .5f}, {1, .9f}};
            e.grade.curves.channels[1] = {{0, 0}, {.6f, .65f}, {1, 1}};
            e.white_balance.kelvin = 5800;
            e.white_balance.tint_shift = 8;
            e.vignette.enabled = true;
            const auto colorError = compare(e, 5);
            qInfo() << "GPU color relative error:" << colorError;
            QVERIFY2(colorError < 8e-5f, "GPU color differs from CPU/export pipeline");
            for (const auto mode : {CurveInterpolation::Smooth, CurveInterpolation::Linear}) {
                e.grade.curves.interpolation = mode;
                QVERIFY2(compare(e, 5) < 8e-5f, "Legacy curve GPU/CPU mismatch");
            }
            e.grade.curves.interpolation = CurveInterpolation::LocalSmooth;
            e.grade.curves.channels[0] = {{0, .02f}, {.2f, .5f}, {.4f, .25f}, {.7f, .8f}, {1, .9f}};
            e.grade.curves.amount = {.65f, .8f, .5f, 1};
            e.defringe.enabled = true;
            e.defringe.purple = .8f;
            e.defringe.green = .6f;
            e.defringe.sensitivity = .9f;
            const auto fringeError = compare(e, 5);
            qInfo() << "GPU spline/defringe relative error:" << fringeError;
            QVERIFY2(fringeError < 1e-4f, "GPU spline/defringe differs from CPU/export");
            MaskGroup local;
            local.grade.exposure = -1;
            local.grade.saturation = .7f;
            MaskShape area;
            area.points = {{10, 10}, {110, 80}};
            area.feather = 7;
            local.shapes = {area};
            e.masks = {local};
            for (const auto &kind : {"rectangle", "ellipse", "polygon", "brush", "linear"}) {
                auto &s = e.masks[0].shapes[0];
                s.kind = kind;
                s.points = std::string(kind) == "polygon"
                               ? std::vector<MaskPoint>{{10, 10}, {110, 15}, {75, 80}, {20, 70}}
                               : std::vector<MaskPoint>{{10, 10}, {110, 80}};
                s.radius = 18;
                for (int flip = 0; flip < 8; ++flip)
                    QVERIFY2(compare(e, flip) < 1.5e-4f, "GPU mask shape/orientation mismatch");
            }
            auto &set = e.masks[0];
            for (bool linear : {false,true}) {
                set.shapes.front().gradient_midpoint = linear ? .25f : .8f;
                set.shapes.front().gradient_linear = linear;
                set.shapes.front().opacity = .62f;
                set.shapes.front().invert = linear;
                QVERIFY2(compare(e, 0) < 1.5e-4f, "Gradient midpoint preview differed from CPU export");
            }
            {
                auto ramp = set.shapes.front();
                ramp.id = 2;
                ramp.within = area.id;
                ramp.gradient_stops = {{0,.4f},{.25f,.9f},{.4f,.3f},{.8f,1},{1,0}};
                set.shapes = {area,ramp};
                for (bool linear : {false,true}) {
                    set.shapes[1].gradient_linear = linear;
                    QVERIFY2(compare(e,0) < 1.5e-4f,"Paired gradient GPU mismatch");
                }
            }
            set.shapes = {area};
            set.shapes.front().kind = "ellipse";
            set.shapes.front().points = {{20,36},{102,60}};
            set.shapes.front().feathering = {true,-2,6,"smooth",true};
            for (const auto degrees : {-51.6f, 90.f, 33.3f}) {
                set.shapes.front().rotation = degrees;
#ifdef Q_OS_WIN
                for (int orientation = 0; orientation < 8; ++orientation) {
                    const float error = compare(e, orientation);
                    QVERIFY2(error < 1.5e-4f, "Rotated ellipse preview differed from CPU export");
                    qInfo() << "Rotated ellipse angle, orientation, relative error" << degrees << orientation << error;
                }
#else
                QVERIFY2(compare(e, 0) < 1.5e-4f, "Rotated ellipse preview differed from CPU export");
#endif
            }
            set.shapes = {area};
            auto cut = area;
            cut.id = 2;
            cut.kind = "ellipse";
            cut.points = {{30, 20}, {80, 70}};
            set.shapes.push_back(cut);
            for (const auto &op : {"add", "subtract", "intersect"}) {
                set.shapes[1].operation = op;
                QVERIFY(compare(e, 0) < 1.5e-4f);
            }
            set.range.luminance = true;
            set.range.low = 1;
            set.range.high = 4;
            set.range.softness = .5f;
            set.range.color = true;
            set.range.hue = 40;
            set.range.width = 90;
            set.invert = true;
            set.opacity = .6f;
            set.defringe = e.defringe;
            set.grade.curves = e.grade.curves;
            set.grade.curves_enabled = true;
            QVERIFY2(compare(e, 0) < 1.5e-4f, "GPU combined range/local grade mismatch");
            const auto maskBefore = gpu.process(input, e, frame, {128, 96, 64, 48, 1}, false);
            set.grade.exposure = -1.5f;
            const auto maskAfter = gpu.process(input, e, frame, {128, 96, 64, 48, 1}, false);
            QCOMPARE(maskAfter.counters.uploads, maskBefore.counters.uploads);
            QCOMPARE(maskAfter.counters.mask_passes, maskBefore.counters.mask_passes);
            QCOMPARE(maskAfter.counters.color_passes, maskBefore.counters.color_passes);
            auto another = set;
            another.id = 2;
            another.range = {};
            another.grade.exposure = .4f;
            e.masks.push_back(another);
            QVERIFY2(compare(e, 0) < 1.5e-4f, "GPU ordered mask sets mismatch");
            for (bool ignore : {false, true})
                for (bool exclusive : {false, true}) {
                    e.masks[0].ignore_global = ignore;
                    e.masks[0].exclusive = exclusive;
                    QVERIFY2(compare(e, 5) < 1.5e-4f, "GPU isolation differs from CPU");
                    std::reverse(e.masks.begin(), e.masks.end());
                    QVERIFY2(compare(e, 0) < 1.5e-4f, "Reordered GPU isolation differs from CPU");
                    std::reverse(e.masks.begin(), e.masks.end());
                }
            e.noise.enabled = true;
            e.sharpening.enabled = true;
            QVERIFY2(compare(e, 0) < 2e-4f, "GPU global-detail bypass differs from CPU");
            e.noise.enabled = false;
            e.sharpening.enabled = false;
            e.masks[0].enabled = false; // Histogram remains available for disabled sets.
            e.masks[0].range = {};
            e.masks[0].invert = false;
            e.masks[0].shapes = {area};
            e.masks[0].opacity = 0;
            auto scoped =
                gpu.process(input, e, frame, {128, 96, 64, 48, 1}, false, {}, false, false, e.masks[0].id);
            QVERIFY(scoped.local_scopes && scoped.local_scopes->samples == 7000);
            auto scopedAgain =
                gpu.process(input, e, frame, {128, 96, 64, 48, 1}, false, {}, false, false, e.masks[0].id);
            QVERIFY(scopedAgain.local_scopes == scoped.local_scopes);
            const auto cpuGlobal =
                apply_color(*input, e.grade, e.white_balance, e.vignette, frame, {}, e.defringe);
            const auto cpuLocal = apply_masks(cpuGlobal, e.masks, frame, {}, input.get());
            const auto cpuScopes = calculate_scopes(
                cpuLocal, 0, {}, [&](int x, int y) { return mask_weight(area, x + .5f, y + .5f) > 0; });
            QCOMPARE(cpuScopes->samples, scoped.local_scopes->samples);
            double scopeError = 0;
            for (int c = 0; c < 4; ++c)
                for (int bin = 0; bin < 256; ++bin)
                    scopeError += std::abs(double(cpuScopes->hdr.histogram[c][bin]) -
                                           scoped.local_scopes->hdr.histogram[c][bin]);
            QVERIFY2(scopeError / (4 * cpuScopes->samples) < .003,
                     "GPU selected-region histogram differs from CPU");
            auto otherScopes =
                gpu.process(input, e, frame, {128, 96, 64, 48, 1}, false, {}, false, false, e.masks[1].id);
            QVERIFY(otherScopes.local_scopes && otherScopes.local_scopes != scoped.local_scopes);
            e.masks[0].enabled = true;
            e.masks[0].opacity = .6;
            e.masks[0].shapes = {area};
            e.masks[0].shapes[0].anchored = true;
            auto &anchor = e.masks[0].shapes[0].space;
            anchor.lens.enabled = true;
            anchor.lens.source = "manual";
            anchor.lens.manual_distortion = .14f;
            anchor.lens.auto_scale = false;
            anchor.orientation = 5;
            anchor.geometry.enabled = true;
            anchor.geometry.straighten = 8;
            anchor.geometry.left = .08f;
            e.masks[1].enabled = false;
            QVERIFY2(compare(e, 5) < 3e-4f, "GPU authored-space mask projection mismatch");
            e.lens.enabled = true;
            e.lens.source = "manual";
            e.lens.manual_distortion = -.08f;
            e.lens.auto_scale = false;
            QVERIFY2(compare(e, 0) < 3e-4f, "GPU mask projection did not update with lens geometry");
            e.masks[0].shapes = {area};
            e.masks[0].ignore_global = false;
            e.masks[0].exclusive = false;
            e.masks[1].enabled = true;
            e.lens = {};
            e.geometry.enabled = true;
            e.geometry.left = .1f;
            e.geometry.top = .2f;
            e.geometry.right = .8f;
            e.geometry.quarter_turns = 1;
            e.geometry.flip_horizontal = true;
            QVERIFY2(compare(e, 5) < 8e-5f, "GPU crop/rotate differs from CPU export");
            e.geometry.straighten = 7.5f;
            const auto warpError = compare(e, 5);
            qInfo() << "GPU straighten relative error:" << warpError;
            QVERIFY2(warpError < .015f, qPrintable(QString("GPU/CPU cubic phase error %1").arg(warpError)));
            const auto before = gpu.process(input, e, frame, {100, 100, 40, 40, .5}, false);
            const auto after = gpu.process(input, e, frame, {120, 100, 50, 40, .25}, false);
            QCOMPARE(before.counters.uploads, 1u);
            QCOMPARE(before.counters.color_passes, after.counters.color_passes);
            QCOMPARE(before.counters.geometry_passes, after.counters.geometry_passes);
            QVERIFY(before.scopes == after.scopes);
            QVERIFY_EXCEPTION_THROWN(
                gpu.process(input, e, frame, {100, 100, 50, 40, 1}, false, [] { return true; }), Cancelled);
            auto flat = std::make_shared<Image>(16, 4);
            std::fill(flat->pixels.begin(), flat->pixels.end(), Rgb{-.2f, 1, 4});
            auto scopes = gpu.process(flat, {}, frame, {16, 4, 8, 2, 1}, true).scopes;
            QCOMPARE(scopes->samples, std::size_t(64));
            QCOMPARE(scopes->hdr.histogram[2][191], 64u);
            QCOMPARE(scopes->sdr.histogram[2][255], 64u);
            QCOMPARE(scopes->negative_samples, std::size_t(64));
            QCOMPARE(scopes->above_white_samples, std::size_t(64));
            QCOMPARE(scopes->minimum, -.2f);
            QCOMPARE(scopes->maximum, 4.0f);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
#endif
    }
    void auto_estimate_workflow() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        auto *button = window.findChild<QPushButton *>("autoEstimate");
        QVERIFY(button && !button->isEnabled());
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        QVERIFY(window.openPath(workflowPhoto()));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && button->isEnabled(), 60000);
        window.findChild<QDoubleSpinBox *>("temperature")->setValue(5000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),60000);
        const auto original = window.edits();
        QCOMPARE(original.white_balance.kelvin,5000.f);
        const int index = window.undoStack()->index();
        Edits selected;
        QTimer::singleShot(0, &window, [&] {
            auto *d = static_cast<EstimateDialog *>(window.findChild<QDialog *>("autoEstimateDialog"));
            QVERIFY(d);
            const auto close = qScopeGuard([&] {
                if (d->isVisible())
                    d->reject();
            });
            auto *apply = d->findChild<QPushButton *>("estimateApply");
            QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), 120000);
            const auto *r = d->recommendation();
            QVERIFY(r && r->recipes > 1 && r->crops.size() == 4);
            QVERIFY(r->wb_reason.find("Kept current white balance")!=std::string::npos);
            QVERIFY(r->edits.white_balance==original.white_balance);
            qInfo() << "Building estimate:" << r->edits.algorithm << "dual" << r->edits.dual.enabled
                    << "Bayer" << r->edits.raw_detail.mosaic_strength << "chroma blotches"
                    << r->edits.noise.blotches << "EV" << r->edits.grade.exposure << "recipes" << r->recipes
                    << QString::fromStdString(r->noise_source);
            const QString previewDir = root.filePath("output/estimate-validation");
            QVERIFY(QDir().mkpath(previewDir));
            QVERIFY(d->grab().save(previewDir + "/building-estimate.png"));
            QVERIFY(window.edits() == original);
            d->findChild<QCheckBox *>("estimateRaw")->setChecked(false);
            d->findChild<QCheckBox *>("estimateBayer")->setChecked(false);
            d->findChild<QCheckBox *>("estimateNoise")->setChecked(false);
            d->findChild<QComboBox *>("estimateLook")->setCurrentIndex(1);
            QVERIFY(!apply->isEnabled());
            d->findChild<QPushButton *>("estimateRun")->click();
            QTRY_VERIFY_WITH_TIMEOUT(apply->isEnabled(), 120000);
            selected = d->recommendation()->edits;
            QCOMPARE(selected.algorithm, original.algorithm);
            QVERIFY(selected.raw_detail == original.raw_detail && selected.dual == original.dual &&
                    selected.noise == original.noise);
            apply->click();
        });
        button->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QCOMPARE(window.undoStack()->index(), index + 1);
        QVERIFY(window.edits() == selected);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QVERIFY(window.edits() == original);
        QTimer::singleShot(50, &window, [&] {
            if (auto *d = window.findChild<QDialog *>("autoEstimateDialog"))
                d->reject();
        });
        button->click();
        QVERIFY(window.edits() == original);

        auto dual = original;
        dual.dual = {true, original.algorithm == "vng4" ? "rcd" : "vng4", .022f};
        QTimer::singleShot(0, &window, [&] {
            auto *d = window.findChild<QDialog *>("rawDetailDialog");
            QVERIFY(d);
            const auto close = qScopeGuard([&] {
                if (d->isVisible())
                    d->reject();
            });
            auto *enabled = d->findChild<QCheckBox *>("dualEnabled");
            auto *smooth = d->findChild<QComboBox *>("dualSmoothAlgorithm");
            auto *threshold = d->findChild<QDoubleSpinBox *>("dualThreshold");
            QVERIFY(enabled && smooth && threshold);
            enabled->setChecked(true);
            smooth->setCurrentIndex(smooth->findData(QString::fromStdString(dual.dual.smooth_algorithm)));
            threshold->setValue(.022);
            d->accept();
        });
        window.findChild<QPushButton *>("rawDetailSettings")->click();
        QVERIFY(window.edits().dual == dual.dual);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto project = tmp.filePath("dual.rawproc.json");
        QVERIFY(window.saveProject(project));
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QVERIFY(window.edits().dual == dual.dual);
    }

    void highlight_project_delivery() {
        if (!QFileInfo::exists(QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/TestImages/Building_In_Sunset.ARW"))
            QSKIP("The original Sony regression RAW is required");
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        QVERIFY(window.openPath(
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW")));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        const auto original = window.edits();
        auto *toggle = window.findChild<QCheckBox *>("outputRolloff");
        auto *peak = window.findChild<QDoubleSpinBox *>("outputPeakNits");
        QVERIFY(toggle && peak && !toggle->isChecked());
        toggle->setChecked(true);
        peak->setValue(470);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QCOMPARE(window.edits().output_peak_nits, 470.f);
        toggle->setChecked(false);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QCOMPARE(peak->value(), 470.);
        QVERIFY(!window.edits().output_rolloff && window.edits().effective_output_peak() == 0);
        QTemporaryDir offFolder;
        QVERIFY(offFolder.isValid());
        const auto offProject = offFolder.filePath("disabled.rawproc.json");
        QVERIFY(window.saveProject(offProject));
        QVERIFY(window.openPath(offProject));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QCOMPARE(peak->value(), 470.);
        QVERIFY(!toggle->isChecked());
        toggle->setChecked(true);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QCOMPARE(window.edits().effective_output_peak(), 470.f);
        auto e = window.edits();
        e.grade.exposure = 6;
        e.geometry.enabled = true;
        e.geometry.left = .35;
        e.geometry.right = .4;
        e.geometry.top = .3;
        e.geometry.bottom = .35;
        window.changeEdits(e, "Highlight fixture");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        auto project = folder.filePath("shoulder.rawproc.json");
        QVERIFY(window.saveProject(project));
        QFile file(project);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(nlohmann::json::parse(file.readAll().toStdString()).at("pipeline_version").get<int>(), 19);
        file.close();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        QVERIFY(toggle->isChecked());
        QCOMPARE(peak->value(), 470.);
        QSignalSpy done(&window, &MainWindow::exportFinished), errors(&window, &MainWindow::errorOccurred);
        ExportSettings settings;
        settings.hdr = true;
        settings.reference_white = 203;
        settings.quality = 100;
        settings.keep_original_metadata = false;
        for (auto kind : {ExportKind::Exr, ExportKind::Png, ExportKind::Jpeg, ExportKind::Jxl}) {
            const int count = done.count();
            QVERIFY(window.exportTo(folder.filePath("out." + export_extension(kind)), kind, settings));
            QTRY_VERIFY_WITH_TIMEOUT(done.count() > count || !errors.empty(), 60000);
            QVERIFY2(errors.empty(), errors.empty() ? "" : qPrintable(errors.last()[0].toString()));
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        }
        const auto linear = read_exr(native_path(folder.filePath("out.exr")));
        const auto png = QImage(folder.filePath("out.png")), jpg = QImage(folder.filePath("out.jpg"));
        QCOMPARE(png.size(), QSize(linear.width, linear.height));
        QCOMPARE(jpg.size(), png.size());
        const auto pq = read_modern_export(folder.filePath("out.jxl"), ExportKind::Jxl, png.size());
        const auto expected = to_srgb(linear, nullptr, true);
        double sumJpeg = 0;
        int samples = 0;
        float maxChannel = 0;
        for (int y = 0; y < linear.height; y += 3)
            for (int x = 0; x < linear.width; x += 3) {
                const size_t i = size_t(y) * linear.width + x;
                const auto &px = linear.pixels[i];
                maxChannel = std::max(maxChannel, *std::max_element(px.begin(), px.end()));
                uint16_t codes[3];
                render_export_row(&px, 1, codes, settings, 16, 470.f / 203.f);
                for (int c = 0; c < 3; ++c)
                    QVERIFY(std::abs(pq.rgb[i * 3 + c] * 65535. - codes[c]) < 1.1);
                QCOMPARE(png.pixelColor(x, y).rgb(), expected.pixelColor(x, y).rgb());
                const auto a = jpg.pixelColor(x, y), b = expected.pixelColor(x, y);
                sumJpeg += std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) +
                           std::abs(a.blue() - b.blue());
                samples += 3;
            }
        QVERIFY(maxChannel > 470.f / 203.f);
        QVERIFY(sumJpeg / samples < 3.);
    }

    void shared_meter_audit() {
        const auto path = qEnvironmentVariable("RAWDEV_TEST_SHARED_METER_DIR");
        if (path.isEmpty())
            QSKIP("Nine-RAW meter audit requires the staged capture directory");
        QDir audit(path);
        QFile table(audit.filePath("shared-meter-results.json"));
        QVERIFY(table.open(QIODevice::ReadOnly));
        const auto expected = nlohmann::json::parse(table.readAll().toStdString()).at("scenes");
        int shared = 0;
        for (const auto &[id, trial] : expected.items()) {
            const auto name = QString("DSC%1.ARW").arg(QString::fromStdString(id).toInt(), 5, 10, QChar('0'));
            const auto raw = decode(native_path(audit.filePath("../raw/" + name)));
            EstimateOptions o;
            o.reconstruction = o.bayer_cleanup = o.denoise = false;
            o.hdr = true;
            o.headroom = 470. / 203.;
            const auto hdr = estimate_raw(raw, {}, o);
            o.hdr = false;
            const auto sdr = estimate_raw(raw, {}, o);
            qInfo() << name << "HDR / SDR EV" << hdr.edits.grade.exposure << sdr.edits.grade.exposure;
            QVERIFY2(std::abs(hdr.edits.grade.exposure - trial.at("hdr").get<double>()) < 1e-5,
                     qPrintable(name));
            QVERIFY2(std::abs(sdr.edits.grade.exposure - trial.at("sdr").get<double>()) < 1e-5,
                     qPrintable(name));
            shared += hdr.edits.grade.exposure == sdr.edits.grade.exposure;
        }
        QCOMPARE(expected.size(), size_t(9));
        QCOMPARE(shared, 8);
    }

    void output_highlight_rendering() {
        Image ramp(128, 64);
        const std::array<float, 8> levels{.25f, .8f, 1.f, 1.4f, 2.f, 3.f, 6.f, 16.f};
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 128; ++x) {
                const float l = levels[x / 16];
                ramp.pixels[y * 128 + x] = {l, .85f * l, .65f * l};
            }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto sdr8 = to_srgb(ramp, nullptr, true);
        for (bool hdr : {false, true}) {
            ExportSettings settings;
            settings.quality = 100;
            settings.hdr = hdr;
            settings.keep_original_metadata = false;
            settings.sampling = ChromaSampling::S444;
            for (auto kind : {ExportKind::Jxl, ExportKind::Heic, ExportKind::Avif}) {
                const auto path =
                    dir.filePath((hdr ? QString("hdr.") : QString("sdr.")) + export_extension(kind));
                auto codec = settings;
                if (kind == ExportKind::Jxl)
                    codec.sampling = ChromaSampling::Auto;
                write_modern_export(path, ramp, kind, codec, {}, {}, 470);
                auto result = read_modern_export(path, kind, {128, 64});
                QCOMPARE(result.hdr, hdr);
                for (int x = 8; x < 128; x += 16) {
                    uint16_t code[3];
                    render_export_row(&ramp.pixels[x], 1, code, codec, 16, hdr ? 470.f / 203.f : 1.f);
                    const auto pixel = sdr8.pixelColor(x, 0);
                    for (int c = 0; c < 3; ++c) {
                        const auto got = result.rgb[(32 * 128 + x) * 3 + c];
                        QVERIFY2(std::abs(got - code[c] / 65535.) <
                                     (kind == ExportKind::Jxl ? .1 / 65535. : .008),
                                 qPrintable(path));
                        if (!hdr)
                            QVERIFY(std::abs(std::array{pixel.red(), pixel.green(), pixel.blue()}[c] -
                                             code[c] / 257.) <= 1.1);
                    }
                }
            }
        }
#ifdef Q_OS_WIN
        if (qApp->platformName() == "windows") {
            QWidget native;
            prepareTestWindow(native);
            native.resize(320, 240);
            native.show();
            HdrRenderer renderer(std::uintptr_t(native.winId()));
            const auto surface = to_linear_surface(ramp);
            for (float target : {0.f, 470.f, 1000.f})
                for (bool hdr : {false, true}) {
                    const float ratio = hdr ? target / 203.f : float(target > 0);
                    renderer.render(surface, {}, QRectF(0, 0, 128, 64), hdr ? 203.f : 80.f, false, hdr, 80, 0,
                                    true, {128, 64}, Qt::black, false, ratio);
                    const auto fp16 = renderer.readback();
                    const auto *row = reinterpret_cast<const float *>(fp16.constScanLine(0));
                    for (int x = 8; x < 128; x += 16) {
                        const auto ref =
                            hdr ? rec2020_to_srgb(output_highlights(ramp.pixels[x], ratio, true))
                                : output_highlights(rec2020_to_srgb(ramp.pixels[x]), ratio, false);
                        for (int c = 0; c < 3; ++c) {
                            const float expected =
                                hdr ? ref[c] * (203.f / 80.f) : std::clamp(ref[c], 0.f, 1.f);
                            QVERIFY(std::abs(row[4 * x + c] - expected) <
                                    .0015f * std::max(1.f, std::abs(expected)));
                        }
                    }
                }
            QCOMPARE(renderer.frames(), std::uint64_t(6));
            RawFrame raw;
            raw.width = 128;
            raw.height = 64;
            raw.camera_to_srgb = {{ {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }};
            raw.metadata = {{"orientation_libraw", 0}};
            GpuProcessor processor;
            auto source = std::make_shared<Image>(ramp);
            for (float target : {0.f, 470.f, 1000.f, 0.f}) {
                Edits edits;
                edits.output_rolloff = target > 0;
                edits.output_peak_nits = target > 0 ? target : 1000;
                const auto output = processor.process(source, edits, raw, {128, 64, 64, 32, 1}, false);
                const auto expected = calculate_scopes(ramp, 0, {}, {}, target > 0);
                QVERIFY(output.scopes && output.scopes->sdr.histogram == expected->sdr.histogram);
                QVERIFY(output.scopes->hdr.histogram == expected->hdr.histogram);
            }
        }
#endif
    }

    void fresh_auto_estimate() {
        const auto path = qEnvironmentVariable("RAWDEV_TEST_PORTRAIT_ARW");
        if (path.isEmpty())
            QSKIP("Original portrait ARW required");
        QVERIFY(path.endsWith(".ARW", Qt::CaseInsensitive));
        const auto raw = decode(native_path(path));
        Edits initial;
        initial.algorithm = "vng4";
        initial.highlights = HighlightMode::Inpaint;
        EstimateOptions opts;
        opts.headroom = 470. / 203.;
        QElapsedTimer time;
        time.start();
        const auto r = estimate_raw(raw, initial, opts);
        qInfo() << "RawNIND candidates" << r.rawnind_trials << "selected" << r.edits.primary_algorithm()
                << "strength" << r.edits.raw_detail.rawnind_strength << "RAW enabled" << r.edits.raw_denoising.enabled;
#ifdef RAWDEV_HAS_RAWNIND
        QVERIFY2(r.rawnind_trials > 0,r.rawnind_error.c_str());
#endif
        qInfo() << "Fresh portrait estimate, ms" << time.elapsed() << "ISO" << r.iso << "noise"
                << QString::fromStdString(r.noise_source) << "dual trials" << r.dual_trials << "profile ratio"
                << r.profile_ratio << "measured/used sigma" << r.measured_sigma << r.used_sigma
                << "primary/smooth/dual" << r.edits.algorithm << r.edits.dual.smooth_algorithm
                << r.edits.dual.enabled << "Bayer" << r.edits.raw_detail.mosaic_strength << "post Y/C/blotch"
                << r.edits.noise.luminance << r.edits.noise.chroma << r.edits.noise.blotches << "WB"
                << QString::fromStdString(r.wb_reason) << "EV" << r.edits.grade.exposure << "recipes"
                << r.recipes;
        QVERIFY(r.iso == 2000 && r.crops.size() == 4 && r.recipes > 1 && r.used_sigma > 0);
        QVERIFY(r.after_chroma <= r.before_chroma * 1.05);
        validate_edits(r.edits, raw.width, raw.height);
    }

#ifdef RAWDEV_HAS_RAWNIND
    void rawnind_project_export() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        const auto photo = qEnvironmentVariable("RAWDEV_TEST_PORTRAIT_ARW",
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW"));
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        auto *algorithm = window.findChild<QComboBox *>("algorithm");
        QVERIFY(algorithm && algorithm->findData("rawnind") < 0);
        auto *modules = window.findChild<QListWidget *>("adjustmentList");
        const auto rows = modules->findItems("RAW denoising", Qt::MatchExactly);
        QVERIFY(rows.size() == 1);
        auto *row = rows.front();
        QCOMPARE(modules->item(modules->row(row) + 1)->text(), QString("Noise reduction"));
        const auto previousAlgorithm = window.edits().algorithm;
        modules->setCurrentItem(row);
        QElapsedTimer previewTime;
        previewTime.start();
        row->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy() && window.ready(), 90000);
        qInfo() << "RawNIND full-photo first preview (ms)" << previewTime.elapsed();
        QCOMPARE(window.edits().primary_algorithm(), std::string("rawnind"));
        QCOMPARE(window.edits().raw_detail.rawnind_strength,.70f);
        QVERIFY(!algorithm->isEnabled());
        auto *strength = window.findChild<QDoubleSpinBox *>("rawNindStrength");
        QVERIFY(strength && strength->isVisible());
        previewTime.restart();
        strength->setValue(63);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),90000);
        qInfo() << "RawNIND strength-change preview (ms)" << previewTime.elapsed();
        QCOMPARE(window.edits().raw_detail.rawnind_color, .63f);
        row->setCheckState(Qt::Unchecked);
        QCOMPARE(window.edits().primary_algorithm(), previousAlgorithm);
        row->setCheckState(Qt::Checked);
        QCOMPARE(window.edits().raw_detail.rawnind_strength, .63f);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),90000);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto project=dir.filePath("rawnind.rawproc.json");
        QVERIFY(window.saveProject(project));
        QFile sidecar(project);
        QVERIFY(sidecar.open(QIODevice::ReadOnly));
        QCOMPARE(nlohmann::json::parse(sidecar.readAll().toStdString()).at("pipeline_version").get<int>(),
                 22);
        sidecar.close();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(),90000);
        QCOMPARE(window.edits().primary_algorithm(), std::string("rawnind"));
        QCOMPARE(window.edits().raw_detail.rawnind_strength,.63f);
        const auto path=dir.filePath("rawnind.jpg");
        QVERIFY(window.exportTo(path,ExportKind::Jpeg,{false,85,203,false}));
        QTRY_VERIFY_WITH_TIMEOUT(exports.size()==1 || !errors.isEmpty(),90000);
        QVERIFY2(errors.isEmpty(), errors.isEmpty() ? "" : qPrintable(errors.front().front().toString()));
        QImage result(path);
        QVERIFY(!result.isNull() && result.width()>1000 && result.height()>1000);
    }
#endif
    void detail_settings_project() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        if (!QFileInfo::exists(workflowPhoto())) QSKIP("A local workflow RAW is required");
        const auto photo =
            workflowPhoto();
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 60000);
        auto *raw = window.findChild<QPushButton *>("rawDetailSettings");
        auto *method = window.findChild<QComboBox *>("noiseMethod");
        auto *coarse = window.findChild<QDoubleSpinBox *>("noiseCoarse");
        auto *halo = window.findChild<QDoubleSpinBox *>("sharpHaloLimit");
        QVERIFY(raw && method && coarse && halo);
        method->setCurrentIndex(1);
        coarse->setValue(30);
        halo->setValue(65);
        auto *rawMethod = window.findChild<QComboBox *>("rawNoiseMethod");
        rawMethod->setCurrentIndex(rawMethod->findData(false));
        window.findChild<QDoubleSpinBox *>("mosaicStrength")->setValue(25);
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("rawDetailDialog");
            QVERIFY(!dialog->findChild<QWidget *>("mosaicStrength"));
            dialog->findChild<QSpinBox *>("lmmseIterations")->setValue(5);
            dialog->accept();
        });
        raw->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QVERIFY(window.edits().noise.method == NoiseMethod::Wavelet && window.edits().noise.enabled);
        QCOMPARE(window.edits().raw_detail.mosaic_strength, .25f);
        QCOMPARE(window.edits().raw_detail.lmmse_iterations, 5);
        QCOMPARE(window.edits().noise.coarse, .30f);
        QCOMPARE(window.edits().sharpening.halo_limit, .65f);
        auto *preset = window.findChild<QComboBox *>("noisePreset");
        auto *blotches = window.findChild<QDoubleSpinBox *>("noiseBlotches");
        QVERIFY(preset && blotches);
        const int portrait = preset->findText("Portrait color blotches");
        QVERIFY(portrait >= 0);
        preset->setCurrentIndex(portrait);
        emit preset->activated(portrait);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QVERIFY(window.edits().noise == NoiseReduction::portrait());
        QCOMPARE(blotches->value(), 85.);
        const auto expected = window.edits();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto project = dir.filePath("detail.rawproc.json");
        QVERIFY(window.saveProject(project));
        QFile file(project);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(nlohmann::json::parse(file.readAll().toStdString()).at("pipeline_version").get<int>(), 17);
        file.close();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QVERIFY(window.edits() == expected);
        QCOMPARE(method->currentIndex(), 1);
        const int reference = preset->findText("Portrait reference (patch-based)");
        QVERIFY(reference >= 0);
        const auto rawChoice = window.edits().primary_algorithm();
        preset->setCurrentIndex(reference);
        emit preset->activated(reference);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QCOMPARE(window.edits().noise, NoiseReduction::portrait_reference());
        QCOMPARE(window.edits().noise.luminance, .26f);
        QCOMPARE(window.edits().noise.coarse, .40f);
        QCOMPARE(window.edits().primary_algorithm(), rawChoice);
        const auto high = preset->findText("High quality · natural detail");
        QVERIFY(high > 0);
        emit preset->activated(high);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QVERIFY(window.edits().noise == NoiseReduction::high_quality());
        QCOMPARE(method->currentIndex(), 2);
        QVERIFY(window.saveProject(project));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(nlohmann::json::parse(file.readAll().toStdString()).at("pipeline_version").get<int>(), 20);
        file.close();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QVERIFY(window.edits().noise == NoiseReduction::high_quality());
        QCOMPARE(method->currentIndex(), 2);
        auto crop = window.edits();
        crop.geometry.enabled = true;
        crop.geometry.left = .45f;
        crop.geometry.right = .55f;
        crop.geometry.top = .45f;
        crop.geometry.bottom = .55f;
        window.changeEdits(crop, "Crop denoise export");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        const auto cleanFile = dir.filePath("quality.exr"), offFile = dir.filePath("off.exr");
        QVERIFY(window.exportTo(cleanFile, ExportKind::Exr));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        const auto clean = read_exr(native_path(cleanFile));
        crop.noise.enabled = false;
        window.changeEdits(crop, "Bypass noise reduction");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        QVERIFY(window.exportTo(offFile, ExportKind::Exr));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        const auto off = read_exr(native_path(offFile));
        QVERIFY(difference(clean, off).at("rmse").get<double>() > 1e-6);
    }
    void detail_reference_crop_data() {
        QTest::addColumn<bool>("grille");
        QTest::newRow("window") << false;
        QTest::newRow("grille") << true;
    }
    void detail_reference_crop() {
        if (!QFileInfo::exists(QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/TestImages/Building_In_Sunset.ARW"))
            QSKIP("The original Sony regression RAW is required");
        QFETCH(bool, grille);
        const auto path =
            QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW");
        auto frame = decode(native_path(path));
        constexpr int side = 384;
        std::vector<float> patch(side * side);
        const int flip = frame.metadata.value("orientation_libraw", 0);
        unsigned phase[2][2]{};
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                const auto site =
                    grille ? display_to_sensor({2420.5 + x, 2060.5 + y}, frame.width, frame.height, flip)
                           : Point{2450.5 + x, 2080.5 + y};
                const int sx = int(site.x), sy = int(site.y);
                QVERIFY(sx >= 0 && sx < frame.width && sy >= 0 && sy < frame.height);
                patch[y * side + x] = frame.mosaic[size_t(sy) * frame.width + sx];
                if (x < 2 && y < 2)
                    phase[y][x] = frame.cfa[sy & 1][sx & 1];
            }
        }
        std::memcpy(frame.cfa, phase, sizeof(phase));
        frame.mosaic = std::move(patch);
        frame.width = frame.height = side;
        const auto reference = reconstruct(frame, "rcd");
        std::mt19937 rng(8042);
        std::normal_distribution<float> noise(0.f, .004f);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                frame.mosaic[y * side + x] += noise(rng) * frame.sensor_clip[frame.cfa[y & 1][x & 1]];
        const auto input = reconstruct(frame, "rcd");
        NoiseReduction n{true, .65f, .8f, 3, .5f};
        const auto classic = apply_details(input, n, {});
        n.method = NoiseMethod::Wavelet;
        const auto wavelet = apply_details(input, n, {});
        RawDetail raw;
        raw.mosaic_strength = .20f;
        const auto combined = apply_details(reconstruct(frame, "rcd", HighlightMode::None, raw), n, {});
        const auto yOf = [](Rgb p) { return .2627 * p[0] + .6780 * p[1] + .0593 * p[2]; };
        const auto gradient = [&](const Image &im, int i) {
            return QPointF(yOf(im.pixels[i + 1]) - yOf(im.pixels[i - 1]),
                           yOf(im.pixels[i + side]) - yOf(im.pixels[i - side]));
        };
        std::vector<double> gradients;
        for (int y = 24; y < side - 24; ++y)
            for (int x = 24; x < side - 24; ++x)
                gradients.push_back(QLineF(QPointF(), gradient(reference, y * side + x)).length());
        std::sort(gradients.begin(), gradients.end());
        const auto metrics = [&](const Image &im) {
            double squared = 0, contrast = 0, referenceContrast = 0;
            int count = 0;
            for (int y = 24; y < side - 24; ++y)
                for (int x = 24; x < side - 24; ++x) {
                    const int i = y * side + x;
                    const auto edge = gradient(reference, i);
                    const double g = std::hypot(edge.x(), edge.y());
                    if (g <= gradients[gradients.size() / 4]) {
                        for (int c = 0; c < 3; ++c)
                            squared += std::pow(double(im.pixels[i][c]) - reference.pixels[i][c], 2);
                        count += 3;
                    }
                    if (g >= gradients[gradients.size() * 95 / 100]) {
                        // Only contrast along the reference edge counts as retained detail.
                        contrast += QPointF::dotProduct(gradient(im, i), edge) / g;
                        referenceContrast += g;
                    }
                }
            return std::pair{std::sqrt(squared / count), contrast / referenceContrast};
        };
        auto hq=n;
        hq.method=NoiseMethod::Patch;
        const auto matched=metrics(apply_details(input,hq,{}));
        qInfo()<<"Patch on added CFA noise, flat RGB RMSE / strong-edge gradient ratio"<<matched;
        const auto baseline = metrics(input), old = metrics(classic), multi = metrics(wavelet),
                   cfa = metrics(combined);
        qInfo() << "Seeded CFA noise, flat RGB RMSE / strong-edge gradient ratio: unfiltered" << baseline
                << "bilateral" << old << "wavelet" << multi << "CFA 20% + wavelet" << cfa;
        QVERIFY(multi.first < baseline.first && cfa.first < baseline.first);
        QVERIFY(matched.first < baseline.first && matched.second > .75);
        if (grille)
            QVERIFY(multi.second > .90 && old.second > .90);
        else
            QVERIFY(multi.second > old.second);
        QVERIFY(cfa.first < multi.first);
        QVERIFY(cfa.second > .80 && cfa.second < 1.20);
        // Matched rendering, one source pixel per output pixel across all five panels.
        const QString dir = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("output/detail-validation");
        QVERIFY(QDir().mkpath(dir));
        constexpr int border = 24, width = side - 2 * border, caption = 36;
        QImage sheet(width * 5, width + caption, QImage::Format_RGB32);
        sheet.fill(QColor(38, 38, 38));
        QPainter painter(&sheet);
        const std::array<const Image *, 5> images{&reference, &input, &classic, &wavelet, &combined};
        const QStringList labels{"Reference", "Added sensor noise", "Bilateral", "Wavelet",
                                 "20% Bayer + wavelet"};
        ExportSettings sdr;
        sdr.hdr = false;
        std::vector<uint16_t> codes(3 * width);
        for (int i = 0; i < 5; ++i) {
            QImage tile(width, width, QImage::Format_RGB32);
            for (int y = 0; y < width; ++y) {
                render_export_row(&images[i]->pixels[(y + border) * side + border], width, codes.data(), sdr,
                                  8);
                auto *dst = reinterpret_cast<QRgb *>(tile.scanLine(y));
                for (int x = 0; x < width; ++x)
                    dst[x] = qRgb(codes[3 * x], codes[3 * x + 1], codes[3 * x + 2]);
            }
            painter.setPen(Qt::white);
            painter.drawText(QRect(i * width, 0, width, caption), Qt::AlignCenter, labels[i]);
            painter.drawImage(i * width, caption, tile);
        }
        painter.end();
        QVERIFY(sheet.save(dir + (grille ? "/grille-denoise.png" : "/window-denoise.png")));
    }

    void fresh_portrait_chroma() {
        const auto path = qEnvironmentVariable("RAWDEV_TEST_PORTRAIT_ARW");
        if (path.isEmpty())
            QSKIP("Requires the original portrait ARW");
        QVERIFY(path.endsWith(".arw", Qt::CaseInsensitive));
        // Load the sensor directly. All comparison panels share this as-shot reconstruction.
        Session session;
        session.load(native_path(path));
        Edits fresh;
        fresh.algorithm = "vng4";
        fresh.highlights = HighlightMode::Inpaint;
        fresh.lens.enabled = fresh.ca.enabled = true;
        const auto full = session.compose(fresh);
        const int flip = session.output_orientation(fresh);
        const QPoint origin(1900, 2550);
        Image crop(920, 800);
        const auto size = oriented_size(full->width, full->height, flip);
        QVERIFY(origin.x() + crop.width <= size.width && origin.y() + crop.height <= size.height);
        for (int y = 0; y < crop.height; ++y)
            for (int x = 0; x < crop.width; ++x) {
                const auto pt = display_to_sensor({origin.x() + x + .5, origin.y() + y + .5}, full->width,
                                                  full->height, flip);
                crop.pixels[size_t(y) * crop.width + x] =
                    full->pixels[size_t(pt.y) * full->width + int(pt.x)];
            }
        const QString dir = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("output/detail-validation");
        QVERIFY(QDir().mkpath(dir));
        const auto raster = [](const Image &im) {
            QImage tile(im.width, im.height, QImage::Format_RGB32);
            ExportSettings sdr;
            sdr.hdr = false;
            std::vector<uint16_t> codes(im.width * 3);
            for (int y = 0; y < im.height; ++y) {
                render_export_row(&im.pixels[size_t(y) * im.width], im.width, codes.data(), sdr, 8);
                auto *row = reinterpret_cast<QRgb *>(tile.scanLine(y));
                for (int x = 0; x < im.width; ++x)
                    row[x] = qRgb(codes[3 * x], codes[3 * x + 1], codes[3 * x + 2]);
            }
            return tile;
        };
        NoiseReduction legacy{true, .15f, .21f, 3, .58f};
        const auto bilateral = apply_details(crop, legacy, {});
        auto current = NoiseReduction::portrait();
        const auto cleaned = apply_details(crop, current, {});
        current.blotches = 0;
        const auto wavelet = apply_details(crop, current, {});
        const auto luma = [](const Rgb &p) { return .2627 * p[0] + .6780 * p[1] + .0593 * p[2]; };
        double maxLumaError = 0;
        for (size_t i = 0; i < crop.pixels.size(); ++i)
            maxLumaError =
                std::max(maxLumaError, std::abs(luma(wavelet.pixels[i]) - luma(cleaned.pixels[i])));
        const auto mottling = [&](const Image &im) {
            // Second differences of 4x4 block means remove constant/linear skin-color gradients.
            const auto block = [&](int x, int y) {
                QPointF chroma;
                for (int dy = 0; dy < 4; ++dy)
                    for (int dx = 0; dx < 4; ++dx) {
                        const auto &p = im.pixels[size_t(y + dy) * im.width + x + dx];
                        const double l = luma(p);
                        chroma += QPointF(p[0] - l, p[2] - l) / (std::abs(l) + .05);
                    }
                return chroma / 16.;
            };
            double sum = 0;
            int count = 0;
            for (int y = 325; y < 469; y += 4)
                for (int x = 360; x < 504; x += 4) {
                    const auto c = 2 * block(x, y);
                    for (const auto v :
                         {block(x - 8, y) + block(x + 8, y) - c, block(x, y - 8) + block(x, y + 8) - c}) {
                        sum += QPointF::dotProduct(v, v);
                        count += 2;
                    }
                }
            return std::sqrt(sum / count);
        };
        qInfo() << "Skin block-color variation, unchanged / screenshot bilateral / wavelet / portrait"
                << mottling(crop) << mottling(bilateral) << mottling(wavelet) << mottling(cleaned)
                << "max linear luminance change from blotch pass" << maxLumaError;
        QVERIFY(maxLumaError < 2e-6);
        QVERIFY(mottling(cleaned) < .75 * mottling(wavelet));
        const QRect detail(410, 278, 465, 410);
        const QStringList names{"Bilateral · screenshot settings", "Wavelet · same fine settings",
                                "Portrait · color blotches 85%"};
        const std::array<const Image *, 3> panels{&bilateral, &wavelet, &cleaned};
        QImage sheet(detail.width() * 3, detail.height() + 34, QImage::Format_RGB32);
        sheet.fill(QColor(36, 36, 36));
        QPainter painter(&sheet);
        for (int i = 0; i < 3; ++i) {
            const int left = i * detail.width();
            painter.setPen(Qt::white);
            painter.drawText(QRect(left, 0, detail.width(), 34), Qt::AlignCenter, names[i]);
            painter.drawImage(QPoint(left, 34), raster(*panels[i]), detail);
        }
        painter.end();
        QVERIFY(sheet.save(dir + "/portrait-color-blotches.png"));
    }

    void high_quality_portrait() {
        const auto path = qEnvironmentVariable("RAWDEV_TEST_PORTRAIT_ARW");
        if (path.isEmpty())
            QSKIP("Set RAWDEV_TEST_PORTRAIT_ARW to the reference portrait");
        const auto out = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("output/denoise-1.1");
        QVERIFY(QDir().mkpath(out));
        GpuProcessor gpu;
        Session session([&](auto src, const OpticalMap &map, const RawFrame &f, float strength,
                            const CancelCheck &cancel) {
            return gpu.correctOptics(std::move(src), map, f, strength, cancel);
        });
        session.load(native_path(path));
        Edits e;
        e.algorithm = "vng4";
        e.highlights = HighlightMode::Inpaint;
        e.lens.enabled = e.ca.enabled = true;
        e.grade.exposure = 2;
        const auto src = session.compose(e);
        const auto &f = session.frame();
        const View view{488, 360, 2962, 2920, .5};
        auto user = NoiseReduction::portrait();
        user.luminance = .22f;
        user.chroma = .80f;
        user.detail = .6f;
        user.coarse = .18f;
        user.blotches = .52f;
        user.chroma_detail = .5f;
        const auto hq = NoiseReduction::high_quality();
        auto equal = hq;
        equal.method = NoiseMethod::Wavelet;
        const auto render = [&](View v) {
            const auto shot = gpu.process(src, e, f, v, false).linear;
            Image result(v.width, v.height);
            for (int y = 0; y < v.height; ++y) {
                const auto *row = reinterpret_cast<const float *>(shot.constScanLine(y));
                for (int x = 0; x < v.width; ++x)
                    result.pixels[y * v.width + x] = {row[4 * x], row[4 * x + 1], row[4 * x + 2]};
            }
            return to_srgb(result);
        };
        const auto metric = [](const QImage &im, QRect roi) {
            // Local 2-to-6-source-pixel brightness variation at half resolution.
            // Two normalized binomial smooths, measured only inside the indicated skin patch.
            const auto intensity = [&](int x, int y) {
                auto p = im.pixel(x, y);
                return .2126 * qRed(p) + .7152 * qGreen(p) + .0722 * qBlue(p);
            };
            const int k[5] = {1, 4, 6, 4, 1};
            double sum = 0, sumsq = 0;
            for (int y = roi.top(); y <= roi.bottom(); ++y)
                for (int x = roi.left(); x <= roi.right(); ++x) {
                    double a = 0, b = 0;
                    for (int j = -2; j <= 2; ++j)
                        for (int i = -2; i <= 2; ++i) {
                            const int w = k[i + 2] * k[j + 2];
                            a += w * intensity(x + i, y + j);
                            b += w * intensity(x + 3 * i, y + 3 * j);
                        }
                    const double d = (a - b) / 256.;
                    sum += d;
                    sumsq += d * d;
                }
            const int count = roi.width() * roi.height();
            return std::sqrt(std::max(0., sumsq / count - sum * sum / (count * count)));
        };
        double oldMetric = 0;
        for (const auto &[name, settings] : std::array<std::pair<QString, NoiseReduction>, 4>{
                 {{"previous-settings", user},
                  {"wavelet-equal", equal},
                  {"high-quality", hq},
                  {"extra-clean", NoiseReduction::high_quality(true)}}}) {
            e.noise = settings;
            QElapsedTimer clock;
            clock.start();
            const auto half = render(view);
            const auto ms = clock.elapsed();
            QVERIFY(half.save(out + "/" + name + "-50.png"));
            const auto full = render({976, 720, view.center_x, view.center_y, 1});
            QVERIFY(full.save(out + "/" + name + "-100.png"));
            const auto skin = metric(half, {322, 65, 71, 49}), hinge = metric(half, {414, 35, 68, 49});
            qInfo() << gpu.adapter() << name << "processing ms / skin / hinge" << ms << skin << hinge;
            if (name == "wavelet-equal")
                oldMetric = skin;
            if (name == "high-quality") {
                QVERIFY(skin < oldMetric);
                e.noise.coarse += .01f;
                clock.restart();
                render(view);
                qInfo() << "Warm 33 MP denoise change, ms" << clock.elapsed();
            }
        }
    }

    void patch_quality_reference() {
        const int w = 256, h = 193;
        Image clean(w, h);
        auto noisy = std::make_shared<Image>(w, h);
        std::mt19937 rng(43009);
        std::normal_distribution<float> random;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float texture = x >= 98 && x < 165 ? .013f * std::sin(y * 1.04719755f) : 0.f;
                const float l = (x >= 182 && x < 187 ? .015f : .12f) + texture;
                const Rgb truth{1.35f * l, .92f * l, .72f * l};
                clean.pixels[y * w + x] = truth;
                const float common = (.037f * random(rng) + .014f * std::sin(.42f * x) * std::cos(.33f * y)) *
                                     std::sqrt(l + .0064f);
                for (int c = 0; c < 3; ++c)
                    noisy->pixels[y * w + x][c] =
                        truth[c] + common + .027f * std::sqrt(l + .0064f) * random(rng);
            }
        GpuProcessor gpu;
        RawFrame f;
        f.width = w;
        f.height = h;
        f.metadata = {{"orientation_libraw", 0}};
        f.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto hq = NoiseReduction::high_quality();
        const auto measure = [&](NoiseReduction settings) {
            Edits e;
            e.noise = settings;
            const auto v = gpu.process(noisy, e, f, {w, h, w * .5, h * .5, 1}, false, {}, false, true).linear;
            const auto Y = [&](int x, int y) {
                const auto *p = reinterpret_cast<const float *>(v.constScanLine(y)) + 4 * x;
                return .2627 * p[0] + .678 * p[1] + .0593 * p[2];
            };
            double err = 0, rgbErr = 0, amp = 0, expectedAmp = 0, rim = 0, trueRim = 0;
            int count = 0;
            for (int y = 20; y < 170; y += 2)
                for (int x = 20; x < 86; x += 2) {
                    double sum = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const auto &p = clean.pixels[(y + dy) * w + x + dx];
                            sum += Y(x + dx, y + dy) - (.2627 * p[0] + .678 * p[1] + .0593 * p[2]);
                            const auto *q =
                                reinterpret_cast<const float *>(v.constScanLine(y + dy)) + 4 * (x + dx);
                            for (int c = 0; c < 3; ++c)
                                rgbErr += std::pow(q[c] - p[c], 2);
                        }
                    err += sum * sum / 16;
                    ++count;
                }
            for (int y = 24; y < 168; ++y) {
                const double weight = std::sin(y * 1.04719755);
                const auto trueY = [&](int x) {
                    const auto &p = clean.pixels[y * w + x];
                    return .2627 * p[0] + .678 * p[1] + .0593 * p[2];
                };
                for (int x = 108; x < 156; ++x) {
                    amp += Y(x, y) * weight;
                    expectedAmp += trueY(x) * weight;
                }
                rim += Y(180, y) - Y(184, y);
                trueRim += trueY(180) - trueY(184);
            }
            return std::array{std::sqrt(err / count), std::sqrt(rgbErr / (12 * count)), amp / expectedAmp,
                              rim / trueRim};
        };
        auto legacy = hq;
        legacy.method = NoiseMethod::Wavelet;
        const auto wave = measure(legacy), patch = measure(hq),
                   strong = measure(NoiseReduction::high_quality(true));
        qInfo() << "Extra clean half-size / RGB error / periodic texture / rim" << strong[0] << strong[1]
                << strong[2] << strong[3];
        QVERIFY(strong[0] < patch[0] && strong[1] < patch[1] && strong[3] > .94);
        qInfo() << "Reference, half-size luma RMSE / native RGB RMSE / six-pixel texture / rim:"
                << "wavelet" << wave[0] << wave[1] << wave[2] << wave[3] << "patch" << patch[0] << patch[1]
                << patch[2] << patch[3];
        QVERIFY(patch[0] < wave[0] && patch[1] < wave[1]);
        QVERIFY(patch[2] > .65 && patch[3] > .95);
    }
    void patch_tile_and_cancel() {
        constexpr int w = 843, h = 791;
        auto im = std::make_shared<Image>(w, h);
        std::mt19937 gen(91);
        std::normal_distribution<float> noise;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float a = (x < 760 ? .03f : .18f) + noise(gen) * (x < 450 ? .002f : .015f);
                im->pixels[y * w + x] = {a + .012f * noise(gen), a, a + .008f * noise(gen)};
            }
        Edits e;
        e.noise = NoiseReduction::high_quality();
        RawFrame f;
        f.width = w;
        f.height = h;
        f.metadata = {{"orientation_libraw", 0}};
        f.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        GpuProcessor whole, tiled;
        const View view{w, h, w * .5, h * .5, 1};
        const auto expected = whole.process(im, e, f, view, false, {}, false, true).linear;
        f.metadata["pixel_shift"] = nlohmann::json::object();
        int polls = 0;
        QVERIFY_EXCEPTION_THROWN(
            tiled.process(im, e, f, view, false, [&] { return ++polls == 18; }, false, true), Cancelled);
        const auto actual = tiled.process(im, e, f, view, false, {}, false, true);
        QVERIFY(actual.host_image);
        float peak = 0;
        for (int y = 0; y < h; ++y) {
            const auto *row = reinterpret_cast<const float *>(expected.constScanLine(y));
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < 3; ++c)
                    peak = std::max(peak, std::abs(row[4 * x + c] - actual.host_image->pixels[y * w + x][c]));
        }
        QVERIFY2(peak < 1e-5f, qPrintable(QString("Patch tile difference %1").arg(peak)));
    }
    void gpu_detail_processing() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        try {
            GpuProcessor gpu;
            auto input = std::make_shared<Image>(97, 145);
            for (int y = 0; y < input->height; ++y)
                for (int x = 0; x < input->width; ++x) {
                    const float base = x < 48 ? .18f : 4.f;
                    const unsigned hash = unsigned(x + 97 * y) * 1664525u + 1013904223u;
                    input->pixels[y * 97 + x] = {base + float(hash % 101) / 1500 - .03f,
                                                 base + float((hash >> 8) % 101) / 1600 - .03f,
                                                 base + float((hash >> 16) % 101) / 1400 - .03f};
                }
            RawFrame raw;
            raw.width = 97;
            raw.height = 145;
            raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
            raw.metadata = {{"orientation_libraw", 0}};
            Edits e;
            const auto compare = [&] {
                const auto expected = apply_details(*input, e.noise, e.sharpening);
                const auto actual = gpu.process(input, e, raw, {97, 145, 48.5, 72.5, 1}, false);
                float error = 0;
                for (int y = 0; y < 145; ++y) {
                    const auto *row = reinterpret_cast<const float *>(actual.linear.constScanLine(y));
                    for (int x = 0; x < 97; ++x)
                        for (int c = 0; c < 3; ++c) {
                            const float v = expected.pixels[y * 97 + x][c];
                            error = std::max(error, std::abs(v - row[4 * x + c]) / (1 + std::abs(v)));
                        }
                }
                return error;
            };
            float worst = 0;
            e.noise.enabled = true;
            e.noise.luminance = .65f;
            e.noise.chroma = .8f;
            for (int radius : {1, 3, 5})
                for (float detail : {.25f, .75f}) {
                    e.noise.radius = radius;
                    e.noise.detail = detail;
                    worst = std::max(worst, compare());
                }
            e.noise = NoiseReduction::high_quality();
            worst = std::max(worst, compare());
            e.noise.coarse = 0;
            worst = std::max(worst, compare());
            e.noise.luminance = e.noise.chroma = e.noise.blotches = 0;
            e.noise.coarse = .8f;
            worst = std::max(worst, compare());
            e.noise = NoiseReduction::portrait();
            worst = std::max(worst, compare());
            e.noise.luminance = e.noise.chroma = 0;
            worst = std::max(worst, compare());
            e.noise.blotches = 0;
            e.noise.luminance = .65f;
            e.noise.chroma = .8f;
            e.noise.method = NoiseMethod::Wavelet;
            e.noise.chroma_detail = .35f;
            for (float coarse : {0.f, .5f, 1.f}) {
                e.noise.coarse = coarse;
                worst = std::max(worst, compare());
            }
            e.sharpening = {true, 1.25f, 1.3f, .002f, .15f, .8f};
            worst = std::max(worst, compare());
            e.noise.method = NoiseMethod::Bilateral;
            e.sharpening = {};
            qInfo() << "GPU noise normalized error:" << worst;
            QVERIFY2(worst < 2e-4f, "GPU noise differs excessively from the OpenCV reference");
            e.noise.enabled = false;
            e.sharpening.enabled = true;
            e.sharpening.amount = .8f;
            e.sharpening.radius = 1.3f;
            e.sharpening.clarity = .35f;
            const auto sharpError = compare();
            qInfo() << "GPU sharpening/clarity normalized error:" << sharpError;
            QVERIFY(sharpError < 2e-5f);
            e.noise.enabled = true;
            QVERIFY(compare() < 3e-4f);
            const auto before = gpu.process(input, e, raw, {97, 145, 48.5, 72.5, 1}, false).counters;
            e.grade.exposure = 1;
            const auto after = gpu.process(input, e, raw, {97, 145, 48.5, 72.5, 1}, false).counters;
            QCOMPARE(before.noise_passes, after.noise_passes);
            QCOMPARE(before.sharp_passes, after.sharp_passes);
            QCOMPARE(after.uploads, 1u);
            e.sharpening.amount = .2f;
            const auto tuned = gpu.process(input, e, raw, {97, 145, 48.5, 72.5, 1}, false).counters;
            QCOMPARE(tuned.noise_passes, after.noise_passes);
            QCOMPARE(tuned.sharp_passes, after.sharp_passes + 1);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
#endif
    }
    void gpu_real_photo() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("Local RAW fixture unavailable");
        MainWindow window(false);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY2(window.lastResult().gpu, qPrintable(window.lastResult().processing_device));
        QVERIFY(window.viewport()->directGpuActive());
        auto *whiteMode = window.findChild<QComboBox *>("previewWhiteMode");
        auto *whiteNits = window.findChild<QDoubleSpinBox *>("previewWhiteNits");
        QVERIFY(whiteMode && whiteNits);
        QCOMPARE(whiteMode->currentIndex(), int(Viewport::WhiteMode::Export));
        QCOMPARE(whiteNits->value(), 203.0);
        const auto systemWhite = window.viewport()->displayInfo().white_nits;
        const auto whiteGeneration = window.lastResult().request.generation;
        whiteNits->setValue(219);
        QCOMPARE(window.viewport()->exportWhite(), 219.f);
        whiteMode->setCurrentIndex(int(Viewport::WhiteMode::System));
        QVERIFY(!whiteNits->isEnabled());
        QCOMPARE(whiteNits->value(), double(qRound(systemWhite)));
        whiteMode->setCurrentIndex(int(Viewport::WhiteMode::Custom));
        whiteNits->setValue(174);
        QCOMPARE(window.viewport()->customWhite(), 174.f);
        QCOMPARE(window.viewport()->displayInfo().white_nits, systemWhite);
        QCOMPARE(window.lastResult().request.generation, whiteGeneration);
        QVERIFY(!window.busy());
        auto *temperature = window.findChild<QDoubleSpinBox *>("temperature");
        auto *tint = window.findChild<QDoubleSpinBox *>("tint");
        QVERIFY(temperature && tint);
        QCOMPARE(temperature->suffix(), QString(" K"));
        QVERIFY(temperature->value() >= 2000 && temperature->value() <= 25000);
        const auto asShot = temperature->value();
        temperature->setValue(5200);
        tint->setValue(8);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().white_balance.kelvin, 5200.0f);
        QCOMPARE(window.edits().white_balance.tint_shift, 8.0f);
        QCOMPARE(window.counters().reconstructions, 1u);
        QCOMPARE(window.counters().color_passes, 0u);
        QCOMPARE(window.lastResult().gpu_counters.uploads, 1u);
        const auto project = root.filePath("output/editor-validation/kelvin-gpu.rawproc.json");
        const auto prior = window.viewport()->sdrSnapshot();
        QVERIFY(window.saveProject(project));
        QFile projectFile(project);
        QVERIFY(projectFile.open(QIODevice::ReadOnly));
        const auto savedProject = nlohmann::json::parse(projectFile.readAll().toStdString());
        projectFile.close();
        QCOMPARE(savedProject.at("export").at("reference_white").get<float>(), 219.f);
        QCOMPARE(savedProject.at("presentation").at("custom_white").get<float>(), 174.f);
        whiteMode->setCurrentIndex(int(Viewport::WhiteMode::Export));
        whiteNits->setValue(250);
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QCOMPARE(window.edits().white_balance.kelvin, 5200.0f);
        QCOMPARE(window.edits().white_balance.tint_shift, 8.0f);
        QCOMPARE(whiteMode->currentIndex(), int(Viewport::WhiteMode::Custom));
        QCOMPARE(whiteNits->value(), 174.0);
        QCOMPARE(window.viewport()->exportWhite(), 219.f);
        QVERIFY(window.viewport()->sdrSnapshot() == prior);
        whiteMode->setCurrentIndex(int(Viewport::WhiteMode::Export));
        whiteNits->setValue(203);
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure");
        nlohmann::json record = {{"adapter", window.lastResult().processing_device.toStdString()},
                                 {"as_shot_kelvin_estimate", asShot},
                                 {"source_size", {7028, 4688}}};
        QElapsedTimer clock;
        qint64 readyTime = 0;
        connect(&window, &MainWindow::imageReady, &window, [&] {
            if (clock.isValid())
                readyTime = clock.elapsed();
        });
        nlohmann::json samples = nlohmann::json::array();
        for (double ev : {.25, .5, .75, 1.0, 1.25}) {
            clock.start();
            exposure->setValue(ev);
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
            QVERIFY(window.lastResult().gpu);
            samples.push_back({{"worker_ms", window.lastResult().elapsed_ms}, {"ready_ms", readyTime}});
        }
        record["gpu"] = samples;
        const auto colors = window.lastResult().gpu_counters.color_passes;
        const auto uploads = window.lastResult().gpu_counters.uploads;
        const auto generation = window.lastResult().request.generation;
        clock.start();
        window.viewport()->setZoom(1);
        window.viewport()->centerOn(2650, 2250);
        window.viewport()->repaint();
        record["navigation_submission_ms"] = clock.elapsed();
        QVERIFY(!window.busy());
        QCOMPARE(window.lastResult().request.generation, generation);
        QCOMPARE(window.lastResult().gpu_counters.color_passes, colors);
        QCOMPARE(window.lastResult().gpu_counters.uploads, uploads);
        record["navigation_worker_requests"] = 0;
        record["raw_reconstructions"] = window.counters().reconstructions;
        record["gpu_uploads"] = uploads;
        record["kelvin_project_roundtrip"] = true;
        record["white_preferences_roundtrip"] = true;
        record["windows_white_nits"] = systemWhite;
        record["photo_white_nits"] = window.viewport()->photoWhiteNits();
        const auto cpuDetails = window.counters().detail_passes;
        auto detailEdits = window.edits();
        detailEdits.noise.enabled = true;
        nlohmann::json detailTimes = nlohmann::json::array();
        for (int stage = 0; stage < 4; ++stage) {
            if (stage == 1)
                detailEdits.noise.chroma = .65f;
            if (stage == 2) {
                detailEdits.sharpening.enabled = true;
                detailEdits.sharpening.clarity = .2f;
            }
            if (stage == 3)
                detailEdits.sharpening.amount = .8f;
            clock.start();
            window.changeEdits(detailEdits, "GPU detail validation");
            // Navigate while processing is in flight. Navigation must not
            // cancel/requeue the edit or expose an unrendered viewport border.
            QVERIFY(window.busy());
            window.viewport()->setZoom(.25);
            window.viewport()->centerOn(2344, 3514);
            const auto navigated = window.viewport()->view();
            const auto during = window.viewport()->sdrSnapshot();
            QVERIFY(!during.isNull());
            QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 30000);
            QVERIFY2(window.lastResult().gpu, qPrintable(window.lastResult().processing_device));
            QCOMPARE(window.viewport()->view().zoom, navigated.zoom);
            QCOMPARE(window.viewport()->view().center_x, navigated.center_x);
            QCOMPARE(window.viewport()->view().center_y, navigated.center_y);
            QCOMPARE(window.counters().detail_passes, cpuDetails);
            detailTimes.push_back({{"stage", stage},
                                   {"worker_ms", window.lastResult().elapsed_ms},
                                   {"ready_ms", readyTime},
                                   {"noise_passes", window.lastResult().gpu_counters.noise_passes},
                                   {"sharp_passes", window.lastResult().gpu_counters.sharp_passes}});
        }
        record["gpu_detail_edits"] = detailTimes;
        QCOMPARE(errors.count(), 0);
        QFile evidence(root.filePath("output/editor-validation/gpu-performance.json"));
        QVERIFY(evidence.open(QIODevice::WriteOnly));
        evidence.write(QByteArray::fromStdString(record.dump(2) + "\n"));
        auto *modules = window.findChild<QListWidget *>("adjustmentList");
        modules->setCurrentRow(0);
        window.viewport()->fit();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(
            sdrWindowSnapshot(window).save(root.filePath("output/editor-validation/kelvin-gpu-editor.png")));
    }
    void layer_editor() {
        MaskPanel panel;
        Edits edits;
        connect(&panel, &MaskPanel::edited, this, [&](const Edits &next, const QString &) {
            edits = next;
            panel.setEdits(edits, true, {});
        });
        panel.setEdits(edits, true, {});
        panel.showLayers();
        auto *dialog = panel.findChild<QDialog *>("layerDialog");
        QVERIFY(dialog && dialog->isVisible());
        auto *list = dialog->findChild<QTreeWidget *>("layerList");
        QVERIFY(list);
        dialog->findChild<QPushButton *>("layerAdd")->click();
        QVERIFY(edits.masks.size() == 1 && edits.masks.front().whole_image);
        dialog->findChild<QPushButton *>("layerCurves")->click();
        auto *curves = panel.findChild<CurveDialog *>("localCurves");
        QVERIFY(curves);
        auto *mode = curves->findChild<QComboBox *>("curveMode");
        auto *change = curves->findChild<QDoubleSpinBox *>("curvePointEV");
        QVERIFY(mode && change);
        mode->setCurrentText("Luma vs Sat");
        curves->picked(.6f);
        change->setValue(15);
        const auto &points = edits.masks.front().grade.curves.selective[LumaSat].points;
        QVERIFY(points.size() == 3 && std::abs(points[1].y - .575f) < 1e-6);
        mode->setCurrentText("Hue vs Hue");
        curves->picked(0);
        change->setValue(-18);
        const auto &hue = edits.masks.front().grade.curves.selective[HueHue].points;
        QCOMPARE(hue.front().y, hue.back().y);
        QVERIFY(std::abs(hue.front().y - .45f) < 1e-6);
        curves->close();
        dialog->findChild<QPushButton *>("layerAddMask")->click();
        MaskShape shape;
        shape.points = {{0, 0}, {60, 60}};
        panel.addShape(shape);
        dialog->findChild<QCheckBox *>("layerProtect")->click();
        QVERIFY(edits.masks.back().protect && !edits.masks.back().whole_image);
        dialog->findChild<QPushButton *>("layerEarlier")->click();
        QVERIFY(edits.masks.front().protect && edits.masks.back().whole_image);
        dialog->findChild<QPushButton *>("layerDuplicate")->click();
        QCOMPARE(list->topLevelItemCount(), 3);
        dialog->findChild<QPushButton *>("layerDelete")->click();
        QCOMPARE(list->topLevelItemCount(), 2);
        list->topLevelItem(1)->setCheckState(0, Qt::Unchecked);
        QTRY_VERIFY(!edits.masks.back().enabled);
    }
    void curve_interaction() {
        CurveDialog dialog;
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        auto *canvas = dialog.findChild<CurveCanvas *>("curveCanvas");
        QVERIFY(canvas);
        int changes = 0;
        connect(&dialog, &CurveDialog::edited, &dialog, [&](const Curves &) { ++changes; });
        QSignalSpy undo(&dialog, &CurveDialog::undoRequested);
        const auto center = (canvas->pointPosition(0) + canvas->pointPosition(1)) / 2;
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, center.toPoint());
        QCOMPARE(canvas->curve().size(), std::size_t(3));
        QCOMPARE(changes, 1);
        const auto from = canvas->pointPosition(1).toPoint(), to = from + QPoint(25, -45);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(canvas, to);
        QCOMPARE(changes, 1); // One photo update per completed drag.
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, to);
        QCOMPARE(changes, 2);
        QVERIFY(canvas->curve()[1].x > .5f && canvas->curve()[1].y > .5f);
        QTest::mouseClick(canvas, Qt::RightButton, Qt::NoModifier, canvas->pointPosition(1).toPoint());
        QCOMPARE(canvas->curve().size(), std::size_t(2));
        QCOMPARE(changes, 3);
        const auto endpoint = canvas->pointPosition(0).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, endpoint);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, endpoint + QPoint(40, -30));
        QCOMPARE(canvas->curve().front().x, 0.0f);
        QVERIFY(canvas->curve().front().y > 0);
        QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(undo.count(), 1);
    }
    void precise_curve_interaction() {
        for (bool regional : {false, true}) {
            CurveDialog dialog(nullptr, regional);
            prepareTestWindow(dialog);
            dialog.show();
            auto *canvas = dialog.findChild<CurveCanvas *>();
            auto *ev = dialog.findChild<QDoubleSpinBox *>("curvePointEV");
            auto *interpolation = dialog.findChild<QComboBox *>("curveInterpolation");
            QVERIFY(canvas && ev && interpolation && interpolation->isVisible());
            QCOMPARE(interpolation->currentData().toInt(), int(CurveInterpolation::LocalSmooth));
            Curves c;
            c.channels[0] = {{0, 0}, {.25f, .25f}, {.5f, .5f}, {.75f, .75f}, {1, 1}};
            dialog.setCurves(c);
            QSignalSpy edits(&dialog, &CurveDialog::edited);
            const auto initial = canvas->pointPosition(2);
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, initial.toPoint() + QPoint(5, 3));
            QCOMPARE(canvas->selectedPoint(), 2);
            QCOMPARE(edits.size(), 0);
            QCOMPARE(canvas->curve(), c.channels[0]);
            ev->setValue(-.05);
            const auto mid = canvas->curve()[2];
            QCOMPARE(mid.x, .5f);
            const double n = std::log1p(c.range);
            QVERIFY(std::abs(std::log2(std::expm1(mid.y * n) / std::expm1(mid.x * n)) + .05) < 1e-6);
            for (int i : {0, 1, 3, 4})
                QVERIFY(canvas->curve()[i] == c.channels[0][i]);
            const auto pos = canvas->pointPosition(2);
            const auto before = canvas->curve();
            auto *plus = dialog.findChild<QToolButton *>("curveZoomIn");
            plus->click();
            plus->click();
            QCOMPARE(canvas->zoom(), 4.);
            QVERIFY(QLineF(pos, canvas->pointPosition(2)).length() < 1e-5);
            const QPoint anchor = canvas->pointPosition(2).toPoint();
            QWheelEvent wheel(anchor, canvas->mapToGlobal(anchor), {}, QPoint(0, 120), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(canvas, &wheel);
            QCOMPARE(canvas->zoom(), 8.);
            QTest::mousePress(canvas, Qt::MiddleButton, Qt::NoModifier, anchor);
            QTest::mouseMove(canvas, anchor + QPoint(21, -19));
            QTest::mouseRelease(canvas, Qt::MiddleButton, Qt::NoModifier, anchor + QPoint(21, -19));
            QVERIFY(QLineF(canvas->pointPosition(2), pos + QPointF(21, -19)).length() < 2.);
            QCOMPARE(edits.size(), 1);
            QCOMPARE(canvas->curve(), before);
            const auto panStart = canvas->pointPosition(2);
            const auto panEnd = panStart.toPoint() + QPoint(-29, 17);
            QTest::mousePress(canvas, Qt::LeftButton, Qt::AltModifier, panStart.toPoint());
            QTest::mouseMove(canvas, panEnd);
            QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, panEnd);
            QVERIFY(QLineF(canvas->pointPosition(2), panStart + QPointF(-29, 17)).length() < 2.);
            QCOMPARE(canvas->selectedPoint(), 2);
            QCOMPARE(canvas->zoom(), 8.);
            QCOMPARE(edits.size(), 1);
            QCOMPARE(canvas->curve(), before);
            const QPoint grip = canvas->pointPosition(2).toPoint();
            const double graphHeight = (canvas->pointPosition(0).y() - canvas->pointPosition(4).y());
            QTest::mousePress(canvas, Qt::LeftButton, Qt::ShiftModifier, grip);
            QTest::mouseRelease(canvas, Qt::LeftButton, Qt::ShiftModifier, grip + QPoint(30, 20));
            QCOMPARE(canvas->curve()[2].x, mid.x);
            QVERIFY(std::abs(canvas->curve()[2].y - (mid.y - 2. / graphHeight)) < 1e-6);
            const auto dragged = canvas->curve()[2];
            QTest::keyClick(canvas, Qt::Key_Down, Qt::ShiftModifier);
            QVERIFY(std::abs(canvas->curve()[2].y - (dragged.y - .0001f)) < 1e-7);
            dialog.findChild<QToolButton *>("curveFit")->click();
            QCOMPARE(canvas->zoom(), 1.);
            QCOMPARE(edits.size(), 3);
        }
    }
    void refinement_help_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("Local RAW fixture unavailable");
        const auto output = root.filePath("output/refinement-validation");
        QVERIFY(QDir().mkpath(output));
        MainWindow window(false);
        prepareTestWindow(window);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        auto *modules = window.findChild<QListWidget *>("adjustmentList");
        auto *helpButton = window.findChild<QToolButton *>("adjustmentHelpButton");
        const auto openHelp = [&](int module) {
            modules->setCurrentRow(module);
            auto *dialog = window.findChild<QDialog *>("adjustmentHelp" + QString::number(module));
            prepareTestWindow(*dialog);
            helpButton->click();
            return dialog;
        };
        modules->setCurrentRow(7);
        QTest::qWait(40);
        QVERIFY(sdrWindowSnapshot(window).save(output + "/noise-basic.png"));
        auto *noiseHelp = openHelp(7);
        QCOMPARE(noiseHelp->findChild<QTabWidget *>("helpTabs")->currentIndex(), 0);
        QTest::qWait(40);
        QVERIFY(noiseHelp->grab().save(output + "/noise-help.png"));
        noiseHelp->findChild<QTabWidget *>("helpTabs")->setCurrentIndex(1);
        auto *radius = noiseHelp->findChild<QDoubleSpinBox *>("noiseRadius");
        QVERIFY(radius && radius->isVisible());
        radius->setValue(4);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().noise.radius, 4);
        QTest::keyClick(noiseHelp, Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(radius->value(), 3.0);
        QTest::qWait(40);
        QVERIFY(noiseHelp->grab().save(output + "/noise-detailed.png"));
        noiseHelp->close();
        auto *caHelp = openHelp(10);
        caHelp->findChild<QTabWidget *>("helpTabs")->setCurrentIndex(1);
        QCOMPARE(window.findChild<QSlider *>("caRedSlider")->value(), 500);
        caHelp->findChild<QDoubleSpinBox *>("caRedScale")->setValue(100.05);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        const float corner = std::hypot(7028.f, 4688.f) * .5f;
        QVERIFY(std::abs(window.findChild<QDoubleSpinBox *>("caRed")->value() - corner * .0005) < .02);
        QCOMPARE(window.edits().ca.enabled, false);
        QTest::qWait(40);
        QVERIFY(caHelp->grab().save(output + "/ca-detailed.png"));
        caHelp->close();
        const auto counters = window.counters();
        const auto gpuBefore = window.lastResult().gpu_counters;
        modules->setCurrentRow(11);
        modules->item(11)->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.lastResult().gpu);
        QCOMPARE(window.counters().reconstructions, counters.reconstructions);
        QCOMPARE(window.counters().detail_passes, counters.detail_passes);
        QVERIFY(window.lastResult().gpu_counters.color_passes > gpuBefore.color_passes);
        const auto gpuUploads = window.lastResult().gpu_counters.uploads;
        auto *fringeHelp = openHelp(11);
        fringeHelp->findChild<QTabWidget *>("helpTabs")->setCurrentIndex(1);
        fringeHelp->findChild<QDoubleSpinBox *>("fringePurpleHue")->setValue(285);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().defringe.purple_hue, 285.f);
        QCOMPARE(window.lastResult().gpu_counters.uploads, gpuUploads);
        QTest::qWait(40);
        QVERIFY(fringeHelp->grab().save(output + "/fringe-detailed.png"));
        fringeHelp->close();
        window.viewport()->setZoom(1);
        window.viewport()->centerOn(2650, 2250);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(sdrWindowSnapshot(window).save(output + "/fringe-basic.png"));
        auto edits = window.edits();
        edits.grade.curves_enabled = true;
        edits.grade.curves.channels[0] = {{0, .02f},    {.15f, .18f}, {.3f, .23f}, {.48f, .62f},
                                          {.63f, .48f}, {.8f, .78f},  {1, .94f}};
        window.changeEdits(edits, "Curve shape");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        window.findChild<QAction *>("curvesAction")->trigger();
        auto *curves = window.findChild<CurveDialog *>("curveDialog");
        QVERIFY(curves);
        QTest::qWait(70);
        QVERIFY(curves->grab().save(output + "/curves-and-parade.png"));
        auto *curveHelp = curves->findChild<QDialog *>("curveHelp");
        prepareTestWindow(*curveHelp);
        curves->findChild<QToolButton *>("curveHelpButton")->click();
        curveHelp->findChild<QTabWidget *>("helpTabs")->setCurrentIndex(1);
        auto *canvas = curves->findChild<CurveCanvas *>("curveCanvas");
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->pointPosition(2).toPoint());
        auto *pointOutput = curveHelp->findChild<QDoubleSpinBox *>("curvePointOutput");
        QVERIFY(pointOutput->isEnabled());
        pointOutput->setValue(30);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(std::abs(window.edits().grade.curves.channels[0][2].y - .3f) < 1e-6);
        curves->findChild<QComboBox *>("curveInterpolation")->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().grade.curves.interpolation, CurveInterpolation::Linear);
        QTest::qWait(40);
        QVERIFY(curveHelp->grab().save(output + "/curve-detailed.png"));
        curveHelp->close();
        curves->findChild<QToolButton *>("curveRed")->click();
        curves->findChild<QCheckBox *>("curveLinkRgb")->setChecked(true);
        curves->findChild<QPushButton *>("curvePresetContrast")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.edits().grade.curves.channels[1] == window.edits().grade.curves.channels[2]);
        QVERIFY(window.edits().grade.curves.channels[1] == window.edits().grade.curves.channels[3]);
        curves->findChild<QDoubleSpinBox *>("curveAmount")->setValue(60);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().grade.curves.amount[2], .6f);
        const auto saved = window.edits();
        const auto project = output + "/refinement.rawproc.json";
        QVERIFY(window.saveProject(project));
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == saved);
        QCOMPARE(errors.count(), 0);
    }
    void common_adjustments() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        QVERIFY(QDir().mkpath(root.filePath("output/editor-validation")));
        const auto photo = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(photo))
            QSKIP("Local RAW fixture is unavailable");
        MainWindow window(false);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        QVERIFY(window.openPath(photo));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.lastResult().gpu && window.lastResult().scopes);
        const auto histogram = [&] { return window.lastResult().scopes->hdr.histogram; };
        const auto baseline = histogram();
        const auto initialPeak = window.lastResult().scopes->maximum;
        const auto sourceHash = window.lastResult().source_hash;
        QVERIFY(window.lastResult().scopes && window.lastResult().scopes->samples > 0);
        auto *list = window.findChild<QListWidget *>("adjustmentList");
        QVERIFY(list);
        QCOMPARE(list->count(), 15);
        const auto module = [list](const QString &name) {
            for (int i = 0; i < list->count(); ++i)
                if (list->item(i)->text() == name)
                    return list->item(i);
            return static_cast<QListWidgetItem *>(nullptr);
        };
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure");
        QVERIFY(exposure);
        exposure->setValue(1);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(std::abs(window.lastResult().scopes->maximum - 2 * initialPeak) < 1e-5);
        module("Exposure")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(window.edits().grade.exposure, 1.0f);
        QVERIFY(histogram() == baseline);
        module("Exposure")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(std::abs(window.lastResult().scopes->maximum - 2 * initialPeak) < 1e-5);
        window.findChild<QAction *>("resetAllAdjustments")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        auto *picker = window.findChild<QPushButton *>("whiteBalancePicker");
        QVERIFY(picker);
        picker->click();
        QTest::mouseClick(window.viewport(), Qt::LeftButton, Qt::NoModifier,
                          window.viewport()->widgetAt({2350, 500}).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(errors.count(), 0);
        QVERIFY(window.edits().white_balance.neutral_gains != Rgb({1, 1, 1}));
        const auto picked = window.edits().white_balance.neutral_gains;
        module("White balance")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(histogram() == baseline &&
                window.edits().white_balance.neutral_gains == picked);
        window.findChild<QAction *>("resetAllAdjustments")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        window.findChild<QDoubleSpinBox *>("shadowsAmount")->setValue(25);
        window.findChild<QDoubleSpinBox *>("highlightsAmount")->setValue(-25);
        window.findChild<QDoubleSpinBox *>("vibrance")->setValue(20);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(window.counters().reconstructions, 1u);
        window.findChild<QAction *>("curvesAction")->trigger();
        auto *curves = window.findChild<CurveDialog *>("curveDialog");
        QVERIFY(curves && curves->isVisible());
        auto *preset = curves->findChild<QPushButton *>("curvePresetContrast");
        QVERIFY(preset);
        preset->click();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(window.edits().grade.curves_enabled);
        const auto savedCurve = window.edits().grade.curves;
        module("Tone curves")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(window.edits().grade.curves == savedCurve);
        module("Tone curves")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(curves->grab().save(root.filePath("output/editor-validation/curves-editor.png")));
        curves->close();
        window.findChild<QAction *>("scopesAction")->trigger();
        auto *scopes = window.findChild<ScopeDialog *>("scopeDialog");
        QVERIFY(scopes && scopes->isVisible());
        auto *scopeMode = scopes->findChild<QComboBox *>("scopeMode");
        QVERIFY(scopeMode);
        scopeMode->setCurrentIndex(2);
        QVERIFY(scopes->grab().save(root.filePath("output/editor-validation/scopes-parade.png")));
        scopes->close();
        window.findChild<QAction *>("resetAllAdjustments")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        const auto beforeDenoise = window.lastResult().gpu_counters.noise_passes;
        module("Noise reduction")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        const auto nr = histogram();
        const auto detailPasses = window.lastResult().gpu_counters.noise_passes;
        module("Noise reduction")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(histogram() == baseline);
        module("Noise reduction")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(histogram() == nr);
        // One full-image rebuild may span several Metal tiles.
        const auto oneRebuild = detailPasses - beforeDenoise;
        QVERIFY(oneRebuild > 0);
        QCOMPARE(window.lastResult().gpu_counters.noise_passes, detailPasses + oneRebuild);
        exposure->setValue(.25);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(window.lastResult().gpu_counters.noise_passes, detailPasses + oneRebuild);
        exposure->setValue(0);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        module("Noise reduction")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        module("Sharpening / clarity")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 60000);
        module("Sharpening / clarity")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        auto *profile = window.findChild<QComboBox *>("lensProfile");
        QVERIFY(profile);
        profile->setCurrentIndex(profile->findData("none"));
        window.findChild<QDoubleSpinBox *>("lensManual")->setValue(1);
        module("Lens correction")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 90000);
        const auto corrected = histogram();
        QVERIFY(corrected != baseline);
        const auto corrections = window.counters().optical_corrections;
        module("Lens correction")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(histogram() == baseline);
        module("Lens correction")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(histogram() == corrected);
        QCOMPARE(window.counters().optical_corrections, corrections);
        module("Lens correction")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        window.findChild<QDoubleSpinBox *>("cropLeft")->setValue(10);
        window.findChild<QDoubleSpinBox *>("cropRight")->setValue(10);
        module("Crop / straighten")->setCheckState(Qt::Checked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QVERIFY(window.viewport()->imageSize().width < 4688);
        QVERIFY(window.findChild<QAction *>("rectangleTool")->isEnabled());
        QVERIFY(!picker->isEnabled());
        const auto project = root.filePath("output/editor-validation/common-adjustments.rawproc.json");
        QVERIFY(window.saveProject(project));
        const auto edits = window.edits();
        const auto savedHistogram = histogram();
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QVERIFY(window.edits() == edits);
        QVERIFY(histogram() == savedHistogram);
        QVERIFY(
            window.exportTo(root.filePath("output/editor-validation/common-crop.png"), Request::Kind::Png));
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), 1, 90000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        module("Crop / straighten")->setCheckState(Qt::Unchecked);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 45000);
        QCOMPARE(window.viewport()->imageSize().width, 4688);
        QVERIFY(picker->isEnabled());
        QCOMPARE(errors.count(), 0);
        QCOMPARE(file_sha256(photo), sourceHash);
        QVERIFY(sdrWindowSnapshot(window).save(root.filePath("output/editor-validation/common-editor.png")));
        nlohmann::json evidence = {{"white_balance_picker", true},
                                   {"per_module_bypass_retains_values", true},
                                   {"noise_cache_reused", true},
                                   {"optics_cache_reused", true},
                                   {"curves_popup", true},
                                   {"hdr_scopes_popup", true},
                                   {"crop_export_and_v2_project", true},
                                   {"source_unchanged", true}};
        QFile record(root.filePath("output/editor-validation/common-results.json"));
        QVERIFY(record.open(QIODevice::WriteOnly));
        record.write(QByteArray::fromStdString(evidence.dump(2) + "\n"));
    }
#ifdef Q_OS_MACOS
    void mac_window_header() {
        if (!native_presentation_available())
            QSKIP("Cocoa window system required");
        MainWindow window(false);
        auto *photo = window.findChild<QToolBar *>("photoToolbar");
        auto *display = window.findChild<QToolBar *>("displayToolbar");
        auto *open = window.findChild<QAction *>("openRaw");
        QVERIFY(photo && display && open);
        auto *button = photo->widgetForAction(open);
        QVERIFY(button);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.setWindowTitle("Example.ARW — Raw Processing[*]");
        for (int width : {1300, 1000}) {
            window.resize(width, 760);
            QCoreApplication::processEvents();
            auto error = checkMacHeader(window, *photo, *button);
            QVERIFY2(error.isEmpty(), qPrintable(error));
            QCOMPARE(photo->y(), display->y());
            QVERIFY(button->isVisibleTo(&window));
        }
        auto *overlays = window.findChild<QAction *>("showOverlays");
        QVERIFY(overlays);
        auto *tool = photo->widgetForAction(overlays);
        QVERIFY(tool && tool->isVisibleTo(&window));
        const bool checked = overlays->isChecked();
        clickMacHeaderTool(*tool);
        QTRY_COMPARE(overlays->isChecked(), !checked);
    }
    void mac_edr_patches() {
        QWidget native;
        native.resize(100, 100);
        native.show();
        HdrRenderer renderer(std::uintptr_t(native.winId()));
        Image patches(5, 1);
        const int nits[] = {100, 203, 300, 400, 500};
        for (int i=0; i<5; ++i)
            patches.pixels[i].fill(nits[i] / 203.f);
        const auto photo = to_linear_surface(patches);
        for (float systemWhite : {125.f, 203.f, 250.f}) {
            QVERIFY(renderer.render(photo, {}, QRectF(0,0,5,1), 203, false, true, systemWhite,
                                    0, false, QSize(5,1)));
            const auto actual = renderer.readback();
            QCOMPARE(actual.size(), QSize(5,1));
            const auto *row = reinterpret_cast<const float *>(actual.constScanLine(0));
            for (int i=0; i<5; ++i)
                for (int channel=0; channel<3; ++channel)
                    QVERIFY(std::abs(row[4*i+channel]*systemWhite-nits[i]) < .5f);
        }
    }
    void mac_mask_scroll_clipping() {
        if (!native_presentation_available())
            QSKIP("Cocoa window system required");
        MainWindow window(false);
        window.findChild<QAction *>("groupedInspector")->setChecked(false);
        window.resize(1200, 760);
        window.show();
        auto *list = window.findChild<QListWidget *>("adjustmentList");
        auto *pages = window.findChild<QStackedWidget *>("adjustmentPages");
        auto *mask = window.findChild<QWidget *>("maskPanel");
        auto *inspector = window.findChild<QWidget *>("inspector");
        QVERIFY(list && pages && mask && inspector);
        list->setCurrentRow(list->count() - 1);
        auto *scroll = qobject_cast<QScrollArea *>(pages->currentWidget());
        QVERIFY(scroll);
        QTRY_VERIFY(scroll->verticalScrollBar()->maximum() > 0);
        for (int position :
             {scroll->verticalScrollBar()->maximum(), 0, scroll->verticalScrollBar()->maximum() / 2}) {
            scroll->verticalScrollBar()->setValue(position);
            QCoreApplication::processEvents();
            QVERIFY(mask->isVisible());
            QVERIFY(scroll->viewport()->isVisibleTo(&window));
            auto *underList =
                window.childAt(list->viewport()->mapTo(&window, list->viewport()->rect().center()));
            QVERIFY(underList && (underList == list || list->isAncestorOf(underList)));
        }
        QVERIFY(window.viewport()->internalWinId());
        for (QWidget *raster : std::vector<QWidget *>{inspector, pages, scroll->viewport(), mask, list})
            QVERIFY2(!raster->internalWinId(), qPrintable(raster->objectName()));
        list->setCurrentRow(1);
        QCoreApplication::processEvents();
        QVERIFY(!mask->isVisibleTo(&window));
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure");
        QVERIFY(exposure->isVisibleTo(&window));
        for (auto *child : mask->findChildren<QWidget *>())
            QVERIFY(!child->isVisibleTo(&window));
    }
    void mac_packed_development() {
        const int w = 803, h = 67;
        auto image = std::make_shared<Image>(w, h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const float f = float((x * 11 + y * 7) % 113) / 70;
                image->pixels[size_t(y) * w + x] = {f - .12f, f * .43f, f * 1.7f};
            }
        RawFrame raw;
        raw.width = w;
        raw.height = h;
        raw.camera_to_srgb = {{ {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }};
        raw.metadata = {{"orientation_libraw", 5}};
        GpuProcessor gpu;
        Edits e;
        e.grade.exposure = .75f;
        e.grade.saturation = 1.1f;
        e.defringe.enabled = true;
        e.vignette.enabled = true;
        e.sharpening.enabled = true;
        e.sharpening.amount = .3f;
        e.noise.enabled = true;
        e.noise.radius = 2;
        auto develop = [&]() { return gpu.process(image, e, raw, {320, 240, 30, 30, 1}, false, {}, true); };
        auto first = develop();
        e.grade.exposure = -.5;
        auto second = develop();
        QCOMPARE(second.counters.uploads, first.counters.uploads);
        QCOMPARE(second.counters.sharp_passes, first.counters.sharp_passes);
        QCOMPARE(second.counters.noise_passes, first.counters.noise_passes);
        const auto detailed = apply_details(*image, e.noise, e.sharpening);
        const auto expected =
            apply_color(detailed, e.grade, e.white_balance, e.vignette, raw, {}, e.defringe);
        QVERIFY(difference(*second.host_image, expected).at("max_absolute_error").get<float>() < .0004f);
        const auto old = second.host_image->pixels.front();
        e.pixels.push_back({0, 0, pixel_space(e, raw), {4, -.5f, 2}});
        auto patched = develop();
        QCOMPARE(patched.counters.color_passes, second.counters.color_passes);
        const auto reference = apply_pixel_edits(second.host_image, e, raw, 5);
        QVERIFY(patched.host_image->pixels == reference->pixels);
        QCOMPARE(second.host_image->pixels.front(), old);
        const auto scopes = calculate_scopes(*reference, 5);
        QVERIFY(patched.scopes->hdr.histogram == scopes->hdr.histogram);
        e.pixels.clear();
        const auto restored = develop();
        QVERIFY(restored.host_image->pixels == second.host_image->pixels);
        e.noise.enabled = false;
        e.sharpening.enabled = false;
        const auto plain = develop();
        const auto plainRef = apply_color(*image, e.grade, e.white_balance, e.vignette, raw, {}, e.defringe);
        QVERIFY(difference(*plain.host_image, plainRef).at("max_absolute_error").get<float>() < .0004f);
    }
    void mac_curve_band() {
        CurveCanvas canvas;
        canvas.setCurve({{0, .5f}, {.5f, .7f}, {1, .5f}}, 4, 4 + LumaSat, CurveInterpolation::LocalSmooth);
        QVERIFY(canvas.addPointAt(.5f));
        const auto original = canvas.curve();
        const auto natural = canvas.pointInfluence(0);
        const auto narrow = canvas.pointInfluence(.125f);
        QCOMPARE(canvas.curve(), original);
        QVERIFY(natural[1024] > 0 && narrow[1024] == 0);
        QVERIFY(narrow[2048] > .99f && narrow[1840] > 0 && narrow[1840] < 1);
        QSignalSpy edits(&canvas, &CurveCanvas::changed);
        QVERIFY(canvas.anchorBand(.125f));
        QCOMPARE(edits.count(), 1);
        QCOMPARE(canvas.selectedPoint(), 2);
        QCOMPARE(canvas.curve().at(1), (CurvePoint{.375f, .5f}));
        QCOMPARE(canvas.curve().at(3), (CurvePoint{.625f, .5f}));
        QCOMPARE(canvas.pointInfluence(0), narrow);
        QVERIFY(!canvas.anchorBand(.25f));
        canvas.setCurve({{0, .55f}, {1, .55f}}, 4, 4 + HueSat, CurveInterpolation::LocalSmooth);
        QVERIFY(canvas.addPointAt(0));
        QVERIFY(canvas.anchorBand(.1f));
        const auto seam = canvas.pointInfluence(0);
        QVERIFY(seam.front() > .99f && seam.back() > .99f && seam[2048] == 0);
        QCOMPARE(canvas.curve().front().y, canvas.curve().back().y);
    }
    void mac_curve_preview() {
        RawFrame raw;
        raw.width = 821;
        raw.height = 71;
        raw.metadata = {{"orientation_libraw", 0}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto image = std::make_shared<Image>(raw.width, raw.height);
        const auto orange = srgb_to_rec2020({1.1f, .6f, .22f});
        std::fill(image->pixels.begin(), image->pixels.end(), orange);
        image->pixels[12] = {.5f, .5f, .5f};
        MaskShape box;
        box.points = {{720, 8}, {810, 63}};
        box.feather = 0;
        MaskGroup first;
        first.shapes = {box};
        first.protect = true;
        first.opacity = .3f;
        first.grade.exposure = .6f;
        MaskGroup second = first;
        second.id = 2;
        second.protect = false;
        second.opacity = .5f;
        second.grade.exposure = -.1f;
        Edits edits;
        edits.masks = {first, second};
        edits.grade.exposure = .5f;
        edits.grade.curves_enabled = true;
        edits.grade.curves.channels[0] = {{0, 0}, {.4f, .3f}, {1, 1}};
        GpuProcessor gpu;
        auto frame = gpu.process(image, edits, raw, {500, 300, 400, 35, 1}, false, {}, true).frame;
        QVERIFY(frame);
        for (int channel : {0, 1, 4 + LumaSat, 4 + HueHue, 4 + SatSat}) {
            const auto preview = gpu.curvePreview(edits, raw, *frame, 2, channel, {});
            QCOMPARE(preview->photo.size(), QSize(821, 71));
            const auto &point = preview->samples[25 * 821 + 780];
            QVERIFY(std::abs(point.coverage - .35f) < 1e-5);
            QCOMPARE(preview->samples[25 * 821 + 480].coverage, 0.f);
            auto expected = gpu.sampleCurve(edits, raw, 2, channel, 780, 25);
            if (channel <= 4)
                expected = std::log1p(expected) / std::log1p(second.grade.curves.range);
            QVERIFY(std::abs(point.input - expected) < .0001f);
        }
        const auto global = gpu.curvePreview(edits, raw, *frame, 0, 4 + HueSat, {});
        QVERIFY(global->samples[12].coverage < .001f);
        QVERIFY(global->samples[13].coverage > .999f);
    }
    void mac_layer_sidebar() {
        MainWindow window(false);
        prepareTestWindow(window);
        window.show();
        const auto path = QDir(QString::fromUtf8(RAWDEV_SOURCE_DIR)).filePath("TestImages/Building_In_Sunset.ARW");
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        const auto base = window.edits();
        auto *tabs = window.findChild<QTabWidget *>("browserTabs");
        auto *list = window.findChild<QListWidget *>("editLayerList");
        auto *panel = window.findChild<AdjustmentPanel *>();
        auto *masks = window.findChild<MaskPanel *>("maskPanel");
        auto *add = window.findChild<QPushButton *>("addEditLayer");
        auto *lock = window.findChild<QCheckBox *>("editLayerLocked");
        QVERIFY(tabs && list && panel && masks && add && lock);
        window.findChild<QAction *>("layersAction")->trigger();
        QCOMPARE(tabs->currentIndex(), 1);
        auto *exposure = panel->findChild<QDoubleSpinBox *>("exposure");
        auto *contrast = panel->findChild<QDoubleSpinBox *>("contrast");
        QVERIFY(exposure && contrast);
        add->click();
        exposure->setValue(.5);
        contrast->setValue(10);
        MaskShape box;
        box.points = {{100, 120}, {300, 350}};
        masks->addShape(box);
        auto *grouped = window.findChild<QAction *>("groupedInspector");
        const auto beforeSwitch = window.edits();
        auto *groups = panel->findChild<QTabBar *>("inspectorGroups");
        auto *compare = panel->findChild<QCheckBox *>("compareAdjustment3");
        auto *mask = panel->findChild<QCheckBox *>(
            QString("compareMask%1").arg(beforeSwitch.layers.front().adjustments.masks.front().id));
        QVERIFY(groups && compare && mask);
        groups->setCurrentIndex(0);
        QVERIFY(compare->isVisible() && mask->isVisible());
        QSignalSpy changes(panel, &AdjustmentPanel::edited);
        const QPoint indicator(12, compare->height() / 2);
        QTest::mouseClick(compare, Qt::LeftButton, Qt::NoModifier, indicator);
        QCOMPARE(groups->currentIndex(), 0);
        QCOMPARE(changes.count(), 1);
        auto expected = beforeSwitch;
        expected.layers.front().adjustments.grade.contrast_enabled = false;
        QCOMPARE(window.edits(), expected);
        QCOMPARE(contrast->value(), 10.);
        QVERIFY(!panel->findChild<QCheckBox *>("groupEnable3")->isChecked());
        QTest::keyClick(compare, Qt::Key_Space);
        QCOMPARE(window.edits(), beforeSwitch);
        QCOMPARE(changes.count(), 2);
        QTest::mouseClick(mask, Qt::LeftButton, Qt::NoModifier, indicator);
        expected = beforeSwitch;
        expected.layers.front().adjustments.masks.front().enabled = false;
        QCOMPARE(window.edits(), expected);
        QTest::mouseClick(mask, Qt::LeftButton, Qt::NoModifier, indicator);
        QCOMPARE(window.edits(), beforeSwitch);
        const QPoint name(68, mask->height() / 2);
        QTest::mouseClick(mask, Qt::LeftButton, Qt::NoModifier, name);
        QTest::mouseDClick(mask, Qt::LeftButton, Qt::NoModifier, name);
        QCOMPARE(groups->currentIndex(), 6);
        QCOMPARE(masks->group(), beforeSwitch.layers.front().adjustments.masks.front().id);
        QCOMPARE(masks->shape(), 0);
        QCOMPARE(changes.count(), 4);
        grouped->setChecked(false);
        grouped->setChecked(true);
        QCOMPARE(window.edits(), beforeSwitch);
        auto *enable = panel->findChild<QCheckBox *>("groupEnable3");
        auto *options = panel->findChild<QToolButton *>("groupOptions3");
        QVERIFY(enable && options);
        enable->click();
        QVERIFY(!window.edits().layers.at(0).adjustments.grade.contrast_enabled);
        QVERIFY(!compare->isChecked());
        QCOMPARE(contrast->value(), 10.);
        options->menu()->actions().last()->trigger();
        QCOMPARE(contrast->value(), 0.);
        QCOMPARE(exposure->value(), .5);
        contrast->setValue(10.);
        const auto first = window.edits().layers.at(0).adjustments;
        QCOMPARE(first.masks.size(), 1u);
        QCOMPARE(first.grade.exposure, .5f);
        lock->click();
        QVERIFY(!panel->isEnabled());
        add->click();
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(exposure->value(), 0.);
        QCOMPARE(contrast->value(), 0.);
        exposure->setValue(-.25);
        contrast->setValue(-12);
        box.points[0].x = 13;
        masks->addShape(box);
        QCOMPARE(window.edits().layers[0].adjustments, first);
        QCOMPARE(window.edits().layers[1].adjustments.masks.size(), 1u);
        QCOMPARE(window.edits().grade, base.grade);
        list->setCurrentRow(1);
        QCOMPARE(exposure->value(), .5);
        QCOMPARE(contrast->value(), 10.);
        QVERIFY(lock->isChecked());
        list->setCurrentRow(2);
        QCOMPARE(contrast->value(), -12.);
        const auto saved = window.edits();
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto file = directory.filePath("stack.rawproc.json");
        QVERIFY(window.saveProject(file));
        QVERIFY(window.openPath(file));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 90000);
        QCOMPARE(window.edits(), saved);
        QCOMPARE(list->currentRow(), 2);
        QCOMPARE(exposure->value(), -.25);
    }
    void mac_editing_passes() {
        RawFrame raw;
        raw.width = 801;
        raw.height = 90;
        raw.metadata = {{"orientation_libraw", 5}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto source = std::make_shared<Image>(raw.width, raw.height);
        for (size_t i = 0; i < source->pixels.size(); ++i) {
            const float v = .12f + (i % 127) / 84.f;
            source->pixels[i] = {v + .02f, v * .65f, v * .42f};
        }
        Edits edits;
        edits.grade.exposure = -.35f;
        MaskGroup mask;
        MaskShape box;
        box.points = {{8, 5}, {790, 86}};
        mask.shapes = {box};
        mask.grade.exposure = -.25f;
        edits.masks = {mask};
        EditLayer first, second;
        first.name = "Light";
        first.adjustments.grade.exposure = .6f;
        first.adjustments.grade.contrast = -.08f;
        first.adjustments.grade.curves_enabled = true;
        first.adjustments.grade.curves.selective[HueSat].points = {{0, .55f}, {1, .55f}};
        mask.shapes[0].points[0].x = 650;
        mask.grade.saturation = .3f;
        first.adjustments.masks = {mask};
        second.id = 2;
        second.name = "Finish";
        second.adjustments.grade.contrast = .31f;
        second.adjustments.grade.exposure = -.45f;
        second.adjustments.noise.enabled = true;
        second.adjustments.noise.luminance = .1f;
        second.adjustments.grade.curves_enabled = true;
        second.adjustments.grade.curves.channels[0] = {{0, 0}, {.4f, .36f}, {1, 1}};
        mask.shapes[0].points[0].x = 760;
        mask.grade.exposure = .75f;
        mask.range.luminance = true;
        mask.range.low = 1;
        second.adjustments.masks = {mask};
        edits.layers = {first, second};
        edits.geometry.enabled = true;
        edits.geometry.left = .15f;
        QCOMPARE(edits_from_json(edits_to_json(edits)), edits);
        const View view{320, 240, 30, 30, 1};
        GpuProcessor stack;
        auto render = [&](int selected) {
            return stack.process(source, edits, raw, view, false, {}, true, false, 1, false, true, selected);
        };
        const auto last = render(2);
        QVERIFY(last.layer_input && last.host_image && last.local_scopes);
        auto pass = [&](std::shared_ptr<const Image> input, int id) {
            GpuProcessor fresh;
            auto stage = edits.stage(id);
            if (id != 2)
                stage.geometry = {};
            return fresh.process(input, stage, raw, view, false, {}, false, true, 0, false, true).host_image;
        };
        const auto base = pass(source, 0);
        const auto intermediate = pass(base, 1);
        const auto expected = pass(intermediate, 2);
        QVERIFY(last.layer_input->pixels == intermediate->pixels);
        QVERIFY(last.host_image->pixels == expected->pixels);
        const auto earlier = render(1);
        QVERIFY(earlier.layer_input->pixels == base->pixels);
        QVERIFY(earlier.host_image->pixels == expected->pixels);
        edits.layers[0].enabled = false;
        QVERIFY(render(2).host_image->pixels == pass(base, 2)->pixels);
        edits.layers[0].enabled = true;
        edits.layers[1].adjustments.grade.exposure += .3f;
        QVERIFY(render(2).host_image->pixels == pass(intermediate, 2)->pixels);
        edits.layers[0].adjustments.grade.exposure -= .25f;
        QVERIFY(render(2).host_image->pixels == pass(pass(base, 1), 2)->pixels);
    }
    void mac_fractional_hue() {
        RawFrame raw;
        raw.width=320;
        raw.height=48;
        raw.metadata = {{"orientation_libraw",0}};
        raw.camera_to_srgb = {{{1,0,0},{0,1,0},{0,0,1}}};
        auto image = std::make_shared<Image>(raw.width,raw.height);
        std::fill(image->pixels.begin(),image->pixels.end(),Rgb{.67f,.34f,.22f});
        GpuProcessor gpu;
        Edits edits;
        const View view{320,48,160,24,1};
        for (float hue : {.07f, -.15f, .51f}) {
            edits.grade.hue=hue;
            const auto cpu=apply_color(*image,edits.grade,edits.white_balance,{},raw);
            const auto result=gpu.process(image,edits,raw,view,false,{},true);
            QVERIFY(result.host_image);
            QVERIFY(difference(*result.host_image,cpu).at("max_absolute_error").get<float>() < .0001f);
            QVERIFY(difference(*result.host_image,*image).at("max_absolute_error").get<float>() > .00015f);
        }
    }
    void mac_selective_layers() {
        RawFrame raw;
        raw.width = 803;
        raw.height = 91;
        raw.metadata = {{"orientation_libraw", 0}};
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        auto image = std::make_shared<Image>(raw.width, raw.height);
        for (size_t i = 0; i < image->pixels.size(); ++i) {
            const auto f = float(i % 113) / 100;
            image->pixels[i] = srgb_to_rec2020({f * 1.2f, .65f, 1 - f});
        }
        GpuProcessor gpu;
        Edits e;
        e.grade.curves_enabled = true;
        auto &curves = e.grade.curves;
        for (int i = 0; i < SelectiveCount; ++i) {
            curves.selective[i].points = {{0, .5f}, {.3f, .53f}, {.75f, .44f}, {1, .5f}};
            curves.selective[i].amount = .8f;
        }
        const View view{320, 240, 30, 30, 1};
        auto render = [&] { return gpu.process(image, e, raw, view, false, {}, true); };
        for (auto mode : {CurveInterpolation::Linear, CurveInterpolation::Smooth, CurveInterpolation::LocalSmooth}) {
            curves.interpolation = mode;
            const auto expected = apply_color(*image, e.grade, e.white_balance, {}, raw);
            const auto result = render();
            QVERIFY(difference(*result.host_image, expected).at("max_absolute_error").get<float>() < .0005f);
            for (int c = 4; c < 4 + SelectiveCount; ++c) {
                const auto sampled = gpu.sampleCurve(e, raw, 0, c, 68, 4);
                const auto reference = curve_input_at(*image, e.grade, e.white_balance, {}, {}, raw, 68, 4, c);
                QVERIFY(std::abs(sampled - reference) < 1e-4);
            }
        }
        MaskGroup cloud;
        cloud.protect = true;
        cloud.opacity = .8f;
        MaskShape shape;
        shape.points = {{639, 1}, {790, 80}};
        shape.feather = 4;
        cloud.shapes = {shape};
        cloud.grade = e.grade;
        auto second = cloud;
        second.id = 2;
        second.opacity = 1;
        second.shapes.front().points.front().x = 678;
        MaskGroup finish;
        finish.whole_image = true;
        finish.id = 3;
        finish.grade.exposure = 1;
        e.masks = {cloud, second, finish};
        const auto result = render();
        const auto global = apply_color(*image, e.grade, e.white_balance, {}, raw);
        const auto reference = apply_masks(global, e.masks, raw);
        QVERIFY(difference(*result.host_image, reference).at("max_absolute_error").get<float>() < .001f);
        const auto probe = gpu.sampleCurve(e, raw, 3, 4 + LumaSat, 749, 27);
        MaskCurveProbe cpu{3, 4 + LumaSat, 749, 27};
        apply_masks(global, e.masks, raw, {}, nullptr, {}, {}, nullptr, &cpu);
        QVERIFY(cpu.sampled && std::abs(cpu.value - probe) < .001f);
    }
    void mac_masked_shared_preview() {
        constexpr int w = 803, h = 77;
        auto image = std::make_shared<Image>(w, h);
        for (size_t i = 0; i < image->pixels.size(); ++i) {
            const auto value = float(i % 107) / 97;
            image->pixels[i] = {value - .02f, value * .8f, value * 1.1f};
        }
        RawFrame raw;
        raw.width = w;
        raw.height = h;
        raw.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        raw.metadata = {{"orientation_libraw", 5}};
        Edits edits;
        edits.noise.enabled = true;
        edits.noise.luminance = .3f;
        edits.noise.blotches = .15f;
        MaskGroup mask;
        MaskShape shape;
        shape.points = {{728, 4}, {802, 74}};
        mask.shapes = {shape};
        mask.range.luminance = true;
        mask.range.low = -2.f;
        mask.grade.exposure = .75f;
        edits.masks = {mask};
        GpuProcessor gpu;
        const View view{320, 240, 30, 30, 1};
        auto render = [&] { return gpu.process(image, edits, raw, view, false, {}, true); };
        const auto original = render();
        QVERIFY(original.frame && original.frame->native && original.host_image);
        const Image saved = *original.host_image;
        edits.grade.contrast = .3f;
        const auto graded = render();
        QVERIFY(graded.frame && graded.frame->native && graded.host_image);
        QCOMPARE(graded.counters.noise_passes, original.counters.noise_passes);
        const auto checkAgainstHost = [&](const GpuPreview &preview) {
            GpuProcessor fresh;
            const auto host = fresh.process(image, edits, raw, view, false, {}, false, true, 0, false, true);
            QVERIFY(host.host_image && preview.host_image);
            QVERIFY(preview.host_image->pixels == host.host_image->pixels);
        };
        checkAgainstHost(graded);
        edits.masks.front().shapes.front().points.front().x = 650;
        const auto moved = render();
        QCOMPARE(moved.counters.noise_passes, graded.counters.noise_passes);
        checkAgainstHost(moved);
        edits.noise.luminance = .6f;
        const auto filtered = render();
        QVERIFY(filtered.counters.noise_passes > moved.counters.noise_passes);
        checkAgainstHost(filtered);
        QVERIFY(original.host_image->pixels == saved.pixels);
    }
    void mac_sparse_pyramid() {
        for (const auto &[w, h] : {std::pair{31, 18}, {17, 1}, {1, 9}, {32, 32}, {803, 67}}) {
            auto image = std::make_shared<Image>(w, h);
            for (size_t i = 0; i < image->pixels.size(); ++i)
                image->pixels[i] = {float(i % 57) * .13f - .9f, .2f, float(i % 19) * .6f};
            GpuFrame sparse, expected;
            sparse.buildLevels(image, {});
            std::vector<GpuFrame::Patch> changes = {{0, {0, 3, -.2f}},
                                                    {uint32_t(w * h - 1), {5, -1, 3}},
                                                    {uint32_t(w * h / 2), {-.3f, 2.1f, 7}},
                                                    { 0,
                                                      {1, -2, 3} }};
            sparse.setPatches(changes, {});
            auto dense = std::make_shared<Image>(*image);
            for (auto &p : changes)
                dense->pixels[p.index] = p.rgb;
            expected.buildLevels(dense, {});
            QCOMPARE(sparse.levels.size(), expected.levels.size());
            for (size_t l = 0; l < sparse.levels.size(); ++l) {
                auto actual = sparse.materialize(l);
                QVERIFY(difference(*actual, *expected.levels[l]).at("max_absolute_error").get<float>() <
                        .00002f);
            }
            GpuFrame next;
            next.width = w;
            next.height = h;
            next.levels = sparse.levels;
            const uint32_t middle = uint32_t(w * h / 2);
            auto changed = next.setPatches({{middle, {4, 1, -1}}, { 0, {1, -2, 3} }}, {}, &sparse);
            QCOMPARE(changed.size(), size_t(2));
            auto revised = std::make_shared<Image>(*image);
            revised->pixels[0] = {1, -2, 3};
            revised->pixels[middle] = {4, 1, -1};
            expected.buildLevels(revised, {});
            for (size_t l = 0; l < next.levels.size(); ++l)
                QVERIFY(difference(*next.materialize(l), *expected.levels[l])
                            .at("max_absolute_error")
                            .get<float>() < .00002f);
            QCOMPARE(sparse.sample(0, w * h - 1), Rgb({5, -1, 3}));
            sparse.setPatches({}, {});
            QCOMPARE(sparse.materialize(0), std::shared_ptr<const Image>(image));
        }
    }
    void mac_shared_frame_presentation() {
        const int w = 805, h = 71;
        auto source = std::make_shared<Image>(w, h);
        std::fill(source->pixels.begin(), source->pixels.end(), Rgb{.18f, .25f, .43f});
        RawFrame raw;
        raw.width = w;
        raw.height = h;
        raw.camera_to_srgb = {{ {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }};
        raw.metadata = {{"orientation_libraw", 0}};
        GpuProcessor gpu;
        Edits edits;
        auto preview = [&] {
            return gpu.process(source, edits, raw, {w, h, w * .5, h * .5, 1}, false, {}, true, false, 0, true,
                               true);
        };
        auto original = preview();
        QVERIFY(original.frame && original.frame->native);
        edits.pixels.push_back({w - 1, h - 1, pixel_space(edits, raw), {-.25f, 2.5f, 1}});
        auto patched = preview();
        QCOMPARE(patched.frame->levels, original.frame->levels);
        QCOMPARE(patched.frame->native, original.frame->native);
        QVERIFY(!patched.host_image);
        const auto exported = gpu.process(source, edits, raw, {}, false, {}, false, true, 0, true, true);
        QCOMPARE(exported.host_image->pixels.back(), edits.pixels.front().rgb);
        QWidget native;
        native.show();
        HdrRenderer renderer(std::uintptr_t(native.winId()));
        for (const auto &frame : {patched.frame, original.frame, patched.frame}) {
            QVERIFY(renderer.setGpuFrame(frame));
            for (int l : {0, 1, 3}) {
                const auto &im = *frame->levels[l];
                const QSize size(im.width, im.height);
                QVERIFY(renderer.render({}, {}, QRectF(QPointF(), QSizeF(size)), 203, false, true, 203, l,
                                        false, size));
                const auto pixels = renderer.readback();
                const auto *row = reinterpret_cast<const float *>(pixels.constScanLine(im.height - 1));
                const auto expected = rec2020_to_srgb(frame->sample(l, im.pixels.size() - 1));
                for (int c = 0; c < 3; ++c)
                    QVERIFY(std::abs(row[4 * (im.width - 1) + c] - expected[c]) < .004f);
            }
        }
        auto held = original.frame->materialize(0);
        const auto reference = held->pixels.front();
        renderer.setGpuFrame({});
        original = {};
        patched = {};
        for (float ev : {1.f, 2.f, -1.f, .5f}) {
            edits.grade.exposure = ev;
            preview();
        }
        QCOMPARE(held->pixels.front(), reference);
    }
    void mac_masked_detail_latency() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_MAC_TIMING"))
            QSKIP("Opt-in Metal timing");
        RawFrame raw;
        raw.width = 2401;
        raw.height = 1601;
        raw.camera_to_srgb = {{ {1, 0, 0}, {0, 1, 0}, {0, 0, 1} }};
        raw.metadata = {{"orientation_libraw", 0}};
        auto image = std::make_shared<Image>(raw.width, raw.height);
        for (size_t i = 0; i < image->pixels.size(); ++i) {
            const float n = float(i % 101) / 128;
            image->pixels[i] = {n, n * .6f, n * 2.f};
        }
        Edits edits;
        edits.noise.enabled = true;
        edits.sharpening.enabled = true;
        edits.noise.blotches = .3f;
        MaskShape rect;
        rect.points = {{3, 4}, {1600, 1200}};
        MaskGroup group;
        group.shapes = {rect};
        group.grade.exposure = .4f;
        edits.masks = {group};
        GpuProcessor gpu;
        for (float ev : {0.f, .2f, .4f, .6f}) {
            edits.grade.exposure = ev;
            QElapsedTimer t;
            t.start();
            auto result = gpu.process(image, edits, raw, {640, 480, 500, 500, 1}, false, {}, true);
            qInfo() << "Masked detail frame" << ev << t.elapsed() << "ms";
            QVERIFY(result.frame && result.scopes);
        }
    }
    void mac_interactive_photo() {
        const auto path = qEnvironmentVariable("RAWDEV_TEST_MAC_RAW");
        if (path.isEmpty())
            QSKIP("Set RAWDEV_TEST_MAC_RAW to benchmark a local RAW");
        MainWindow window(false);
        window.resize(1230, 800);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred);
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 120000);
        auto *canvas = window.viewport();
        QTRY_VERIFY_WITH_TIMEOUT(canvas->directGpuActive(), 15000);
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure");
        QVERIFY(exposure);

        const int x = 100, y = 100;
        auto finish = [&](const char *name, QElapsedTimer &timer) {
            while (window.busy() && timer.elapsed() < 60000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                QThread::msleep(1);
            }
            QVERIFY(!window.busy() && errors.isEmpty());
            qInfo() << name << timer.elapsed() << "ms" << window.lastResult().timings;
        };
        auto firstExposure = true;
        for (double value : {.5, 1., -.25}) {
            QElapsedTimer t;
            t.start();
            exposure->setValue(value);
            QImage live;
            if (firstExposure) {
                live = canvas->hdrReadback();
                qInfo() << "first exposure readback" << t.elapsed() << "ms";
            }
            finish("exposure", t);
            if (firstExposure) {
                const auto settled = canvas->hdrReadback();
                QCOMPARE(live.size(), settled.size());
                QVERIFY(!live.isNull());
                const auto center = live.rect().center();
                for (int j = -10; j <= 10; ++j) {
                    const auto *a =
                        reinterpret_cast<const float *>(live.constScanLine(center.y() + j)) + center.x() * 4;
                    const auto *b = reinterpret_cast<const float *>(settled.constScanLine(center.y() + j)) +
                                    center.x() * 4;
                    for (int c = 0; c < 3; ++c)
                        QVERIFY(std::abs(a[c] - b[c]) <= .004f * std::max(1.f, std::abs(b[c])));
                }
                firstExposure = false;
            }
            QCOMPARE(window.lastResult().request.edits.grade.exposure, float(value));
        }
        auto edits = window.edits();
        edits.pixels.push_back(
            {x, y, pixel_space(edits, *window.lastResult().single_raw), {-.25f, 1.5f, 4.f}});
        for (int i = 0; i < 3; ++i) {
            edits.pixels.back().rgb[0] = -.25f * i;
            QElapsedTimer t;
            t.start();
            window.changeEdits(edits, "Change pixel");
            finish("pixel", t);
            QCOMPARE(window.lastResult().request.edits.pixels, edits.pixels);
            const auto values = hostPixelNeighborhood(*window.lastResult().gpu_frame, edits,
                                                      *window.lastResult().single_raw, {x + .5, y + .5});
            QVERIFY(values.values[12] && *values.values[12] == edits.pixels[0].rgb);
        }
        auto *pixelMode = window.findChild<QAction *>("pixelEditMode");
        QVERIFY(pixelMode && pixelMode->isEnabled());
        pixelMode->setChecked(true);
        const auto generation = window.lastResult().request.generation;
        QElapsedTimer opening;
        opening.start();
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, canvas->rect().center());
        auto *dialog = window.findChild<PixelEditor *>();
        QVERIFY(dialog);
        qInfo() << "Open pixel editor" << opening.elapsed() << "ms";
        QCOMPARE(window.lastResult().request.generation, generation);
        dialog->reject();
    }
    void mac_photo_workflow() {
        const auto path=qEnvironmentVariable("RAWDEV_TEST_MAC_RAW");
        if (path.isEmpty()) QSKIP("Set RAWDEV_TEST_MAC_RAW to an available Bayer RAW");
        QTemporaryDir output;
        QVERIFY(output.isValid());
        MainWindow window(false);
        window.resize(1100,750);
        window.show();
        QSignalSpy errors(&window,&MainWindow::errorOccurred), exports(&window,&MainWindow::exportFinished);
        QVERIFY(window.openPath(path));
        QTRY_VERIFY_WITH_TIMEOUT((window.ready() && !window.busy()) || !errors.empty(),150000);
        QVERIFY2(errors.empty(), errors.empty() ? "" : qPrintable(errors.front().front().toString()));
        QVERIFY(window.lastResult().gpu);
        QVERIFY(window.lastResult().processing_device.contains("Metal"));
        window.raise();
        window.activateWindow();
        window.viewport()->update();
        QTRY_VERIFY_WITH_TIMEOUT(window.viewport()->hdrFrames()>0, 12000);
        qInfo() << window.viewport()->displayStatus() << "presented frames" << window.viewport()->hdrFrames();
        qInfo() << "Opened" << window.lastResult().storage_size.width << window.lastResult().storage_size.height
                << window.lastResult().processing_device << window.lastResult().timings;
        auto edits=window.edits();
        edits.vignette.enabled=true;
        edits.vignette.amount=-.6f;
        edits.grade.exposure=.5f;
        edits.geometry.enabled=true;
        edits.geometry.left=.45f; edits.geometry.right=.55f;
        edits.geometry.top=.45f; edits.geometry.bottom=.55f;
        window.changeEdits(edits, "Crop and vignette");
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(),120000);
        QVERIFY(errors.empty());
        QVERIFY(window.saveProject(output.filePath("photo.rawproc.json")));
        for (const auto kind : {ExportKind::Exr,ExportKind::Png,ExportKind::Jpeg,ExportKind::Avif,ExportKind::Heic,ExportKind::Jxl}) {
            const auto file=output.filePath("crop."+export_extension(kind));
            const int count=exports.count();
            ExportSettings settings;
            settings.hdr=(kind==ExportKind::Avif || kind==ExportKind::Heic || kind==ExportKind::Jxl);
            QVERIFY(window.exportTo(file,kind,settings));
            QTRY_VERIFY_WITH_TIMEOUT(exports.count()>count || !errors.empty(),120000);
            QVERIFY2(errors.empty(), errors.empty() ? "" : qPrintable(errors.front().front().toString()));
            QVERIFY(QFileInfo(file).size()>100);
            if(kind==ExportKind::Exr) {
                const auto exr=read_exr(native_path(file));
                QVERIFY(exr.width>20 && exr.height>20);
            }
            qInfo() << "Exported" << export_extension(kind) << QFileInfo(file).size();
        }
    }
#endif
    void full_raw_workflow() {
        const QDir root(QString::fromUtf8(RAWDEV_SOURCE_DIR));
        const auto raw = root.filePath("TestImages/Building_In_Sunset.ARW");
        if (!QFile::exists(raw))
            QSKIP("Local Sony regression fixture is not present");
        const auto folder = root.filePath("output/editor-validation");
        QVERIFY(QDir().mkpath(folder));
        const auto project = folder + QString::fromUtf8("/grille-測試.rawproc.json");
        const auto exr = folder + "/edited.exr", png = folder + "/edited.png";
        MainWindow window(false);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1600, 1000);
        window.show();
        QSignalSpy errors(&window, &MainWindow::errorOccurred), exports(&window, &MainWindow::exportFinished);
        int heartbeat = 0;
        QTimer timer;
        timer.setInterval(20);
        connect(&timer, &QTimer::timeout, this, [&] { ++heartbeat; });
        timer.start();
        QVERIFY(window.openPath(raw));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QCOMPARE(errors.count(), 0);
        QVERIFY(heartbeat > 5);
        QCOMPARE(window.viewport()->imageSize().width, 4688);
        QCOMPARE(window.viewport()->imageSize().height, 7028);
        const auto sourceHash = window.lastResult().source_hash;
        QCOMPARE(window.counters().decodes, 1u);
        QCOMPARE(window.counters().reconstructions, 1u);
        auto baseline = window.lastResult().composed;
        auto *displayMode = window.findChild<QAction *>("displayMode");
        QVERIFY(displayMode);
        QVERIFY(window.viewport()->hdrEnabled());
        const auto display = window.viewport()->displayInfo();
        if (display.hdr) {
            QVERIFY2(window.viewport()->hdrActive(), qPrintable(window.viewport()->displayDetails()));
            QVERIFY(!window.viewport()->hdrReadback().isNull());
        }
        // Qt screenshots are explicitly SDR; HDR is verified through FP16 readback.
        displayMode->trigger();
        QVERIFY(!window.viewport()->hdrEnabled());
        QVERIFY(!window.viewport()->hdrActive());
        QVERIFY(!window.busy());
        QVERIFY(window.lastResult().composed == baseline);
        QCOMPARE(window.counters().reconstructions, 1u);
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/editor-fit.png"));
        window.viewport()->setZoom(1);
        window.viewport()->centerOn(2650, 2250);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.viewport()->view().zoom, 1.0);
        displayMode->trigger();
        QVERIFY(window.viewport()->hdrEnabled());
        if (display.hdr) {
            const auto presented = window.viewport()->hdrReadback();
            QCOMPARE(presented.size(),
                     QSize(window.viewport()->view().width, window.viewport()->view().height));
            std::size_t highlights = 0;
            for (int y = 0; y < presented.height(); y += 3) {
                const auto *output = reinterpret_cast<const float *>(presented.constScanLine(y));
                for (int x = 0; x < presented.width(); x += 3) {
                    const auto input =
                        sourceAtPixel(*window.viewport(), *baseline, window.lastResult().orientation, x, y);
                    if (!input)
                        continue;
                    const auto rgb = rec2020_to_srgb(*input);
                    for (int c = 0; c < 3; ++c) {
                        const float expected = rgb[c] * presentationScale(*window.viewport());
                        QVERIFY2(std::abs(output[4 * x + c] - expected) <
                                     std::max(0.001f, std::abs(expected) * 0.001f),
                                 qPrintable(QString("Grille pixel %1,%2 channel %3: %4 vs %5")
                                                .arg(x)
                                                .arg(y)
                                                .arg(c)
                                                .arg(output[4 * x + c])
                                                .arg(expected)));
                        highlights += rgb[c] > 1;
                    }
                }
            }
            QVERIFY(highlights > 0);
        }
        QCOMPARE(window.viewport()->sdrSnapshot().width(),
                 qRound(window.viewport()->width() * window.viewport()->devicePixelRatioF()));
        auto *rectangle = window.findChild<QAction *>("rectangleTool");
        QVERIFY(rectangle);
        window.findChild<QComboBox *>("maskMode")->setCurrentIndex(1);
        rectangle->setChecked(true);
        auto *canvas = window.viewport();
        auto start = canvas->widgetAt({2300, 2000}).toPoint(), end = canvas->widgetAt({3000, 2500}).toPoint();
        QVERIFY(canvas->rect().contains(start) && canvas->rect().contains(end));
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(canvas, end, 20);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, end);
        QCOMPARE(window.edits().regions.size(), std::size_t(1));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        const auto region = window.edits().regions[0];
        QVERIFY(std::abs(region.x - 4528) <= 1 && std::abs(region.y - 2300) <= 1);
        QVERIFY(std::abs(region.width - 500) <= 1 && std::abs(region.height - 700) <= 1);
        QCOMPARE(window.counters().reconstructions, 2u);
        QCOMPARE(window.counters().decodes, 1u);
        QVERIFY(window.lastResult().composed->pixels.front() == baseline->pixels.front());
        // Each completed drag is one undoable geometry edit in portrait coordinates.
        auto center = canvas->widgetAt({2650, 2250}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(canvas, center + QPoint(20, -30), 10);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, center + QPoint(20, -30));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().regions[0].x, region.x + qRound(30 * canvas->devicePixelRatioF()));
        QCOMPARE(window.edits().regions[0].y, region.y + qRound(20 * canvas->devicePixelRatioF()));
        QCOMPARE(window.edits().regions[0].width, region.width);
        QCOMPARE(window.edits().regions[0].height, region.height);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.edits().regions[0] == region);
        auto corner = canvas->widgetAt({3000, 2500}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, corner);
        QTest::mouseMove(canvas, corner + QPoint(15, 25), 10);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, corner + QPoint(15, 25));
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().regions[0].width, region.width + qRound(25 * canvas->devicePixelRatioF()));
        QCOMPARE(window.edits().regions[0].height, region.height + qRound(15 * canvas->devicePixelRatioF()));
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.edits().regions[0] == region);
        QCOMPARE(window.counters().reconstructions, 2u);
        auto *strength = window.findChild<QDoubleSpinBox *>("strength");
        QVERIFY(strength);
        strength->setValue(0);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.lastResult().composed->pixels == baseline->pixels);
        window.undoStack()->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().regions[0].strength, 1.0f);
        auto *exposure = window.findChild<QDoubleSpinBox *>("exposure");
        auto *saturation = window.findChild<QDoubleSpinBox *>("saturation");
        QVERIFY(exposure && saturation);
        for (int i = 0; i < 15; ++i)
            exposure->setValue(i / 10.0);
        exposure->setValue(1.0);
        saturation->setValue(110);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.lastResult().request.edits.grade.exposure, 1.0f);
        QCOMPARE(window.counters().decodes, 1u);
        QCOMPARE(window.counters().reconstructions, 2u);
        auto *cancel = window.findChild<QAction *>("cancelProcessing");
        QVERIFY(cancel);
        exposure->setValue(2.0);
        QVERIFY(cancel->isEnabled());
        cancel->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.lastResult().request.edits.grade.exposure, 1.0f);
        QCOMPARE(window.edits().grade.exposure, 2.0f);
        exposure->setValue(1.0);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        auto *algorithm = window.findChild<QComboBox *>("algorithm");
        QVERIFY(algorithm);
        algorithm->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.counters().reconstructions, 3u);
        algorithm->setCurrentIndex(0);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.counters().reconstructions, 3u);
        rectangle->setChecked(true);
        start = canvas->widgetAt({2850, 2100}).toPoint();
        end = canvas->widgetAt({2950, 2200}).toPoint();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(canvas, end, 20);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, end);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QCOMPARE(window.edits().regions.size(), std::size_t(2));
        QCOMPARE(window.counters().reconstructions, 3u);
        QVERIFY(window.saveProject(project));
        QVERIFY(window.undoStack()->isClean());
        const auto savedEdits = window.edits();
        auto savedComposition = window.lastResult().composed;
        window.viewport()->setZoom(2);
        window.viewport()->centerOn(2600, 2250);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.viewport()->hdrEnabled());
        if (display.hdr) {
            QVERIFY(window.viewport()->hdrActive());
            QVERIFY(!window.viewport()->hdrReadback().isNull());
        }
        displayMode->trigger();
        QVERIFY(sdrWindowSnapshot(window).save(folder + "/editor-grille-200.png"));
        displayMode->trigger();
        auto *bypass = window.findChild<QAction *>("bypassEdits");
        QVERIFY(bypass);
        bypass->setChecked(true);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.lastResult().composed->pixels == baseline->pixels);
        QCOMPARE(window.counters().reconstructions, 3u);
        bypass->setChecked(false);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QVERIFY(window.exportTo(exr, Request::Kind::Exr));
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), 1, 45000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        auto exported = read_exr(native_path(exr));
        QCOMPARE(exported.width, 4688);
        QCOMPARE(exported.height, 7028);
        const auto expected = grade_pixel(savedComposition->pixels[7027], savedEdits.grade);
        for (int c = 0; c < 3; ++c)
            QVERIFY(std::abs(exported.pixels[0][c] - expected[c]) <
                    1e-5f * std::max(1.f, std::abs(expected[c])));
        QVERIFY(statistics(exported)["samples_above_one"].get<std::size_t>() > 0);
        exported.pixels.clear();
        exported.pixels.shrink_to_fit();
        QVERIFY(window.exportTo(png, Request::Kind::Png));
        QTRY_COMPARE_WITH_TIMEOUT(exports.count(), 2, 45000);
        QTRY_VERIFY_WITH_TIMEOUT(!window.busy(), 15000);
        QImageReader pngReader(png);
        QCOMPARE(pngReader.size(), QSize(4688, 7028));
        auto rendered = pngReader.read();
        QCOMPARE(rendered.colorSpace(), QColorSpace(QColorSpace::SRgb));
        rendered = {};
        QCOMPARE(errors.count(), 0);
        QCOMPARE(window.counters().reconstructions, 3u);
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        QVERIFY(window.edits() == savedEdits);
        QVERIFY(window.lastResult().composed->pixels == savedComposition->pixels);
        QCOMPARE(window.lastResult().source_hash, sourceHash);
        QCOMPARE(file_sha256(raw), sourceHash);
        QFile projectFile(project);
        QVERIFY(projectFile.open(QIODevice::ReadOnly));
        auto bad = nlohmann::json::parse(projectFile.readAll().toStdString());
        bad["raw"]["sha256"] = std::string(64, '0');
        QFile badFile(folder + "/wrong-source.rawproc.json");
        QVERIFY(badFile.open(QIODevice::WriteOnly));
        badFile.write(QByteArray::fromStdString(bad.dump()));
        badFile.close();
        QVERIFY(window.openPath(badFile.fileName()));
        QTRY_VERIFY_WITH_TIMEOUT(errors.count() == 1 && !window.busy(), 15000);
        QVERIFY(!window.ready());
        QVERIFY(errors.last().first().toString().contains("fingerprint"));
        QVERIFY(window.openPath(project));
        QTRY_VERIFY_WITH_TIMEOUT(window.ready() && !window.busy(), 45000);
        nlohmann::json evidence = {{"source_sha256", sourceHash.toStdString()},
                                   {"full_resolution", {4688, 7028}},
                                   {"ui_responsive_heartbeat_ticks", heartbeat},
                                   {"decodes_before_reopen", 1},
                                   {"reconstructions_before_reopen", 3},
                                   {"regions_saved", 2},
                                   {"project_roundtrip_exact", true},
                                   {"exr_verified", true},
                                   {"png_pixels_and_srgb_profile_verified", true},
                                   {"wrong_source_rejected", true},
                                   {"source_unchanged", true},
                                   {"qt_version", qVersion()},
                                   {"platform", QGuiApplication::platformName().toStdString()},
                                   {"device_pixel_ratio", window.devicePixelRatioF()},
                                   {"cancelled_preview_discarded", true}};
        evidence["region_move_resize_undo_verified"] = true;
        evidence["hdr"] = {{"default_requested", true},
                           {"active_on_test_monitor", display.hdr},
                           {"adapter", display.adapter.toStdString()},
                           {"display", display.name.toStdString()},
                           {"white_nits", display.white_nits},
                           {"white_from_windows", display.white_known},
                           {"reported_peak_nits", display.peak_nits},
                           {"bits_per_color", display.bits_per_color},
                           {"fp16_grille_readback_verified", display.hdr},
                           {"mode_switch_reuses_processing", true},
                           {"region_edits_performed_with_hdr_requested", true}};
        QFile record(folder + "/results.json");
        QVERIFY(record.open(QIODevice::WriteOnly));
        record.write(QByteArray::fromStdString(evidence.dump(2) + "\n"));
    }
};
QTEST_MAIN(DesktopTests)
#include "gui_tests.moc"
