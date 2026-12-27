// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "preferred_presets.hpp"
#include "window_header.hpp"
#include <QButtonGroup>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace rawdev::gui {
namespace {
QString settingsKey(const DisplayInfo &display) {
    return "display/preferredPresets/v1/" + display.display_uuid;
}

QString identity(const ReferencePreset &preset) {
    // On displays without IDs, a unique name still permits browsing. Never
    // use this fallback for applying a preset or restoring the display.
    return preset.uid.isEmpty() ? "name/" + preset.name : "id/" + QString::fromLatin1(preset.uid.toHex());
}

PreferredPresets initialList(const DisplayInfo &display) {
    PreferredPresets result;
    for (const auto *name : {"HDR Photography (P3-D65)", "Photography (P3-D65)", "HDR Video (P3-ST 2084)"}) {
        for (const auto &p : display.reference_presets) {
            if (p.name.compare(QLatin1String(name), Qt::CaseInsensitive) == 0) {
                result.choices << p.slot;
                break;
            }
        }
    }
    if (!result.choices.isEmpty())
        result.defaultSlot = result.choices.contains(display.active_preset_slot)
                                 ? display.active_preset_slot : result.choices.first();
    return result;
}

QHash<QString, int> uniqueSlots(const DisplayInfo &display) {
    QHash<QString, int> result;
    for (const auto &p : display.reference_presets) {
        const auto key = identity(p);
        result.insert(key, result.contains(key) ? -1 : p.slot);
    }
    return result;
}
}

PreferredPresets preferred_presets(const DisplayInfo &display) {
    if (display.display_uuid.isEmpty())
        return initialList(display);
    // The user's default is stored first. A missing entry can return after a
    // reconnect, so a catalog refresh never rewrites the saved preference.
    const auto saved = QSettings().value(settingsKey(display)).toStringList();
    if (saved.isEmpty())
        return initialList(display);
    const auto byId = uniqueSlots(display);
    PreferredPresets result;
    for (const auto &id : saved) {
        const int slot = byId.value(id, -1);
        if (slot >= 0 && !result.choices.contains(slot))
            result.choices << slot;
    }
    if (result.choices.isEmpty())
        return initialList(display);
    result.defaultSlot = result.choices.first();
    result.customized = true;
    return result;
}

