// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QtGlobal>
class QMainWindow;
namespace rawdev::gui {
class MenuCaption;
MenuCaption *install_menu_caption(QMainWindow &window);
bool handle_menu_caption(MenuCaption *caption, void *message, qintptr *result);
}
