#import <AppKit/AppKit.h>
#include <QMainWindow>
#include <QToolBar>
#include <cmath>

// AppKit owns the native controls, so a QWidget grab alone cannot test this row.
QString checkMacHeader(QMainWindow &window, QToolBar &toolbar, QWidget &firstTool) {
    auto *view = (__bridge NSView *)reinterpret_cast<void *>(window.winId());
    auto *native = view.window;
    if (!native || native.titleVisibility != NSWindowTitleHidden ||
        !(native.styleMask & NSWindowStyleMaskFullSizeContentView) || !native.titlebarAppearsTransparent)
        return "The native title is still in a separate row";
    NSView *root = view;
    while (root.superview)
        root = root.superview;
    auto box = [&](QWidget &w) {
        const auto p = w.mapTo(&window, QPoint());
        return NSMakeRect(p.x(), view.isFlipped ? p.y() : NSHeight(view.bounds) - p.y() - w.height(),
                          w.width(), w.height());
    };
    const NSRect tool = box(firstTool), row = box(toolbar);
    for (auto kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        auto *button = [native standardWindowButton:kind];
        if (!button || button.hiddenOrHasHiddenAncestor)
            return "A native window button is hidden";
        const auto b = [button convertRect:button.bounds toView:view];
        if (NSMaxX(b) > NSMinX(tool) || NSMidY(b) < NSMinY(row) || NSMidY(b) > NSMaxY(row))
            return QString("Native button (%1,%2), toolbar (%3,%4) and first tool (%5,%6) do not share a "
                           "clear row")
                .arg(NSMaxX(b))
                .arg(NSMidY(b))
                .arg(NSMinY(row))
                .arg(NSMaxY(row))
                .arg(NSMinX(tool))
                .arg(NSMidY(tool));
        const auto center = [button convertPoint:NSMakePoint(NSMidX(button.bounds), NSMidY(button.bounds))
                                          toView:root.superview];
        auto *hit = [root hitTest:center];
        if (hit != button && ![hit isDescendantOf:button])
            return QString("Native button intercepted by %1")
                .arg(QString::fromNSString(NSStringFromClass(hit.class)));
    }
    const auto toolCenter = [view convertPoint:NSMakePoint(NSMidX(tool), NSMidY(tool)) toView:root.superview];
    auto *hit = [root hitTest:toolCenter];
    if (hit != view && ![hit isDescendantOf:view])
        return QString("Photo tool intercepted by %1")
            .arg(QString::fromNSString(NSStringFromClass(hit.class)));
    if (const auto path = qEnvironmentVariable("RAWDEV_TEST_HEADER_PNG");
        !path.isEmpty() && window.width() == 1300) {
        NSRect area = root.bounds;
        area.size.height = std::min<CGFloat>(76, NSHeight(root.bounds));
        if (!root.isFlipped)
            area.origin.y = NSMaxY(root.bounds) - NSHeight(area);
        auto *bitmap = [root bitmapImageRepForCachingDisplayInRect:area];
        [root cacheDisplayInRect:area toBitmapImageRep:bitmap];
        NSData *png = [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (![png writeToFile:path.toNSString() atomically:YES])
            return "Could not capture test header";
    }
    if (!(native.styleMask & NSWindowStyleMaskResizable) || !native.isMovable)
        return "Standard window move/resize disabled";
    return {};
}

void clickMacHeaderTool(QWidget &tool) {
    auto *widget = tool.window();
    auto *view = (__bridge NSView *)reinterpret_cast<void *>(widget->winId());
    const QPoint p = tool.mapTo(widget, tool.rect().center());
    const auto at =
        [view convertPoint:NSMakePoint(p.x(), view.isFlipped ? p.y() : NSHeight(view.bounds) - p.y())
                    toView:nil];
    auto *window = view.window;
    for (auto type : {NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp}) {
        auto *event = [NSEvent mouseEventWithType:type
                                         location:at
                                    modifierFlags:0
                                        timestamp:NSProcessInfo.processInfo.systemUptime
                                     windowNumber:window.windowNumber
                                          context:nil
                                      eventNumber:0
                                       clickCount:1
                                         pressure:1];
        [window sendEvent:event];
    }
}


bool macDialogHeaderMatches(QWidget &dialog) {
    auto *view = (__bridge NSView *)reinterpret_cast<void *>(dialog.winId());
    NSWindow *window = view.window;
    const QColor color = dialog.palette().color(QPalette::Window);
    const NSColor *actual = [window.backgroundColor colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    NSString *appearance = [window.effectiveAppearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua, NSAppearanceNameDarkAqua]];
    return window && window.titlebarAppearsTransparent && actual &&
           [appearance isEqualToString:color.lightnessF() < .5 ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua] &&
           std::abs(actual.redComponent - color.redF()) < .01 &&
           std::abs(actual.greenComponent - color.greenF()) < .01 &&
           std::abs(actual.blueComponent - color.blueF()) < .01;
}

bool macProjectPickerFilter() {
    @autoreleasepool {
        id<NSOpenSavePanelDelegate> d = [[NSClassFromString(@"RawProcessingProjectFilter") alloc] init];
        if (!d || ![d respondsToSelector:@selector(panel:shouldEnableURL:)])
            return false;
        const auto selectable = [d](NSString *name) {
            NSURL *url = [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:name]
                                    isDirectory:NO];
            return bool([d panel:nil shouldEnableURL:url]);
        };
        return selectable(@"sky.rawproc") && selectable(@"sky.RAWPROC.JSON") &&
               !selectable(@"config.json") && !selectable(@"image.rawproc.backup.json") &&
               [d panel:nil shouldEnableURL:[NSURL fileURLWithPath:NSTemporaryDirectory() isDirectory:YES]];
    }
}
