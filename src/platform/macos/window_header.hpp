// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
class QDialog;
class QMainWindow;
class QToolBar;

namespace rawdev::gui {
void install_mac_dialog_header(QDialog &dialog);
void install_mac_window_header(QMainWindow &window, QToolBar &photo, QToolBar &display);
}
