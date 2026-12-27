// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "arw_handler.hpp"
#include <QDir>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>

namespace rawdev::gui {
void offerArwDefault(QWidget *window, bool firstLaunch) {
    @autoreleasepool {
        NSBundle *bundle = NSBundle.mainBundle;
        const auto path = QString::fromNSString(bundle.bundleURL.URLByResolvingSymlinksInPath.path);
        if (!canSetArwDefault(QString::fromNSString(bundle.bundleIdentifier), path, QDir::homePath())) {
            if (!firstLaunch)
                QMessageBox::information(window, "Sony ARW", "Open Raw Processing from Applications to set it as the default.");
            return;
        }
        QSettings settings;
        const auto key = QStringLiteral("mac/askedForSonyArwDefault");
        if (firstLaunch && settings.value(key, false).toBool())
            return;
        UTType *type = [UTType typeWithFilenameExtension:@"arw"];
        if (![type.identifier isEqualToString:@"com.sony.arw-raw-image"]) {
            if (!firstLaunch)
                QMessageBox::warning(window, "Sony ARW", "macOS could not identify the Sony ARW file type.");
            return;
        }
        NSWorkspace *workspace = NSWorkspace.sharedWorkspace;
        NSURL *current = [workspace URLForApplicationToOpenContentType:type];
        if ([current.URLByResolvingSymlinksInPath isEqual:bundle.bundleURL.URLByResolvingSymlinksInPath]) {
            settings.setValue(key, true);
            if (!firstLaunch)
                QMessageBox::information(window, "Sony ARW", "Raw Processing is already the default for Sony ARW files.");
            return;
        }
        QMessageBox box(QMessageBox::Question, "Sony ARW files",
                        "Open Sony .ARW files in Raw Processing by default?", QMessageBox::NoButton, window);
        box.setTextFormat(Qt::PlainText);
        const auto name = QString::fromNSString(current.lastPathComponent.stringByDeletingPathExtension);
        box.setInformativeText((name.isEmpty() ? QString() : QString("Finder currently uses %1. ").arg(name)) +
            "Other RAW formats keep their current apps. You can choose this later from the File menu.");
        auto *accept = box.addButton("Make Default", QMessageBox::AcceptRole);
        auto *keep = box.addButton("Keep Current", QMessageBox::RejectRole);
        box.setDefaultButton(keep);
        box.exec();
        settings.setValue(key, true);
        if (box.clickedButton() != accept)
            return;
        QPointer<QWidget> parent(window);
        [workspace setDefaultApplicationAtURL:bundle.bundleURL toOpenContentType:type completionHandler:^(NSError *error) {
            if (!error)
                return;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (parent)
                    QMessageBox::information(parent, "Sony ARW default unchanged",
                        QString::fromNSString(error.localizedDescription) +
                        "\n\nTo try again, choose File → Make Default for Sony ARW…");
            });
        }];
    }
}
}
