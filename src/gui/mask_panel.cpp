// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "mask_panel.hpp"
#include "gradient_editor.hpp"
#include "viewport.hpp"
#include "adjustment_panel.hpp"
#include "curve_editor.hpp"
#include "mask_edge_controls.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
namespace rawdev::gui {
namespace {
class MaskTreeDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option,
                          const QModelIndex &index) const override {
        return index.column() == 0 ? QStyledItemDelegate::createEditor(parent, option, index) : nullptr;
    }
};
QDoubleSpinBox *number(QWidget *parent, const char *name, double lo, double hi, double value,
                       const QString &suffix = {}) {
    auto *s = new QDoubleSpinBox(parent);
    s->setObjectName(name);
    s->setRange(lo, hi);
    s->setValue(value);
    s->setDecimals(suffix == " EV" ? 2 : 0);
    s->setSingleStep(suffix == " EV" ? .01 : 1);
    s->setSuffix(suffix);
    s->setKeyboardTracking(false);
    return s;
}
Edits groupEdits(const MaskGroup &g) {
    Edits e;
    e.grade = g.grade;
    e.white_balance = g.white_balance;
    e.defringe = g.defringe;
    return e;
}
}
MaskPanel::MaskPanel(QWidget *parent, Viewport *display) : QWidget(parent), display_(display) {
    setObjectName("maskPanel");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *hint =
        new QLabel("Select a set, then draw masks. All masks in that set share the adjustments below.", this);
    hint->setWordWrap(true);
    hint->hide();
    auto *actions = new QHBoxLayout;
    auto button = [&](QString text, QString name, auto fn) {
        auto *b = new QPushButton(text, this);
        b->setObjectName(name);
        actions->addWidget(b);
        connect(b, &QPushButton::clicked, this, fn);
    };
    button("Sets…", "showSets", [this] { showLayers(); });
    button("New set", "newMaskGroup", [this] { newGroup(); });
    button("Duplicate", "duplicateMask", [this] { duplicate(); });
    button("?", "maskHelp", [this] { help(); });
    layout->addLayout(actions);
    tree_ = new QTreeWidget(this);
    tree_->setObjectName("maskTree");
    tree_->setItemDelegate(new MaskTreeDelegate(tree_));
    tree_->setHeaderHidden(false);
    tree_->setColumnCount(2);
    tree_->setHeaderLabels({"Enabled / mask", "Overlay"});
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->setFixedHeight(5 * (tree_->fontMetrics().height() + 4) + 2 * tree_->frameWidth());
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    layout->addWidget(tree_);
    auto *order = new QHBoxLayout;
    auto *up = new QPushButton("↑", this), *down = new QPushButton("↓", this),
         *del = new QPushButton("Delete selected", this);
    up->setToolTip("Move selected set or mask earlier");
    down->setToolTip("Move selected set or mask later");
    order->addWidget(up);
    order->addWidget(down);
    del->setObjectName("deleteMask");
    order->addWidget(del, 1);
    layout->addLayout(order);
    connect(up, &QPushButton::clicked, this, [this] { reorder(-1); });
    connect(down, &QPushButton::clicked, this, [this] { reorder(1); });
    connect(del, &QPushButton::clicked, this, &MaskPanel::remove);
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        if (syncing_)
            return;
        group_ = item ? item->data(0, Qt::UserRole).toInt() : 0;
        shape_ = item ? item->data(0, Qt::UserRole + 1).toInt() : 0;
        refreshSelection();
        emit selectionChanged();
    });
    connect(tree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item, int column) {
        if (syncing_)
            return;
        const int group = item->data(0, Qt::UserRole).toInt(),
                  shape = item->data(0, Qt::UserRole + 1).toInt();
        if (column == 1) {
            const bool visible = item->checkState(1) == Qt::Checked;
            QMetaObject::invokeMethod(
                this,
                [this, group, shape, visible, revision = target_revision_] {
                    if (ready_ && revision == target_revision_)
                        emit overlayVisibilityChanged(group, shape, visible);
                },
                Qt::QueuedConnection);
            return;
        }
        const auto name = item->text(0).toStdString();
        const bool enabled = item->checkState(0) == Qt::Checked;
        // Qt still owns item on this signal's stack. Never rebuild/delete the
        // tree there; capture values and commit after the item event completes.
        QMetaObject::invokeMethod(
            this,
            [this, group, shape, name, enabled, revision = target_revision_] {
                if (!ready_ || revision != target_revision_)
                    return;
                auto e = edits_;
                for (auto &g : e.masks)
                    if (g.id == group) {
                        if (!shape) {
                            g.name = name;
                            g.enabled = enabled;
                        } else
                            for (auto &s : g.shapes)
                                if (s.id == shape)
                                    s.enabled = enabled;
                    }
                if (e != edits_)
                    emit edited(e, "Mask name / enabled");
            },
            Qt::QueuedConnection);
    });
    radius_ = number(this, "maskBrushRadius", 1, 2000, 48, " px");
    shape_controls_ = new QWidget(this);
    shape_controls_->setAccessibleName(tr("Selected mask"));
    auto *shapeForm = new QFormLayout(shape_controls_);
    operation_ = new QComboBox(this);
    operation_->setObjectName("maskOperation");
    operation_->addItems({"Add", "Subtract", "Intersect"});
    shapeForm->addRow("Combine", operation_);
    within_ = new QComboBox(this);
    within_->setObjectName("maskWithin");
    within_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    within_->setToolTip(tr("Limit this shape to another mask in this set. The chosen mask becomes a boundary only. Unlink it here to use it independently."));
    shapeForm->addRow(tr("Within"), within_);
    connect(within_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (syncing_ || index < 0) return;
        const int parent = within_->itemData(index).toInt();
        update([parent](auto &,auto *s) {
            if (s) s->within = parent;
        }, tr("Clip mask"));
    });
    mask_strength_ = number(this, "shapeStrength", 0, 100, 100, " %");
    mask_strength_->setToolTip(tr("Scale this shape before Add, Subtract or Intersect. Set strength scales the combined result."));
    shapeForm->addRow(tr("Mask strength"), mask_strength_);
    connect(mask_strength_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        update([value](auto &, auto *shape) {
            if (shape) shape->opacity = float(value / 100);
        }, tr("Mask strength"));
    });
    gradient_curve_ = new QComboBox(this);
    gradient_curve_->setObjectName("gradientCurve");
    gradient_curve_->addItems({tr("Smooth"), tr("Linear")});
    shapeForm->addRow(tr("Falloff"), gradient_curve_);
    midpoint_ = number(this, "gradientMidpoint", 5, 95, 50, " %");
    midpoint_->setToolTip(tr("Distance along the gradient at half strength. Drag the diamond on the photo or enter 50% to center it."));
    shapeForm->addRow(tr("Midpoint"), midpoint_);
    auto *points = new QPushButton(tr("Gradient points…"), this);
    points->setObjectName("gradientPoints");
    shapeForm->addRow(points);
    connect(points,&QPushButton::clicked,this,&MaskPanel::editGradient);
    connect(gradient_curve_, &QComboBox::currentIndexChanged, this, [this](int index) {
        update([index](auto &, auto *shape) {
            if (shape && shape->kind == "linear") shape->gradient_linear = index == 1;
        }, tr("Gradient falloff"));
    });
    connect(midpoint_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        update([value](auto &, auto *shape) {
            if (shape && shape->kind == "linear") shape->gradient_midpoint = float(value / 100);
        }, tr("Gradient midpoint"));
    });
    rotation_ = number(this, "maskRotation", -180, 180, 0, "°");
    rotation_->setDecimals(1);
    rotation_->setWrapping(true);
    rotation_->setToolTip(tr("Clockwise angle. Drag the round handle on the ellipse or hold Shift for 15° steps."));
    shapeForm->addRow(tr("Rotation"), rotation_);
    shapeForm->setRowVisible(rotation_, false);
    connect(rotation_, &QDoubleSpinBox::valueChanged, this, [this](double degrees) {
        update([degrees](auto &, auto *shape) {
            if (shape && shape->kind == "ellipse")
                shape->rotation = float(degrees);
        }, tr("Ellipse rotation"));
    });
    feather_ = number(this, "maskFeather", 0, 2000, 32, " px");
    invert_ = new QCheckBox("Invert this mask", this);
    shapeForm->addRow("Brush radius", radius_);
    brush_softness_ = number(this, "brushSoftness", 0, 100, 50, " %");
    brush_softness_->setToolTip("0%: hard edge. 100%: fades from the center to the outer radius. Applies to "
                                "the selected brush and the next stroke.");
    shapeForm->addRow("Brush softness", brush_softness_);
    feather_->hide();
    auto *repair = new QPushButton(tr("Repair selection…"), this);
    repair->setObjectName("repairSelection");
    repair->setToolTip(tr("Paint directly on this object mask, including previously saved fixes."));
    shapeForm->addRow(repair);
    connect(repair, &QPushButton::clicked, this, [this] {
        if (edges_)
            edges_->close();
        emit repairRequested(group_, shape_);
    });
    auto *edges = new QPushButton("Refine edges / feather…", this);
    edges->setObjectName("maskEdges");
    shapeForm->addRow(edges);
    connect(edges, &QPushButton::clicked, this, &MaskPanel::showEdges);
    shapeForm->addRow(invert_);
    connect(brush_softness_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        update(
            [value](auto &, auto *s) {
                if (s && s->kind == "brush") {
                    s->feather = s->radius * float(value) / 100;
                    s->feathering = {};
                }
            },
            "Brush softness");
        if (!syncing_)
            emit brushSettingsChanged();
    });
    connect(operation_, &QComboBox::currentIndexChanged, this, [this](int i) {
        update(
            [i](auto &, auto *s) {
                if (s)
                    s->operation = std::array<std::string, 3>{"add", "subtract", "intersect"}[i];
            },
            "Mask combine");
    });
    connect(feather_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &, auto *s) {
                if (s) {
                    s->feather = float(v);
                    s->feathering = {};
                }
            },
            "Mask feather");
        if (!syncing_)
            emit brushSettingsChanged();
    });
    connect(invert_, &QCheckBox::toggled, this, [this](bool v) {
        update(
            [v](auto &, auto *s) {
                if (s)
                    s->invert = v;
            },
            "Mask invert");
    });
    auto *preview = new QHBoxLayout;
    fill_ = new QCheckBox(tr("Show mask (M)"), this);
    fill_->setObjectName("showMaskStrength");
    fill_->setToolTip(tr("Preview the selected shape or the visible shapes in a set. Includes feathering and strength, before range filters and other sets."));
    preview_style_ = new QComboBox(this);
    preview_style_->setObjectName("maskPreviewStyle");
    preview_style_->addItems({tr("Tint"), tr("Grayscale")});
    preview->addWidget(fill_);
    auto *readout = new QLabel(this);
    readout->setObjectName("maskStrengthReadout");
    readout->setMinimumWidth(readout->fontMetrics().horizontalAdvance("100%"));
    readout->setAlignment(Qt::AlignCenter);
    readout->setToolTip(tr("Mask strength under the pointer, before range filters and other sets."));
    preview->addWidget(readout);
    preview->addStretch();
    if (display_)
        connect(display_, &Viewport::hovered, this, [this, readout](QPointF point) {
            if (!isVisible()) return;
            const auto value = display_->maskStrengthAt(display_->widgetAt(point), true);
            readout->setText(value ? QString::number(qRound(*value * 100)) + "%" : QString());
        });
    connect(this, &MaskPanel::selectionChanged, readout, &QLabel::clear);
    preview->addWidget(preview_style_);
    layout->addLayout(preview);
    connect(fill_, &QCheckBox::toggled, this, [this](bool on) {
        if (on && display_)
            display_->setOverlaysVisible(true);
        emit selectionChanged();
    });
    connect(preview_style_, &QComboBox::currentIndexChanged, this, [this] {
        if (fill_->isChecked()) emit selectionChanged();
        else fill_->setChecked(true);
    });
    group_controls_ = new QWidget(this);
    group_controls_->setAccessibleName(tr("Shared adjustments"));
    auto *form = new QFormLayout(group_controls_);
    ignore_global_ = new QCheckBox("Ignore global adjustments", this);
    ignore_global_->setObjectName("maskIgnoreGlobal");
    ignore_global_->setToolTip(
        "Use the RAW-refined, lens-aligned image before global tone, color, noise and sharpening. Other "
        "local sets still apply unless Exclusive is checked. Crop and lens geometry stay shared.");
    exclusive_ = new QCheckBox("Exclusive: exclude other local edits", this);
    exclusive_->setObjectName("maskExclusive");
    exclusive_->setToolTip("Only this set's local edits apply in its region, regardless of list order. Two "
                           "enabled exclusive sets cannot overlap geometrically, including feathered "
                           "coverage. Range filters do not bypass this overlap check.");
    form->addRow(ignore_global_);
    form->addRow(exclusive_);
    connect(ignore_global_, &QCheckBox::toggled, this, [this](bool v) {
        update([v](auto &g, auto *) { g.ignore_global = v; }, "Ignore global adjustments");
    });
    connect(exclusive_, &QCheckBox::toggled, this,
            [this](bool v) { update([v](auto &g, auto *) { g.exclusive = v; }, "Exclusive local set"); });
    strength_ = number(this, "maskStrength", 0, 100, 100, " %");
    exposure_ = number(this, "maskExposure", -10, 10, 0, " EV");
    exposure_->setSingleStep(.05);
    contrast_ = number(this, "maskContrast", -100, 100, 0);
    saturation_ = number(this, "maskSaturation", 0, 200, 100, " %");
    vibrance_ = number(this, "maskVibrance", -100, 100, 0);
    form->addRow("Exposure", exposure_);
    form->addRow("Contrast", contrast_);
    form->addRow("Saturation", saturation_);
    form->addRow("Vibrance", vibrance_);
    form->addRow("Set strength", strength_);
    connect(strength_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update([v](auto &g, auto *) { g.opacity = float(v / 100); }, "Set strength");
    });
    connect(exposure_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &g, auto *) {
                g.grade.exposure_enabled = true;
                g.grade.exposure = float(v);
            },
            "Local exposure");
    });
    connect(contrast_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &g, auto *) {
                g.grade.contrast_enabled = true;
                g.grade.contrast = float(v / 100);
            },
            "Local contrast");
    });
    connect(vibrance_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &g, auto *) {
                g.grade.color_enabled = true;
                g.grade.vibrance = float(v / 100);
            },
            "Local vibrance");
    });
    connect(saturation_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &g, auto *) {
                g.grade.color_enabled = true;
                g.grade.saturation = float(v / 100);
            },
            "Local saturation");
    });
    auto *curves = new QPushButton("Local curves…", this), *more = new QPushButton("More adjustments…", this);
    curves->setObjectName("localCurvesButton");
    more->setObjectName("moreMaskAdjustments");
    more->setToolTip(tr("Highlights, shadows, hue, white balance and other adjustments for this set."));
    auto *editButtons = new QHBoxLayout;
    editButtons->addWidget(curves);
    editButtons->addWidget(more);
    form->addRow(editButtons);
    connect(curves, &QPushButton::clicked, this, [this] { showCurves(group_); });
    connect(more, &QPushButton::clicked, this, &MaskPanel::showAdvanced);
    auto *ranges = new QWidget(this);
    ranges->setObjectName("maskRangeControls");
    auto *rangeForm = new QFormLayout(ranges);
    luma_ = new QCheckBox("Restrict by brightness", this);
    rangeForm->addRow(luma_);
    pick_brightness_ = new QPushButton("Pick brightness from photo…", this);
    pick_brightness_->setObjectName("maskPickBrightness");
    pick_brightness_->setCheckable(true);
    pick_brightness_->setToolTip("Click a pixel to select its brightness ±0.5 EV. Fine-tune From, To and "
                                 "Range softness afterwards. Esc cancels.");
    rangeForm->addRow(pick_brightness_);
    connect(pick_brightness_, &QPushButton::clicked, this,
            [this](bool active) { emit brightnessPickerRequested(group_, active); });
    low_ = number(this, "maskRangeLow", -20, 20, -16, " EV");
    high_ = number(this, "maskRangeHigh", -20, 20, 16, " EV");
    softness_ = number(this, "maskRangeSoftness", .01, 8, 1, " EV");
    rangeForm->addRow("From (relative to gray)", low_);
    rangeForm->addRow("To", high_);
    rangeForm->addRow("Range softness", softness_);
    color_ = new QCheckBox("Restrict by color", this);
    rangeForm->addRow(color_);
    hue_ = number(this, "maskRangeHue", 0, 360, 0, "°");
    width_ = number(this, "maskRangeWidth", 1, 180, 30, "°");
    rangeForm->addRow("Hue", hue_);
    rangeForm->addRow("Hue width", width_);
    connect(luma_, &QCheckBox::toggled, this,
            [this](bool v) { update([v](auto &g, auto *) { g.range.luminance = v; }, "Brightness range"); });
    connect(color_, &QCheckBox::toggled, this,
            [this](bool v) { update([v](auto &g, auto *) { g.range.color = v; }, "Color range"); });
    connect(low_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &g, auto *) {
                g.range.low = float(v);
                g.range.high = std::max(g.range.high, float(v));
            },
            "Brightness range low");
    });
    connect(high_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [v](auto &g, auto *) {
                g.range.high = float(v);
                g.range.low = std::min(g.range.low, float(v));
            },
            "Brightness range high");
    });
    connect(softness_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update([v](auto &g, auto *) { g.range.softness = float(v); }, "Brightness softness");
    });
    connect(hue_, &QDoubleSpinBox::valueChanged, this,
            [this](double v) { update([v](auto &g, auto *) { g.range.hue = float(v); }, "Range hue"); });
    connect(width_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update([v](auto &g, auto *) { g.range.width = float(v); }, "Range hue width");
    });
    auto *properties = new QTabWidget(this);
    properties->setObjectName("maskProperties");
    properties->addTab(group_controls_, tr("Set edits"));
    properties->setTabToolTip(0, tr("Adjustments shared by every mask in this set"));
    properties->addTab(shape_controls_, "Shape");
    properties->addTab(ranges, "Ranges");
    layout->addWidget(properties);
    connect(radius_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        update(
            [this, v](auto &, auto *s) {
                if (s && s->kind == "brush") {
                    s->radius = float(v);
                    s->feather = float(v) * brushSoftness() / 100;
                }
            },
            "Brush radius");
        if (!syncing_)
            emit brushSettingsChanged();
    });
    layout->addStretch();
}
void MaskPanel::setEdits(const Edits &edits, bool ready, const nlohmann::json &metadata) {
    if (!ready && edges_)
        edges_->discard();
    const QScopedValueRollback guard(syncing_, true);
    const QSignalBlocker treeSignals(tree_);
    edits_ = edits;
    metadata_ = metadata;
    ready_ = ready;
    setEnabled(ready);
    if (layers_)
        layers_->setEnabled(ready);
    const int scroll = tree_->verticalScrollBar()->value();
    std::map<int, bool> expanded;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto *p = tree_->topLevelItem(i);
        expanded[p->data(0, Qt::UserRole).toInt()] = p->isExpanded();
    }
    tree_->clear();
    if (!edits.masks.empty() &&
        std::none_of(edits.masks.begin(), edits.masks.end(), [&](const auto &g) { return g.id == group_; })) {
        group_ = edits.masks.front().id;
        shape_ = 0;
    }
    if (edits.masks.empty())
        group_ = shape_ = 0;
    for (const auto &g : edits.masks)
        if (g.id == group_ && shape_ &&
            std::none_of(g.shapes.begin(), g.shapes.end(), [&](const auto &s) { return s.id == shape_; }))
            shape_ = 0;
    for (const auto &g : edits.masks) {
        auto *item = new QTreeWidgetItem(tree_, {QString::fromStdString(g.name)});
        item->setData(0, Qt::UserRole, g.id);
        item->setData(0, Qt::UserRole + 1, 0);
        item->setFlags(item->flags() | Qt::ItemIsEditable | Qt::ItemIsUserCheckable);
        item->setCheckState(0, g.enabled ? Qt::Checked : Qt::Unchecked);
        item->setExpanded(!expanded.contains(g.id) || expanded[g.id]);
        if (g.id == group_) {
            if (!shape_)
                tree_->setCurrentItem(item);
        }
        for (const auto &s : g.shapes) {
            auto *child = new QTreeWidgetItem(
                item, {QString::fromStdString(s.operation + " · " +
                                              (s.kind == "raster" ? "object selection" : s.kind == "linear" ? "gradient" : s.kind)) +
                       QString(" %1").arg(s.id)});
            if (s.within)
                child->setText(0,child->text(0)+tr(" within %1").arg(s.within));
            else if (std::any_of(g.shapes.begin(),g.shapes.end(),[&](const auto &m){return m.within == s.id;}))
                child->setText(0,tr("Boundary · %1").arg(child->text(0).section(" · ",1)));
            child->setData(0, Qt::UserRole, g.id);
            child->setData(0, Qt::UserRole + 1, s.id);
            child->setFlags(child->flags() | Qt::ItemIsUserCheckable);
            child->setCheckState(0, s.enabled ? Qt::Checked : Qt::Unchecked);
            if (g.id == group_ && s.id == shape_) {
                tree_->setCurrentItem(child);
            }
        }
    }
    tree_->verticalScrollBar()->setValue(scroll);
    setOverlayVisibility(overlays_);
    refreshSelection();
}
void MaskPanel::setOverlayVisibility(const OverlayVisibility &visibility) {
    overlays_ = visibility;
    const QSignalBlocker blocker(tree_);
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto *group = tree_->topLevelItem(i);
        const int id = group->data(0, Qt::UserRole).toInt();
        group->setCheckState(1, overlays_.hidden_sets.contains(id) ? Qt::Unchecked : Qt::Checked);
        group->setToolTip(1, "Show or hide this set's outlines and handles. Adjustments remain enabled; "
                             "individual visibility choices are preserved.");
        for (int k = 0; k < group->childCount(); ++k) {
            auto *mask = group->child(k);
            const int shape = mask->data(0, Qt::UserRole + 1).toInt();
            mask->setCheckState(1,
                                overlays_.hidden_masks.contains({id, shape}) ? Qt::Unchecked : Qt::Checked);
            mask->setToolTip(
                1,
                overlays_.hidden_sets.contains(id)
                    ? "This set's overlays are hidden. This mask's own visibility choice is remembered."
                    : "Show or hide this mask's outline, handles and fill. Its adjustment remains active.");
        }
    }
}
void MaskPanel::refreshSelection() {
    const QScopedValueRollback guard(syncing_, true);
    const MaskGroup *selected = nullptr;
    const MaskShape *shape = nullptr;
    for (const auto &g : edits_.masks)
        if (g.id == group_) {
            selected = &g;
            for (const auto &s : g.shapes)
                if (s.id == shape_)
                    shape = &s;
        }
    if (layers_)
        refreshLayers(selected);
    group_controls_->setEnabled(selected);
    findChild<QWidget *>("maskRangeControls")->setEnabled(selected);
    operation_->setEnabled(shape);
    const bool ellipse = shape && shape->kind == "ellipse";
    auto *form = static_cast<QFormLayout *>(shape_controls_->layout());
    const bool gradient = shape && shape->kind == "linear";
    form->setRowVisible(rotation_, ellipse);
    const bool boundary = shape && std::any_of(selected->shapes.begin(),selected->shapes.end(),
        [&](const auto &s) { return s.within == shape->id; });
    within_->clear();
    within_->addItem(tr("No boundary"),0);
    if (shape && !boundary)
        for (const auto &other : selected->shapes)
            if (other.id != shape->id && !other.within)
                within_->addItem(tr("%1 · %2").arg(other.id).arg(other.kind == "raster" ? tr("Object") :
                    other.kind == "linear" ? tr("Gradient") : QString::fromStdString(other.kind)), other.id);
    within_->setCurrentIndex(shape ? within_->findData(shape->within) : 0);
    form->setRowVisible(within_, within_->count()>1);
    operation_->setEnabled(shape && !boundary);
    auto *del = findChild<QPushButton *>("deleteMask");
    del->setEnabled(!boundary);
    del->setToolTip(boundary ? tr("Unlink the masks using this boundary first.") : QString());
    form->setRowVisible(midpoint_, gradient && shape->gradient_stops.empty());
    auto *points = findChild<QPushButton *>("gradientPoints");
    form->setRowVisible(points, gradient);
    if (gradient)
        points->setText(shape->gradient_stops.empty() ? tr("Gradient points…") :
                        tr("Gradient points (%1)…").arg(int(shape->gradient_stops.size())));
    form->setRowVisible(gradient_curve_, gradient);
    form->setRowVisible(radius_, !gradient);
    form->setRowVisible(brush_softness_, !gradient);
    form->setRowVisible(findChild<QPushButton *>("maskEdges"), !gradient);
    fill_->setEnabled(selected);
    preview_style_->setEnabled(selected);
    mask_strength_->setEnabled(shape);
    if (shape)
        mask_strength_->setValue(shape->opacity * 100);
    if (gradient) {
        gradient_curve_->setCurrentIndex(shape->gradient_linear ? 1 : 0);
        midpoint_->setValue(shape->gradient_midpoint * 100);
    }
    if (ellipse)
        rotation_->setValue(shape->rotation);
    feather_->setEnabled(shape && shape->kind != "raster");
    findChild<QPushButton *>("repairSelection")->setVisible(shape && shape->kind == "raster" && shape->source.logits);
    findChild<QPushButton *>("maskEdges")->setEnabled(shape && shape->kind != "linear");
    invert_->setEnabled(shape);
    if (selected) {
        ignore_global_->setChecked(selected->ignore_global);
        exclusive_->setChecked(selected->exclusive);
        strength_->setValue(selected->opacity * 100);
        exposure_->setValue(selected->grade.exposure);
        contrast_->setValue(selected->grade.contrast * 100);
        saturation_->setValue(selected->grade.saturation * 100);
        vibrance_->setValue(selected->grade.vibrance * 100);
        luma_->setChecked(selected->range.luminance);
        color_->setChecked(selected->range.color);
        low_->setValue(selected->range.low);
        high_->setValue(selected->range.high);
        softness_->setValue(selected->range.softness);
        hue_->setValue(selected->range.hue);
        width_->setValue(selected->range.width);
        low_->setEnabled(selected->range.luminance);
        high_->setEnabled(selected->range.luminance);
        softness_->setEnabled(selected->range.luminance);
        hue_->setEnabled(selected->range.color);
        width_->setEnabled(selected->range.color);
    }
    if (shape) {
        operation_->setCurrentIndex(shape->operation == "add" ? 0 : shape->operation == "subtract" ? 1 : 2);
        feather_->setValue(shape->feather);
        invert_->setChecked(shape->invert);
        if (shape->kind == "brush") {
            radius_->setValue(shape->radius);
            brush_softness_->setMaximum(std::max(100., std::ceil(100. * shape->feather / shape->radius)));
            brush_softness_->setValue(100. * shape->feather / shape->radius);
        }
    }
    if (local_editor_ || curves_) {
        const auto found = std::find_if(edits_.masks.begin(), edits_.masks.end(),
                                        [&](const auto &g) { return g.id == dialog_group_; });
        if (found == edits_.masks.end()) {
            if (advanced_)
                advanced_->close();
            if (curves_)
                curves_->close();
        } else {
            const auto name = QString::fromStdString(found->name);
            if (local_editor_) {
                advanced_->setWindowTitle(name + tr(" — adjustments"));
                local_editor_->setEdits(groupEdits(*found), ready_, {}, metadata_);
            }
            if (curves_) {
                curves_->setWindowTitle(name + tr(" — curves"));
                curves_->setCurves(found->grade.curves);
            }
        }
    }
    if (edges_) {
        const MaskShape *target = nullptr;
        for (const auto &g : edits_.masks)
            if (g.id == edge_group_)
                for (const auto &s : g.shapes)
                    if (s.id == edge_shape_)
                        target = &s;
        if (target)
            edges_->setShape(*target);
        else
            edges_->discard();
    }
}
void MaskPanel::editGradient() {
    MaskShape initial;
    for (const auto &g : edits_.masks)
        if (g.id == group_)
            for (const auto &s : g.shapes)
                if (s.id == shape_) initial = s;
    if (initial.kind != "linear")
        return;
    const auto revision = target_revision_;
    const int group = group_, id = shape_;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Gradient points"));
    dialog.resize(490, 365);
    auto *layout = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(tr("Click to add a point. Drag to change position and strength. "
                               "Right-click an interior point to remove it. Up to 16 points."), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *plot = new GradientEditor(initial, &dialog);
    layout->addWidget(plot, 1);
    auto *row = new QHBoxLayout;
    layout->addLayout(row);
    auto *x = number(&dialog,"stopPosition",0,100,0," %");
    auto *y = number(&dialog,"stopStrength",0,100,0," %");
    for (auto *spin : {x,y}) {
        spin->setDecimals(1);
        spin->setSingleStep(.5);
        spin->setKeyboardTracking(false);
    }
    row->addWidget(new QLabel(tr("Position"),&dialog));
    row->addWidget(x);
    row->addWidget(new QLabel(tr("Strength"),&dialog));
    row->addWidget(y);
    auto *remove = new QPushButton(tr("Remove"),&dialog);
    remove->setAutoDefault(false);
    row->addWidget(remove);
    connect(remove,&QPushButton::clicked,plot,&GradientEditor::removePoint);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel|QDialogButtonBox::Ok,&dialog);
    auto *simple = buttons->addButton(tr("Use simple midpoint"),QDialogButtonBox::ResetRole);
    bool clear = false;
    connect(simple, &QPushButton::clicked, &dialog, [&] { clear = true; dialog.accept(); });
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout->addWidget(buttons);
    const auto change = [&] { plot->setPoint(x->value()/100.,y->value()/100.); };
    connect(x,&QDoubleSpinBox::valueChanged,&dialog,change);
    connect(y,&QDoubleSpinBox::valueChanged,&dialog,change);
    const auto sync = [&] {
        const auto &points = plot->shape().gradient_stops;
        const int i = plot->selected();
        const bool inside = i>0 && i+1<int(points.size());
        const QSignalBlocker blockX(x),blockY(y);
        x->setEnabled(inside);
        remove->setEnabled(inside);
        x->setValue(points[i].x*100);
        y->setValue(points[i].y*100);
        if (display_ && group_ == group && shape_ == id && revision == target_revision_)
            display_->previewGradient(group,id,points);
    };
    connect(plot,&GradientEditor::changed,&dialog,sync);
    sync();
    if (dialog.exec()==QDialog::Accepted && revision==target_revision_ && group_==group && shape_==id) {
        update([&](auto &, auto *s) {
            if (s && s->kind=="linear")
                s->gradient_stops = clear ? std::vector<MaskPoint>{} : plot->shape().gradient_stops;
        },tr("Gradient points"));
    }
    emit selectionChanged(); // restore the document preview, including on Cancel
}

