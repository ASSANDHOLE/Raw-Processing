// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/adjustments.hpp"
#include <QDialog>
#include <QImage>
#include <QLineF>
class QComboBox;
class QLabel;
namespace rawdev::gui {
class Viewport;
enum class ScopeDomain { HdrEv, HdrNits, SdrPercent };
void addScopeDomains(QComboBox *box);
class ScopePlot : public QWidget {
    Q_OBJECT
  public:
    explicit ScopePlot(QWidget *parent = nullptr, Viewport *display = nullptr);
    void setData(std::shared_ptr<const Scopes> data);
    void setMode(int mode, ScopeDomain domain);
    void setLuminanceContext(double referenceNits, double peakNits);
    ScopeDomain domain() const {
        return domain_;
    }
    void setCompact(bool compact);
    std::shared_ptr<const Scopes> data() const {
        return data_;
    }
    QLineF zeroEvLine() const;
    QLineF displayPeakLine() const;

  private:
    std::shared_ptr<const Scopes> data_;
    int mode_{};
    ScopeDomain domain_{ScopeDomain::HdrEv};
    bool compact_{};
    double reference_nits_{203}, peak_nits_{};
    QRectF graph() const;
    QLineF levelLine(double fraction) const;
    void paintScale(QPainter &p, const QRectF &graph) const;
    bool event(QEvent *event) override;
    QImage waveform_;
    void buildWaveform();
    void paintEvent(QPaintEvent *) override;
};
class ScopeDialog : public QDialog {
    Q_OBJECT
  public:
    explicit ScopeDialog(QWidget *parent = nullptr, Viewport *display = nullptr);
    void setDomain(ScopeDomain domain);
    void setData(std::shared_ptr<const Scopes> data);
  signals:
    void domainChanged(ScopeDomain domain);

  private:
    ScopePlot *plot_{};
    QComboBox *mode_{}, *domain_{};
    QLabel *summary_{};
};
}
