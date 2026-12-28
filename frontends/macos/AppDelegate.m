/*
 * AppDelegate: builds the menu bar and main window, owns the session
 * lifecycle, and hosts the FujiNet configuration (WKWebView) and console log
 * windows. Mirrors the GTK/Qt/Win32 frontends over the same apple2session
 * API, with the native debugger window in debugger/DebuggerWindow.m.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import "AppDelegate.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>

#import "DisplayView.h"
#import "SettingsWindow.h"
#import "controllers/ControllersWindow.h"
#import "help/HelpWindow.h"
#import "debugger/DebuggerWindow.h"

#include <stdlib.h>
#include <string.h>

/* The version shown by orderFrontStandardAboutPanel: comes from the bundle's
 * CFBundleShortVersionString, which Info.plist.in fills in from
 * PROJECT_VERSION -- so nothing here repeats it. */

static NSArray<UTType *> *typesForExtensions(NSArray<NSString *> *exts)
{
    NSMutableArray<UTType *> *types = [NSMutableArray array];
    for (NSString *ext in exts) {
        UTType *t = [UTType typeWithFilenameExtension:ext];
        if (t)
            [types addObject:t];
    }
    return types;
}

#define TOAST_SECONDS 2.5

@interface AppDelegate () <NSWindowDelegate, NSMenuDelegate, WKUIDelegate>
@end

@implementation AppDelegate {
    apple2session *_session;
    NSWindow *_window;
    DisplayView *_display;
    id<NSObject> _activity;          /* no App Nap, no timer coalescing while we run */
    NSWindow *_configWindow;
    NSWindow *_logWindow;
    NSTextView *_logView;
    NSTimer *_logTimer;
    Apple2SettingsWindow *_settings;
    NSMenu *_machineMenu, *_mediaMenu, *_disksMenu;
    NSMenuItem *_disksItem;          /* the IIgs's own drives */
    Apple2ControllersWindow *_controllers;
    NSTextField *_toast;             /* over the picture, fades */
    unsigned _toastGeneration;       /* the pad generation already toasted */
    NSUInteger _toastSerial;
    NSTimer *_sysactTimer;           /* console actions a gamepad or key posted, pad toasts */
    id _keyMonitor;                  /* F9 in the machine window */
}

- (instancetype)initWithSession:(apple2session *)session
{
    self = [super init];
    if (self)
        _session = session;
    return self;
}

/* ---- session helpers ----------------------------------------------------- */

- (void)restartSession
{
    [_display setCaptured:NO];
    apple2session_stop(_session);
    apple2session_start_opts opts;
    apple2session_default_opts(_session, &opts);
    if (apple2session_start(_session, &opts) != 0)
        NSLog(@"session restart: %s", apple2session_last_error(_session));
}

- (void)applyDisplaySettings
{
    [_display setAspectMode:apple2session_get_int(_session, "aspect_mode", 0)];
    [_display setSmooth:apple2session_get_int(_session, "smooth_scaling", 0)];
    [_display setMonitor:apple2session_get_int(_session, "iigs_monitor", 1) != 0];
}

/* ---- actions ------------------------------------------------------------- */

- (void)runCombo:(NSMenuItem *)sender
{
    const apple2session_combo *combo =
        apple2session_combo_run(_session, (apple2session_combo_id)sender.tag);
    if (combo) [self showToast:@(combo->name)];
}

/* The running machine's key combinations, and Power Cycle. */
- (void)fillMachineMenu
{
    const apple2session_combo *combo;
    [_machineMenu removeAllItems];
    for (int i = 0; (combo = apple2session_combo_at(_session, i)); i++) {
        NSMenuItem *item = [self item:@(combo->label) action:@selector(runCombo:) key:@""];
        item.tag = combo->id;
        [_machineMenu addItem:item];
    }
    [_machineMenu addItem:[self item:@"Power Cycle" action:@selector(powerCycle:) key:@""]];
}

- (void)powerCycle:(id)sender
{
    (void)sender;
    [self runSysaction:APPLE2SESSION_SYSACT_POWER];
}

