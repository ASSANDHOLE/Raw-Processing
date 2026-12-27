// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "viewport.hpp"
#include <QDialog>
#include <QFutureWatcher>
#include <QPointer>
#include <QWidget>
#include <atomic>
class QCheckBox;
class QDoubleSpinBox;
class QComboBox;
class QLabel;
class QTimer;
class QThreadPool;
namespace rawdev::gui {
QThreadPool *mask_refinement_pool();
class MaskEdgeControls : public QWidget {
    Q_OBJECT
  public:
    explicit MaskEdgeControls(QWidget *parent = nullptr);
    void setSettings(const MaskFeather &, const MaskEdgeSettings &, bool raster, bool reference = true,
                     int matteRadius = 0);
    MaskFeather feather() const;
    MaskEdgeSettings edges() const;
    void showHelp();
  signals:
    void changed(const MaskFeather &, const MaskEdgeSettings &);

  private:
    bool syncing_{};
    QCheckBox *holes_{}, *refine_{}, *enabled_{}, *matte_{};
    QDoubleSpinBox *hole_size_{}, *radius_{}, *amount_{}, *width_{}, *start_{}, *end_{};
    QComboBox *placement_{}, *curve_{};
    QWidget *cleanup_{}, *refinement_{}, *advanced_{}, *feather_group_{};
    QPointer<QDialog> help_;
    void syncSimple();
    void notify();
};
class MaskEdgeDialog : public QDialog {
    Q_OBJECT
  public:
    explicit MaskEdgeDialog(const MaskShape &, QWidget *parent = nullptr);
    ~MaskEdgeDialog() override;
    void done(int result) override;
    void discard();
    bool busy() const;
    void setShape(const MaskShape &);
    MaskEdgeControls *controls() const {
        return controls_;
    }
  signals:
    void edited(const MaskShape &);

  private:
    struct Work {
        MaskShape shape;
        QString error;
        int generation{};
    };
    MaskShape shape_;
    MaskShape committed_;
    MaskSource legacy_source_;
    std::shared_ptr<MaskRefinement> refinement_{std::make_shared<MaskRefinement>()};
    MaskEdgeControls *controls_{};
    QLabel *status_{};
    QTimer *timer_{};
    QFutureWatcher<Work> watcher_;
    std::shared_ptr<std::atomic_int> generation_;
    int running_generation_{};
    bool pending_{};
    std::optional<int> closing_;
    void start();
};
}
