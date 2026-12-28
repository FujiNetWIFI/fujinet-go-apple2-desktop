/*
 * Apple2SettingsWindow -- see SettingsWindow.h.
 *
 * Rows write straight through to the shared settings store, the way the GNOME
 * preferences window does -- same keys, same defaults, same option order as
 * the GTK, Qt and Win32 frontends, so a machine configured in one shows up the
 * same in the others. What needs the session restarted is collected while the
 * window is open and applied in one restart when it closes.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import "SettingsWindow.h"

#import "InputSettings.h"
#import "SettingsForm.h"
#import "help/HelpWindow.h"

#include <string.h>

/* The core's own options, by LABEL and not index: the pop-ups come from
 * apple2session_machine_name() and friends, so a card added upstream shows up
 * here with no edit. A pop-up's tag is its index here. */
typedef struct {
    const char *label;
    const char *key;
    const char *(*name_at)(int);
    const char *def;
} option_row;

static const option_row kOptionRows[] = {
    {"Model",   "machine",    apple2session_machine_name,    NULL},
    {"Video",   "video_mode", apple2session_video_mode_name, NULL},
    {"Slot 3",  "slot3",      apple2session_slot3_name,      "Empty"},
    {"Slot 4",  "slot4",      apple2session_slot4_name,      "Mockingboard"},
    {"Slot 5",  "slot5",      apple2session_slot5_name,      "Empty"},
    {"Slot 6",  "slot6",      apple2session_slot6_name,      "Disk II"},
    {"Slot 7",  "slot7",      apple2session_slot7_name,      "FujiNet"},
};
#define MODEL_ROW 0
#define VIDEO_ROW 1
#define FIRST_SLOT_ROW 2
#define OPTION_ROW_COUNT ((int)(sizeof(kOptionRows) / sizeof(kOptionRows[0])))

@interface Apple2SettingsWindow () <NSWindowDelegate, NSToolbarDelegate>
@end

@implementation Apple2SettingsWindow {
    apple2session *_session;
    NSWindow *_window;
    NSDictionary<NSString *, NSView *> *_panes;
    NSString *_shown;                    /* the pane's name */
    NSMutableArray<NSGridRow *> *_apple2Rows;  /* what a IIgs has no use for */
    NSMutableArray<NSGridRow *> *_iigsRows;    /* ... and what only it has */
    NSTextField *_externalField;
    Apple2InputPane *_inputPane;
    BOOL _restart;                       /* wanted when the window closes */
}

@synthesize window = _window;

+ (NSArray<NSString *> *)paneNames
{
    return @[ @"Machine", @"FujiNet", @"Display", @"Input" ];
}

- (instancetype)initWithSession:(apple2session *)session
{
    self = [super init];
    if (!self) return nil;
    _session = session;
    _shown = @"Machine";
    return self;
}

- (void)dealloc
{
    [_inputPane stop];
}

- (NSView *)pane
{
    return _panes[_shown];
}

/* ---- Machine ------------------------------------------------------------- */

- (NSPopUpButton *)popUpForOptionRow:(int)rowIndex
{
    const option_row *row = &kOptionRows[rowIndex];
    const char *current = apple2session_get_str(_session, row->key,
                                                row->def ? row->def : row->name_at(0));
    NSMutableArray<NSString *> *titles = [NSMutableArray array];
    NSInteger selected = 0;
    const char *name;
    for (int i = 0; (name = row->name_at(i)); i++) {
        [titles addObject:@(name)];
        if (current && strcmp(name, current) == 0)
            selected = i;
    }
    NSPopUpButton *popup = Apple2SettingsPopUp(titles, selected, self, @selector(optionChanged:));
    popup.tag = rowIndex;
    return popup;
}