- (void)importDiskImage:(id)sender
{
    (void)sender;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Import Disk Image";
    panel.allowedContentTypes = typesForExtensions(
        @[ @"dsk", @"do", @"po", @"2mg", @"nib", @"woz", @"hdv" ]);
    if ([panel runModal] != NSModalResponseOK || !panel.URL)
        return;

    char dest[1024];
    if (apple2session_import_media(_session, panel.URL.path.UTF8String, dest,
                                   sizeof(dest)) != 0) {
        [self alert:@"Import failed"
               info:@(apple2session_last_error(_session))];
        return;
    }
    [self alert:@"Disk image imported"
           info:@"Copied to the FujiNet SD folder. Mount it from "
                @"FujiNet ▸ Configuration."];
}

/* As a menu opens: the machine's combinations, or the IIgs's own drives and what
 * is in them. */
- (void)menuNeedsUpdate:(NSMenu *)menu
{
    if (menu == _machineMenu) [self fillMachineMenu];
    if (menu != _mediaMenu) return;
    _disksItem.hidden = !apple2session_is_iigs(_session);
    [_disksMenu removeAllItems];
    for (int i = 0; i < APPLE2_IIGS_DRIVES; i++) {
        NSString *disk = @(apple2session_iigs_disk(_session, i));
        NSMenuItem *drive = [[NSMenuItem alloc] init];
        drive.title = [NSString stringWithFormat:@"%s: %@", apple2session_iigs_drive_name(i),
                       disk.length ? disk.lastPathComponent : @"empty"];
        drive.submenu = [[NSMenu alloc] initWithTitle:drive.title];
        NSMenuItem *insert = [self item:@"Insert…" action:@selector(insertDisk:) key:@""];
        insert.tag = i;
        [drive.submenu addItem:insert];
        if (disk.length) {
            NSMenuItem *eject = [self item:@"Eject" action:@selector(ejectDisk:) key:@""];
            eject.tag = i;
            [drive.submenu addItem:eject];
        }
        [_disksMenu addItem:drive];
    }
}

- (void)insertDisk:(NSMenuItem *)sender
{
    const int drive = (int)sender.tag;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @(apple2session_iigs_drive_name(drive));
    panel.allowedContentTypes = typesForExtensions(
        @[ @"2mg", @"po", @"dsk", @"do", @"nib", @"woz", @"hdv", @"img" ]);
    if ([panel runModal] != NSModalResponseOK || !panel.URL)
        return;
    if (apple2session_iigs_set_disk(_session, drive, panel.URL.path.UTF8String) != 0)
        [self alert:@"Cannot use that disk" info:@(apple2session_last_error(_session))];
    else if (apple2session_iigs_drive_is_hd(drive))
        [self showToast:@"Power cycle to use the hard disk"];
}

- (void)ejectDisk:(NSMenuItem *)sender
{
    apple2session_iigs_set_disk(_session, (int)sender.tag, "");
}

- (void)importSystemRoms:(id)sender
{
    (void)sender;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.title = @"Import System ROMs";
    panel.allowsMultipleSelection = YES;
    panel.allowedContentTypes = typesForExtensions(@[ @"rom", @"bin" ]);
    if ([panel runModal] != NSModalResponseOK)
        return;

    /* AppleWin looks ROMs up by exact filename, so whatever is picked keeps
     * its name. Only a WITH_APPLE_ROMS=OFF build reads them. */
    int ok = 0;
    for (NSURL *url in panel.URLs) {
        char dest[1024];
        if (apple2session_import_rom(_session, url.path.UTF8String, dest,
                                     sizeof(dest)) == 0)
            ok++;
    }
    if (ok == 0) {
        [self alert:@"Import failed"
               info:@(apple2session_last_error(_session))];
        return;
    }
    [self restartSession];
    [self alert:@"System ROMs imported"
           info:[NSString stringWithFormat:@"Imported %d ROM file%s. "
                                           @"The session has restarted.",
                                           ok, ok == 1 ? "" : "s"]];
}

- (void)alert:(NSString *)message info:(NSString *)info
{
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = message;
    if (info)
        alert.informativeText = info;
    [alert runModal];
}

