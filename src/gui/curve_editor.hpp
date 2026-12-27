// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/adjustments.hpp"
#include <QDialog>
class QComboBox;
class QButtonGroup;
class QDoubleSpinBox;
class QCheckBox;
class QPushButton;
class QLabel;
class QCloseEvent;
namespace rawdev::gui {
class Viewport;
struct CurvePreview;
class AffectedColorsView;
class CurveCanvas : public QWidget {
    Q_OBJECT
  public:
    explicit CurveCanvas(QWidget *parent = nullptr, bool regional = false);
    void setCurve(Curve curve, float range, int channel, CurveInterpolation interpolation);
    void setOverlay(const Curves &curves, std::shared_ptr<const Scopes> scopes, bool histogram);
    int selectedPoint() const {
        return selected_;
    }
    void setSelectedPoint(float x, float y);
    void deleteSelectedPoint();
    bool addPointAt(float normalizedInput);
    const Curve &curve() const {
        return curve_;
    }
    QPointF pointPosition(int index) const;
    void setInfluence(std::vector<float> weights);
    bool anchorBand(float width);
    std::vector<float> pointInfluence(float width) const;
    void zoomBy(double factor);
    void fitGraph();
    void setPanMode(bool enabled);
    double zoom() const {
        return 1.0 / domain_.width();
    }
  signals:
    void changed(const Curve &curve);
    void selectionChanged();
    void zoomChanged();

  private:
    Curve curve_{{0, 0}, {1, 1}};
    float range_{4};
    int channel_{}, selected_{-1};
    bool dragging_{}, inserted_{}, fine_drag_{}, pan_mode_{};
    Qt::MouseButton pan_button_{Qt::NoButton};
    QPointF last_mouse_;
    CurvePoint drag_start_;
    QRectF domain_{0, 0, 1, 1}; // Input and output coordinates increase from zero to one.
    CurveInterpolation interpolation_{CurveInterpolation::LocalSmooth};
    bool histogram_{true};
    bool regional_{};
    Curves overlay_;
    std::vector<float> influence_;
    Curve anchoredCurve(float width, int &selected) const;
    std::shared_ptr<const Scopes> scopes_;
    QRectF graph() const;
    QPointF normalized(QPointF point) const;
    QPointF screenPoint(double x, double y) const;
    void setView(QPointF origin, double span);
    void zoomAt(double value, QPointF anchor);
    void revealSelected();
    void positionSelected(float x, float y);
    void movePoint(QPointF point, bool fine);
    bool event(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
};
class CurveDialog : public QDialog {
    Q_OBJECT
  public:
    explicit CurveDialog(QWidget *parent = nullptr, bool regional = false, Viewport *display = nullptr);
    void setCurves(const Curves &curves);
    void setScopes(std::shared_ptr<const Scopes> scopes);
    int channel() const;
    void setPicking(bool active);
    void setPhotoToolsVisible(bool visible);
    void picked(float input);
    void pickError(const QString &message);
    void setPreviewData(std::shared_ptr<const CurvePreview> data, const QString &error = {});
    void stopPreview();
    bool settingBand() const { return setting_band_; }
  signals:
    void edited(const Curves &curves);
    void pickRequested(bool active);
    void previewRequested(int channel);
    void undoRequested();
    void redoRequested();

  private:
    Curves curves_;
    CurveCanvas *canvas_{};
    QButtonGroup *channels_{};
    QComboBox *mode_{}, *range_{}, *interpolation_{};
    QWidget *tone_presets_{};
    QDoubleSpinBox *input_{}, *output_{}, *amount_{}, *point_ev_{};
    QCheckBox *link_{}, *histogram_{};
    QPushButton *delete_{}, *pick_{};
    QLabel *pick_status_{};
    void closeEvent(QCloseEvent *) override;
    void hideEvent(QHideEvent *event) override;
    void updateBand();
    float bandWidth() const;
    int preview_channel_{};
    bool setting_band_{};
    QDoubleSpinBox *band_{};
    QCheckBox *preview_{};
    QPushButton *anchor_{};
    AffectedColorsView *affected_{};
    QLabel *scope_caption_{};
    QString normal_caption_;
    std::shared_ptr<const CurvePreview> inputs_;
    class ScopePlot *scope_plot_{};
    std::shared_ptr<const Scopes> scopes_;
    bool syncing_{};
    void refresh();
    void updateSelection();
    void applyCurve(const Curve &curve);
    void keyPressEvent(QKeyEvent *event) override;
};
}