- (void)optionChanged:(NSPopUpButton *)sender
{
    const option_row *row = &kOptionRows[sender.tag];
    const char *name = row->name_at((int)sender.indexOfSelectedItem);
    if (!name || strcmp(name, apple2session_get_str(_session, row->key, "")) == 0)
        return;
    apple2session_set_str(_session, row->key, name);
    _restart = YES;
    if (sender.tag == MODEL_ROW) {
        [self showMachineRows];
        [self fitWindow];
    }
}

- (BOOL)isIIgs
{
    return apple2session_machine_is_iigs(apple2session_get_str(_session, "machine", "")) != 0;
}

/* The IIgs has no AppleWin video modes or slot cards, and the others have none
 * of its options. */
- (void)showMachineRows
{
    const BOOL iigs = [self isIIgs];
    for (NSGridRow *row in _apple2Rows) row.hidden = iigs;
    for (NSGridRow *row in _iigsRows) row.hidden = !iigs;
    [self updateHelpContext];
}

- (void)setMachineInt:(const char *)key fallback:(int)def value:(int)value
{
    if (apple2session_get_int(_session, key, def) == value) return;
    apple2session_set_int(_session, key, value);
    _restart = YES;
}

- (void)iigsSpeedChanged:(NSPopUpButton *)sender
{
    apple2session_iigs_set_speed(_session, (int)sender.indexOfSelectedItem);
}

- (void)iigsMemoryChanged:(NSPopUpButton *)sender
{
    [self setMachineInt:"iigs_memory" fallback:8
                  value:apple2session_iigs_memory_size((int)sender.indexOfSelectedItem)];
}

- (void)iigsRomChanged:(NSPopUpButton *)sender
{
    [self setMachineInt:"iigs_rom" fallback:1 value:sender.indexOfSelectedItem == 1 ? 3 : 1];
}

- (void)iigsBootChanged:(NSPopUpButton *)sender
{
    [self setMachineInt:"iigs_hd_first" fallback:0 value:(int)sender.indexOfSelectedItem];
}

- (void)iigsMonitorChanged:(NSPopUpButton *)sender
{
    apple2session_set_int(_session, "iigs_monitor", sender.indexOfSelectedItem == 0);
    if (_onDisplay) _onDisplay();
}

- (void)iigsBorderChanged:(NSButton *)sender
{
    apple2session_iigs_set_border(_session, sender.state == NSControlStateValueOn);
}

- (void)addIIgsRowsTo:(Apple2SettingsForm *)form
{
    NSMutableArray<NSString *> *speeds = [NSMutableArray array];
    NSMutableArray<NSString *> *sizes = [NSMutableArray array];
    NSMutableArray<NSString *> *roms = [NSMutableArray array];
    const char *name;
    NSInteger size = 0;
    for (int i = 0; (name = apple2session_iigs_speed_name(i)); i++) [speeds addObject:@(name)];
    for (int i = 0; (name = apple2session_iigs_memory_name(i)); i++) {
        [sizes addObject:@(name)];
        if (apple2session_iigs_memory_size(i) == apple2session_get_int(_session, "iigs_memory", 8))
            size = i;
    }
    for (int i = 0; (name = apple2session_iigs_rom_name(_session, i)); i++) [roms addObject:@(name)];

    [form beginGroup];
    [_iigsRows addObject:[form addLabel:@"Expansion memory"
        control:Apple2SettingsPopUp(sizes, size, self, @selector(iigsMemoryChanged:))]];
    [_iigsRows addObject:[form addLabel:@"ROM version"
        control:Apple2SettingsPopUp(roms, apple2session_get_int(_session, "iigs_rom", 1) == 3,
                                    self, @selector(iigsRomChanged:))]];
    [_iigsRows addObject:[form addLabel:@"Start from"
        control:Apple2SettingsPopUp(@[ @"FujiNet", @"Hard disk image" ],
                                    apple2session_get_int(_session, "iigs_hd_first", 0) != 0,
                                    self, @selector(iigsBootChanged:))]];
    [_iigsRows addObject:[form addNote:
        @"These restart the machine when this window closes."]];

    [form beginGroup];
    [_iigsRows addObject:[form addLabel:@"Speed"
        control:Apple2SettingsPopUp(speeds, apple2session_iigs_speed(_session),
                                    self, @selector(iigsSpeedChanged:))]];
    [_iigsRows addObject:[form addLabel:@"Monitor"
        control:Apple2SettingsPopUp(@[ @"AppleColor RGB", @"Sharp pixels" ],
                                    apple2session_get_int(_session, "iigs_monitor", 1) == 0,
                                    self, @selector(iigsMonitorChanged:))]];
    [_iigsRows addObject:[form addLabel:nil
        control:Apple2SettingsCheckBox(@"Border", apple2session_get_int(_session, "iigs_border", 0) != 0,
                                       self, @selector(iigsBorderChanged:))]];
    [_iigsRows addObject:[form addNote:
        @"These apply at once. GS/OS counts on the AppleColor RGB to blend its colours."]];
}

