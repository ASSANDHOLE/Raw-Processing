// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QDialog>
#include <QFormLayout>
namespace rawdev::gui {
class ControlHelp : public QDialog {
    Q_OBJECT
  public:
    ControlHelp(const QString &title, const QString &quick, const QString &detail, QWidget *parent = nullptr);
    QFormLayout *controls() const {
        return controls_;
    }
  signals:
    void undoRequested();
    void redoRequested();

  protected:
    void keyPressEvent(QKeyEvent *event) override;

  private:
    QFormLayout *controls_{};
};
}