void MaskPanel::showEdges() {
    for (const auto &g : edits_.masks)
        if (g.id == group_)
            for (const auto &s : g.shapes)
                if (s.id == shape_) {
                    if (edges_ && edges_->isVisible() && edge_group_ == g.id && edge_shape_ == s.id) {
                        edges_->raise();
                        edges_->activateWindow();
                        return;
                    }
                    if (edges_)
                        edges_->close();
                    edge_group_ = g.id;
                    edge_shape_ = s.id;
                    auto *dialog = new MaskEdgeDialog(s, this);
                    edges_ = dialog;
                    const int group = g.id, shape = s.id;
                    const auto original_source = s.source;
                    connect(dialog, &MaskEdgeDialog::edited, this,
                            [this, group, shape, original_source, revision = target_revision_](const MaskShape &value) {
                                if (!ready_ || revision != target_revision_)
                                    return;
                                auto e = edits_;
                                bool found = false;
                                for (auto &g : e.masks)
                                    if (g.id == group)
                                        for (auto &s : g.shapes)
                                            if (s.id == shape) {
                                                // The dialog only changes edge data; geometry and unrelated
                                                // edits may have changed meanwhile.
                                                if (original_source.logits &&
                                                    s.source.logits != original_source.logits)
                                                    return;
                                                s.feathering = value.feathering;
                                                s.edges = value.edges;
                                                s.feather = value.feather;
                                                if (s.kind == "raster") {
                                                    s.source = value.source;
                                                    s.raster = value.raster;
                                                }
                                                found = true;
                                            }
                                if (found && e != edits_)
                                    emit edited(e, QString("Mask edges · %1/%2").arg(group).arg(shape));
                            });
                    dialog->show();
                    return;
                }
}
void MaskPanel::update(const std::function<void(MaskGroup &, MaskShape *)> &fn, const QString &label) {
    if (syncing_ || !ready_)
        return;
    auto e = edits_;
    for (auto &g : e.masks)
        if (g.id == group_) {
            auto it =
                std::find_if(g.shapes.begin(), g.shapes.end(), [&](const auto &s) { return s.id == shape_; });
            fn(g, it == g.shapes.end() ? nullptr : &*it);
        }
    emit edited(e, label + QString(" · %1/%2").arg(group_).arg(shape_));
}
void MaskPanel::setBrightnessPicking(bool active) {
    pick_brightness_->setChecked(active);
}
void MaskPanel::applyPickedBrightness(float ev) {
    update([ev](MaskGroup &g, MaskShape *) {
        g.range.luminance = true;
        g.range.low = std::max(-20.f, ev - .5f);
        g.range.high = std::min(20.f, ev + .5f);
    }, "Pick mask brightness");
}
void MaskPanel::resetTarget() {
    ++target_revision_;
    group_ = shape_ = dialog_group_ = 0;
    if (layers_)
        layers_->hide();
    if (curves_)
        curves_->close();
    if (advanced_)
        advanced_->close();
    if (edges_)
        edges_->discard();
}
void MaskPanel::showLayers() {
    if (!ready_)
        return;
    if (layers_) {
        layers_->show();
        layers_->raise();
        layers_->activateWindow();
        return;
    }
    auto *dialog = new QDialog(this);
    layers_ = dialog;
    dialog->setObjectName("layerDialog");
    dialog->setWindowTitle(tr("Adjustment sets in this layer"));
    dialog->resize(475, 505);
    auto *layout = new QVBoxLayout(dialog);
    auto *add = new QHBoxLayout;
    auto button = [dialog](QHBoxLayout *row, const QString &text, const char *name, auto handler) {
        auto *control = new QPushButton(text, dialog);
        control->setObjectName(name);
        control->setAutoDefault(false);
        row->addWidget(control);
        connect(control, &QPushButton::clicked, dialog, handler);
    };
    button(add, tr("Add whole image"), "layerAdd", [this] { newGroup(true); });
    button(add, tr("Add masked set"), "layerAddMask", [this] {
        newGroup();
        emit editMasksRequested();
    });
    layout->addLayout(add);
    auto *caption = new QLabel(tr("Applied from top to bottom after this layer’s adjustments."), dialog);
    caption->setWordWrap(true);
    layout->addWidget(caption);
    layer_list_ = new QTreeWidget(dialog);
    layer_list_->setObjectName("layerList");
    layer_list_->setItemDelegate(new MaskTreeDelegate(layer_list_));
    layer_list_->setRootIsDecorated(false);
    layer_list_->setHeaderLabels({tr("Set"), tr("Coverage"), tr("Strength")});
    layer_list_->header()->setStretchLastSection(false);
    layer_list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layer_list_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layer_list_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    layer_list_->setMinimumHeight(125);
    layout->addWidget(layer_list_, 1);
    connect(layer_list_, &QTreeWidget::currentItemChanged, dialog, [this](QTreeWidgetItem *item) {
        if (item && !syncing_) {
            group_ = item->data(0, Qt::UserRole).toInt();
            shape_ = 0;
            const QSignalBlocker blocker(tree_);
            for (int i = 0; i < tree_->topLevelItemCount(); ++i)
                if (tree_->topLevelItem(i)->data(0, Qt::UserRole).toInt() == group_)
                    tree_->setCurrentItem(tree_->topLevelItem(i));
            refreshSelection();
            emit selectionChanged();
        }
    });
    connect(layer_list_, &QTreeWidget::itemChanged, dialog, [this](QTreeWidgetItem *item, int column) {
        if (syncing_ || column != 0)
            return;
        const int id = item->data(0, Qt::UserRole).toInt();
        const auto name = item->text(0).trimmed().toStdString();
        const bool enabled = item->checkState(0) == Qt::Checked;
        QMetaObject::invokeMethod(layers_, [this, id, name, enabled, revision = target_revision_] {
            if (!ready_ || revision != target_revision_)
                return;
            auto next = edits_;
            for (auto &layer : next.masks)
                if (layer.id == id) {
                    if (!name.empty())
                        layer.name = name;
                    layer.enabled = enabled;
                }
            if (next != edits_)
                emit edited(next, tr("Layer name / enabled %1").arg(id));
            else
                refreshSelection();
        }, Qt::QueuedConnection);
    });
    auto *empty = new QLabel(tr("Add a set to adjust the whole image or a masked area."), dialog);
    empty->setObjectName("layerEmpty");
    empty->setWordWrap(true);
    layout->addWidget(empty);
    layer_actions_ = new QWidget(dialog);
    auto *controls = new QVBoxLayout(layer_actions_);
    controls->setContentsMargins(0, 0, 0, 0);
    auto *order = new QHBoxLayout;
    button(order, tr("Earlier"), "layerEarlier", [this] { shape_ = 0; reorder(-1); });
    button(order, tr("Later"), "layerLater", [this] { shape_ = 0; reorder(1); });
    button(order, tr("Duplicate"), "layerDuplicate", [this] { shape_ = 0; duplicate(); });
    button(order, tr("Delete"), "layerDelete", [this] { shape_ = 0; remove(); });
    controls->addLayout(order);
    auto *mix = new QHBoxLayout;
    mix->addWidget(new QLabel(tr("Strength"), dialog));
    layer_strength_ = number(dialog, "layerStrength", 0, 100, 100, " %");
    mix->addWidget(layer_strength_);
    mix->addStretch();
    protect_ = new QCheckBox(tr("Protect from later sets"), dialog);
    protect_->setObjectName("layerProtect");
    protect_->setToolTip(tr("Later sets fade out in this set’s coverage. At 100% strength, fully covered pixels keep this result."));
    mix->addWidget(protect_);
    controls->addLayout(mix);
    connect(layer_strength_, &QDoubleSpinBox::valueChanged, dialog, [this](double v) {
        update([v](auto &g, auto *) { g.opacity = float(v / 100); }, "Layer strength");
    });
    connect(protect_, &QCheckBox::toggled, dialog, [this](bool on) {
        update([on](auto &g, auto *) { g.protect = on; }, "Layer protection");
    });
    auto *actions = new QHBoxLayout;
    button(actions, tr("Adjustments…"), "layerEdit", [this] { showAdvanced(); });
    button(actions, tr("Curves…"), "layerCurves", [this] { showCurves(group_); });
    button(actions, tr("Masks / ranges…"), "layerMasks", [this] { emit editMasksRequested(); });
    controls->addLayout(actions);
    layout->addWidget(layer_actions_);
    auto *info = new QLabel(dialog);
    info->setObjectName("layerInfo");
    info->setWordWrap(true);
    layout->addWidget(info);
    auto *undo = new QShortcut(QKeySequence::Undo, dialog);
    auto *redo = new QShortcut(QKeySequence::Redo, dialog);
    connect(undo, &QShortcut::activated, this, &MaskPanel::undoRequested);
    connect(redo, &QShortcut::activated, this, &MaskPanel::redoRequested);
    refreshSelection();
    dialog->show();
}
void MaskPanel::refreshLayers(const MaskGroup *selected) {
    const QSignalBlocker blocker(layer_list_);
    const auto &groups = edits_.masks;
    // Update the rows in place so a selection or a pending name edit stays valid.
    while (layer_list_->topLevelItemCount() > int(groups.size()))
        delete layer_list_->takeTopLevelItem(layer_list_->topLevelItemCount() - 1);
    int row = 0;
    for (bool exclusive : {false, true})
        for (const auto &layer : groups) {
            if (layer.exclusive != exclusive)
                continue;
            auto *item = layer_list_->topLevelItem(row++);
            if (!item) {
                item = new QTreeWidgetItem(layer_list_);
                item->setFlags(item->flags() | Qt::ItemIsEditable | Qt::ItemIsUserCheckable);
            }
            item->setData(0, Qt::UserRole, layer.id);
            item->setText(0, QString::fromStdString(layer.name));
            item->setCheckState(0, layer.enabled ? Qt::Checked : Qt::Unchecked);
            auto coverage = layer.whole_image ? tr("Whole image")
                            : layer.shapes.size() == 1 ? tr("1 mask")
                                                       : tr("%1 masks").arg(layer.shapes.size());
            if (layer.range.luminance || layer.range.color)
                coverage += tr(" · Range");
            if (layer.protect)
                coverage += tr(" · Protected");
            if (layer.exclusive)
                coverage += tr(" · Exclusive");
            item->setText(1, coverage);
            item->setText(2, tr("%1%").arg(qRound(layer.opacity * 100)));
            if (layer.id == group_)
                layer_list_->setCurrentItem(item);
        }
    layers_->findChild<QLabel *>("layerEmpty")->setVisible(groups.empty());
    layers_->findChild<QPushButton *>("layerAdd")->setEnabled(groups.size() < 32);
    layers_->findChild<QPushButton *>("layerAddMask")->setEnabled(groups.size() < 32);
    layers_->findChild<QPushButton *>("layerDuplicate")->setEnabled(groups.size() < 32);
    layer_actions_->setEnabled(selected && ready_);
    auto *info = layers_->findChild<QLabel *>("layerInfo");
    if (!selected) {
        info->clear();
        return;
    }
    layer_strength_->setValue(selected->opacity * 100);
    protect_->setChecked(selected->protect);
    const int current = layer_list_->indexOfTopLevelItem(layer_list_->currentItem());
    auto samePass = [&](int index) {
        auto *item = layer_list_->topLevelItem(index);
        if (!item)
            return false;
        const int id = item->data(0, Qt::UserRole).toInt();
        return std::any_of(groups.begin(), groups.end(), [=](const auto &g) {
            return g.id == id && g.exclusive == selected->exclusive;
        });
    };
    layers_->findChild<QPushButton *>("layerEarlier")->setEnabled(samePass(current - 1));
    layers_->findChild<QPushButton *>("layerLater")->setEnabled(samePass(current + 1));
    if (!selected->hasCoverage())
        info->setText(tr("Draw a mask to define this set’s coverage."));
    else if (selected->protect && selected->whole_image && !selected->range.luminance && !selected->range.color)
        info->setText(tr("Protection covers the entire image. Lower strength or add a mask to let later sets through."));
    else if (selected->exclusive)
        info->setText(tr("Exclusive sets run last and use the layer’s global grade as input."));
    else if (selected->whole_image)
        info->setText(tr("Drawing a mask limits this set to the selected area."));
    else
        info->setText(tr("Protection follows mask edges, ranges and layer strength."));
}
void MaskPanel::newGroup(bool wholeImage) {
    if (!ready_)
        return;
    auto e = edits_;
    MaskGroup g;
    for (const auto &v : e.masks)
        g.id = std::max(g.id, v.id + 1);
    g.whole_image = wholeImage;
    g.name = (wholeImage ? "Full image " : "Adjustment ") + std::to_string(g.id);
    group_ = g.id;
    shape_ = 0;
    e.masks.push_back(g);
    emit edited(e, "Add adjustment set");
    emit selectionChanged();
}
void MaskPanel::addShape(const MaskShape &shape) {
    if (!ready_)
        return;
    auto e = edits_;
    if (std::none_of(e.masks.begin(), e.masks.end(), [&](const auto &g) { return g.id == group_; })) {
        MaskGroup g;
        for (const auto &v : e.masks)
            g.id = std::max(g.id, v.id + 1);
        g.name = "Adjustment " + std::to_string(g.id);
        group_ = g.id;
        e.masks.push_back(g);
    }
    for (auto &g : e.masks)
        if (g.id == group_) {
            auto s = shape;
            s.id = 1;
            for (const auto &v : g.shapes)
                s.id = std::max(s.id, v.id + 1);
            shape_ = s.id;
            g.whole_image = false;
            g.shapes.push_back(s);
        }
    emit edited(e, "Add mask");
    emit selectionChanged();
}
void MaskPanel::editSet(int group) {
    select(group, 0);
    findChild<QTabWidget *>("maskProperties")->setCurrentIndex(0);
    if (auto *item = tree_->currentItem())
        tree_->scrollToItem(item);
}
void MaskPanel::select(int group, int shape) {
    group_ = group;
    shape_ = shape;
    setEdits(edits_, ready_, metadata_);
    emit selectionChanged();
}
void MaskPanel::geometry(int group, int shape, const MaskShape &value) {
    auto e = edits_;
    for (auto &g : e.masks)
        if (g.id == group)
            for (auto &s : g.shapes)
                if (s.id == shape) {
                    s.points = value.points;
                    if (s.kind == "ellipse")
                        s.rotation = value.rotation;
                    if (s.kind == "linear") {
                        s.gradient_midpoint = value.gradient_midpoint;
                        s.gradient_stops = value.gradient_stops;
                    }
                }
    emit edited(e, "Mask geometry");
}
void MaskPanel::remove() {
    auto e = edits_;
    if (shape_) {
        for (auto &g : e.masks)
            if (g.id == group_)
            {
                if (std::any_of(g.shapes.begin(),g.shapes.end(),[&](const auto &s){return s.within==shape_;}))
                    return;
                std::erase_if(g.shapes, [&](const auto &s) { return s.id == shape_; });
            }
        shape_ = 0;
    } else {
        std::erase_if(e.masks, [&](const auto &g) { return g.id == group_; });
        group_ = 0;
    }
    emit edited(e, "Delete mask / set");
    emit selectionChanged();
}
void MaskPanel::duplicate() {
    auto e = edits_;
    for (auto &g : e.masks)
        if (g.id == group_) {
            if (shape_) {
                auto it = std::find_if(g.shapes.begin(), g.shapes.end(),
                                       [&](const auto &s) { return s.id == shape_; });
                if (it == g.shapes.end())
                    return;
                auto copy = *it;
                for (const auto &s : g.shapes)
                    copy.id = std::max(copy.id, s.id + 1);
                shape_ = copy.id;
                g.shapes.push_back(copy);
            } else {
                auto copy = g;
                for (const auto &v : e.masks)
                    copy.id = std::max(copy.id, v.id + 1);
                copy.name += " copy";
                group_ = copy.id;
                e.masks.push_back(copy);
            }
            break;
        }
    emit edited(e, "Duplicate mask / set");
    emit selectionChanged();
}
void MaskPanel::reorder(int direction) {
    auto e = edits_;
    if (shape_) {
        for (auto &g : e.masks)
            if (g.id == group_)
                for (int i = 0; i < int(g.shapes.size()); ++i)
                    if (g.shapes[i].id == shape_) {
                        const int j = i + direction;
                        if (j >= 0 && j < int(g.shapes.size()))
                            std::swap(g.shapes[i], g.shapes[j]);
                        break;
                    }
    } else
        for (int i = 0; i < int(e.masks.size()); ++i)
            if (e.masks[i].id == group_) {
                int j = i + direction;
                while (j >= 0 && j < int(e.masks.size()) && e.masks[j].exclusive != e.masks[i].exclusive)
                    j += direction;
                if (j >= 0 && j < int(e.masks.size()))
                    std::swap(e.masks[i], e.masks[j]);
                break;
            }
    emit edited(e, "Reorder masks");
}
bool MaskPanel::fill() const {
    return fill_->isChecked();
}
bool MaskPanel::monochromePreview() const {
    return preview_style_->currentIndex() == 1;
}
void MaskPanel::togglePreview() {
    if (fill_->isEnabled())
        fill_->toggle();
}
float MaskPanel::brushSoftness() const {
    return float(brush_softness_->value());
}
float MaskPanel::brushRadius() const {
    return float(radius_->value());
}
void MaskPanel::showAdvanced() {
    const auto it =
        std::find_if(edits_.masks.begin(), edits_.masks.end(), [&](const auto &g) { return g.id == group_; });
    if (it == edits_.masks.end())
        return;
    if (advanced_)
        delete advanced_;
    if (curves_)
        delete curves_;
    dialog_group_ = group_;
    auto *dialog = new QDialog(this);
    advanced_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QString::fromStdString(it->name) + tr(" — adjustments"));
    dialog->resize(490, 780);
    auto *layout = new QVBoxLayout(dialog);
    auto *editor = new AdjustmentPanel(new QWidget, dialog);
    editor->setLocalMode();
    local_editor_ = editor;
    layout->addWidget(editor);
    editor->setEdits(groupEdits(*it), true, {}, metadata_);
    connect(editor, &AdjustmentPanel::edited, this, [this](const Edits &value, const QString &label) {
        auto e = edits_;
        for (auto &g : e.masks)
            if (g.id == dialog_group_) {
                g.grade = value.grade;
                g.white_balance = value.white_balance;
                g.defringe = value.defringe;
            }
        emit edited(e, "Local " + label + QString(" %1").arg(dialog_group_));
    });
    connect(editor, &AdjustmentPanel::curvesRequested, this, [this] { showCurves(dialog_group_); });
    connect(editor, &AdjustmentPanel::undoRequested, this, &MaskPanel::undoRequested);
    connect(editor, &AdjustmentPanel::redoRequested, this, &MaskPanel::redoRequested);
    dialog->show();
}
void MaskPanel::showCurves(int id) {
    const auto it =
        std::find_if(edits_.masks.begin(), edits_.masks.end(), [&](const auto &g) { return g.id == id; });
    if (it == edits_.masks.end())
        return;
    if (advanced_ && dialog_group_ != id)
        delete advanced_;
    if (curves_)
        delete curves_;
    dialog_group_ = id;
    auto *dialog = new CurveDialog(this, true, display_);
    curves_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("localCurves");
    dialog->setWindowTitle(QString::fromStdString(it->name) + tr(" — curves"));
    dialog->setToolTip(
        "Histogram and parade sample the current developed pixels inside this set, before crop/straighten. "
        "Disabled sets still show their region. Feather and brightness/color ranges define coverage.");
    dialog->setCurves(it->grade.curves);
    connect(dialog, &CurveDialog::edited, this, [this, id](const Curves &c) {
        auto e = edits_;
        for (auto &g : e.masks)
            if (g.id == id) {
                g.grade.curves = c;
                g.grade.curves_enabled = true;
            }
        emit edited(e, curves_ && curves_->settingBand() ? QString("Add local curve band %1").arg(id)
                                                        : QString("Local curves %1").arg(id));
    });
    connect(dialog, &CurveDialog::previewRequested, this,
            [this, dialog, id](int channel) { emit curvePreviewRequested(dialog, id, channel); });
    connect(dialog, &CurveDialog::pickRequested, this,
            [this, dialog, id](bool active) { emit curvePickerRequested(dialog, id, active); });
    connect(dialog, &CurveDialog::undoRequested, this, &MaskPanel::undoRequested);
    connect(dialog, &CurveDialog::redoRequested, this, &MaskPanel::redoRequested);
    connect(dialog, &QDialog::finished, this, &MaskPanel::scopeRequested);
    dialog->show();
    emit scopeRequested();
}
int MaskPanel::scopeGroup() const {
    return curves_ && curves_->isVisible() ? dialog_group_ : 0;
}
void MaskPanel::setScopes(int id, std::shared_ptr<const Scopes> scopes) {
    if (curves_ && id == scopeGroup())
        curves_->setScopes(std::move(scopes));
}
void MaskPanel::help() {
    auto *d = new QDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle("Masks — drawing and shared edits");
    d->resize(600, 550);
    auto *l = new QVBoxLayout(d);
    auto *text = new QTextBrowser(d);
    text->setHtml(
        "<h3>Draw, then adjust</h3><p>Choose Local adjustments in the mask workspace. Create a set, then "
        "draw one or more masks. The set's exposure, color, curves and fringe controls affect their combined "
        "area. RAW refinement has a separate list and only changes demosaicing.</p><p><b>Polygon:</b> click "
        "to place points. A line follows the pointer. Click near the first point (the circle turns green) or "
        "press Enter to close. Ctrl+Z or Backspace removes the last point while drawing. Esc cancels. "
        "Middle-drag pans and the wheel zooms without losing your points.</p>"
        "<p><b>Hide overlays:</b> Ctrl+H or View → Show overlays hides all outlines, handles and fills, "
        "including SAM prompts. "
        "The Overlay column hides an individual mask or set; the Enabled column controls the adjustment "
        "itself. "
        "Global hiding remembers individual choices. Hidden masks cannot be selected or dragged on the "
        "photo; their controls still work in the list. "
        "Starting a new drawing reveals overlays.</p><p><b>Edit:</b> leave Draw "
        "mode, then hover an outline. Drag its edge, center cross or selected interior to move the mask; "
        "drag a point to "
        "reshape it. Rectangle and ellipse corner points resize. Drag the round handle on a selected "
        "ellipse to rotate it. Hold Shift for 15° steps or type an angle in Shape → Rotation. "
        "Each completed edit is one Undo "
        "step. RAW rectangles and polygons also move by dragging inside them.</p>"
        "<p><b>Repair selection</b> edits the SAM mask before refinement. With AI edges on, "
        "paint changes only the area you touch. Clear touch-ups restores the refined matte. "
        "Show paint marks additions in gold and removals in coral.</p>"
        "<p><b>Separate brush masks</b> have adjustable softness.  0% gives a hard edge; 100% fades all the way from the center to the outer "
        "edge. The dashed inner outline marks the full-strength core. Changing radius keeps the softness "
        "percentage. Refine edges / feather offers exact pixel endpoints and different falloffs; the brush "
        "softness shortcut restores the ordinary inward fade.</p>"
        "<p><b>Following the photograph:</b> each mask remembers the lens correction, crop and rotation "
        "in which it was drawn. Later geometry changes move its outline and adjustment together. You can "
        "draw or edit while cropped; the original points are retained when geometry settings change.</p>"
        "<p><b>Combine:</b> Add joins areas without doubling the effect in overlaps; Subtract cuts "
        "a hole; Intersect keeps only the overlap. Order matters. Disable an individual mask or an entire "
        "set, duplicate it, or double-click the set name to rename it.</p><p><b>Ignore global "
        "adjustments:</b> "
        "bypasses global tone, color and detail edits, keeping RAW reconstruction and lens geometry shared. "
        "Previous nonexclusive local edits still apply. <b>Exclusive:</b> excludes every other set at full "
        "coverage, regardless of list order; feather/strength blends that isolated result back. Combine both "
        "options to start from the reconstructed image. Two enabled exclusive sets cannot overlap: the "
        "previous edit is kept and an error explains the conflict. Disabled or zero-strength sets do not "
        "reserve space. Shape geometry, including feathers, defines conflicts; brightness/color filters "
        "cannot separate overlapping exclusive sets.</p><p><b>Local curves:</b> the histogram/parade samples "
        "the set's covered pixels in the current developed image, before crop/straighten. A disabled set "
        "still shows its region for editing.</p><p><b>Detailed behavior:</b> "
        "feather starts inward for drawn shapes; Refine edges / feather also offers Centered, Outside and "
        "custom start/end positions, with a live curve in its ? helper. Linear gradients run from no "
        "adjustment at the first point to full at the second. Hold Shift to snap the angle in 15° steps. "
        "Move the diamond to position half strength. Drag the shaft to move the gradient. "
        "Choose Smooth or Linear in Shape, and use Invert to reverse the direction. Brightness range is measured in stops relative to 18% gray on the globally "
        "developed image (or reconstructed image when Ignore global is on), including values above SDR "
        "white. Pick brightness from photo selects half a stop on either side of the clicked pixel. "
        "Adjust From, To and Range softness to refine it. Local edits do not move that range. Show mask (M) "
        "previews the selected shape or the visible shapes in the selected set. It includes feathering "
        "and strength before brightness and color restrictions. Move the pointer to read the percentage. Local adjustments apply "
        "before crop/straighten; ordinary sets follow list order, then exclusive sets apply last.</p>");
    l->addWidget(text);
    auto *preview = new QPushButton("Selected mask: live feather curve…", d);
    preview->setEnabled(shape_ != 0);
    connect(preview, &QPushButton::clicked, d, [this] {
        showEdges();
        if (edges_)
            edges_->controls()->showHelp();
    });
    l->addWidget(preview);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, d);
    connect(close, &QDialogButtonBox::rejected, d, &QDialog::close);
    l->addWidget(close);
    d->show();
}
}
