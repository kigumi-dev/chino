// chino macOS backend shim: AppKit (Objective-C, manual retain/release).
//
// Compiled as Objective-C (no ARC) with Cocoa.framework. Exports the kg_mac_*
// C ABI declared by mac/bindings.kg and calls back into the Kigumi-provided
// kg_chino_mac_activate / kg_chino_mac_render / kg_chino_mac_event symbols.
//
// NOTE: this file has not been compiled or run on macOS in this repository's
// Linux verification environment; see mac/README.md.

#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

// Kigumi-exported callbacks.
extern int32_t kg_chino_mac_activate(void *ud);
extern int32_t kg_chino_mac_render(void *ud);
extern void kg_chino_mac_event(void *ud, int64_t node, int32_t kind, int64_t iparam, const char *text);

// ---------------------------------------------------------------------------
// Process-wide UI state. Widgets, events, and rendering run on the main thread.
// ---------------------------------------------------------------------------
static bool g_syncing = false;
static int g_closed = 0; // accessed via __atomic builtins
static int g_scheduled = 0; // accessed via __atomic builtins
static uint64_t g_generation = 0;
static void *g_ud = NULL;
static id g_app_delegate = nil;
static NSAutoreleasePool *g_pool = nil;
static double g_window_width = 480.0;
static double g_window_height = 320.0;

static char kKgActionTargetKey;
static char kKgTextDelegateKey;
static char kKgWindowDelegateKey;

// Opaque C ABI handle. Owns one retain on widget or window (and on the
// scroll-view constraint array, when present).
typedef struct KgHandle {
    NSView *widget;              // retained non-window widget (stack/scroll/leaf)
    NSWindow *window;            // retained for a Window handle
    NSView *content;             // raw alias: window content or scroll documentView
    NSArray *scrollConstraints;  // retained constraints attached to clipView
    BOOL scrollVertical;
    int32_t buttonStyle;
    BOOL visible;
} KgHandle;

static KgHandle *H(void *p) {
    return (KgHandle *)p;
}

static KgHandle *KgNewHandle(void) {
    KgHandle *h = (KgHandle *)calloc(1, sizeof(KgHandle));
    if (h) {
        h->visible = YES;
        h->buttonStyle = -1;
        h->scrollVertical = YES;
    }
    return h;
}

// ---------------------------------------------------------------------------
// UTF-8 <-> NSString helpers.
// ---------------------------------------------------------------------------
static NSString *KgFromUTF8(const char *utf8) {
    if (!utf8) {
        return @"";
    }
    NSString *s = [NSString stringWithUTF8String:utf8];
    return s ? s : @"";
}

// Static buffer returned by kg_mac_entry_text; valid until the next call.
static char *g_entry_text = NULL;
static size_t g_entry_text_cap = 0;

static const char *KgCopyEntryText(NSString *value) {
    const char *utf8 = value ? [value UTF8String] : "";
    if (!utf8) {
        utf8 = "";
    }
    const size_t len = strlen(utf8);
    if (len + 1 > g_entry_text_cap) {
        const size_t cap = len + 1;
        char *next = (char *)realloc(g_entry_text, cap);
        if (!next) {
            return "";
        }
        g_entry_text = next;
        g_entry_text_cap = cap;
    }
    memcpy(g_entry_text, utf8, len + 1);
    return g_entry_text;
}

// ---------------------------------------------------------------------------
// Event targets and delegates. Each is retained by the control/window through
// objc_setAssociatedObject so AppKit's assign/weak target/delegate outlives the
// callback setup.
// ---------------------------------------------------------------------------
@interface KgActionTarget : NSObject {
    void *_ud;
    int64_t _node;
    int32_t _kind;
}
@property (nonatomic, assign) void *ud;
@property (nonatomic, assign) int64_t node;
@property (nonatomic, assign) int32_t kind;
@end

@implementation KgActionTarget
@synthesize ud = _ud;
@synthesize node = _node;
@synthesize kind = _kind;

- (void)fire:(id)sender {
    if (g_syncing || g_closed) {
        return;
    }
    if (self.kind == 0) {
        kg_chino_mac_event(self.ud, self.node, 0, 0, NULL);
    } else if (self.kind == 2) {
        NSButton *button = (NSButton *)sender;
        const int64_t on = (button.state == NSControlStateValueOn) ? 1 : 0;
        kg_chino_mac_event(self.ud, self.node, 2, on, NULL);
    }
}
@end

