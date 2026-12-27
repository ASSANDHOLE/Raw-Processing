// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "reference_presets.hpp"
#include <QDeadlineTimer>
#include <QMessageBox>
#include <QPushButton>
#include <QThread>

namespace rawdev::gui {
namespace {
const ReferencePreset *findUnique(const DisplayInfo &display, const QByteArray &uid) {
    if (uid.isEmpty())
        return nullptr;
    const ReferencePreset *match = nullptr;
    for (const auto &p : display.reference_presets)
        if (p.uid == uid) {
            if (match)
                return nullptr;
            match = &p;
        }
    return match;
}
bool stillActive(const DisplayInfo &display, const QByteArray &uid) {
    return display.preset_switching && display.activePreset() && findUnique(display, uid) == display.activePreset();
}
}

QString PresetSession::apply(const DisplayInfo &display, const ReferencePreset &target) {
    const auto uuid = display.display_uuid;
    const auto live = read_(uuid);
    if (uuid.isEmpty() || live.display_uuid != uuid || live.display_id != display.display_id ||
        !display.activePreset() || !stillActive(live, display.activePreset()->uid))
        return QObject::tr("The screen or active preset changed. Check the current display and try again.");
    const auto *choice = findUnique(live, target.uid);
    if (!choice)
        return QObject::tr("This preset is no longer available. Choose another preset.");
    const auto &before = *live.activePreset();
    if (before.uid == choice->uid)
        return {};
    const auto previous = changes_.constFind(uuid);
    const bool continuing = previous != changes_.cend() && previous->applied.uid == before.uid;
    const auto original = continuing ? previous->original : before;
    const auto brightness = continuing ? previous->brightness :
                            before.adjustable_white ? brightness_(live) : std::nullopt;
    if (!select_(live, *choice))
        return QObject::tr("macOS declined the change. Try selecting the preset in System Settings.");

    // A successful setter call alone does not guarantee the switch took effect.
    QDeadlineTimer deadline(2000);
    DisplayInfo after;
    for (;;) {
        after = read_(uuid);
        if (after.display_id == live.display_id && after.display_uuid == uuid && stillActive(after, choice->uid))
            break;
        if (deadline.hasExpired())
            return QObject::tr("Could not verify the change. Check the active preset in macOS Displays.");
        QThread::msleep(50);
    }
    if (original.uid == choice->uid) {
        changes_.remove(uuid);
        if (brightness && !restore_(after, *brightness))
            return QObject::tr("The preset is back, but brightness could not be verified. "
                               "The previous slider setting was %1%.").arg(*brightness * 100, 0, 'f', 1);
    } else {
        changes_.insert(uuid, {display.name, uuid, original, *choice, brightness});
    }
    return {};
}

QList<PresetChange> PresetSession::pending() const {
    QList<PresetChange> list;
    for (auto change : changes_) {
        const auto live = read_(change.uuid);
        // Never take over a display someone has changed elsewhere.
        if (live.display_uuid != change.uuid || !stillActive(live, change.applied.uid))
            continue;
        if (const auto *original = findUnique(live, change.original.uid))
            change.original = *original;
        change.applied = *live.activePreset();
        list.push_back(change);
    }
    return list;
}

bool PresetSession::confirmQuit(QWidget *parent) {
    const auto list = pending();
    if (list.isEmpty())
        return true;
    QStringList details;
    for (const auto &change : list) {
        auto text = QObject::tr("%1\n%2 → %3").arg(change.screen, change.applied.name, change.original.name);
        if (change.brightness)
            text += QObject::tr("\nRestore brightness to %1%").arg(*change.brightness * 100, 0, 'f', 1);
        else if (change.original.adjustable_white)
            text += QObject::tr("\nPrevious brightness unavailable");
        details << text;
    }
    QMessageBox prompt(QMessageBox::Question, QObject::tr("Display Settings"),
                       list.size() == 1 ? QObject::tr("Restore the previous display preset before quitting?")
                                        : QObject::tr("Restore the previous display presets before quitting?"),
                       QMessageBox::NoButton, parent);
    prompt.setObjectName("macRestorePresets");
    prompt.setOption(QMessageBox::Option::DontUseNativeDialog);
    prompt.setTextFormat(Qt::PlainText);
    prompt.setInformativeText(details.join("\n\n"));
    auto *restore = prompt.addButton(QObject::tr("Restore"), QMessageBox::AcceptRole);
    auto *keep = prompt.addButton(QObject::tr("Keep current"), QMessageBox::ActionRole);
    auto *cancel = prompt.addButton(QObject::tr("Cancel quit"), QMessageBox::RejectRole);
    restore->setObjectName("restorePreset");
    keep->setObjectName("keepPreset");
    cancel->setObjectName("cancelQuit");
    prompt.setDefaultButton(restore);
    prompt.setEscapeButton(cancel);
    prompt.exec();
    if (prompt.clickedButton() == keep)
        return true;
    if (prompt.clickedButton() != restore)
        return false;
    QStringList errors;
    for (const auto &change : list) {
        auto live = read_(change.uuid);
        if (live.display_uuid != change.uuid || !stillActive(live, change.applied.uid))
            continue;
        live.name = change.screen;
        const auto error = apply(live, change.original);
        if (!error.isEmpty())
            errors << QObject::tr("%1 — %2").arg(change.screen, error);
    }
    if (errors.isEmpty())
        return true;
    QMessageBox failure(QMessageBox::Warning, QObject::tr("Display Settings"),
                        QObject::tr("Some display settings could not be restored."), QMessageBox::NoButton, parent);
    failure.setTextFormat(Qt::PlainText);
    failure.setInformativeText(errors.join("\n"));
    auto *quit = failure.addButton(QObject::tr("Quit anyway"), QMessageBox::AcceptRole);
    failure.addButton(QObject::tr("Stay open"), QMessageBox::RejectRole);
    failure.exec();
    return failure.clickedButton() == quit;
}
}
