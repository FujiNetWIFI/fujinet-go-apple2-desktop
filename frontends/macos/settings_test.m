/*
 * settings_test: every pane of the Settings window, for an Apple II and an Apple
 * IIgs, is laid out cleanly -- nothing cut off, overlapping, ambiguous or off
 * the common edge -- the window follows the model and the pane with its top
 * edge still, and the controls still work once the window was closed and
 * opened again.
 *
 *   settings_test [folder]     also saves each pane as a PNG, light and dark
 *
 * With nobody logged in at the screen (the CI machine), a window may not be
 * possible: then the panes are laid out and drawn by themselves, and what needs
 * the window is not checked. It says which it did. Exits 77 (skipped) if AppKit
 * cannot do even that.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import <Cocoa/Cocoa.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

/* content is what the pane has to fill. */
static void checkLayout(NSView *pane, NSView *content, NSString *where)
{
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
        const NSRect place = placeOf(view, pane);
        NSString *name = [NSString stringWithFormat:@"%@: %@ %@", where, nameOf(view),
                             NSStringFromRect(place)];
        check(NSContainsRect(NSInsetRect(pane.bounds, 8.0, 8.0), place),
              [name stringByAppendingString:@" is outside the pane or against its edge"]);

        /* room for its text */
        NSTextField *text = [view isKindOfClass:[NSTextField class]] ? (NSTextField *)view : nil;
        if (text && !text.editable) {
            const NSSize need = [text.cell cellSizeForBounds:NSMakeRect(0, 0, NSWidth(place) + 0.5, 10000)];
            check(need.width <= NSWidth(place) + 1.0 && need.height <= NSHeight(place) + 1.0,
                  [NSString stringWithFormat:@"%@ needs %@", name, NSStringFromSize(need)]);
        } else if (!text) {
            const NSSize need = view.intrinsicContentSize;
            check(need.width <= NSWidth(place) + 1.0 && need.height <= NSHeight(place) + 1.0,
                  [NSString stringWithFormat:@"%@ needs %@", name, NSStringFromSize(need)]);
        }

        if ([view isKindOfClass:[NSPopUpButton class]] || (text && text.editable)) {
            if (edge < 0) { edge = NSMinX(place); width = NSWidth(place); }
            check(fabs(NSMinX(place) - edge) < 1.0 && fabs(NSWidth(place) - width) < 1.0,
                  [name stringByAppendingString:@" is off the common edge or width"]);
        }
        for (NSUInteger j = i + 1; j < views.count; j++) {
            const NSRect both = NSIntersectionRect(place, placeOf(views[j], pane));
            check(NSWidth(both) < 1.0 || NSHeight(both) < 1.0,
                  [NSString stringWithFormat:@"%@ overlaps %@", name, nameOf(views[j])]);
        }
    }
}

/* host is the window or, without one, the view. */
static void savePicture(NSView *view, id<NSAppearanceCustomization> host, NSString *path, BOOL dark)
{
    NSAppearance *look = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua
                                                            : NSAppearanceNameAqua];
    host.appearance = look;
    [view layoutSubtreeIfNeeded];
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    const NSRect all = view.bounds;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:(NSInteger)(NSWidth(all) * 2)
                      pixelsHigh:(NSInteger)(NSHeight(all) * 2)
                   bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                  colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    rep.size = all.size;
    /* the window's own background first: the toolbar's highlight blends with it */
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [look performAsCurrentDrawingAppearance:^{
        [NSColor.windowBackgroundColor set];
        NSRectFill(NSMakeRect(0, 0, NSWidth(all), NSHeight(all)));
    }];
    [NSGraphicsContext restoreGraphicsState];
    [view cacheDisplayInRect:all toBitmapImageRep:rep];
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

static void savePictures(NSView *view, id<NSAppearanceCustomization> host, NSString *folder,
                         NSString *where)
{
    for (int dark = 0; dark < 2; dark++)
        savePicture(view, host, [folder stringByAppendingPathComponent:
            [NSString stringWithFormat:@"%@-%@.png", where, dark ? @"dark" : @"light"]], dark);
    host.appearance = nil;
}

static NSString *whereIs(NSString *pane, BOOL isIIgs)
{
    return [NSString stringWithFormat:@"%@-%@", pane.lowercaseString, isIIgs ? @"iigs" : @"apple2"];
}

static void checkModelRows(NSView *machine, BOOL isIIgs)
{
    check(shows(machine, @"Slot 3") == !isIIgs, @"the slots are the Apple II's");
    check(shows(machine, @"Expansion memory") == isIIgs, @"the memory is the IIgs's");
}