@interface KgTextDelegate : NSObject <NSTextFieldDelegate> {
    void *_ud;
    int64_t _node;
}
@property (nonatomic, assign) void *ud;
@property (nonatomic, assign) int64_t node;
@end

@implementation KgTextDelegate
@synthesize ud = _ud;
@synthesize node = _node;

- (void)controlTextDidChange:(NSNotification *)note {
    if (g_syncing || g_closed) {
        return;
    }
    NSTextField *field = (NSTextField *)[note object];
    NSString *value = field.stringValue;
    const char *utf8 = value ? [value UTF8String] : "";
    kg_chino_mac_event(self.ud, self.node, 1, 0, utf8 ? utf8 : "");
}

- (BOOL)control:(NSControl *)control textView:(NSTextView *)textView doCommandBySelector:(SEL)commandSelector {
    (void)textView;
    if (commandSelector != @selector(insertNewline:)) {
        return NO;
    }
    if (g_syncing || g_closed) {
        return YES;
    }
    NSTextField *field = (NSTextField *)control;
    NSString *value = field.stringValue;
    const char *utf8 = value ? [value UTF8String] : "";
    kg_chino_mac_event(self.ud, self.node, 3, 0, utf8 ? utf8 : "");
    return YES;
}
@end

static void kg_mac_stop_loop(void) {
    [NSApp stop:nil];
    NSEvent *ev = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                    location:NSZeroPoint
                               modifierFlags:0
                                   timestamp:0
                                windowNumber:0
                                     context:nil
                                      subtype:0
                                        data1:0
                                        data2:0];
    [NSApp postEvent:ev atStart:YES];
}

@interface KgWindowDelegate : NSObject <NSWindowDelegate>
@end

@implementation KgWindowDelegate

- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    __atomic_store_n(&g_closed, 1, __ATOMIC_RELEASE);
    kg_mac_stop_loop();
}
@end

@interface KgAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation KgAppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp activateIgnoringOtherApps:YES];
    if (g_ud) {
        @autoreleasepool {
            kg_chino_mac_activate(g_ud);
        }
    }
    [NSApp activateIgnoringOtherApps:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
    (void)sender;
    return NO;
}

- (void)chinoQuit:(id)sender {
    (void)sender;
    kg_mac_stop_loop();
}

- (void)applicationWillTerminate:(NSNotification *)notification {
    (void)notification;
    __atomic_store_n(&g_closed, 1, __ATOMIC_RELEASE);
}
@end

@interface KgStackView : NSStackView
@end

@implementation KgStackView

- (BOOL)isFlipped {
    return YES;
}

@end

// Status page: vertical stack that keeps its bold title and description labels.
@interface KgStatusView : NSStackView {
    NSTextField *_titleField;
    NSTextField *_descField;
}
@property (nonatomic, retain) NSTextField *titleField;
@property (nonatomic, retain) NSTextField *descField;
@end

@implementation KgStatusView
@synthesize titleField = _titleField;
@synthesize descField = _descField;

- (void)dealloc {
    [_titleField release];
    [_descField release];
    [super dealloc];
}
@end

// ---------------------------------------------------------------------------
// Shared widget helpers.
// ---------------------------------------------------------------------------
static NSTextField *KgMakeLabel(NSString *text, BOOL bold, BOOL wraps) {
    NSTextField *field = [[NSTextField alloc] initWithFrame:NSZeroRect];
    field.editable = NO;
    field.selectable = NO;
    field.bezeled = NO;
    field.bordered = NO;
    field.drawsBackground = NO;
    field.stringValue = text ? text : @"";

    NSFont *font = bold
        ? [NSFont boldSystemFontOfSize:[NSFont systemFontSize]]
        : [NSFont systemFontOfSize:[NSFont systemFontSize]];
    field.font = font;

    NSTextFieldCell *cell = (NSTextFieldCell *)[field cell];
    cell.wraps = wraps;
    cell.usesSingleLineMode = !wraps;
    if (wraps) {
        cell.lineBreakMode = NSLineBreakByWordWrapping;
    }
    return [field autorelease];
}

static NSStackView *KgMakeStack(BOOL vertical, CGFloat spacing) {
    NSStackView *stack = [[KgStackView alloc] initWithFrame:NSZeroRect];
    stack.orientation = vertical
        ? NSUserInterfaceLayoutOrientationVertical
        : NSUserInterfaceLayoutOrientationHorizontal;
    stack.alignment = vertical ? NSLayoutAttributeWidth : NSLayoutAttributeHeight;
    stack.spacing = spacing < 0.0 ? 0.0 : spacing;
    stack.distribution = NSStackViewDistributionFill;
    stack.edgeInsets = NSEdgeInsetsMake(0.0, 0.0, 0.0, 0.0);
    stack.translatesAutoresizingMaskIntoConstraints = YES;
    stack.detachesHiddenViews = NO;
    return [stack autorelease];
}

