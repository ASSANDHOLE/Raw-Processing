// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "overlay_visibility.hpp"
#include "rawdev/editor.hpp"
#include <QPointer>
#include <QWidget>
class QTreeWidget;
class QDoubleSpinBox;
class QCheckBox;
class QComboBox;
class QDialog;
class QPushButton;
namespace rawdev::gui {
class AdjustmentPanel;
class CurveDialog;
class MaskEdgeDialog;
class Viewport;
class MaskPanel : public QWidget {
    Q_OBJECT
  public:
    explicit MaskPanel(QWidget *parent = nullptr, Viewport *display = nullptr);
    void setEdits(const Edits &edits, bool ready, const nlohmann::json &metadata);
    void addShape(const MaskShape &shape);
    void select(int group, int shape);
    void editSet(int group);
    void geometry(int group, int shape, const MaskShape &value);
    void showLayers();
    void resetTarget();
    int group() const {
        return group_;
    }
    int shape() const {
        return shape_;
    }
    bool fill() const;
    bool monochromePreview() const;
    void togglePreview();
    void setBrightnessPicking(bool active);
    void applyPickedBrightness(float ev);
    float brushRadius() const;
    float brushSoftness() const;
    int scopeGroup() const;
    void setScopes(int group, std::shared_ptr<const Scopes> scopes);
    void setOverlayVisibility(const OverlayVisibility &visibility);
  signals:
    void edited(const Edits &edits, const QString &description);
    void selectionChanged();
    void editMasksRequested();
    void repairRequested(int group, int shape);
    void toolRequested(const QString &tool);
    void undoRequested();
    void redoRequested();
    void scopeRequested();
    void curvePickerRequested(CurveDialog *dialog, int group, bool active);
    void curvePreviewRequested(CurveDialog *dialog, int group, int channel);
    void brightnessPickerRequested(int group, bool active);
    void brushSettingsChanged();
    void overlayVisibilityChanged(int group, int shape, bool visible);

  private:
    Edits edits_;
    Viewport *display_{};
    OverlayVisibility overlays_;
    nlohmann::json metadata_;
    int group_{}, shape_{}, dialog_group_{};
    unsigned target_revision_{};
    bool syncing_{}, ready_{};
    QTreeWidget *tree_{};
    QComboBox *within_{}, *operation_{}, *gradient_curve_{}, *preview_style_{};
    QDoubleSpinBox *midpoint_{}, *mask_strength_{};
    QDoubleSpinBox *feather_{}, *rotation_{}, *radius_{}, *strength_{}, *exposure_{}, *contrast_{}, *saturation_{},
        *vibrance_{};
    QDoubleSpinBox *low_{}, *high_{}, *softness_{}, *hue_{}, *width_{};
    QDoubleSpinBox *brush_softness_{};
    void refreshSelection();
    QCheckBox *fill_{}, *invert_{}, *luma_{}, *color_{};
    QPushButton *pick_brightness_{};
    QCheckBox *ignore_global_{}, *exclusive_{};
    QWidget *shape_controls_{}, *group_controls_{};
    QPointer<QDialog> layers_;
    QTreeWidget *layer_list_{};
    QWidget *layer_actions_{};
    QCheckBox *protect_{};
    QDoubleSpinBox *layer_strength_{};
    void refreshLayers(const MaskGroup *selected);
    QPointer<QDialog> advanced_;
    QPointer<AdjustmentPanel> local_editor_;
    QPointer<CurveDialog> curves_;
    QPointer<MaskEdgeDialog> edges_;
    int edge_group_{}, edge_shape_{};
    void update(const std::function<void(MaskGroup &, MaskShape *)> &fn, const QString &label);
    void newGroup(bool wholeImage = false);
    void remove();
    void duplicate();
    void reorder(int direction);
    void showAdvanced();
    void showCurves(int group);
    void help();
    void showEdges();
    void editGradient();
};
}
