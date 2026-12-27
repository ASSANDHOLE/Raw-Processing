// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "pixel_editor.hpp"
#include "backend.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>

namespace rawdev::gui {
namespace {
double luma(const Rgb &c) {
    return .2627 * c[0] + .6780 * c[1] + .0593 * c[2];
}
QString number(float v) {
    return QString::number(v, 'g', std::numeric_limits<float>::max_digits10);
}
QString triple(const Rgb &c) {
    return number(c[0]) + ", " + number(c[1]) + ", " + number(c[2]);
}
std::optional<Rgb> clipboardRgb() {
    const auto fields =
        QApplication::clipboard()->text().trimmed().split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts);
    if (fields.size() != 3)
        return {};
    Rgb c{};
    for (int i = 0; i < 3; ++i) {
        bool ok;
        c[i] = fields[i].toFloat(&ok);
        if (!ok || !std::isfinite(c[i]))
            return {};
    }
    return c;
}
QColor swatch(Rgb c) {
    const auto s = rec2020_to_srgb(c);
    const auto encode = [](float x) {
        const auto a = std::clamp(double(x), 0., 1.);
        return a <= .0031308 ? 12.92 * a : 1.055 * std::pow(a, 1 / 2.4) - .055;
    };
    return QColor::fromRgbF(encode(s[0]), encode(s[1]), encode(s[2]));
}
}
PixelEditor::PixelEditor(const PixelNeighborhood &patch, QWidget *parent)
    : QDialog(parent), original_(*patch.values[12]) {
    setObjectName("pixelEditor");
    setWindowTitle(QString("Edit pixel (%1, %2)").arg(patch.target.x()).arg(patch.target.y()));
    setWindowModality(Qt::WindowModal);
    auto *layout = new QVBoxLayout(this);
    auto *hint = new QLabel("Click a neighbor to copy its color. The outlined center previews your edit; "
                            "click it to reset the draft. Swatches show SDR. Final RGB values use linear "
                            "Rec.2020, with reference white at 1.0.");
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *row = new QHBoxLayout;
    layout->addLayout(row);
    auto *neighborhood = new QWidget(this);
    auto *grid = new QGridLayout(neighborhood);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);
    grid->setSizeConstraint(QLayout::SetFixedSize);
    row->addWidget(neighborhood, 0, Qt::AlignTop);
    for (int i = 0; i < 25; ++i) {
        auto *cell = new QPushButton;
        cell->setObjectName(QString("pixelSample%1").arg(i));
        cell->setFixedSize(29, 29);
        if (i == 12)
            center_ = cell;
        cell->setAutoDefault(false);
        grid->addWidget(cell, i / 5, i % 5);
        cell->setEnabled(patch.values[i].has_value());
        if (!patch.values[i])
            continue;
        const auto rgb = *patch.values[i];
        const auto label = QString("(%1, %2)   %3")
                               .arg(patch.target.x() + i % 5 - 2)
                               .arg(patch.target.y() + i / 5 - 2)
                               .arg(triple(rgb));
        cell->setToolTip(label);
        cell->setAccessibleName(label);
        cell->setStyleSheet(
            QString("background:%1; border:%2;")
                .arg(swatch(rgb).name(), i == 12 ? "2px solid #efbe64" : "1px solid #62656c"));
        connect(cell, &QPushButton::clicked, this, [this, rgb, i] {
            if (i == 12)
                setValues(original_);
            else
                useSample(rgb);
        });
    }
    auto *form = new QFormLayout;
    row->addLayout(form);
    for (int c = 0; c < 3; ++c) {
        rgb_[c] = new QLineEdit;
        rgb_[c]->setObjectName(QString("pixelChannel%1").arg(c));
        form->addRow(QStringList{"Red", "Green", "Blue"}[c], rgb_[c]);
        connect(rgb_[c], &QLineEdit::textChanged, this, [this] { refresh(); });
    }
    ev_ = new QDoubleSpinBox;
    ev_->setObjectName("pixelExposure");
    ev_->setRange(-20, 20);
    ev_->setSingleStep(.05);
    ev_->setSuffix(" EV");
    form->addRow("Exposure", ev_);
    sat_ = new QDoubleSpinBox;
    sat_->setObjectName("pixelSaturation");
    sat_->setRange(0, 400);
    sat_->setSuffix(" %");
    form->addRow("Saturation", sat_);
    hue_ = new QDoubleSpinBox;
    hue_->setObjectName("pixelHue");
    hue_->setRange(-180, 180);
    hue_->setSuffix("°");
    form->addRow("Hue", hue_);
    mix_ = new QDoubleSpinBox;
    mix_->setObjectName("pixelMix");
    mix_->setRange(0, 100);
    mix_->setSuffix(" %");
    mix_->setToolTip("Blend the edited RGB with the pixel value at the time you opened this dialog.");
    form->addRow("Apply strength", mix_);
    color_only_ = new QCheckBox("Keep target luminance when sampling or pasting");
    color_only_->setObjectName("pixelColorOnly");
    layout->addWidget(color_only_);
    auto *actions = new QHBoxLayout;
    layout->addLayout(actions);
    copy_ = new QPushButton("Copy RGB");
    auto *pasteButton = new QPushButton("Paste RGB");
    copy_->setObjectName("pixelCopy");
    pasteButton->setObjectName("pixelPaste");
    actions->addWidget(copy_);
    actions->addWidget(pasteButton);
    actions->addStretch();
    actions->addWidget(new QLabel("Original"));
    auto *originalSwatch = new QLabel;
    originalSwatch->setFixedSize(28, 20);
    originalSwatch->setToolTip(triple(original_));
    originalSwatch->setStyleSheet(QString("background:%1").arg(swatch(original_).name()));
    actions->addWidget(originalSwatch);
    message_ = new QLabel;
    message_->setWordWrap(true);
    layout->addWidget(message_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    apply_ = buttons->button(QDialogButtonBox::Ok);
    apply_->setText("Apply pixel");
    apply_->setObjectName("pixelApply");
    if (patch.editIndex >= 0) {
        auto *remove = buttons->addButton("Remove pixel edit", QDialogButtonBox::ResetRole);
        remove->setObjectName("pixelRemove");
        connect(remove, &QPushButton::clicked, this, [this] {
            remove_ = true;
            accept();
        });
    }
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(copy_, &QPushButton::clicked, this, [this] {
        const auto text = triple(value());
        auto *clipboard = QApplication::clipboard();
        clipboard->setText(text);
        message_->setText(clipboard->text() == text ? "Copied linear RGB."
                                                    : "Clipboard unavailable. Try copying again.");
    });
    connect(pasteButton, &QPushButton::clicked, this, &PixelEditor::paste);
    connect(new QShortcut(QKeySequence::Copy, this), &QShortcut::activated, copy_, &QPushButton::click);
    connect(new QShortcut(QKeySequence::Paste, this), &QShortcut::activated, pasteButton,
            &QPushButton::click);
    connect(ev_, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
    connect(sat_, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
    connect(hue_, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
    connect(mix_, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
    setValues(original_);
    for (auto *field : findChildren<QLineEdit *>())
        field->installEventFilter(this);
    apply_->setFocus();
}
std::optional<Rgb> PixelEditor::adjusted() const {
    Rgb rgb;
    for (int c = 0; c < 3; ++c) {
        bool ok;
        rgb[c] = rgb_[c]->text().toFloat(&ok);
        if (!ok || !std::isfinite(rgb[c]))
            return {};
    }
    Grade grade;
    grade.exposure = float(ev_->value());
    grade.saturation = float(sat_->value() / 100);
    grade.hue = float(hue_->value());
    rgb = grade_pixel(rgb, grade);
    for (int i = 0; i < 3; ++i) {
        rgb[i] = std::lerp(original_[i], rgb[i], float(mix_->value() / 100));
        if (!std::isfinite(rgb[i]))
            return {};
    }
    return rgb;
}
Rgb PixelEditor::value() const {
    return adjusted().value();
}
void PixelEditor::refresh() {
    const auto v = adjusted();
    apply_->setEnabled(bool(v));
    copy_->setEnabled(bool(v));
    if (v)
        center_->setStyleSheet(QString("background:%1; border:2px solid #efbe64;").arg(swatch(*v).name()));
    message_->setText(v ? "Result RGB   " + triple(*v) : "Enter three finite RGB values.");
}
void PixelEditor::setValues(Rgb c) {
    for (int i = 0; i < 3; ++i)
        rgb_[i]->setText(number(c[i]));
    ev_->setValue(0);
    sat_->setValue(100);
    hue_->setValue(0);
    mix_->setValue(100);
    refresh();
}
void PixelEditor::useSample(Rgb c) {
    if (color_only_->isChecked()) {
        const double src = luma(c), dst = luma(original_);
        if (src <= 1e-12 || dst <= 0) {
            message_->setText("Color-only paste needs positive luminance. Use full RGB for black pixels.");
            return;
        }
        for (auto &v : c)
            v = float(v * (dst / src));
    }
    setValues(c);
}
void PixelEditor::paste() {
    if (const auto c = clipboardRgb())
        useSample(*c);
    else
        message_->setText("Paste three finite linear RGB numbers, separated by commas or spaces.");
}
bool PixelEditor::eventFilter(QObject *object, QEvent *event) {
    auto *field = qobject_cast<QLineEdit *>(object);
    if (field && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            (field == rgb_[0] || field == rgb_[1] || field == rgb_[2])) {
            key->accept();
            if (event->type() == QEvent::KeyPress)
                field->selectAll();
            return true; // RGB is already live. Keep the pixel editor open.
        }
        const bool copy = key->matches(QKeySequence::Copy) && !field->hasSelectedText();
        const bool pasteRgb = key->matches(QKeySequence::Paste) && clipboardRgb().has_value();
        if (copy || pasteRgb) {
            if (event->type() == QEvent::KeyPress) {
                if (copy)
                    copy_->click();
                else
                    paste();
            }
            key->accept();
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}
}
