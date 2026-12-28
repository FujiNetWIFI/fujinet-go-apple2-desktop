/*
 * settings_test: every pane of the Settings window, for an Apple II and an Apple
 * IIgs, is laid out cleanly -- nothing cut off, overlapping, ambiguous or off
 * the common edge -- the window follows the model and the pane with its top
 * edge still, and the controls still work once the window was closed and
 * opened again.
 *
 *   settings_test [folder]     also saves each pane as a PNG, light and dark
 *
 * Exits 77 (skipped) with no window server.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import <Cocoa/Cocoa.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#import "SettingsWindow.h"

#include "../../core/tests/test_tmpdir.h"

static int g_failures, g_checks;

static void check(BOOL ok, NSString *what)
{
    g_checks++;
    if (ok) return;
    g_failures++;
    fprintf(stderr, "FAIL %s\n", what.UTF8String);
}

/* What a person sees or clicks, not the views inside it. */
static void collect(NSView *view, NSMutableArray<NSView *> *out)
{
    if (view.hiddenOrHasHiddenAncestor) return;
    if ([view isKindOfClass:[NSControl class]]) {
        [out addObject:view];
        return;
    }
    for (NSView *sub in view.subviews) collect(sub, out);
}

static void checkAmbiguous(NSView *view, NSString *where)
{
    if (view.hiddenOrHasHiddenAncestor) return;
    check(!view.hasAmbiguousLayout,
          [NSString stringWithFormat:@"%@: ambiguous layout: %@", where, view]);
    if ([view isKindOfClass:[NSControl class]]) return;
    for (NSView *sub in view.subviews) checkAmbiguous(sub, where);
}

static NSString *nameOf(NSView *view)
{
    if ([view isKindOfClass:[NSPopUpButton class]])
        return [NSString stringWithFormat:@"pop-up \"%@\"", ((NSPopUpButton *)view).titleOfSelectedItem];
    if ([view isKindOfClass:[NSButton class]])
        return [NSString stringWithFormat:@"button \"%@\"", ((NSButton *)view).title];
    return [NSString stringWithFormat:@"text \"%@\"", ((NSControl *)view).stringValue];
}

static NSRect placeOf(NSView *view, NSView *pane)
{
    return [pane convertRect:[view alignmentRectForFrame:view.frame] fromView:view.superview];
}

static void checkLayout(Apple2SettingsWindow *settings, NSString *where)
{
    NSView *pane = settings.pane;
    NSView *content = settings.window.contentView;
    [settings.window layoutIfNeeded];
    checkAmbiguous(pane, where);
    check(fabs(NSWidth(pane.frame) - NSWidth(content.bounds)) < 1.0 &&
          fabs(NSHeight(pane.frame) - NSHeight(content.bounds)) < 1.0,
          [NSString stringWithFormat:@"%@: the pane is %@, the window's inside %@", where,
              NSStringFromSize(pane.frame.size), NSStringFromSize(content.bounds.size)]);

    NSMutableArray<NSView *> *views = [NSMutableArray array];
    collect(pane, views);
    check(views.count > 3, [where stringByAppendingString:@": the pane is empty"]);
    CGFloat edge = -1.0, width = -1.0;
    for (NSUInteger i = 0; i < views.count; i++) {
        NSView *view = views[i];
        const NSRect at = placeOf(view, pane);
        NSString *name = [NSString stringWithFormat:@"%@: %@ %@", where, nameOf(view),
                             NSStringFromRect(at)];
        check(NSContainsRect(NSInsetRect(pane.bounds, 8.0, 8.0), at),
              [name stringByAppendingString:@" is outside the pane or against its edge"]);

        /* room for its text */
        NSTextField *text = [view isKindOfClass:[NSTextField class]] ? (NSTextField *)view : nil;
        if (text && !text.editable) {
            const NSSize need = [text.cell cellSizeForBounds:NSMakeRect(0, 0, NSWidth(at) + 0.5, 10000)];
            check(need.width <= NSWidth(at) + 1.0 && need.height <= NSHeight(at) + 1.0,
                  [NSString stringWithFormat:@"%@ needs %@", name, NSStringFromSize(need)]);
        } else if (!text) {
            const NSSize need = view.intrinsicContentSize;
            check(need.width <= NSWidth(at) + 1.0 && need.height <= NSHeight(at) + 1.0,
                  [NSString stringWithFormat:@"%@ needs %@", name, NSStringFromSize(need)]);
        }

        if ([view isKindOfClass:[NSPopUpButton class]] || (text && text.editable)) {
            if (edge < 0) { edge = NSMinX(at); width = NSWidth(at); }
            check(fabs(NSMinX(at) - edge) < 1.0 && fabs(NSWidth(at) - width) < 1.0,
                  [name stringByAppendingString:@" is off the common edge or width"]);
        }
        for (NSUInteger j = i + 1; j < views.count; j++) {
            const NSRect both = NSIntersectionRect(at, placeOf(views[j], pane));
            check(NSWidth(both) < 1.0 || NSHeight(both) < 1.0,
                  [NSString stringWithFormat:@"%@ overlaps %@", name, nameOf(views[j])]);
        }
    }
}

