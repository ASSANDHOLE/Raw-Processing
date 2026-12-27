// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "backend.hpp"
#include "defaults.hpp"
#include "overlay_visibility.hpp"
#include "viewport.hpp"
#include <QMainWindow>
#include <QPointer>
#include <QUndoStack>
#include <map>

class QAction;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;
class QTabWidget;
class QToolBar;
class QToolButton;

namespace rawdev::gui {
class AdjustmentPanel;
#ifdef Q_OS_MACOS
class PresetSession;
#endif
class CurveDialog;
class BracketDialog;
class PixelShiftDialog;
class PixelEditor;
class MenuCaption;
#ifdef Q_OS_WIN
class SdrSession;
#endif
class ZoomControl;
class ScopeDialog;
class ScopePlot;
class MaskPanel;
class LayerPanel;
class ModelStore;
class AgentControl;
class ModelDialog;
class SegmentationDialog;
class MainWindow : public QMainWindow {
    Q_OBJECT
  public:
    explicit MainWindow(bool interactive = true, QWidget *parent = nullptr);
    ~MainWindow() override;
    bool openPath(const QString &path);
    bool openBracket(const QStringList &paths);
    bool openPixelShift(const QStringList &paths);
    bool saveProject(const QString &path);
    bool exportTo(const QString &path, Request::Kind kind, const ExportSettings &settings = {});
    void changeEdits(const Edits &edits, const QString &description);
    bool ready() const {
        return ready_;
    }
    bool busy() const {
        return controller_->busy() || validation_pending_;
    }
    const Edits &edits() const {
        return edits_;
    }
    Counters counters() const {
        return last_.counters;
    }
    const Result &lastResult() const {
        return last_;
    }
    Viewport *viewport() const {
        return viewport_;
    }
    QUndoStack *undoStack() const {
        return undo_;
    }
  signals:
    void imageReady();
    void errorOccurred(const QString &error);
    void exportFinished(const QString &path);

