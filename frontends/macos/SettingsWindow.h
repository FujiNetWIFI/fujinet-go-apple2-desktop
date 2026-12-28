/*
 * Apple2SettingsWindow -- the Settings window (Command+,): Machine, FujiNet,
 * Display and Input, chosen from its toolbar. The window is as tall as the pane
 * it shows. See SettingsWindow.m.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#import <Cocoa/Cocoa.h>

#include "apple2session.h"

@interface Apple2SettingsWindow : NSObject
- (instancetype)initWithSession:(apple2session *)session;

/* A setting the picture follows at once changed. */
@property (nonatomic, copy) void (^onDisplay)(void);
/* The window closed after a change that needs the session restarted. */
@property (nonatomic, copy) void (^onRestart)(void);
/* The controller plugged in or its colour changed. */
@property (nonatomic, copy) void (^onController)(void);
/* YES: open the Controllers window. NO: the default controls were restored. */
@property (nonatomic, copy) void (^onControls)(BOOL open);

/* On the pane it last showed. */
- (void)show;
/* "Machine", "FujiNet", "Display" or "Input"; anything else is Machine. */
- (void)showPane:(NSString *)name;
+ (NSArray<NSString *> *)paneNames;
/* The pane by itself, for a test with no window server: call it on an object
 * whose window was never shown. */
- (NSView *)paneWithoutWindow:(NSString *)name;

@property (nonatomic, readonly) NSWindow *window;
@property (nonatomic, readonly) NSView *pane;       /* the one shown */
@end