bool edit_preferred_presets(QWidget *parent, DisplayInfo display) {
    if (display.display_uuid.isEmpty() || display.reference_presets.isEmpty())
        return false;
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Preferred Presets"));
    dialog.setObjectName("macPreferredEditor");
    install_mac_dialog_header(dialog);
    auto *layout = new QVBoxLayout(&dialog);
    auto *title = new QLabel(display.name, &dialog);
    title->setTextFormat(Qt::PlainText);
    auto font = title->font();
    font.setBold(true);
    title->setFont(font);
    layout->addWidget(title);
    auto *hint = new QLabel(QObject::tr("Choose which presets appear and which one is selected by default. "
                                       "Saving this list leaves the display unchanged."), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    const auto saved = preferred_presets(display);
    const auto byId = uniqueSlots(display);
    // Keep existing choices and custom modes near the top. The table is a
    // snapshot so that a display poll cannot move a row under a click.
    QList<int> order = saved.choices;
    for (const auto custom : {true, false})
        for (const auto &p : display.reference_presets)
            if (p.custom == custom && !order.contains(p.slot))
                order << p.slot;
    auto *table = new QTableWidget(int(order.size()), 4, &dialog);
    table->setObjectName("macPreferredTable");
    table->setHorizontalHeaderLabels({QObject::tr("Preset"), QObject::tr("SDR white"),
                                      QObject::tr("HDR peak"), QObject::tr("Default")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionsClickable(false);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(std::max(25, table->fontMetrics().height()+10));
    table->setColumnWidth(1, 94);
    table->setColumnWidth(2, 94);
    table->setColumnWidth(3, 72);
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setMinimumWidth(490);
    layout->addWidget(table, 1);
    auto *defaults = new QButtonGroup(&dialog);
    const auto nits = [](double value) {
        return value > 0 ? QObject::tr("%L1 nits").arg(value) : QStringLiteral("—");
    };
    for (int row = 0; row < order.size(); ++row) {
        const auto &p = *display.presetAtSlot(order[row]);
        const bool unique = byId.value(identity(p), -1) == p.slot;
        auto *name = new QTableWidgetItem(p.name);
        name->setData(Qt::UserRole, identity(p));
        name->setCheckState(Qt::Unchecked);
        name->setToolTip(unique ? p.name + "\n" + p.description : QObject::tr("Ambiguous preset identifier."));
        if (!unique)
            name->setFlags(Qt::NoItemFlags);
        table->setItem(row, 0, name);
        for (int column : {1, 2}) {
            auto *value = new QTableWidgetItem(column == 2 ? nits(p.hdr_peak_nits) :
                                               p.adjustable_white ? QObject::tr("Adjustable") : nits(p.fixed_white_nits));
            value->setTextAlignment(Qt::AlignCenter);
            table->setItem(row, column, value);
        }
        auto *cell = new QWidget(table);
        auto *center = new QHBoxLayout(cell);
        center->setContentsMargins(0, 0, 0, 0);
        auto *radio = new QRadioButton(cell);
        radio->setAccessibleName(QObject::tr("Use %1 as default").arg(p.name));
        radio->setToolTip(radio->accessibleName());
        radio->setEnabled(unique);
        center->addWidget(radio, 0, Qt::AlignCenter);
        defaults->addButton(radio, row);
        table->setCellWidget(row, 3, cell);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel |
                                         QDialogButtonBox::RestoreDefaults, &dialog);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setObjectName("macSavePreferred");
    save->setDefault(true);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const auto sync = [table, defaults, save] {
        const auto checked = [table](int row) {
            return row >= 0 && table->item(row, 0)->checkState() == Qt::Checked;
        };
        if (!checked(defaults->checkedId())) {
            defaults->setExclusive(false);
            if (auto *old = defaults->checkedButton())
                old->setChecked(false);
            defaults->setExclusive(true);
            for (int row = 0; row < table->rowCount(); ++row) {
                if (checked(row)) {
                    defaults->button(row)->setChecked(true);
                    break;
                }
            }
        }
        save->setEnabled(defaults->checkedId() >= 0);
    };
    const auto showList = [&](const PreferredPresets &list) {
        const QSignalBlocker blocker(table);
        for (int row = 0; row < order.size(); ++row) {
            auto *choice = defaults->button(row);
            const bool included = choice->isEnabled() && list.choices.contains(order[row]);
            table->item(row, 0)->setCheckState(included ? Qt::Checked : Qt::Unchecked);
            if (included && order[row] == list.defaultSlot)
                choice->setChecked(true);
        }
        sync();
    };
    QObject::connect(defaults, &QButtonGroup::idClicked, &dialog, [table](int row) {
        table->item(row, 0)->setCheckState(Qt::Checked);
    });
    QObject::connect(table, &QTableWidget::itemChanged, &dialog, sync);
    QObject::connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked,
                     &dialog, [&] { showList(initialList(display)); });
    showList(saved);
    dialog.resize(590, std::min(640, 150 + int(order.size()) * table->verticalHeader()->defaultSectionSize()));
    if (dialog.exec() != QDialog::Accepted || defaults->checkedId() < 0)
        return false;
    QStringList keys;
    keys << table->item(defaults->checkedId(), 0)->data(Qt::UserRole).toString();
    for (int row = 0; row < order.size(); ++row) {
        auto *item = table->item(row, 0);
        if (item->checkState() == Qt::Checked && row != defaults->checkedId())
            keys << item->data(Qt::UserRole).toString();
    }
    QSettings settings;
    settings.setValue(settingsKey(display), keys);
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        QMessageBox::warning(parent, QObject::tr("Preferred Presets"),
                             QObject::tr("Could not save the preset list to application preferences."));
        return false;
    }
    return true;
}
}