  protected:
    void closeEvent(QCloseEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override;
#endif

  private:
    bool eventFilter(QObject *object, QEvent *event) override;
    MenuCaption *menu_caption_{};
#ifdef Q_OS_WIN
    std::unique_ptr<SdrSession> sdr_session_;
#endif
    friend class AgentControl;
    AgentControl *agent_{};
    QAction *agent_action_{};
    Controller *controller_{};
    Viewport *viewport_{};
    QUndoStack *undo_{};
    QListWidget *files_{}, *regions_{};
    QComboBox *algorithm_{}, *highlights_{}, *region_algorithm_{};
    QComboBox *region_mode_{};
    QComboBox *white_mode_{};
#ifdef Q_OS_MACOS
    std::shared_ptr<PresetSession> preset_session_;
    QFutureWatcher<QString> preset_change_;
    bool closing_{};
#endif
    QDoubleSpinBox *white_nits_{}, *output_peak_{};
    QCheckBox *output_rolloff_{};
    QDoubleSpinBox *strength_{}, *feather_{};
    QDoubleSpinBox *chroma_scale_{};
    AdjustmentPanel *adjustments_{};
    MaskPanel *masks_panel_{};
    QAction *mask_strength_action_{};
    ModelStore *model_store_{}, *matte_store_{};
    QMetaObject::Connection selection_check_;
    QPointer<ModelDialog> model_dialog_;
    QPointer<SegmentationDialog> segmentation_dialog_;
    QAction *select_object_{};
    QAction *overlays_action_{};
    QAction *grid_action_{};
    OverlayVisibility overlays_;
    std::map<int, OverlayVisibility> layer_overlays_;
    int active_layer_{};
    QTabWidget *browser_tabs_{};
    LayerPanel *layer_panel_{};
    QWidget *raw_box_{};
    void selectLayer(int id);
    void changeStage(const Edits &stage, const QString &label);
    const LayerAdjustments &activeAdjustments() const;
    bool canEditLayer() const;
    OverlayVisibility &activeOverlays();
    QComboBox *mask_mode_{};
    QTabWidget *mask_tabs_{};
    QCheckBox *raw_masks_enabled_{};
    QString mask_kind_{"rectangle"};
    std::shared_ptr<MaskGeometry> mask_geometry_;
    nlohmann::json mask_geometry_metadata_;
    CurveDialog *curve_dialog_{};
    BracketDialog *bracket_dialog_{};
    PixelShiftDialog *pixel_shift_dialog_{};
    ScopeDialog *scope_dialog_{};
    ScopePlot *histogram_{};
    QWidget *inspector_{};
    QToolButton *histogram_toggle_{};
    bool auto_histogram_{};
    QComboBox *histogram_domain_{};
    QPointer<CurveDialog> pick_dialog_, preview_dialog_;
    int preview_group_{};
    void startCurvePreview(CurveDialog *dialog, int group, int channel);
    int pick_group_{};
    bool picking_brightness_{};
    quint64 pick_token_{};
    std::optional<PhotoPickRequest> pending_photo_pick_;
    void startCurvePick(CurveDialog *, int group, bool active);
    void cancelPhotoPick(bool restore = true);
    bool crop_active_{};
    QRectF crop_initial_;
    View crop_saved_view_;
    bool crop_saved_fit_{};
    QAction *crop_action_{};
    QAction *pixel_edit_action_{};
    QPointer<PixelEditor> pixel_dialog_;
    void showPixelEditor(const PixelNeighborhood &patch);
    QToolBar *crop_toolbar_{};
    QComboBox *crop_aspect_{};
    QPushButton *crop_apply_{};
    void beginCrop();
    void finishCrop(bool apply, bool refresh = true);
    QCheckBox *region_enabled_{}, *outlines_{};
    QLabel *status_{}, *pixel_{}, *info_{}, *region_bounds_{}, *display_label_{};
    ZoomControl *zoom_control_{};
    QProgressBar *progress_{};
    QAction *export_action_{}, *save_action_{}, *bypass_action_{}, *rectangle_action_{}, *cancel_action_{};
    QAction *bracket_action_{};
    QAction *pixel_shift_action_{};
    QPushButton *auto_estimate_{}, *raw_detail_{}, *export_button_{}, *delete_region_{};
    ExportPreferences exports_;
    Edits edits_;
    std::optional<Edits> pending_carry_;
    EditorDefaults defaults_;
    Result last_;
    QString source_, project_, expected_hash_;
    QStringList bracket_sources_, expected_hashes_;
    quint64 source_token_{};
    int selected_region_{};
    bool ready_{}, interactive_{}, exporting_{}, syncing_{}, opening_{};
    bool native_available_{};
    bool show_bracket_when_ready_{};
    bool pixel_shift_source_{}, show_pixel_shift_when_ready_{};
    bool selection_pending_{};
    int pending_repair_group_{}, pending_repair_mask_{}, pending_repair_layer_{};
    QThreadPool validation_pool_;
    std::shared_ptr<std::atomic_int> validation_generation_{std::make_shared<std::atomic_int>(0)};
    bool validation_pending_{};
    Request request(Request::Kind kind = Request::Kind::Preview) const;
    void requestPreview();
    void syncControls();
    void applyEdits(const Edits &edits);
    void updateRegion(const std::function<void(Region &)> &edit, const QString &label);
    void drawMask(const QString &kind);
    void syncMasks();
    void syncOverlayUi();
    void addRawPolygon(const MaskShape &shape, int id = 0);
    void showCurves();
    void showModels();
    void showSegmentation();
    void openSelection(int group, int mask);
    void showBracket();
    void showPixelShift();
    bool openSources(const QString &path, const QStringList &sources, bool pixel_shift = false);
    void showScopes();
    void pickWhiteBalance(const QPointF &position);
    void showError(const QString &error);
    void saveDialog(bool saveAs = false, bool json = false);
    void exportDialog();
    bool confirmDiscard();
    QString browseFolder(bool project = false) const;
    void populateFiles(const QString &directory);
};
}
