// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "export_preferences.hpp"
#include "viewport.hpp"
#include "theme.hpp"
#include <QDialog>

class QCheckBox;
class QComboBox;
class QSpinBox;
class QLabel;
namespace rawdev::gui {
void migrateLegacyPreferences(QSettings &legacy, QSettings &current);
struct EditorDefaults {
    Edits edits;
    Appearance appearance;
    ExportPreferences exports;
    Viewport::WhiteMode white_mode{Viewport::WhiteMode::Export};
    int custom_white{203};
    bool hdr_preview{true};

    static EditorDefaults load();
    bool save() const;
    Edits newEdits(int source_count, bool pixel_shift) const;
    void copyGlobalAdjustments(const Edits &source);
};

class AdjustmentPanel;
class ExportOptions;
class DefaultsDialog : public QDialog {
  public:
    DefaultsDialog(const EditorDefaults &, const Edits *current, QWidget *parent);
    EditorDefaults values() const;

  private:
    EditorDefaults draft_;
    QComboBox *theme_{}, *fontFamily_{}, *fontSmoothing_{};
    QLabel *fontPreview_{};
    void previewFont();
    QSpinBox *fontPoints_{};
    Appearance selectedAppearance() const;
    AdjustmentPanel *adjustments_{};
    ExportOptions *exports_{};
    QComboBox *algorithm_{}, *highlights_{}, *white_{}, *fusion_{}, *sampling_{};
    QCheckBox *hdr_{}, *align_{}, *match_{};
    QSpinBox *custom_{}, *deghost_{}, *motion_{}, *detail_{}, *chroma_{};
    void refresh();
};
}