- (void)showFujiNetConfig:(id)sender
{
    (void)sender;
    if (apple2session_fujinet_external(_session)) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"FujiNet is external";
        alert.informativeText = @"Use the web UI of the FujiNet instance "
                                @"that connects to this app.";
        [alert runModal];
        return;
    }
    if (_configWindow) {
        [_configWindow makeKeyAndOrderFront:nil];
        return;
    }
    NSRect frame = NSMakeRect(0, 0, 1000, 760);
    /* Miniaturizable so Window ▸ Minimize (and the yellow button) apply to
     * the auxiliary windows too, not just the machine window. */
    _configWindow = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskTitled |
                            NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _configWindow.title = @"FujiNet Configuration";
    _configWindow.releasedWhenClosed = NO;
    WKWebView *web = [[WKWebView alloc] initWithFrame:frame];
    web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    web.UIDelegate = self;
    NSString *url = [NSString
        stringWithUTF8String:apple2session_fujinet_webui_url(_session)];
    [web loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:url]]];
    _configWindow.contentView = web;
    [_configWindow center];
    [_configWindow makeKeyAndOrderFront:nil];
}

/* The FujiNet web UI's OneDrive/Google Drive "Authorize" buttons open the
 * provider's consent page via window.open(). WKWebView has no popup window
 * of its own to show it in unless a UIDelegate supplies one, so hand the URL
 * to the system browser instead: Google and Microsoft both reject OAuth
 * flows from an embedded webview's user-agent anyway. */
- (WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)navigationAction
                    windowFeatures:(WKWindowFeatures *)windowFeatures
{
    (void)webView;
    (void)configuration;
    (void)windowFeatures;
    if (navigationAction.request.URL)
        [[NSWorkspace sharedWorkspace] openURL:navigationAction.request.URL];
    return nil;
}

- (void)showFujiNetLog:(id)sender
{
    (void)sender;
    if (apple2session_fujinet_external(_session)) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"FujiNet is external";
        alert.informativeText = @"Its console output is in the process "
                                @"that is running it.";
        [alert runModal];
        return;
    }
    if (_logWindow) {
        [_logWindow makeKeyAndOrderFront:nil];
        return;
    }
    NSRect frame = NSMakeRect(0, 0, 820, 560);
    _logWindow = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskTitled |
                            NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _logWindow.title = @"FujiNet Console Log";
    _logWindow.releasedWhenClosed = NO;

    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 36, frame.size.width, frame.size.height - 36)];
    scroll.hasVerticalScroller = YES;
    scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _logView = [[NSTextView alloc] initWithFrame:frame];
    _logView.editable = NO;
    _logView.font = [NSFont monospacedSystemFontOfSize:11
                                                weight:NSFontWeightRegular];
    scroll.documentView = _logView;
    {
        /* the log over a strip with the Help button */
        NSView *box = [[NSView alloc] initWithFrame:frame];
        NSButton *help = Apple2HelpButton(@"fujilog");
        [help setFrameOrigin:NSMakePoint(10, 6)];
        help.autoresizingMask = NSViewMaxXMargin | NSViewMaxYMargin;
        [box addSubview:scroll];
        [box addSubview:help];
        _logWindow.contentView = box;
    }
    Apple2SetHelpContext(_logWindow, @"fujilog");

    _logTimer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                repeats:YES
                                                  block:^(NSTimer *timer) {
                                                    (void)timer;
                                                    [self refreshLog];
                                                  }];
    [self refreshLog];
    [_logWindow center];
    [_logWindow makeKeyAndOrderFront:nil];
}

- (void)refreshLog
{
    static char buf[128 * 1024];
    int n = apple2session_fujinet_copy_log(_session, buf, sizeof(buf));
    NSString *text = n > 0 ? [NSString stringWithUTF8String:buf]
                           : @"(no FujiNet output yet)";
    NSScrollView *scroll = _logView.enclosingScrollView;
    const NSPoint origin = scroll.contentView.bounds.origin;
    const BOOL atEnd =
        !scroll || (NSMaxY(scroll.contentView.documentVisibleRect) >=
                    NSMaxY(((NSView *)scroll.documentView).frame) - 4.0);
    /* Unchanged: leave the view alone (keeps the scroll position and any
     * selection). Follow the tail only while the reader is at the bottom. */
    if (!text || [text isEqualToString:_logView.string])
        return;
    _logView.string = text;
    if (atEnd) {
        [_logView scrollToEndOfDocument:nil];
    } else {
        [scroll.contentView scrollToPoint:origin];
        [scroll reflectScrolledClipView:scroll.contentView];
    }
}

