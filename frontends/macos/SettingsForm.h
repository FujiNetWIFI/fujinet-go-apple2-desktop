/*
 * Apple2SettingsForm -- one pane of the Settings window: labels on the right of
 * their column, controls on one left edge, grey notes under what they explain,
 * and the Help button at the bottom right. Auto Layout throughout; every pane
 * is as wide as the others and as tall as its visible rows.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#import <Cocoa/Cocoa.h>

@interface Apple2SettingsForm : NSView
/* The Help button opens what the window's Help context is. */
- (instancetype)init;
/* Each adds a row at the bottom, and returns it so it can be hidden. label is
 * nil for a control that says what it is (a checkbox, a button). */
- (NSGridRow *)addLabel:(NSString *)label control:(NSView *)control;
- (NSGridRow *)addNote:(NSString *)text;
/* The next row starts a group: more room above it. */
- (void)beginGroup;
@end

/* A pop-up with these titles, as wide as every other one. */
NSPopUpButton *Apple2SettingsPopUp(NSArray<NSString *> *titles, NSInteger selected,
                                   id target, SEL action);
NSButton *Apple2SettingsCheckBox(NSString *title, BOOL checked, id target, SEL action);
NSTextField *Apple2SettingsField(NSString *text, NSString *placeholder,
                                 id target, SEL action);