- (NSView *)buildMachinePane
{
    Apple2SettingsForm *form = [[Apple2SettingsForm alloc] init];
    _apple2Rows = [NSMutableArray array];
    _iigsRows = [NSMutableArray array];

    [form addLabel:@(kOptionRows[MODEL_ROW].label) control:[self popUpForOptionRow:MODEL_ROW]];
    [form addNote:@"A new model starts when this window closes."];

    [form beginGroup];
    [_apple2Rows addObject:[form addLabel:@(kOptionRows[VIDEO_ROW].label)
                                  control:[self popUpForOptionRow:VIDEO_ROW]]];
    [form beginGroup];
    for (int i = FIRST_SLOT_ROW; i < OPTION_ROW_COUNT; i++)
        [_apple2Rows addObject:[form addLabel:@(kOptionRows[i].label)
                                      control:[self popUpForOptionRow:i]]];
    [_apple2Rows addObject:[form addNote:
        @"FujiNet lives in slot 7, which the //e tries before the Disk ][ in slot 6. "
        @"Video and the slots restart the machine when this window closes."]];

    [self addIIgsRowsTo:form];
    return form;
}

/* ---- FujiNet ------------------------------------------------------------- */

/* The address field is live only with the external FujiNet on. */
- (void)externalChanged:(NSButton *)sender
{
    const int enabled = sender.state == NSControlStateValueOn;
    apple2session_set_int(_session, "fujinet_external", enabled);
    _externalField.enabled = enabled != 0;
    _restart = YES;
}

/* Valid text (or none, meaning 127.0.0.1:1985) is saved; anything else is shown
 * in red and not saved. */
- (void)externalAddrChanged:(NSTextField *)sender
{
    NSString *text = [sender.stringValue stringByTrimmingCharactersInSet:
        NSCharacterSet.whitespaceAndNewlineCharacterSet];
    char host[64];
    int port;
    if (apple2session_parse_hostport(text.UTF8String, host, sizeof host, &port) != 0) {
        sender.textColor = NSColor.systemRedColor;
        return;
    }
    sender.textColor = NSColor.controlTextColor;
    if (strcmp(text.UTF8String, apple2session_get_str(_session, "fujinet_external_addr", "")) == 0)
        return;
    apple2session_set_str(_session, "fujinet_external_addr", text.UTF8String);
    _restart = YES;
}

- (NSView *)buildFujiNetPane
{
    Apple2SettingsForm *form = [[Apple2SettingsForm alloc] init];
    const BOOL external = apple2session_get_int(_session, "fujinet_external", 0) != 0;

    [form addLabel:nil control:Apple2SettingsCheckBox(@"Use external FujiNet", external,
                                                      self, @selector(externalChanged:))];
    [form addNote:@"Skips the built-in FujiNet and waits for another one to connect."];

    [form beginGroup];
    _externalField = Apple2SettingsField(
        @(apple2session_get_str(_session, "fujinet_external_addr", "")), @"0.0.0.0:1985",
        self, @selector(externalAddrChanged:));
    _externalField.enabled = external;
    [form addLabel:@"Listen address:port" control:_externalField];
    [form addNote:@"Point the other FujiNet's SmartPort-over-SLIP client here. 0.0.0.0 accepts "
                  @"connections from the network, 127.0.0.1 only from this Mac."];

    [form beginGroup];
    [form addNote:@"These restart the machine when this window closes."];
    return form;
}

