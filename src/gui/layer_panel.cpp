// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "layer_panel.hpp"
#include "workspace_icons.hpp"
#include <QCheckBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace rawdev::gui {
LayerPanel::LayerPanel(QWidget *parent) : QWidget(parent) {
    setObjectName("layerPanel");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(5, 8, 5, 6);
    add_ = new QPushButton(tr("+ New layer"), this);
    add_->setObjectName("addEditLayer");
    add_->setToolTip(tr("Start with the current result and fresh adjustments."));
    layout->addWidget(add_);
    list_ = new QListWidget(this);
    list_->setObjectName("editLayerList");
    list_->setAccessibleName(tr("Editing order, first to last"));
    list_->setIconSize(QSize(14, 14));
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setTextElideMode(Qt::ElideRight);
    list_->setMinimumHeight(120);
    list_->setUniformItemSizes(true);
    layout->addWidget(list_, 1);
    summary_ = new QLabel(this);
    summary_->setObjectName("editLayerSummary");
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    locked_ = new QCheckBox(tr("Lock adjustments"), this);
    locked_->setObjectName("editLayerLocked");
    locked_->setToolTip(tr("Keep this layer’s settings fixed while editing other layers."));
    layout->addWidget(locked_);
    auto addPair = [&](const QString &a, const QString &b, QPushButton *&first, QPushButton *&second) {
        auto *row = new QHBoxLayout;
        row->setSpacing(4);
        first = new QPushButton(a, this);
        second = new QPushButton(b, this);
        row->addWidget(first);
        row->addWidget(second);
        layout->addLayout(row);
    };
    addPair(tr("↑ Earlier"), tr("↓ Later"), earlier_, later_);
    addPair(tr("Duplicate"), tr("Delete"), duplicate_, remove_);
    earlier_->setObjectName("editLayerEarlier");
    later_->setObjectName("editLayerLater");
    duplicate_->setObjectName("duplicateEditLayer");
    remove_->setObjectName("deleteEditLayer");
    connect(add_, &QPushButton::clicked, this, [this] { insert(false); });
    connect(duplicate_, &QPushButton::clicked, this, [this] { insert(true); });
    connect(earlier_, &QPushButton::clicked, this, [this] { moveLayer(-1); });
    connect(later_, &QPushButton::clicked, this, [this] { moveLayer(1); });
    connect(remove_, &QPushButton::clicked, this, [this] {
        auto next = layers_;
        next.erase(next.begin() + current_ - 1);
        emit changed(next, current_ == 1 ? 0 : next[current_ - 2].id, tr("Delete layer"));
    });
    connect(locked_, &QCheckBox::toggled, this, [this](bool locked) {
        if (!current_)
            return;
        auto next = layers_;
        auto &layer = next[current_ - 1];
        layer.locked = locked;
        emit changed(next, layer.id, tr("Layer lock %1").arg(layer.id));
    });
    connect(list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (item)
            emit selected(item->data(Qt::UserRole).toInt());
    });
    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        const int row = list_->row(item);
        if (row <= 0 || row > int(layers_.size()))
            return;
        auto next = layers_;
        auto &layer = next[row - 1];
        const auto name = item->text().trimmed();
        if (!name.isEmpty() && name.toUtf8().size() <= 256)
            layer.name = name.toStdString();
        else {
            const QSignalBlocker blocker(list_);
            item->setText(QString::fromStdString(layer.name));
        }
        layer.enabled = item->checkState() == Qt::Checked;
        if (layers_ != next)
            emit changed(next, layer.id, tr("Layer visibility or name %1").arg(layer.id));
    });
}
void LayerPanel::insert(bool duplicate) {
    auto next = layers_;
    EditLayer layer;
    if (duplicate) {
        layer = layers_.at(current_ - 1);
        layer.name = QString::fromStdString(layer.name).left(55).toStdString() + " copy";
        layer.locked = false;
    }
    layer.id = 1;
    for (const auto &other : layers_)
        layer.id = std::max(layer.id, other.id + 1);
    if (layer.id > 1000000) {
        layer.id = 1;
        while (std::any_of(layers_.begin(), layers_.end(), [&](const auto &v) { return v.id == layer.id; }))
            ++layer.id;
    }
    if (!duplicate)
        layer.name = tr("Layer %1").arg(layer.id).toStdString();
    next.insert(duplicate ? next.begin() + current_ : next.end(), layer);
    emit changed(next, layer.id, duplicate ? tr("Duplicate layer") : tr("Add editing layer"));
}
void LayerPanel::moveLayer(int direction) {
    auto next = layers_;
    const int index = current_ - 1;
    const auto id = next.at(index).id;
    std::swap(next.at(index), next.at(index + direction));
    emit changed(next, id, tr("Reorder layers"));
}
void LayerPanel::refresh(const Edits &edits, int selected, bool ready) {
    const QSignalBlocker blockList(list_), blockLock(locked_);
    layers_ = edits.layers;
    setEnabled(ready);
    current_ = 0;
    while (list_->count() > int(layers_.size()) + 1)
        delete list_->takeItem(list_->count() - 1);
    for (int row = 0; row <= int(layers_.size()); ++row) {
        auto *item = list_->item(row);
        if (!item) {
            item = new QListWidgetItem(list_);
            item->setSizeHint(QSize(0, 34));
        }
        if (row == 0) {
            item->setText(tr("Base · RAW"));
            item->setToolTip(tr("RAW reconstruction, optical corrections and the first editing pass."));
            item->setData(Qt::UserRole, 0);
            continue;
        }
        const auto &layer = layers_[row - 1];
        item->setData(Qt::UserRole, layer.id);
        item->setFlags(item->flags() | Qt::ItemIsEditable | Qt::ItemIsUserCheckable);
        item->setText(QString::fromStdString(layer.name));
        if (layer.locked == item->icon().isNull())
            item->setIcon(layer.locked ? toolIcon(WorkspaceTool::Lock) : QIcon{});
        item->setCheckState(layer.enabled ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(tr("%1 · Double-click to rename. Uncheck to bypass the entire layer.").arg(item->text()));
        if (layer.id == selected)
            current_ = row;
    }
    list_->setCurrentRow(current_);
    const auto *layer = current_ ? &layers_[current_ - 1] : nullptr;
    const auto &a = layer ? layer->adjustments : static_cast<const LayerAdjustments &>(edits);
    const bool locked = layer && layer->locked;
    locked_->setEnabled(layer);
    locked_->setChecked(locked);
    earlier_->setEnabled(current_ > 1);
    later_->setEnabled(layer && current_ < int(layers_.size()));
    duplicate_->setEnabled(layer && layers_.size() < 32);
    remove_->setEnabled(layer && !locked);
    add_->setEnabled(layers_.size() < 32);
    QStringList parts, detail;
    if (layer && !layer->enabled)
        parts << tr("Bypassed");
    if (a.grade.exposure_enabled && a.grade.exposure != 0)
        parts << tr("%1 EV").arg(a.grade.exposure, 0, 'f', 2);
    if (a.grade.contrast_enabled && a.grade.contrast != 0)
        parts << tr("Contrast %1").arg(qRound(a.grade.contrast * 100));
    if (a.grade.curves_enabled)
        detail << tr("Curves");
    if (!a.masks.empty())
        detail << (a.masks.size() == 1 ? tr("1 mask set") : tr("%1 mask sets").arg(a.masks.size()));
    auto summary = parts.join(" · ");
    if (!detail.empty()) {
        if (!summary.isEmpty())
            summary += "\n";
        summary += detail.join(" · ");
    }
    summary_->setText(summary.isEmpty() ? tr("Edits apply from top to bottom.") : summary);
}
}
