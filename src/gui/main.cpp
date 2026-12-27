// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "theme.hpp"
#include "agent_control.hpp"
#include "defaults.hpp"
#include "window.hpp"
#include <QApplication>
#include <QIcon>
#ifdef Q_OS_MACOS
#include <QFileOpenEvent>
#include "arw_handler.hpp"
#include <QTimer>

class MacFileOpenHandler : public QObject {
  public:
    explicit MacFileOpenHandler(rawdev::gui::MainWindow &window) : window_(window) {}
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() != QEvent::FileOpen)
            return false;
        const auto url = static_cast<QFileOpenEvent *>(event)->url();
        if (!url.isLocalFile())
            return false;
        QTimer::singleShot(0, &window_, [this, path = url.toLocalFile()] { window_.openPath(path); });
        return true;
    }
  private:
    rawdev::gui::MainWindow &window_;
};
#endif
#include <QPalette>
#include <QTimer>

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--mcp") {
        QCoreApplication app(argc,argv);
        QCoreApplication::setApplicationVersion(QStringLiteral(RAWDEV_VERSION));
        return rawdev::gui::runAgentStdio();
    }
    if (!qEnvironmentVariableIsSet("OMP_NUM_THREADS"))
        qputenv("OMP_NUM_THREADS", "8");
    rawdev::gui::configure_ui_font_backend();
    QApplication app(argc, argv);
#ifdef RAWDEV_WINDOWS_LAB
    app.setApplicationName("RawProcessing-Lab-Layers");
    app.setApplicationDisplayName(QStringLiteral(RAWDEV_WINDOWS_LAB));
#elif defined(RAWDEV_LAB_NAME)
    app.setApplicationName(QStringLiteral(RAWDEV_LAB_NAME));
    app.setApplicationDisplayName(QStringLiteral(RAWDEV_LAB_NAME));
#else
    app.setApplicationName("RawProcessing-UI"); // Stable preferences and cache identity.
    app.setApplicationDisplayName(QStringLiteral("Raw Processing"));
#endif
    app.setOrganizationName("RawProcessing");
    app.setApplicationVersion(QStringLiteral(RAWDEV_VERSION));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/bayer.ico")));
#ifndef RAWDEV_WINDOWS_LAB
    QSettings legacy(QSettings::UserScope, "RawProcessing", "RawProcessing");
    QSettings current;
    rawdev::gui::migrateLegacyPreferences(legacy, current);
#endif
    rawdev::gui::apply_theme(app);
    rawdev::gui::MainWindow window;
#ifdef Q_OS_MACOS
    MacFileOpenHandler files(window);
    app.installEventFilter(&files);
#endif
    window.show();
#if defined(Q_OS_MACOS) && !defined(RAWDEV_LAB_NAME)
    QTimer::singleShot(0, &window, [&window] { rawdev::gui::offerArwDefault(&window, true); });
#endif
    const auto args = app.arguments();
    if (args.size() > 1)
        QTimer::singleShot(0, &window, [&window, path = args[1]] { window.openPath(path); });
    return app.exec();
}
