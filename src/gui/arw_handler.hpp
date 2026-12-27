// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QString>
class QWidget;

namespace rawdev::gui {
inline bool canSetArwDefault(const QString &bundleId, const QString &bundlePath, const QString &home) {
    return bundleId == "org.rawprocessing.editor" &&
           (bundlePath == "/Applications/Raw Processing.app" ||
            bundlePath == home + "/Applications/Raw Processing.app");
}
void offerArwDefault(QWidget *window, bool firstLaunch);
}