static void KgAttachAction(NSControl *control, void *ud, int64_t node, int32_t kind) {
    if (!control) {
        return;
    }
    KgActionTarget *target = [[KgActionTarget alloc] init];
    target.ud = ud;
    target.node = node;
    target.kind = kind;
    control.target = target;
    control.action = @selector(fire:);
    objc_setAssociatedObject(control, &kKgActionTargetKey, target, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [target release];
}

static void KgAttachTextDelegate(NSTextField *field, void *ud, int64_t node) {
    if (!field) {
        return;
    }
    KgTextDelegate *delegate = [[KgTextDelegate alloc] init];
    delegate.ud = ud;
    delegate.node = node;
    field.delegate = delegate;
    objc_setAssociatedObject(field, &kKgTextDelegateKey, delegate, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [delegate release];
}

static BOOL KgStackContains(NSStackView *stack, NSView *view) {
    for (NSView *v in stack.arrangedSubviews) {
        if (v == view) {
            return YES;
        }
    }
    return NO;
}

static void KgStackDetach(NSStackView *stack, NSView *view) {
    if (!stack || !view) {
        return;
    }
    if (KgStackContains(stack, view)) {
        [stack removeArrangedSubview:view];
    }
    if ([view superview]) {
        [view removeFromSuperview];
    }
}

static void KgStackAppend(NSStackView *stack, NSView *view) {
    if (!stack || !view) {
        return;
    }
    KgStackDetach(stack, view);
    view.translatesAutoresizingMaskIntoConstraints = NO;
    [stack addArrangedSubview:view];
}

static void KgStackInsert(NSStackView *stack, NSView *view, int32_t pos) {
    if (!stack || !view) {
        return;
    }
    KgStackDetach(stack, view);
    view.translatesAutoresizingMaskIntoConstraints = NO;
    const NSInteger count = (NSInteger)[[stack arrangedSubviews] count];
    NSInteger at = pos < 0 ? 0 : (NSInteger)pos;
    if (at > count) {
        at = count;
    }
    [stack insertArrangedSubview:view atIndex:at];
}

static void KgScrollDetach(KgHandle *h) {
    if (!h || !h->widget) {
        return;
    }
    NSScrollView *sv = (NSScrollView *)h->widget;
    if (h->scrollConstraints) {
        NSClipView *clip = (NSClipView *)[sv contentView];
        if (clip) {
            [clip removeConstraints:h->scrollConstraints];
        }
        [h->scrollConstraints release];
        h->scrollConstraints = nil;
    }
    if (h->content) {
        [sv setDocumentView:nil];
        h->content = nil;
    }
}

static void KgScrollAttach(KgHandle *h, NSView *doc) {
    if (!h || !h->widget || !doc) {
        return;
    }
    NSScrollView *sv = (NSScrollView *)h->widget;
    KgScrollDetach(h);
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    [sv setDocumentView:doc];
    h->content = doc;

    NSClipView *clip = (NSClipView *)[sv contentView];
    const NSLayoutAttribute second = h->scrollVertical
        ? NSLayoutAttributeTrailing
        : NSLayoutAttributeBottom;
    NSArray *constraints = [[NSArray alloc] initWithObjects:
        [NSLayoutConstraint constraintWithItem:doc
                                     attribute:NSLayoutAttributeLeading
                                     relatedBy:NSLayoutRelationEqual
                                        toItem:clip
                                     attribute:NSLayoutAttributeLeading
                                    multiplier:1.0
                                      constant:0.0],
        [NSLayoutConstraint constraintWithItem:doc
                                     attribute:second
                                     relatedBy:NSLayoutRelationEqual
                                        toItem:clip
                                     attribute:second
                                    multiplier:1.0
                                      constant:0.0],
        [NSLayoutConstraint constraintWithItem:doc
                                     attribute:NSLayoutAttributeTop
                                     relatedBy:NSLayoutRelationEqual
                                        toItem:clip
                                     attribute:NSLayoutAttributeTop
                                    multiplier:1.0
                                      constant:0.0],
        nil];
    [clip addConstraints:constraints];
    h->scrollConstraints = constraints; // owned (alloc)
}

static void KgApplyButtonStyle(KgHandle *h, int32_t style) {
    if (!h || !h->widget || h->buttonStyle == style) {
        return;
    }
    NSButton *button = (NSButton *)h->widget;
    button.bordered = YES;
    button.bezelColor = nil;
    switch (style) {
        case 1: // Suggested
            if (@available(macOS 10.14, *)) {
                button.bezelColor = [NSColor controlAccentColor];
            } else {
                button.bezelColor = [NSColor colorWithCalibratedRed:0.12 green:0.45 blue:0.85 alpha:1.0];
            }
            break;
        case 2: // Destructive
            button.bezelColor = [NSColor colorWithCalibratedRed:0.75 green:0.11 blue:0.16 alpha:1.0];
            break;
        case 3: // Flat
            button.bordered = NO;
            button.bezelColor = nil;
            break;
        default: // Default
            break;
    }
    h->buttonStyle = style;
}

static void KgFreeHandle(KgHandle *h) {
    if (!h) {
        return;
    }
    if (h->scrollConstraints) {
        if (h->widget) {
            NSScrollView *sv = (NSScrollView *)h->widget;
            NSClipView *clip = (NSClipView *)[sv contentView];
            if (clip) {
                [clip removeConstraints:h->scrollConstraints];
            }
        }
        [h->scrollConstraints release];
        h->scrollConstraints = nil;
    }
    if (h->window) {
        [h->window setDelegate:nil];
        [h->window release];
        h->window = nil;
    }
    if (h->widget) {
        [h->widget release];
        h->widget = nil;
    }
    free(h);
}

// ---------------------------------------------------------------------------
// Host loop / scheduling / sync flag.
// ---------------------------------------------------------------------------
int32_t kg_mac_run(void *ud) {
    __atomic_add_fetch(&g_generation, 1, __ATOMIC_ACQ_REL);
    g_ud = ud;
    __atomic_store_n(&g_closed, 0, __ATOMIC_RELEASE);
    g_syncing = false;
    __atomic_store_n(&g_scheduled, 0, __ATOMIC_RELEASE);

    g_pool = [[NSAutoreleasePool alloc] init];
    NSApplication *app = [NSApplication sharedApplication];
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];

    KgAppDelegate *delegate = [[KgAppDelegate alloc] init];
    g_app_delegate = delegate; // owned (+1 from alloc)
    [app setDelegate:delegate];

    NSMenu *mainMenu = [[NSMenu alloc] initWithTitle:@""];
    NSMenuItem *appItem = [[NSMenuItem alloc] initWithTitle:@"chino" action:NULL keyEquivalent:@""];
    [mainMenu addItem:appItem];
    NSMenu *appMenu = [[NSMenu alloc] initWithTitle:@"chino"];
    NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:@"Quit chino"
                                                      action:@selector(chinoQuit:)
                                               keyEquivalent:@"q"];
    [appMenu addItem:quitItem];
    [appItem setSubmenu:appMenu];
    [app setMainMenu:mainMenu];
    [quitItem release];
    [appMenu release];
    [appItem release];
    [mainMenu release];

    [app run];
    return 0;
}

