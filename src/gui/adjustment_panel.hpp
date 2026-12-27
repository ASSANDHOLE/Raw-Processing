// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <QWidget>
#include <functional>
class QListWidget;
class QStackedWidget;
class QFormLayout;
class QDoubleSpinBox;
class QCheckBox;
class QComboBox;
class QTabBar;
class QSplitter;
class QScrollArea;
class QToolButton;
class QHBoxLayout;
class QVBoxLayout;
class QLabel;
namespace rawdev::gui {
class ControlHelp;
class AdjustmentPanel : public QWidget {
    Q_OBJECT
  public:
    explicit AdjustmentPanel(QWidget *local_regions, QWidget *parent = nullptr, bool rememberListLayout = false);
    void setEdits(const Edits &edits, bool ready, const LensStatus &lens = {},
                  const nlohmann::json &metadata = {}, bool bayerAvailable = true);
    void showLocal();
    void setGrouped(bool grouped, QWidget *rawBox);
    bool grouped() const { return grouped_; }
    void setLayerMode(const QString &name, bool locked);
    void setLocalMode();
    void setDefaultsMode();
  signals:
    void edited(const Edits &edits, const QString &description);
    void curvesRequested();
    void maskSetRequested(int id);
    void rawRefinementRequested();
    void scopesRequested();
    void cropRequested();
    void whitePickerRequested();
    void undoRequested();
    void redoRequested();

  private:
    enum Module {
        White,
        Exposure,
        Tone,
        Contrast,
        Color,
        CurveModule,
        RawNoise,
        Noise,
        Sharpen,
        Lens,
        CA,
        Fringe,
        VignetteModule,
        Crop,
        Local,
        Count
    };
    struct Number {
        QDoubleSpinBox *widget;
        std::function<double(const Edits &)> read;
    };
    struct Check {
        QCheckBox *widget;
        std::function<bool(const Edits &)> read;
    };
    enum Group { All, Light, Colour, Detail, Optics, Raw, Masks, GroupCount };
    struct Section {
        Group group{};
        QWidget *content{}, *container{};
        QAction *jump{};
        QCheckBox *enabled{}, *comparison{};
        QToolButton *disclosure{};
    };
    bool grouped_{};
    QSplitter *split_{};
    QWidget *grouped_panel_{};
    QTabBar *group_tabs_{};
    QHBoxLayout *header_{};
    QToolButton *mask_options_{}, *jump_{};
    QStackedWidget *group_pages_{};
    std::array<Section, Count> sections_{};
    QVBoxLayout *raw_layout_{}, *comparison_layout_{};
    std::vector<QCheckBox *> mask_comparisons_;
    void buildComparison();
    void syncMaskComparisons();
    void buildGroups();
    void selectModule(int index);
    void syncGroups();
    QListWidget *list_{};
    QStackedWidget *pages_{};
    QLabel *state_{}, *lens_status_{}, *ca_status_{}, *wb_status_{};
    QComboBox *raw_noise_method_{}, *noise_method_{}, *profile_{}, *rotation_{}, *lens_source_{};
    std::vector<Number> numbers_;
    std::vector<Check> checks_;
    Edits edits_;
    std::array<float, 2> wb_values_{6500, 0};
    bool syncing_{}, defaults_mode_{};
    float ca_radius_{1000};
    std::array<ControlHelp *, Count> help_{};
    QLabel *ca_detail_status_{};
    void setupHelp();
    void showHelp();
    bool enabled(Module module) const;
    static void enable(Edits &edits, Module module, bool value);
    void reset();
    void resetModule(Module module);
    void updateModuleTitle();
    QFormLayout *page(const QString &title);
    void number(QFormLayout *form, const char *name, const QString &label, double low, double high,
                double step, int decimals, const QString &suffix, std::function<double(const Edits &)> read,
                std::function<void(Edits &, double)> write);
    void slider(QFormLayout *form, const char *name, const QString &label, double low, double high,
                double step, int decimals, const QString &suffix, std::function<double(const Edits &)> read,
                std::function<void(Edits &, double)> write, const QString &help);
    void note(QFormLayout *form, const QString &text);
    void check(QFormLayout *form, const char *name, const QString &label,
               std::function<bool(const Edits &)> read, std::function<void(Edits &, bool)> write);
};
}
