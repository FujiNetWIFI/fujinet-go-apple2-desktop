/*
 * Apple2SettingsForm -- see SettingsForm.h.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#import "SettingsForm.h"

#import "help/HelpWindow.h"

#define MARGIN      20.0
#define LABEL_W     140.0
#define COLUMN_GAP  10.0
#define FIELD_W     360.0       /* the notes' width: the column's */
#define CONTROL_W   260.0       /* pop-ups and text fields */
#define NOTE_GAP    5.0         /* above a note */
#define ROW_GAP     10.0        /* above a control */
#define GROUP_GAP   22.0        /* above a group's first control */

@implementation Apple2SettingsForm {
    NSGridView *_grid;
    BOOL _group;
}

- (instancetype)init
{
    self = [super initWithFrame:NSZeroRect];
    if (!self) return nil;
    self.translatesAutoresizingMaskIntoConstraints = NO;

    _grid = [NSGridView gridViewWithNumberOfColumns:2 rows:0];
    _grid.translatesAutoresizingMaskIntoConstraints = NO;
    _grid.rowSpacing = 0;            /* each row brings its own */
    _grid.columnSpacing = COLUMN_GAP;
    _grid.rowAlignment = NSGridRowAlignmentFirstBaseline;
    [_grid columnAtIndex:0].width = LABEL_W;
    [_grid columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    [_grid columnAtIndex:1].width = FIELD_W;
    [_grid columnAtIndex:1].xPlacement = NSGridCellPlacementLeading;
    [self addSubview:_grid];

    NSButton *help = Apple2HelpButton(nil);
    help.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:help];

    [NSLayoutConstraint activateConstraints:@[
        [self.widthAnchor constraintEqualToConstant:MARGIN + LABEL_W + COLUMN_GAP + FIELD_W + MARGIN],
        [_grid.topAnchor constraintEqualToAnchor:self.topAnchor constant:MARGIN],
        [_grid.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:MARGIN],
        [help.topAnchor constraintEqualToAnchor:_grid.bottomAnchor constant:ROW_GAP],
        [help.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-MARGIN],
        [help.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-MARGIN],
    ]];
    return self;
}

- (NSGridRow *)addRow:(NSArray<NSView *> *)views gap:(CGFloat)gap
{
    NSGridRow *row = [_grid addRowWithViews:views];
    if (_grid.numberOfRows > 1)
        row.topPadding = _group ? GROUP_GAP : gap;
    _group = NO;
    return row;
}

- (NSGridRow *)addLabel:(NSString *)label control:(NSView *)control
{
    NSView *left = label ? [NSTextField labelWithString:label] : [NSGridCell emptyContentView];
    return [self addRow:@[ left, control ] gap:ROW_GAP];
}

- (NSGridRow *)addNote:(NSString *)text
{
    NSTextField *note = [NSTextField wrappingLabelWithString:text];
    note.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    note.textColor = NSColor.secondaryLabelColor;
    note.selectable = NO;
    note.preferredMaxLayoutWidth = FIELD_W;
    [note.widthAnchor constraintEqualToConstant:FIELD_W].active = YES;
    return [self addRow:@[ [NSGridCell emptyContentView], note ] gap:NOTE_GAP];
}

- (void)beginGroup
{
    _group = YES;
}
@end

NSPopUpButton *Apple2SettingsPopUp(NSArray<NSString *> *titles, NSInteger selected,
                                   id target, SEL action)
{
    NSPopUpButton *popup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [popup addItemsWithTitles:titles];
    if (selected >= 0 && selected < popup.numberOfItems)
        [popup selectItemAtIndex:selected];
    popup.target = target;
    popup.action = action;
    [popup.widthAnchor constraintEqualToConstant:CONTROL_W].active = YES;
    return popup;
}

NSButton *Apple2SettingsCheckBox(NSString *title, BOOL checked, id target, SEL action)
{
    NSButton *box = [NSButton checkboxWithTitle:title target:target action:action];
    box.state = checked ? NSControlStateValueOn : NSControlStateValueOff;
    return box;
}

NSTextField *Apple2SettingsField(NSString *text, NSString *placeholder,
                                 id target, SEL action)
{
    NSTextField *field = [NSTextField textFieldWithString:text];
    field.placeholderString = placeholder;
    field.target = target;
    field.action = action;
    [field.cell setSendsActionOnEndEditing:YES];
    [field.widthAnchor constraintEqualToConstant:CONTROL_W].active = YES;
    return field;
}