void kg_mac_cleanup(void) {
    g_syncing = false;
    __atomic_store_n(&g_closed, 1, __ATOMIC_RELEASE);
    if (g_app_delegate) {
        [NSApp setDelegate:nil];
        [g_app_delegate release];
        g_app_delegate = nil;
    }
    g_ud = NULL;
    if (g_pool) {
        [g_pool drain];
        g_pool = nil;
    }
}

void kg_mac_schedule(void *ud) {
    if (__atomic_load_n(&g_closed, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (__atomic_exchange_n(&g_scheduled, 1, __ATOMIC_ACQ_REL)) {
        return;
    }
    const uint64_t generation = __atomic_load_n(&g_generation, __ATOMIC_ACQUIRE);
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            if (__atomic_load_n(&g_generation, __ATOMIC_ACQUIRE) != generation) {
                return;
            }
            __atomic_store_n(&g_scheduled, 0, __ATOMIC_RELEASE);
            if (!g_closed) {
                kg_chino_mac_render(ud);
            }
        }
    });
}

void kg_mac_sync_begin(void) {
    g_syncing = true;
}

void kg_mac_sync_end(void) {
    g_syncing = false;
}

void kg_mac_set_window_size(int32_t width, int32_t height) {
    g_window_width = width > 0 ? (double)width : 480.0;
    g_window_height = height > 0 ? (double)height : 320.0;
}