- (void)showDebugger:(id)sender
{
    (void)sender;
    [DebuggerWindow toggleForSession:_session];
}

/* The mouse is the desktop's again once the picture has lost the keyboard. */
- (void)windowDidResignKey:(NSNotification *)note
{
    if (note.object == _window) [_display setCaptured:NO];
}

/* ---- settings ------------------------------------------------------------ */

- (void)buildSettings
{
    __weak AppDelegate *weakSelf = self;
    _settings = [[Apple2SettingsWindow alloc] initWithSession:_session];
    _settings.onDisplay = ^{ [weakSelf applyDisplaySettings]; };
    _settings.onRestart = ^{ [weakSelf restartSession]; };
    _settings.onController = ^{
        AppDelegate *strong = weakSelf;
        if (strong) [strong->_controllers refresh];
    };
    _settings.onControls = ^(BOOL open) {
        AppDelegate *strong = weakSelf;
        if (!strong) return;
        if (open) {
            [strong->_controllers show];
        } else {
            [strong->_controllers refresh];
            [strong showToast:@"Default controls restored"];
        }
    };
}

- (void)showSettings:(id)sender
{
    (void)sender;
    [_settings show];
}

/* ---- menus --------------------------------------------------------------- */

- (NSMenuItem *)item:(NSString *)title action:(SEL)sel key:(NSString *)key
{
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                 action:sel
                                          keyEquivalent:key];
    item.target = self;
    return item;
}

