// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "export_preferences.hpp"
#include <QDialog>
class QComboBox;
class QSpinBox;
class QLabel;
class QCheckBox;
class QPushButton;
namespace rawdev::gui {
class ExportOptions : public QWidget {
  public:
    ExportOptions(const ExportPreferences &preferences, QWidget *parent = nullptr);
    void setOptions(const ExportPreferences &preferences);
    const ExportPreferences &preferences() const { return preferences_; }

  private:
    QComboBox *format_{}, *range_{}, *sampling_{};
    QSpinBox *quality_{}, *white_{};
    QLabel *description_{};
    QCheckBox *metadata_{};
    ExportPreferences preferences_;
    QPushButton *heic_options_{};
    void showFormat();
    void updateOptions();
};
class ExportDialog : public QDialog {
  public:
    ExportDialog(const ExportPreferences &preferences, QWidget *parent = nullptr);
    const ExportPreferences &preferences() const { return options_->preferences(); }

  private:
    ExportOptions *options_;
};
}
