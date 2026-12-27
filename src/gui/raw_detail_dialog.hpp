// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/raw.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QSpinBox>

namespace rawdev::gui {
inline bool editRawDetail(RawDetail &settings, QWidget *parent, DualDemosaic *dual = nullptr) {
    QDialog dialog(parent);
    dialog.setObjectName("rawDetailDialog");
    dialog.setWindowTitle("Demosaicing detail");
    auto *form = new QFormLayout(&dialog);
    const auto note = [&](const QString &text) {
        auto *label = new QLabel(text);
        label->setWordWrap(true);
        form->addRow(label);
    };
    const auto number = [&](const char *id, const QString &label, int limit, int value) {
        auto *spin = new QSpinBox;
        spin->setObjectName(id);
        spin->setRange(0, limit);
        spin->setValue(value);
        form->addRow(label, spin);
        return spin;
    };
    note("These refinements apply wherever DCB or LMMSE is selected, including RAW refinement regions.");
    auto *dcb = number("dcbIterations", "DCB correction passes", 5, settings.dcb_iterations);
    auto *enhance = new QCheckBox("Use DCB enhanced color interpolation");
    enhance->setChecked(settings.dcb_enhance);
    form->addRow(enhance);
    auto *lmmse = number("lmmseIterations", "LMMSE refinement level", 6, settings.lmmse_iterations);
    note(
        "LMMSE level 0 operates in linear light. Levels 1–4 enable its gamma step and progressively "
        "more median filtering. Levels 5–6 add refinement passes. Compare colored edges as well as texture.");
    QCheckBox *enableDual{};
    QComboBox *smooth{};
    QDoubleSpinBox *threshold{};
    if (dual) {
        enableDual = new QCheckBox("Blend two demosaicers before RAW patches");
        enableDual->setObjectName("dualEnabled");
        enableDual->setChecked(dual->enabled);
        form->addRow(enableDual);
        smooth = new QComboBox;
        smooth->setObjectName("dualSmoothAlgorithm");
        for (const auto &algorithm : demosaicers())
            smooth->addItem(algorithm.label, algorithm.id);
        smooth->setCurrentIndex(smooth->findData(QString::fromStdString(dual->smooth_algorithm)));
        smooth->setToolTip("Choose a different algorithm from the global algorithm to use a blend.");
        form->addRow("Low-detail areas", smooth);
        threshold = new QDoubleSpinBox;
        threshold->setObjectName("dualThreshold");
        threshold->setDecimals(3);
        threshold->setRange(.001, .25);
        threshold->setSingleStep(.002);
        threshold->setValue(dual->threshold);
        threshold->setToolTip("Higher thresholds extend the low-detail algorithm into stronger texture.");
        form->addRow("Detail threshold", threshold);
        smooth->setEnabled(dual->enabled);
        threshold->setEnabled(dual->enabled);
        QObject::connect(enableDual, &QCheckBox::toggled, smooth, &QWidget::setEnabled);
        QObject::connect(enableDual, &QCheckBox::toggled, threshold, &QWidget::setEnabled);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(480, dialog.sizeHint().height());
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (dual)
        *dual = {enableDual->isChecked(), smooth->currentData().toString().toStdString(),
                 float(threshold->value())};
    settings.dcb_iterations = dcb->value();
    settings.lmmse_iterations = lmmse->value();
    settings.dcb_enhance = enhance->isChecked();
    return true;
}
}
