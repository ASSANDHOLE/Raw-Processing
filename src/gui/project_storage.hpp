// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <QString>

namespace rawdev::gui {
struct ProjectData {
    nlohmann::json document;
    std::vector<RasterMask> planes;
};
bool isProjectPath(const QString &path);
QString projectSavePath(QString name, bool json);
#ifdef Q_OS_MACOS
QString chooseMacProject(const QString &folder);
#endif
ProjectData readProjectFile(const QString &path);
void writeProjectFile(const QString &path, nlohmann::json document, const Edits &edits);
}