// ---------------------------------------------------------------------------
// Window.
// ---------------------------------------------------------------------------
void *kg_mac_window_new(void) {
    KgHandle *h = KgNewHandle();
    NSWindow *window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0.0, 0.0, g_window_width, g_window_height)
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [window setReleasedWhenClosed:NO];
    [window setTitle:@"chino"];

    KgWindowDelegate *delegate = [[KgWindowDelegate alloc] init];
    [window setDelegate:delegate];
    objc_setAssociatedObject(window, &kKgWindowDelegateKey, delegate,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [delegate release];

    h->window = window;
    return h;
}

void kg_mac_window_set_title(void *win, const char *utf8) {
    KgHandle *h = H(win);
    if (!h || !h->window) {
        return;
    }
    NSString *title = KgFromUTF8(utf8);
    if (![[h->window title] isEqualToString:title]) {
        [h->window setTitle:title];
    }
}

void kg_mac_window_set_content(void *win, void *child) {
    KgHandle *h = H(win);
    if (!h || !h->window) {
        return;
    }
    if (child) {
        KgHandle *c = H(child);
        if (!c || !c->widget) {
            return;
        }
        NSView *view = c->widget;
        view.translatesAutoresizingMaskIntoConstraints = YES;
        [h->window setContentView:view];
        h->content = view;
    } else {
        NSView *empty = [[NSView alloc] initWithFrame:NSZeroRect];
        [h->window setContentView:empty];
        [empty release];
        h->content = nil;
    }
}

