// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "sdr_white.hpp"
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <windows.h>
#include <vector>

namespace rawdev::gui {
namespace {
QString monitorSource(QWidget *owner) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    const auto monitor = MonitorFromWindow(reinterpret_cast<HWND>(owner->winId()), MONITOR_DEFAULTTONULL);
    if (!monitor || !GetMonitorInfoW(monitor, &info))
        return {};
    return QString::fromWCharArray(info.szDevice);
}
QList<SdrScreen> activeHdrScreens() {
    QList<SdrScreen> result;
#if defined(NTDDI_WIN11_GA) && NTDDI_VERSION >= NTDDI_WIN11_GA
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 n{}, m{};
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &n, &m) != ERROR_SUCCESS)
            return {};
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(n);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(m);
        const auto rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &n, paths.data(), &m, modes.data(), nullptr);
        if (rc == ERROR_INSUFFICIENT_BUFFER)
            continue;
        if (rc != ERROR_SUCCESS)
            return {};
        paths.resize(n);
        for (const auto &path : paths) {
            const auto &s = path.sourceInfo;
            const auto &t = path.targetInfo;
            // Reject mirrored routes even when the other display is SDR.
            if (std::count_if(paths.begin(), paths.end(), [&](const auto &p) {
                    return p.sourceInfo.id == s.id && p.sourceInfo.adapterId.LowPart == s.adapterId.LowPart &&
                           p.sourceInfo.adapterId.HighPart == s.adapterId.HighPart;
                }) != 1)
                continue;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
            src.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(src), s.adapterId, s.id};
            DISPLAYCONFIG_TARGET_DEVICE_NAME dst{};
            dst.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(dst), t.adapterId, t.id};
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color{};
            color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(color), t.adapterId, t.id};
            DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
            white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white), t.adapterId, t.id};
            if (DisplayConfigGetDeviceInfo(&src.header) || DisplayConfigGetDeviceInfo(&dst.header) ||
                !dst.monitorDevicePath[0] || !src.viewGdiDeviceName[0] ||
                DisplayConfigGetDeviceInfo(&color.header) || color.activeColorMode != DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR ||
                DisplayConfigGetDeviceInfo(&white.header) || white.SDRWhiteLevel < 1000 || white.SDRWhiteLevel > 6000)
                continue;
            const auto name = QString::fromWCharArray(src.viewGdiDeviceName);
            const auto label = QString::fromWCharArray(dst.monitorFriendlyDeviceName);
            result.push_back({QString::fromWCharArray(dst.monitorDevicePath), label.isEmpty() ? name : label, name,
                              t.adapterId.LowPart, unsigned(t.adapterId.HighPart), t.id, white.SDRWhiteLevel});
        }
        break;
    }
#endif
    return result;
}
bool writeLevel(const SdrScreen &target, unsigned value) {
    // Windows exposes only the getter publicly. This optional packet is
    // isolated here. Never fall back to registry writes or monitor backlight.
    struct Packet {
        DISPLAYCONFIG_DEVICE_INFO_HEADER header;
        UINT32 raw;
        BYTE finalValue;
    };
    static_assert(sizeof(Packet) == 28);
    Packet p{};
    p.header = {static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(0xffffffeeu), sizeof(p),
                {target.low, LONG(target.high)}, target.target};
    p.raw = value;
    p.finalValue = 1;
    return DisplayConfigSetDeviceInfo(&p.header) == ERROR_SUCCESS;
}
QString level(unsigned raw) {
    return QString("%1 nits").arg(raw * .08, 0, 'f', raw % 25 == 0 ? 0 : 2);
}
}

SdrSession::SdrSession() : SdrSession(activeHdrScreens, writeLevel) {}

std::optional<SdrScreen> SdrSession::screen(const QString &source) const {
    std::optional<SdrScreen> found;
    for (const auto &s : read_()) {
        if (s.source != source)
            continue;
        if (found || s.identity.isEmpty())
            return {};
        found = s;
    }
    return found;
}

QString SdrSession::apply(SdrScreen seen, unsigned value) {
    if (value < 1000 || value > 6000 || screen(seen.source) != seen)
        return "The display or its setting changed. Check the current level and try again.";
    const auto same = [&](const SdrChange &c) { return c.last.identity == seen.identity; };
    auto it = std::find_if(changes_.begin(), changes_.end(), same);
    if (it != changes_.end() && it->last != seen) {
        changes_.erase(it);
        it = changes_.end();
    }
    const auto original = it == changes_.end() ? seen.raw : it->original;
    if (value == seen.raw)
        return {};
    if (!write_(seen, value))
        return "Windows rejected this change. You can use Windows HDR settings instead.";
    auto readback = screen(seen.source);
    auto expected = seen;
    if (readback)
        expected.raw = readback->raw;
    if (readback != expected || expected.raw == seen.raw ||
        (expected.raw != value && expected.raw != ((value+25)/50)*50))
        return "Windows did not confirm the requested level. Check Windows HDR settings.";
    changes_.removeIf(same);
    if (expected.raw != original)
        changes_.append({expected, original});
    return {};
}

QList<SdrChange> SdrSession::pending() {
    const auto now = read_();
    // A manual change relinquishes ownership. Missing or ambiguous targets
    // are never written. Keep their record in case the same display returns.
    changes_.removeIf([&](const SdrChange &c) {
        return std::any_of(now.begin(), now.end(), [&](const auto &s) {
            return s.identity == c.last.identity && s.raw != c.last.raw;
        });
    });
    QList<SdrChange> result;
    for (const auto &c : changes_)
        if (now.contains(c.last))
            result.append(c);
    return result;
}