- (void)buildMenus
{
    NSString *appName = @"FujiNet Go Apple II";
    NSMenu *menubar = [[NSMenu alloc] init];

    /* A menu bar built in code gets nothing for free: the standard items
     * every Mac app is expected to have (Services, Hide/Hide Others/Show
     * All, Minimize/Zoom, the window list) exist only if they are added
     * here -- and Services and the window list stay empty until AppKit is
     * told which menus they belong to (servicesMenu / windowsMenu). */
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    NSMenu *appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:[@"About " stringByAppendingString:appName]
                       action:@selector(orderFrontStandardAboutPanel:)
                keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];

    [appMenu addItem:[self item:@"Settings…"
                         action:@selector(showSettings:)
                            key:@","]];
    [appMenu addItem:[NSMenuItem separatorItem]];

    NSMenu *servicesMenu = [[NSMenu alloc] initWithTitle:@"Services"];
    NSMenuItem *servicesItem = [appMenu addItemWithTitle:@"Services"
                                                  action:NULL
                                           keyEquivalent:@""];
    servicesItem.submenu = servicesMenu;
    NSApp.servicesMenu = servicesMenu;
    [appMenu addItem:[NSMenuItem separatorItem]];

    [appMenu addItemWithTitle:[@"Hide " stringByAppendingString:appName]
                       action:@selector(hide:)
                keyEquivalent:@"h"];
    NSMenuItem *hideOthers =
        [appMenu addItemWithTitle:@"Hide Others"
                           action:@selector(hideOtherApplications:)
                    keyEquivalent:@"h"];
    hideOthers.keyEquivalentModifierMask =
        NSEventModifierFlagOption | NSEventModifierFlagCommand;
    [appMenu addItemWithTitle:@"Show All"
                       action:@selector(unhideAllApplications:)
                keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];

    [appMenu addItemWithTitle:[@"Quit " stringByAppendingString:appName]
                       action:@selector(terminate:)
                keyEquivalent:@"q"];
    appItem.submenu = appMenu;
    [menubar addItem:appItem];

    NSMenuItem *machineItem = [[NSMenuItem alloc] init];
    NSMenu *machine = [[NSMenu alloc] initWithTitle:@"Machine"];
    machine.delegate = self;         /* menuNeedsUpdate: */
    _machineMenu = machine;
    [self fillMachineMenu];
    machineItem.submenu = machine;
    [menubar addItem:machineItem];

    NSMenuItem *mediaItem = [[NSMenuItem alloc] init];
    NSMenu *media = [[NSMenu alloc] initWithTitle:@"Media"];
    [media addItem:[self item:@"Import Disk Image…"
                       action:@selector(importDiskImage:)
                          key:@"i"]];
    [media addItem:[self item:@"Import System ROMs…"
                       action:@selector(importSystemRoms:)
                          key:@""]];
    _disksMenu = [[NSMenu alloc] initWithTitle:@"Apple IIgs Drives"];
    _disksItem = [[NSMenuItem alloc] initWithTitle:@"Apple IIgs Drives" action:NULL keyEquivalent:@""];
    _disksItem.submenu = _disksMenu;
    [media addItem:_disksItem];
    media.delegate = self;           /* menuNeedsUpdate: */
    _mediaMenu = media;
    mediaItem.submenu = media;
    [menubar addItem:mediaItem];

    NSMenuItem *fujiItem = [[NSMenuItem alloc] init];
    NSMenu *fuji = [[NSMenu alloc] initWithTitle:@"FujiNet"];
    [fuji addItem:[self item:@"Configuration…"
                      action:@selector(showFujiNetConfig:)
                         key:@""]];
    [fuji addItem:[self item:@"Console Log…"
                      action:@selector(showFujiNetLog:)
                         key:@""]];
    fujiItem.submenu = fuji;
    [menubar addItem:fujiItem];

    NSMenuItem *viewItem = [[NSMenuItem alloc] init];
    NSMenu *view = [[NSMenu alloc] initWithTitle:@"View"];
    NSMenuItem *fs = [view addItemWithTitle:@"Toggle Full Screen"
                                     action:@selector(toggleFullScreen:)
                              keyEquivalent:@"f"];
    fs.keyEquivalentModifierMask =
        NSEventModifierFlagControl | NSEventModifierFlagCommand;
    [view addItem:[self item:@"Controllers" action:@selector(toggleControllers:) key:@"k"]];
    NSMenuItem *dbg = [self item:@"Debugger"
                          action:@selector(showDebugger:)
                             key:[NSString stringWithFormat:@"%C",
                                                            (unichar)
                                                                NSF12FunctionKey]];
    dbg.keyEquivalentModifierMask = 0;
    [view addItem:dbg];
    viewItem.submenu = view;
    [menubar addItem:viewItem];

    /* Window menu. AppKit appends the list of open windows (the machine
     * window, the debugger, the FujiNet console log) to whichever menu is
     * handed to windowsMenu, and manages their check marks -- that list is
     * what "show or hide windows" means to a Mac user. */
    NSMenuItem *windowItem = [[NSMenuItem alloc] init];
    NSMenu *windowMenu = [[NSMenu alloc] initWithTitle:@"Window"];
    /* Close lives here rather than in a File menu: there is no File menu,
     * and the debugger / config / log windows need a keyboard close. */
    [windowMenu addItemWithTitle:@"Close"
                          action:@selector(performClose:)
                   keyEquivalent:@"w"];
    [windowMenu addItemWithTitle:@"Minimize"
                          action:@selector(performMiniaturize:)
                   keyEquivalent:@"m"];
    [windowMenu addItemWithTitle:@"Zoom"
                          action:@selector(performZoom:)
                   keyEquivalent:@""];
    [windowMenu addItem:[NSMenuItem separatorItem]];
    [windowMenu addItemWithTitle:@"Bring All to Front"
                          action:@selector(arrangeInFront:)
                   keyEquivalent:@""];
    windowItem.submenu = windowMenu;
    [menubar addItem:windowItem];
    NSApp.windowsMenu = windowMenu;

    NSMenuItem *helpItem = [[NSMenuItem alloc] init];
    NSMenu *help = [[NSMenu alloc] initWithTitle:@"Help"];
    /* openHelp:, not showHelp: (AppKit's: "Help isn't available") */
    [help addItem:[self item:@"FujiNet Go Apple II Help" action:@selector(openHelp:) key:@"?"]];
    helpItem.submenu = help;
    [menubar addItem:helpItem];

    NSApp.mainMenu = menubar;
    NSApp.helpMenu = help;
    /* the Help menu's search field finds the Help's sections too */
    [NSApp registerUserInterfaceItemSearchHandler:[Apple2HelpWindow shared]];
}