static void testWindow(apple2session *session, NSString *apple2, NSString *iigs, NSString *folder)
{
    __block int restarts = 0, displays = 0, controllers = 0;
    Apple2SettingsWindow *settings = [[Apple2SettingsWindow alloc] initWithSession:session];
    settings.onRestart = ^{ restarts++; };
    settings.onDisplay = ^{ displays++; };
    settings.onController = ^{ controllers++; };

    for (NSString *model in @[ apple2, iigs ]) {
        const BOOL isIIgs = model == iigs;
        [settings showPane:@"Machine"];
        check(settings.window.visible, @"the window is on the screen");
        const NSRect opened = settings.window.frame;
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
        check(NSEqualRects(opened, settings.window.frame),
              [NSString stringWithFormat:@"the window moved once it was open: %@, then %@ (screen %@)",
                  NSStringFromRect(opened), NSStringFromRect(settings.window.frame),
                  NSStringFromRect(settings.window.screen.visibleFrame)]);
        if (NSIsEmptyRect(settings.window.screen.frame)) {
            /* the CI machine: AppKit moves the window below a menu bar that is
             * not there, but only the second time it comes to the front */
            if (!isIIgs) printf("no screen: the window's place is taken once it settles\n");
            [settings showPane:@"Machine"];
        }
        const CGFloat top = NSMaxY(settings.window.frame);
        const CGFloat tall = NSHeight(settings.window.frame);
        if (isIIgs) {
            check(choose(settings.pane, model), @"the model can be chosen");
            check(fabs(NSMaxY(settings.window.frame) - top) < 1.0,
                  @"the top edge stays still when the model changes");
            check(fabs(NSHeight(settings.window.frame) - tall) > 1.0,
                  @"the window follows the model's rows");
        }
        checkModelRows(settings.pane, isIIgs);
        for (NSString *pane in [Apple2SettingsWindow paneNames]) {
            [settings showPane:pane];
            check(fabs(NSMaxY(settings.window.frame) - top) < 1.0,
                  [NSString stringWithFormat:@"%@: the top edge moved from %.1f: %@", whereIs(pane, isIIgs),
                      top, NSStringFromRect(settings.window.frame)]);
            [settings.window layoutIfNeeded];
            checkLayout(settings.pane, settings.window.contentView, whereIs(pane, isIIgs));
            if (folder && (!isIIgs || [pane isEqual:@"Machine"]))     /* with the toolbar */
                savePictures(settings.window.contentView.superview, settings.window, folder,
                             whereIs(pane, isIIgs));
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
}

static void testViews(apple2session *session, NSString *apple2, NSString *iigs, NSString *folder)
{
    Apple2SettingsWindow *settings = [[Apple2SettingsWindow alloc] initWithSession:session];
    for (NSString *model in @[ apple2, iigs ]) {
        const BOOL isIIgs = model == iigs;
        NSView *machine = [settings paneWithoutWindow:@"Machine"];
        const CGFloat tall = machine.fittingSize.height;
        if (isIIgs) {
            check(choose(machine, model), @"the model can be chosen");
            check(fabs(machine.fittingSize.height - tall) > 1.0, @"the pane follows the model's rows");
        }
        checkModelRows(machine, isIIgs);
        for (NSString *name in [Apple2SettingsWindow paneNames]) {
            NSView *pane = [settings paneWithoutWindow:name];
            const NSSize size = pane.fittingSize;
            NSView *host = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
            [host addSubview:pane];
            [NSLayoutConstraint activateConstraints:@[
                [pane.topAnchor constraintEqualToAnchor:host.topAnchor],
                [pane.leadingAnchor constraintEqualToAnchor:host.leadingAnchor],
            ]];
            [host layoutSubtreeIfNeeded];
            checkLayout(pane, host, whereIs(name, isIIgs));
            if (folder && (!isIIgs || [name isEqual:@"Machine"]))
                savePictures(host, host, folder, whereIs(name, isIIgs));
            [pane removeFromSuperview];
        }
    }
}

static int runTest(BOOL window, NSString *folder)
{
    alarm(45);                       /* a window server that never answers */
    if (folder)
        [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES
                                                 attributes:nil error:NULL];
    [NSApplication sharedApplication];
    if (window) NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;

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
    if (apple2 && iigs) {
        if (window) testWindow(session, apple2, iigs, folder);
        else testViews(session, apple2, iigs, folder);
    }
    apple2session_free(session);
    [NSFileManager.defaultManager removeItemAtPath:@(config) error:NULL];
    [NSFileManager.defaultManager removeItemAtPath:@(data) error:NULL];
    printf("%s: %d checks, %d failures\n", window ? "in a window" : "panes only, no window",
           g_checks, g_failures);
    fflush(stdout);
    return g_failures ? 1 : 0;
}

/* AppKit may end the process when it has no window server: run in another.
 * The exit code, or -1 if a signal ended it. */
static int runChild(const char *self, const char *how, NSString *folder)
{
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@(self)];
    task.arguments = folder ? @[ @(how), folder ] : @[ @(how) ];
    if (![task launchAndReturnError:NULL]) return -1;
    [task waitUntilExit];
    return task.terminationReason == NSTaskTerminationReasonExit ? task.terminationStatus : -1;
}

int main(int argc, const char *argv[])
{
    @autoreleasepool {
        const BOOL window = argc > 1 && strcmp(argv[1], "--window") == 0;
        if (window || (argc > 1 && strcmp(argv[1], "--views") == 0))
            return runTest(window, argc > 2 ? @(argv[2]) : nil);

        NSString *folder = argc > 1 ? @(argv[1]) : nil;
        NSDictionary *login = CFBridgingRelease(CGSessionCopyCurrentDictionary());
        const int whole = runChild(argv[0], "--window", folder);
        if (whole != -1) return whole;
        if (login) return 1;
        fprintf(stderr, "no login session, and no window: the panes by themselves\n");
        const int views = runChild(argv[0], "--views", folder);
        if (views == -1) {
            fprintf(stderr, "SKIP: AppKit does not run here\n");
            return 77;
        }
        return views;
    }
}
