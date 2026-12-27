// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "backend.hpp"
#include "sam_engine.hpp"
#include "viewport.hpp"
#include <QDialog>
#include <QFutureWatcher>
#include <QPointer>
class QLabel;
class QCheckBox;
class QComboBox;
class QSpinBox;
class QSlider;
class QPushButton;
namespace rawdev::gui {
class Viewport;
class MaskEdgeControls;
class ModelStore;
class ModelDialog;
class SegmentationDialog : public QDialog {
    Q_OBJECT
  public:
    explicit SegmentationDialog(const Result &photo, const QString &weights, Viewport *presentation,
                                QWidget *parent = nullptr, std::optional<MaskShape> existing = {},
                                ModelStore *matteStore = nullptr);
    ~SegmentationDialog() override;
    Viewport *viewport() const {
        return canvas_;
    }
    bool busy() const;
    std::vector<MaskShape> selection() const;
  signals:
    void selectionReady(const std::vector<MaskShape> &shapes);

  private:
    struct State;
    struct Work {
        MaskSource source;
        RasterMask raster;
        std::shared_ptr<const CoordinateField> projection;
        QString error, device;
        qint64 encode_ms{}, predict_ms{}, refine_ms{};
        quint64 generation{};
    };
    struct Draft {
        std::vector<SamPoint> points;
        std::vector<MaskRepair> repairs;
        int candidate{-1};
        MaskFeather feather{true, 0, 7, "smooth"};
        MaskEdgeSettings edges{true, true, 12, 8, .7f};
        RasterMask matte;
        int matte_radius{};
        bool paint_input{};
        std::vector<MaskRepair> matte_repairs;
        bool samLocked() const { return edges.use_matte || !repairs.empty(); }
        const auto &activePaint() const { return edges.use_matte ? matte_repairs : repairs; }
        auto &activePaint() { return edges.use_matte ? matte_repairs : repairs; }
    };
    struct MatteResult {
        RasterMask alpha;
        int radius{};
        QString error;
    };
    QFutureWatcher<MatteResult> matte_watcher_;
    ModelStore *matte_store_{};
    QPointer<ModelDialog> matte_dialog_;
    QPushButton *run_matte_{}, *edge_button_{}, *model_button_{};
    QComboBox *matte_width_{};
    QCheckBox *use_matte_{}, *fill_gaps_{};
    bool matting_{}, verifying_matte_{};
    void updateMatteControls();
    void showMatteModel();
    void requestMatte();
    void refreshEdgeControls();
    std::shared_ptr<State> state_;
    QFutureWatcher<Work> watcher_;
    struct OverlayWork {
        QImage image;
        bool covered{};
        int generation{};
        QString error;
    };
    QFutureWatcher<OverlayWork> overlay_watcher_;
    QImage displayed_overlay_;
    std::shared_ptr<std::atomic_int> overlay_generation_{std::make_shared<std::atomic_int>(0)};
    quint64 generation_{};
    bool running_{}, overlay_running_{};
    bool prediction_valid_{};
    QSizeF photo_size_;
    MaskSpace space_;
    Viewport *canvas_{};
    QLabel *status_{};
    QComboBox *tool_{}, *candidate_{};
    QSpinBox *radius_{};
    QLabel *sam_lock_{}, *instructions_{};
    QSlider *opacity_{};
    QCheckBox *show_repairs_{};
    QPushButton *clear_repairs_{};
    QPushButton *apply_{}, *undo_{}, *redo_{};
    std::vector<Draft> history_{Draft{}};
    size_t history_index_{};
    RasterMask refined_;
    std::shared_ptr<const CoordinateField> projection_;
    MaskSource source_;
    QPointer<MaskEdgeControls> edge_controls_;
    bool eventFilter(QObject *, QEvent *) override;
    void commit(Draft draft);
    void undo(int direction);
    void requestPrediction();
    void start();
    void updateOverlay();
    void updateTool();
    void updateInstructions();
    int toolIndex() const;
};
}
