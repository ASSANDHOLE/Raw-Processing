// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#import <AppKit/AppKit.h>
#include "project_storage.hpp"

@interface RawProcessingProjectFilter : NSObject <NSOpenSavePanelDelegate>
@end
@implementation RawProcessingProjectFilter
- (BOOL)panel:(id)sender shouldEnableURL:(NSURL *)url {
    NSNumber *folder = nil;
    if (url.hasDirectoryPath || ([url getResourceValue:&folder forKey:NSURLIsDirectoryKey error:nil] && folder.boolValue))
        return YES;
    return rawdev::gui::isProjectPath(QString::fromNSString(url.lastPathComponent));
}
@end

namespace rawdev::gui {
QString chooseMacProject(const QString &folder) {
    @autoreleasepool {
        NSOpenPanel *panel = NSOpenPanel.openPanel;
        // NSOpenPanel keeps only a weak reference to its delegate.
        __attribute__((objc_precise_lifetime)) RawProcessingProjectFilter *filter =
            [[RawProcessingProjectFilter alloc] init];
        panel.delegate = filter;
        panel.title = @"Open project";
        panel.message = @"Choose a .rawproc or .rawproc.json project.";
        panel.directoryURL = [NSURL fileURLWithPath:folder.toNSString() isDirectory:YES];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        const auto choice = [panel runModal];
        panel.delegate = nil;
        return choice == NSModalResponseOK ? QString::fromNSString(panel.URL.path) : QString{};
    }
}
}