void kg_mac_window_present(void *win) {
    KgHandle *h = H(win);
    if (!h || !h->window) {
        return;
    }
    [h->window center];
    [h->window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

void kg_mac_window_free(void *win) {
    KgFreeHandle(H(win));
}

// ---------------------------------------------------------------------------
// Box (NSStackView) containers.
// ---------------------------------------------------------------------------
void *kg_mac_box_new(int32_t vertical, int32_t spacing) {
    KgHandle *h = KgNewHandle();
    const CGFloat sp = spacing < 0 ? 0.0 : (CGFloat)spacing;
    NSStackView *stack = KgMakeStack(vertical != 0 ? YES : NO, sp);
    h->widget = [stack retain];
    return h;
}

void kg_mac_box_set_spacing(void *box, int32_t spacing) {
    KgHandle *h = H(box);
    if (!h || !h->widget) {
        return;
    }
    NSStackView *stack = (NSStackView *)h->widget;
    const CGFloat sp = spacing < 0 ? 0.0 : (CGFloat)spacing;
    if (stack.spacing != sp) {
        stack.spacing = sp;
    }
}

void kg_mac_box_set_vertical(void *box, int32_t vertical) {
    KgHandle *h = H(box);
    if (!h || !h->widget) {
        return;
    }
    NSStackView *stack = (NSStackView *)h->widget;
    const BOOL isVertical = vertical != 0 ? YES : NO;
    stack.orientation = isVertical
        ? NSUserInterfaceLayoutOrientationVertical
        : NSUserInterfaceLayoutOrientationHorizontal;
    stack.alignment = isVertical ? NSLayoutAttributeWidth : NSLayoutAttributeHeight;
}

void kg_mac_box_append(void *box, void *child) {
    KgHandle *b = H(box);
    KgHandle *c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    KgStackAppend((NSStackView *)b->widget, c->widget);
    [c->widget setHidden:!c->visible];
}

void kg_mac_box_insert(void *box, void *child, int32_t pos) {
    KgHandle *b = H(box);
    KgHandle *c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    KgStackInsert((NSStackView *)b->widget, c->widget, pos);
    [c->widget setHidden:!c->visible];
}

void kg_mac_box_remove(void *box, void *child) {
    KgHandle *b = H(box);
    KgHandle *c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    KgStackDetach((NSStackView *)b->widget, c->widget);
}

void kg_mac_box_reorder(void *box, void *child, int32_t pos) {
    KgHandle *b = H(box);
    KgHandle *c = H(child);
    if (!b || !c || !b->widget || !c->widget) {
        return;
    }
    NSStackView *stack = (NSStackView *)b->widget;
    NSView *view = c->widget;
    NSArray<NSView *> *arranged = [stack arrangedSubviews];
    const NSInteger count = (NSInteger)[arranged count];
    NSInteger at = pos < 0 ? 0 : (NSInteger)pos;
    if (at > count) {
        at = count;
    }
    const NSUInteger current = [arranged indexOfObjectIdenticalTo:view];
    if (current != NSNotFound && current == (NSUInteger)at) {
        [view setHidden:!c->visible];
        return;
    }
    [view retain];
    KgStackInsert(stack, view, pos);
    [view setHidden:!c->visible];
    [view release];
}

// ---------------------------------------------------------------------------
// Scrolled (NSScrollView + inner stack as documentView).
// ---------------------------------------------------------------------------
void *kg_mac_scrolled_new(void) {
    KgHandle *h = KgNewHandle();
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    sv.hasVerticalScroller = YES;
    sv.hasHorizontalScroller = NO;
    sv.autohidesScrollers = YES;
    sv.drawsBackground = NO;
    sv.borderType = NSNoBorder;
    h->widget = sv;
    h->scrollVertical = YES;
    return h;
}

void kg_mac_scrolled_set_child(void *scroll, void *child) {
    KgHandle *h = H(scroll);
    if (!h || !h->widget) {
        return;
    }
    if (child) {
        KgHandle *c = H(child);
        if (!c || !c->widget) {
            return;
        }
        if (h->content == c->widget) {
            [c->widget setHidden:!c->visible];
            return;
        }
        KgScrollAttach(h, c->widget);
    } else {
        KgScrollDetach(h);
    }
}

void kg_mac_scrolled_set_vertical(void *scroll, int32_t vertical) {
    KgHandle *h = H(scroll);
    if (!h || !h->widget) {
        return;
    }
    NSScrollView *sv = (NSScrollView *)h->widget;
    const BOOL isVertical = vertical != 0 ? YES : NO;
    if (h->scrollVertical == isVertical) {
        return;
    }
    h->scrollVertical = isVertical;
    sv.hasVerticalScroller = isVertical;
    sv.hasHorizontalScroller = !isVertical;
    if (h->content) {
        NSView *doc = h->content;
        KgScrollAttach(h, doc);
    }
}

// ---------------------------------------------------------------------------
// Label.
// ---------------------------------------------------------------------------
void *kg_mac_label_new(const char *utf8) {
    KgHandle *h = KgNewHandle();
    NSTextField *label = KgMakeLabel(KgFromUTF8(utf8), NO, NO);
    h->widget = [label retain];
    return h;
}

void kg_mac_label_set_text(void *label, const char *utf8) {
    KgHandle *h = H(label);
    if (!h || !h->widget) {
        return;
    }
    NSTextField *field = (NSTextField *)h->widget;
    NSString *text = KgFromUTF8(utf8);
    if (![[field stringValue] isEqualToString:text]) {
        [field setStringValue:text];
    }
}

void kg_mac_label_set_selectable(void *label, int32_t selectable) {
    KgHandle *h = H(label);
    if (!h || !h->widget) {
        return;
    }
    NSTextField *field = (NSTextField *)h->widget;
    [field setSelectable:selectable != 0];
}

// ---------------------------------------------------------------------------
// Button.
// ---------------------------------------------------------------------------
void *kg_mac_button_new(const char *utf8) {
    KgHandle *h = KgNewHandle();
    NSButton *button = [[NSButton alloc] initWithFrame:NSZeroRect];
    [button setButtonType:NSButtonTypeMomentaryPushIn];
    [button setBezelStyle:NSBezelStyleRounded];
    [button setTitle:KgFromUTF8(utf8)];
    h->widget = button;
    h->buttonStyle = -1;
    return h;
}

void kg_mac_button_set_label(void *btn, const char *utf8) {
    KgHandle *h = H(btn);
    if (!h || !h->widget) {
        return;
    }
    NSButton *button = (NSButton *)h->widget;
    NSString *title = KgFromUTF8(utf8);
    if (![[button title] isEqualToString:title]) {
        [button setTitle:title];
    }
}

void kg_mac_button_set_style(void *btn, int32_t style) {
    KgApplyButtonStyle(H(btn), style);
}

void kg_mac_button_on_click(void *btn, void *ud, int64_t node) {
    KgHandle *h = H(btn);
    if (!h || !h->widget) {
        return;
    }
    KgAttachAction((NSControl *)h->widget, ud, node, 0);
}

// ---------------------------------------------------------------------------
// Common widget operations.
// ---------------------------------------------------------------------------
void kg_mac_widget_set_visible(void *w, int32_t visible) {
    KgHandle *h = H(w);
    if (!h || !h->widget) {
        return;
    }
    h->visible = visible != 0 ? YES : NO;
    [h->widget setHidden:!h->visible];
}

void kg_mac_widget_set_enabled(void *w, int32_t enabled) {
    KgHandle *h = H(w);
    if (!h || !h->widget) {
        return;
    }
    if ([h->widget isKindOfClass:[NSControl class]]) {
        NSControl *control = (NSControl *)h->widget;
        const BOOL want = enabled != 0 ? YES : NO;
        if ([control isEnabled] != want) {
            [control setEnabled:want];
        }
    }
}

void kg_mac_widget_free(void *w) {
    KgFreeHandle(H(w));
}

void kg_mac_widget_set_accessible(void *w, const char *label, const char *description) {
    KgHandle *h = H(w);
    if (!h) {
        return;
    }
    NSView *target = h->widget;
    if (!target && h->window) {
        target = [h->window contentView];
    }
    if (!target) {
        return;
    }
    [target setAccessibilityLabel:KgFromUTF8(label)];
    [target setAccessibilityHelp:KgFromUTF8(description)];
}

// ---------------------------------------------------------------------------
// TextField (NSTextField).
// ---------------------------------------------------------------------------
void *kg_mac_entry_new(const char *utf8, const char *placeholder) {
    KgHandle *h = KgNewHandle();
    NSTextField *field = [[NSTextField alloc] initWithFrame:NSZeroRect];
    field.editable = YES;
    field.selectable = YES;
    field.bezeled = YES;
    field.bordered = YES;
    field.drawsBackground = YES;
    field.stringValue = KgFromUTF8(utf8);
    field.placeholderString = KgFromUTF8(placeholder);
    h->widget = field;
    return h;
}

void kg_mac_entry_set_text(void *entry, const char *utf8) {
    KgHandle *h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    NSTextField *field = (NSTextField *)h->widget;
    NSString *text = KgFromUTF8(utf8);
    if (![[field stringValue] isEqualToString:text]) {
        [field setStringValue:text];
    }
}

const char *kg_mac_entry_text(void *entry) {
    KgHandle *h = H(entry);
    if (!h || !h->widget) {
        return "";
    }
    NSTextField *field = (NSTextField *)h->widget;
    return KgCopyEntryText(field.stringValue);
}

void kg_mac_entry_set_placeholder(void *entry, const char *utf8) {
    KgHandle *h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    NSTextField *field = (NSTextField *)h->widget;
    NSString *placeholder = KgFromUTF8(utf8);
    NSString *current = field.placeholderString ? field.placeholderString : @"";
    if (![current isEqualToString:placeholder]) {
        field.placeholderString = placeholder;
    }
}

void kg_mac_entry_on_change(void *entry, void *ud, int64_t node) {
    KgHandle *h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    KgAttachTextDelegate((NSTextField *)h->widget, ud, node);
}

void kg_mac_entry_on_submit(void *entry, void *ud, int64_t node) {
    KgHandle *h = H(entry);
    if (!h || !h->widget) {
        return;
    }
    KgAttachTextDelegate((NSTextField *)h->widget, ud, node);
}

void kg_mac_widget_focus(void *w) {
    KgHandle *h = H(w);
    if (!h || !h->widget) {
        return;
    }
    NSWindow *window = h->window ? h->window : [h->widget window];
    if (window) {
        [window makeFirstResponder:h->widget];
    }
}

// ---------------------------------------------------------------------------
// Checkbox (NSButton switch).
// ---------------------------------------------------------------------------
void *kg_mac_check_new(const char *utf8, int32_t active) {
    KgHandle *h = KgNewHandle();
    NSButton *button = [[NSButton alloc] initWithFrame:NSZeroRect];
    [button setButtonType:NSButtonTypeSwitch];
    [button setTitle:KgFromUTF8(utf8)];
    [button setAllowsMixedState:NO];
    [button setState:(active != 0) ? NSControlStateValueOn : NSControlStateValueOff];
    h->widget = button;
    return h;
}

void kg_mac_check_set_active(void *check, int32_t active) {
    KgHandle *h = H(check);
    if (!h || !h->widget) {
        return;
    }
    NSButton *button = (NSButton *)h->widget;
    const BOOL wantOn = active != 0 ? YES : NO;
    const BOOL isOn = (button.state == NSControlStateValueOn) ? YES : NO;
    if (isOn != wantOn) {
        button.state = wantOn ? NSControlStateValueOn : NSControlStateValueOff;
    }
}

int32_t kg_mac_check_active(void *check) {
    KgHandle *h = H(check);
    if (!h || !h->widget) {
        return 0;
    }
    NSButton *button = (NSButton *)h->widget;
    return (button.state == NSControlStateValueOn) ? 1 : 0;
}

void kg_mac_check_set_label(void *check, const char *utf8) {
    KgHandle *h = H(check);
    if (!h || !h->widget) {
        return;
    }
    NSButton *button = (NSButton *)h->widget;
    NSString *title = KgFromUTF8(utf8);
    if (![[button title] isEqualToString:title]) {
        [button setTitle:title];
    }
}

void kg_mac_check_on_toggle(void *check, void *ud, int64_t node) {
    KgHandle *h = H(check);
    if (!h || !h->widget) {
        return;
    }
    KgAttachAction((NSControl *)h->widget, ud, node, 2);
}

// ---------------------------------------------------------------------------
// StatusPage: vertical stack with bold title + wrapping description.
// ---------------------------------------------------------------------------
void *kg_mac_status_new(void) {
    KgHandle *h = KgNewHandle();
    KgStatusView *stack = [[KgStatusView alloc] initWithFrame:NSZeroRect];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeWidth;
    stack.spacing = 8.0;
    stack.edgeInsets = NSEdgeInsetsMake(24.0, 24.0, 24.0, 24.0);

    NSTextField *title = KgMakeLabel(@"", YES, NO);
    NSTextField *desc = KgMakeLabel(@"", NO, YES);
    title.translatesAutoresizingMaskIntoConstraints = NO;
    desc.translatesAutoresizingMaskIntoConstraints = NO;
    stack.titleField = title;
    stack.descField = desc;
    [stack addArrangedSubview:title];
    [stack addArrangedSubview:desc];

    h->widget = stack;
    return h;
}

void kg_mac_status_set_title(void *page, const char *utf8) {
    KgHandle *h = H(page);
    if (!h || !h->widget) {
        return;
    }
    KgStatusView *stack = (KgStatusView *)h->widget;
    NSTextField *field = stack.titleField;
    if (!field) {
        return;
    }
    NSString *text = KgFromUTF8(utf8);
    if (![[field stringValue] isEqualToString:text]) {
        [field setStringValue:text];
    }
}

void kg_mac_status_set_description(void *page, const char *utf8) {
    KgHandle *h = H(page);
    if (!h || !h->widget) {
        return;
    }
    KgStatusView *stack = (KgStatusView *)h->widget;
    NSTextField *field = stack.descField;
    if (!field) {
        return;
    }
    NSString *text = KgFromUTF8(utf8);
    if (![[field stringValue] isEqualToString:text]) {
        [field setStringValue:text];
    }
}

// ---------------------------------------------------------------------------
// Progress (NSProgressIndicator, 0..1 mapped to 0..100).
// ---------------------------------------------------------------------------
void *kg_mac_progress_new(void) {
    KgHandle *h = KgNewHandle();
    NSProgressIndicator *bar = [[NSProgressIndicator alloc] initWithFrame:NSZeroRect];
    bar.indeterminate = NO;
    bar.style = NSProgressIndicatorStyleBar;
    bar.minValue = 0.0;
    bar.maxValue = 100.0;
    bar.doubleValue = 0.0;
    h->widget = bar;
    return h;
}

void kg_mac_progress_set_fraction(void *p, double fraction) {
    KgHandle *h = H(p);
    if (!h || !h->widget) {
        return;
    }
    double f = fraction;
    if (!(f >= 0.0)) {
        f = 0.0;
    } else if (f > 1.0) {
        f = 1.0;
    }
    NSProgressIndicator *bar = (NSProgressIndicator *)h->widget;
    const double value = f * 100.0;
    if (bar.doubleValue != value) {
        bar.doubleValue = value;
    }
}

// ---------------------------------------------------------------------------
// Separator (NSBox separator).
// ---------------------------------------------------------------------------
void *kg_mac_separator_new(void) {
    KgHandle *h = KgNewHandle();
    NSBox *box = [[NSBox alloc] initWithFrame:NSZeroRect];
    box.boxType = NSBoxSeparator;
    box.translatesAutoresizingMaskIntoConstraints = NO;
    [box addConstraint:[NSLayoutConstraint constraintWithItem:box
                                                   attribute:NSLayoutAttributeHeight
                                                   relatedBy:NSLayoutRelationEqual
                                                      toItem:nil
                                                   attribute:NSLayoutAttributeNotAnAttribute
                                                  multiplier:1.0
                                                    constant:1.0]];
    h->widget = box;
    return h;
}