/* ---- Display ------------------------------------------------------------- */

- (void)aspectChanged:(NSPopUpButton *)sender
{
    apple2session_set_int(_session, "aspect_mode", (int)sender.indexOfSelectedItem);
    if (_onDisplay) _onDisplay();
}

/* Scanlines is a core option, so it needs a restart. Smoothing is no longer its
 * own control; it just follows scanlines. */
- (void)scanlinesChanged:(NSButton *)sender
{
    const int enabled = sender.state == NSControlStateValueOn;
    apple2session_set_int(_session, "scanlines", enabled);
    apple2session_set_int(_session, "smooth_scaling", enabled);
    _restart = YES;
    if (_onDisplay) _onDisplay();
}

- (NSView *)buildDisplayPane
{
    Apple2SettingsForm *form = [[Apple2SettingsForm alloc] init];
    NSArray<NSString *> *aspects = @[ @"TV (4:3)", @"Square pixels", @"Integer scale" ];
    NSInteger aspect = apple2session_get_int(_session, "aspect_mode", 0);
    if (aspect < 0 || aspect >= (NSInteger)aspects.count) aspect = 0;

    [form addLabel:@"Aspect ratio"
           control:Apple2SettingsPopUp(aspects, aspect, self, @selector(aspectChanged:))];
    [form addNote:@"Applies at once."];
    [form beginGroup];
    [form addLabel:nil
           control:Apple2SettingsCheckBox(@"Scanlines", apple2session_get_int(_session, "scanlines", 1) != 0,
                                          self, @selector(scanlinesChanged:))];
    [form addNote:@"Restarts the machine when this window closes."];
    return form;
}

/* ---- the window ---------------------------------------------------------- */

- (void)buildPanes
{
    __weak Apple2SettingsWindow *weakSelf = self;
    [_inputPane stop];
    _inputPane = [[Apple2InputPane alloc]
        initWithSession:_session
               controls:^(BOOL open) {
                   Apple2SettingsWindow *strong = weakSelf;
                   if (strong && strong->_onControls) strong->_onControls(open);
               }
                changed:^{
                    Apple2SettingsWindow *strong = weakSelf;
                    if (strong && strong->_onController) strong->_onController();
                }
                restart:^{
                    Apple2SettingsWindow *strong = weakSelf;
                    if (strong) strong->_restart = YES;
                }];
    for (NSView *old in _panes.allValues)
        [old removeFromSuperview];
    _panes = @{
        @"Machine": [self buildMachinePane],
        @"FujiNet": [self buildFujiNetPane],
        @"Display": [self buildDisplayPane],
        @"Input":   _inputPane.view,
    };
    [self showMachineRows];
}

- (void)buildWindow
{
    _window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 540, 400)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    NSToolbar *toolbar = [[NSToolbar alloc] initWithIdentifier:@"Apple2Settings"];
    toolbar.delegate = self;
    toolbar.allowsUserCustomization = NO;
    toolbar.displayMode = NSToolbarDisplayModeIconAndLabel;
    _window.toolbarStyle = NSWindowToolbarStylePreference;
    _window.toolbar = toolbar;
    toolbar.selectedItemIdentifier = _shown;
    /* the toolbar takes its height now, not once the window is on the screen,
     * where it would move the top edge */
    [_window layoutIfNeeded];
    [_window displayIfNeeded];
}

/* Command+? and the Help button follow the pane, and the model. */
- (void)updateHelpContext
{
    NSString *page = [_shown isEqual:@"Machine"] && [self isIIgs] ? @"IIgs" : _shown;
    Apple2SetHelpContext(_window, [@"prefs/" stringByAppendingString:page]);
}