/* For the window in front: Settings, the debugger's tab ... */
- (void)openHelp:(id)sender
{
    (void)sender;
    [[Apple2HelpWindow shared] showFor:[NSApp keyWindow]];
}

/* ---- lifecycle ----------------------------------------------------------- */

- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;

    /* An emulator is latency-critical work: App Nap must not throttle the
     * machine thread or coalesce its timers when the window is behind
     * another, and Game Mode (Info.plist) asks the system to favour it. */
    _activity = [[NSProcessInfo processInfo]
        beginActivityWithOptions:(NSActivityUserInitiated | NSActivityLatencyCritical)
                          reason:@"Emulating an Apple II"];
    [self buildMenus];
    [self buildSettings];

    NSRect frame = NSMakeRect(0, 0, 1120, 900);
    _window = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskTitled |
                            NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _window.title = @"FujiNet Go Apple II";
    _window.contentMinSize = NSMakeSize(APPLE2SESSION_FB_MAX_WIDTH / 2,
                                        APPLE2SESSION_FB_MAX_HEIGHT / 2);

    _display = [[DisplayView alloc] initWithSession:_session];
    _display.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _display.frame = ((NSView *)_window.contentView).bounds;
    [_window.contentView addSubview:_display];
    _window.delegate = self;         /* windowDidResignKey: */
    /* layer-backed, so the display's layer and the toast over it composite in
     * the order they were added */
    ((NSView *)_window.contentView).wantsLayer = YES;
    [self buildToast:_window.contentView];
    [self applyDisplaySettings];

    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [_window makeFirstResponder:_display];
    [_display start];

    __weak AppDelegate *weakSelf = self;
    _display.onCaptureChanged = ^(BOOL on) {
        if (on) [weakSelf showToast:@"Mouse captured: Control+End or the middle button lets it go"];
    };
    _controllers = [[Apple2ControllersWindow alloc]
        initWithSession:_session
                appKeys:^BOOL(uint32_t keysym) { return [weakSelf handleAppKey:keysym]; }];
    _controllers.sysactionHandler = ^(int sysact) { [weakSelf runSysaction:sysact]; };
    /* No toast for the pads already attached at launch. */
    _toastGeneration = apple2session_gamepad_generation(_session);

    /* Console actions a gamepad button or a bound key posted (those threads
     * cannot touch AppKit) and pads coming and going: well inside 50 ms. */
    _sysactTimer = [NSTimer scheduledTimerWithTimeInterval:0.05
        repeats:YES block:^(NSTimer *tmr) { (void)tmr; [weakSelf sysactTick]; }];
    _sysactTimer.tolerance = 0.01;

    /* F9 in the machine window opens the Controllers panel (the panel handles
     * its own F9; the debugger keeps F9 for breakpoints). */
    _keyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
        handler:^NSEvent *(NSEvent *evt) {
            AppDelegate *strong = weakSelf;
            if (strong && evt.window == strong->_window && !evt.isARepeat &&
                !(evt.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl |
                                       NSEventModifierFlagOption | NSEventModifierFlagShift)) &&
                apple2session_keysym_from_macos_keycode(evt.keyCode) == APPLE2SESSION_KEYSYM_F9) {
                [strong->_controllers toggle];
                return nil;
            }
            return evt;
        }];

    /* Developer affordances shared with the other frontends. */
    if (getenv("APPLE2_OPEN_DEBUGGER"))
        [DebuggerWindow showForSession:_session];
    if (getenv("APPLE2_OPEN_CONTROLLERS"))
        [_controllers toggle];
    if (getenv("APPLE2_OPEN_PREFS"))         /* =Input: on that pane */
        [_settings showPane:@(getenv("APPLE2_OPEN_PREFS"))];
}