QString SdrSession::restore(const QList<SdrChange> &confirmed) {
    QStringList issues;
    for (const auto &c : confirmed) {
        if (std::none_of(changes_.begin(), changes_.end(), [&](const auto &entry) {
                return entry.last == c.last && entry.original == c.original;
            }))
            continue;
        auto error = apply(c.last, c.original);
        if (error.isEmpty()) {
            auto expected = c.last;
            expected.raw = c.original;
            if (screen(expected.source) != expected)
                error = "The original level could not be restored exactly.";
        }
        if (!error.isEmpty())
            issues << c.last.name + " — " + error;
    }
    return issues.join('\n');
}

void SdrSession::showSettings(QWidget *owner) {
    QDialog dialog(owner);
    dialog.setWindowTitle("Windows SDR content brightness");
    dialog.setMinimumWidth(400);
    auto *layout = new QVBoxLayout(&dialog);
    auto *current = new QLabel;
    layout->addWidget(current);
    auto *info = new QLabel("This changes SDR brightness for all apps on this HDR display. "
                            "Photo white and export settings stay unchanged.");
    info->setWordWrap(true);
    layout->addWidget(info);
    auto *slider = new QSlider(Qt::Horizontal);
    slider->setObjectName("systemSdrSlider");
    slider->setRange(0,100);
    auto *caption = new QLabel;
    layout->addWidget(caption);
    layout->addWidget(slider);
    auto *row = new QHBoxLayout;
    layout->addLayout(row);
    auto *message = new QLabel;
    message->setWordWrap(true);
    layout->addWidget(message);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close);
    auto *applyButton = buttons->button(QDialogButtonBox::Apply);
    applyButton->setObjectName("applySystemSdr");
    auto *settings = buttons->addButton("Windows HDR settings…", QDialogButtonBox::ActionRole);
    QObject::connect(settings, &QPushButton::clicked, [] { QDesktopServices::openUrl(QUrl("ms-settings:display-advancedcolor")); });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    std::optional<SdrScreen> selected;
    unsigned requested{};
    const auto choose = [&](unsigned raw) {
        requested = raw;
        const QSignalBlocker block(slider);
        slider->setValue(qRound((int(raw)-1000)/50.));
        caption->setText(QString("Target  %1    ·    Windows slider %2").arg(level(raw))
                             .arg((int(raw)-1000)/50.,0,'f',raw%50 ? 2 : 0));
        applyButton->setEnabled(selected && raw != selected->raw);
    };
    for (unsigned raw : {1250u,1750u,2538u}) {
        auto *button = new QPushButton(raw == 2538 ? "≈ 203 nits" : level(raw));
        row->addWidget(button);
        QObject::connect(button, &QPushButton::clicked, &dialog, [&,raw] { choose(raw); });
    }
    QObject::connect(slider, &QSlider::valueChanged, &dialog, [&](int v) { choose(1000 + v*50); });
    const auto refresh = [&] {
        selected = screen(monitorSource(owner));
        current->setText(selected ? selected->name + "    ·    Current  " + level(selected->raw)
                                  : "No single supported HDR display detected.");
        slider->setEnabled(bool(selected));
        for (int i=0;i<row->count();++i)
            row->itemAt(i)->widget()->setEnabled(bool(selected));
        choose(selected ? selected->raw : 1000);
        caption->setVisible(bool(selected));
    };
    QObject::connect(applyButton, &QPushButton::clicked, &dialog, [&] {
        if (!selected)
            return;
        const auto error = monitorSource(owner) == selected->source ? apply(*selected, requested)
                                                                   : QString("The editor moved to a different screen.");
        refresh();
        message->setText(!error.isEmpty() ? error : pending().isEmpty() ? "Original brightness restored."
                          : "Applied. You can restore the original brightness when you quit.");
    });
    for (auto *button : dialog.findChildren<QPushButton *>())
        button->setAutoDefault(false);
    refresh();
    dialog.exec();
}

bool SdrSession::confirmExit(QWidget *owner) {
    if (changes_.isEmpty())
        return true;
    const auto list = pending();
    if (list.isEmpty())
        return true;
    QStringList lines;
    for (const auto &c : list)
        lines << QString("%1    %2 → %3").arg(c.last.name, level(c.last.raw), level(c.original));
    QMessageBox box(QMessageBox::Question, "Windows SDR content brightness",
                    "Restore the starting brightness before quitting?", QMessageBox::NoButton, owner);
    box.setInformativeText(lines.join('\n'));
    auto *reset = box.addButton("Restore", QMessageBox::AcceptRole);
    auto *keep = box.addButton("Keep current", QMessageBox::ActionRole);
    auto *cancel = box.addButton("Cancel quit", QMessageBox::RejectRole);
    box.setDefaultButton(reset);
    box.setEscapeButton(cancel);
    box.exec();
    if (box.clickedButton() == keep)
        return true;
    if (box.clickedButton() != reset)
        return false;
    const auto error = restore(list);
    if (error.isEmpty())
        return true;
    QMessageBox::warning(owner, "Check Windows HDR settings", error);
    return false;
}
}