static void savePicture(NSWindow *window, NSString *path, BOOL dark)
{
    NSAppearance *look = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua
                                                            : NSAppearanceNameAqua];
    window.appearance = look;
    [window displayIfNeeded];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    NSView *view = window.contentView.superview;      /* with the title bar and toolbar */
    const NSRect all = view.bounds;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:(NSInteger)(NSWidth(all) * 2)
                      pixelsHigh:(NSInteger)(NSHeight(all) * 2)
                   bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                  colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    rep.size = all.size;
    [view cacheDisplayInRect:all toBitmapImageRep:rep];
    /* the window's own background, where the views leave it to the window */
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [look performAsCurrentDrawingAppearance:^{
        [NSColor.windowBackgroundColor set];
        NSRectFillUsingOperation(NSMakeRect(0, 0, NSWidth(all), NSHeight(all)),
                                 NSCompositingOperationDestinationOver);
    }];
    [NSGraphicsContext restoreGraphicsState];
    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    check(png && [png writeToFile:path atomically:YES],
          [@"could not write " stringByAppendingString:path]);
}

/* The first pop-up offering title, chosen as a click would. */
static BOOL choose(NSView *pane, NSString *title)
{
    NSMutableArray<NSView *> *views = [NSMutableArray array];
    collect(pane, views);
    for (NSView *view in views) {
        if (![view isKindOfClass:[NSPopUpButton class]]) continue;
        NSPopUpButton *popup = (NSPopUpButton *)view;
        if ([popup indexOfItemWithTitle:title] < 0) continue;
        [popup selectItemWithTitle:title];
        return [popup sendAction:popup.action to:popup.target];
    }
    return NO;
}

static BOOL shows(NSView *pane, NSString *label)
{
    NSMutableArray<NSView *> *views = [NSMutableArray array];
    collect(pane, views);
    for (NSView *view in views)
        if ([view isKindOfClass:[NSTextField class]] &&
            [((NSTextField *)view).stringValue isEqual:label]) return YES;
    return NO;
}

int main(int argc, const char *argv[])
{
    @autoreleasepool {
        NSDictionary *login = CFBridgingRelease(CGSessionCopyCurrentDictionary());
        if (!login) {
            fprintf(stderr, "SKIP: no window server\n");
            return 77;
        }
        NSString *folder = argc > 1 ? @(argv[1]) : nil;
        if (folder)
            [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES
                                                     attributes:nil error:NULL];
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;

        char config[1024], data[1024];
        test_tmpl(config, sizeof config, "a2settings-config");
        test_tmpl(data, sizeof data, "a2settings-data");
        if (!mkdtemp(config) || !mkdtemp(data)) return 1;
        apple2session_paths paths;
        memset(&paths, 0, sizeof paths);
        paths.config_dir = config;
        paths.data_dir = data;
        apple2session *session = apple2session_new(&paths);
        if (!session) return 1;

        NSString *apple2 = nil, *iigs = nil;
        const char *name;
        for (int i = 0; (name = apple2session_machine_name(i)); i++) {
            if (apple2session_machine_is_iigs(name)) iigs = @(name);
            else if (!apple2) apple2 = @(name);
        }
        check(apple2 && iigs, @"the models are listed");

        __block int restarts = 0, displays = 0, controllers = 0;
        Apple2SettingsWindow *settings = [[Apple2SettingsWindow alloc] initWithSession:session];
        settings.onRestart = ^{ restarts++; };
        settings.onDisplay = ^{ displays++; };
        settings.onController = ^{ controllers++; };

        for (NSString *model in @[ apple2, iigs ]) {
            const BOOL gs = model == iigs;
            [settings showPane:@"Machine"];
            const CGFloat top = NSMaxY(settings.window.frame);
            const CGFloat tall = NSHeight(settings.window.frame);
            if (gs) {
                check(choose(settings.pane, model), @"the model can be chosen");
                check(fabs(NSMaxY(settings.window.frame) - top) < 1.0,
                      @"the top edge stays still when the model changes");
                check(fabs(NSHeight(settings.window.frame) - tall) > 1.0,
                      @"the window follows the model's rows");
            }
            check(shows(settings.pane, @"Slot 3") == !gs, @"the slots are the Apple II's");
            check(shows(settings.pane, @"Expansion memory") == gs, @"the memory is the IIgs's");
            for (NSString *pane in [Apple2SettingsWindow paneNames]) {
                [settings showPane:pane];
                NSString *where = [NSString stringWithFormat:@"%@-%@", pane.lowercaseString,
                                      gs ? @"iigs" : @"apple2"];
                check(fabs(NSMaxY(settings.window.frame) - top) < 1.0,
                      [where stringByAppendingString:@": the top edge moved"]);
                checkLayout(settings, where);
                if (!folder || (gs && ![pane isEqual:@"Machine"])) continue;
                for (int dark = 0; dark < 2; dark++)
                    savePicture(settings.window,
                        [folder stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%@.png",
                            where, dark ? @"dark" : @"light"]], dark);
                settings.window.appearance = nil;
            }
        }

        /* closing applies the model once; opened again, the controls work */
        check(restarts == 0, @"nothing restarts while the window is open");
        [settings.window close];
        check(restarts == 1, @"closing restarts the machine once");
        [settings show];
        check(shows(settings.pane, @"Controller"), @"it opens on the pane it last showed");
        check(choose(settings.pane, @"Paddles") && controllers == 1 &&
              apple2session_controller_mode(session) == APPLE2_MODE_PADDLES,
              @"the Input pane works after the window was closed");
        [settings showPane:@"Display"];
        check(choose(settings.pane, @"Square pixels") && displays == 1 &&
              apple2session_get_int(session, "aspect_mode", 0) == 1, @"the aspect ratio applies at once");
        [settings.window close];
        check(restarts == 1, @"closing with nothing to apply restarts nothing");

        settings = nil;
        apple2session_free(session);
        [NSFileManager.defaultManager removeItemAtPath:@(config) error:NULL];
        [NSFileManager.defaultManager removeItemAtPath:@(data) error:NULL];
        printf("%d checks, %d failures\n", g_checks, g_failures);
    }
    return g_failures ? 1 : 0;
}
