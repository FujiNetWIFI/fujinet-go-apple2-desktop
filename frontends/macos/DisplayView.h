/*
 * DisplayView: the emulator video view for the macOS frontend.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import <Cocoa/Cocoa.h>

#include "apple2session.h"

@interface DisplayView : NSView

- (instancetype)initWithSession:(apple2session *)session;
- (void)start;
- (void)stop;
- (void)setAspectMode:(int)mode;
- (void)setSmooth:(BOOL)smooth;
/* Draw a IIgs as its AppleColor RGB Monitor does (apple2crt.h). */
- (void)setMonitor:(BOOL)on;
/* The mouse belongs to the IIgs: hidden and pinned, its movement sent to the
 * machine. A click on the picture captures it (only a IIgs has one);
 * Control+End, the middle button or the window losing the keyboard lets it go.
 * onCaptureChanged says when. */
- (void)setCaptured:(BOOL)on;
- (BOOL)captured;
@property (nonatomic, copy) void (^onCaptureChanged)(BOOL captured);

@end