/* The window takes the pane's size; its top edge stays where it is. */
- (void)fitWindow
{
    NSView *content = _window.contentView;
    if (!content) return;
    [self.pane layoutSubtreeIfNeeded];
    const NSSize want = self.pane.fittingSize;
    const CGFloat wider = want.width - NSWidth(content.frame);
    const CGFloat taller = want.height - NSHeight(content.frame);
    if (wider == 0 && taller == 0) return;
    NSRect frame = _window.frame;
    frame.size.width += wider;
    frame.size.height += taller;
    frame.origin.y -= taller;
    const BOOL animate = _window.visible &&
        !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    [_window setFrame:frame display:YES animate:animate];
}

- (void)selectPane:(NSString *)name
{
    if (![[Apple2SettingsWindow paneNames] containsObject:name])
        name = @"Machine";
    [_window makeFirstResponder:nil];    /* commit a field edit */
    [self.pane removeFromSuperview];
    _shown = [name copy];
    _window.title = _shown;
    _window.toolbar.selectedItemIdentifier = _shown;
    [self updateHelpContext];
    [self fitWindow];

    /* Not tied to the bottom: the window's size is fitWindow's to set. */
    NSView *content = _window.contentView, *pane = self.pane;
    [content addSubview:pane];
    [NSLayoutConstraint activateConstraints:@[
        [pane.topAnchor constraintEqualToAnchor:content.topAnchor],
        [pane.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
    ]];
    [_window recalculateKeyViewLoop];
}

- (void)toolbarPicked:(NSToolbarItem *)sender
{
    if (![sender.itemIdentifier isEqual:_shown])
        [self selectPane:sender.itemIdentifier];
}

- (void)show
{
    [self showPane:_shown];
}

- (void)showPane:(NSString *)name
{
    const BOOL first = _window == nil;
    if (first) [self buildWindow];
    if (!_window.visible) {
        [self buildPanes];               /* the store may have changed since */
        [self selectPane:name];
        if (first) [_window center];
    } else if (![name isEqual:_shown]) {
        [self selectPane:name];
    }
    [_window makeKeyAndOrderFront:nil];
}

- (NSView *)paneWithoutWindow:(NSString *)name
{
    if (!_panes) [self buildPanes];
    return _panes[name];
}

- (void)windowWillClose:(NSNotification *)note
{
    (void)note;
    [_window makeFirstResponder:nil];    /* commit a field edit */
    [_inputPane stop];
    if (!_restart) return;
    _restart = NO;
    if (_onRestart) _onRestart();
}

/* ---- the toolbar --------------------------------------------------------- */

- (NSToolbarItem *)toolbar:(NSToolbar *)toolbar
     itemForItemIdentifier:(NSToolbarItemIdentifier)identifier
 willBeInsertedIntoToolbar:(BOOL)flag
{
    (void)toolbar;
    (void)flag;
    NSDictionary<NSString *, NSString *> *symbols = @{
        @"Machine": @"desktopcomputer",
        @"FujiNet": @"network",
        @"Display": @"display",
        @"Input":   @"gamecontroller",
    };
    if (!symbols[identifier]) return nil;
    NSToolbarItem *item = [[NSToolbarItem alloc] initWithItemIdentifier:identifier];
    item.label = identifier;
    item.image = [NSImage imageWithSystemSymbolName:symbols[identifier]
                           accessibilityDescription:identifier];
    item.target = self;
    item.action = @selector(toolbarPicked:);
    return item;
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarDefaultItemIdentifiers:(NSToolbar *)toolbar
{
    (void)toolbar;
    return [Apple2SettingsWindow paneNames];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarAllowedItemIdentifiers:(NSToolbar *)toolbar
{
    (void)toolbar;
    return [Apple2SettingsWindow paneNames];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarSelectableItemIdentifiers:(NSToolbar *)toolbar
{
    (void)toolbar;
    return [Apple2SettingsWindow paneNames];
}
@end