/* ---- Controllers window -------------------------------------------------------- */

- (void)toggleControllers:(id)sender
{
    (void)sender;
    [_controllers toggle];
}

/* The toast: a label over the top of the picture that fades. */
- (void)buildToast:(NSView *)content
{
    _toast = [NSTextField labelWithString:@""];
    _toast.font = [NSFont boldSystemFontOfSize:13];
    _toast.textColor = NSColor.whiteColor;
    _toast.drawsBackground = YES;
    _toast.backgroundColor = [NSColor colorWithWhite:0.0 alpha:0.7];
    _toast.alignment = NSTextAlignmentCenter;
    _toast.alphaValue = 0.0;
    [_toast setFrame:NSMakeRect(0, content.bounds.size.height - 34, content.bounds.size.width, 26)];
    [_toast setAutoresizingMask:NSViewWidthSizable | NSViewMinYMargin];
    [content addSubview:_toast];
}

- (void)showToast:(NSString *)text
{
    if (!text) return;
    _toast.stringValue = text;
    _toast.alphaValue = 1.0;
    const NSUInteger serial = ++_toastSerial;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(TOAST_SECONDS * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        /* a newer message restarts the clock */
        if (serial != self->_toastSerial) return;
        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
            ctx.duration = 0.5;
            self->_toast.animator.alphaValue = 0.0;
        } completionHandler:nil];
    });
}

/* A console action (APPLE2SESSION_SYSACT_*) run on the UI thread, from the
 * panel, a menu, a bound key or a gamepad button. */
- (void)runSysaction:(int)sysact
{
    switch (sysact) {
    case APPLE2SESSION_SYSACT_RESET:
        apple2session_sysaction_fire(_session, APPLE2SESSION_SYSACT_RESET);
        [self showToast:@"Reset"];
        break;
    case APPLE2SESSION_SYSACT_POWER:
        apple2session_sysaction_fire(_session, APPLE2SESSION_SYSACT_POWER);
        [self showToast:@"Power cycle"];
        break;
    case APPLE2SESSION_SYSACT_DEBUG_STOP:
        apple2session_sysaction_fire(_session, APPLE2SESSION_SYSACT_DEBUG_STOP);
        [DebuggerWindow showForSession:_session];
        break;
    default:
        break;
    }
}

/* What the 50 ms timer does: the console actions a gamepad button or a bound
 * key posted, and a toast when a gamepad came or went. */
- (void)sysactTick
{
    const unsigned pending = apple2session_sysaction_take(_session);
    for (int act = 0; act < APPLE2SESSION_SYSACT_COUNT; act++)
        if (pending & (1u << act)) [self runSysaction:act];
    const unsigned gen = apple2session_gamepad_generation(_session);
    if (gen != _toastGeneration) {
        _toastGeneration = gen;
        char msg[160];
        if (apple2session_gamepad_last_event(_session, msg, (int)sizeof msg) > 0)
            [self showToast:@(msg)];
    }
}

/* F9 and F12 are the app's and not bindable; called with a key typed in the
 * Controllers panel. YES when taken. */
- (BOOL)handleAppKey:(uint32_t)keysym
{
    if (keysym == APPLE2SESSION_KEYSYM_F9) {
        [_controllers toggle];
        return YES;
    }
    if (keysym == APPLE2SESSION_KEYSYM_F12) {
        [DebuggerWindow toggleForSession:_session];
        return YES;
    }
    return NO;
}

- (void)applicationWillTerminate:(NSNotification *)note
{
    (void)note;
    [_logTimer invalidate];
    [_sysactTimer invalidate];
    if (_keyMonitor) {
        [NSEvent removeMonitor:_keyMonitor];
        _keyMonitor = nil;
    }
    [_display stop];
    if (_activity) {
        [[NSProcessInfo processInfo] endActivity:_activity];
        _activity = nil;
    }
    apple2session_stop(_session);
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender
{
    (void)sender;
    return YES;
}

@end
