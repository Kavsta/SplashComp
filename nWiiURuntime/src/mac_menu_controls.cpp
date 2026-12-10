#include "runtime/mac_menu_controls.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

using nwii::runtime::InputControlAction;
using nwii::runtime::InputControlsView;
using nwii::runtime::MacMenuControls;
using nwii::runtime::MenuControl;

namespace {

NSString* display_text(const std::string& value) {
    NSString* text = [NSString stringWithUTF8String:value.c_str()];
    return text ? text : @"";
}

NSTextField* label(NSView* parent, NSRect frame, NSString* title) {
    auto* field = [NSTextField labelWithString:title];
    field.frame = frame;
    field.lineBreakMode = NSLineBreakByTruncatingTail;
    [parent addSubview:field];
    return field;
}

NSButton* button(NSView* parent, NSRect frame, NSString* title, id target,
                 SEL action, NSInteger tag = 0) {
    auto* control = [NSButton buttonWithTitle:title target:target action:action];
    control.frame = frame;
    control.tag = tag;
    [parent addSubview:control];
    return control;
}

// SDL's Cocoa backend uses the physical key position. Use Carbon's key codes
// so Dvorak, AZERTY, and input methods do not change which position we bind.
const char* scancode_name(unsigned short key) {
    switch (key) {
        case kVK_ANSI_A: return "A";
        case kVK_ANSI_B: return "B";
        case kVK_ANSI_C: return "C";
        case kVK_ANSI_D: return "D";
        case kVK_ANSI_E: return "E";
        case kVK_ANSI_F: return "F";
        case kVK_ANSI_G: return "G";
        case kVK_ANSI_H: return "H";
        case kVK_ANSI_I: return "I";
        case kVK_ANSI_J: return "J";
        case kVK_ANSI_K: return "K";
        case kVK_ANSI_L: return "L";
        case kVK_ANSI_M: return "M";
        case kVK_ANSI_N: return "N";
        case kVK_ANSI_O: return "O";
        case kVK_ANSI_P: return "P";
        case kVK_ANSI_Q: return "Q";
        case kVK_ANSI_R: return "R";
        case kVK_ANSI_S: return "S";
        case kVK_ANSI_T: return "T";
        case kVK_ANSI_U: return "U";
        case kVK_ANSI_V: return "V";
        case kVK_ANSI_W: return "W";
        case kVK_ANSI_X: return "X";
        case kVK_ANSI_Y: return "Y";
        case kVK_ANSI_Z: return "Z";
        case kVK_ANSI_1: return "1";
        case kVK_ANSI_2: return "2";
        case kVK_ANSI_3: return "3";
        case kVK_ANSI_4: return "4";
        case kVK_ANSI_5: return "5";
        case kVK_ANSI_6: return "6";
        case kVK_ANSI_7: return "7";
        case kVK_ANSI_8: return "8";
        case kVK_ANSI_9: return "9";
        case kVK_ANSI_0: return "0";
        case kVK_ANSI_Equal: return "=";
        case kVK_ANSI_Minus: return "-";
        case kVK_ANSI_LeftBracket: return "[";
        case kVK_ANSI_RightBracket: return "]";
        case kVK_ANSI_Quote: return "'";
        case kVK_ANSI_Semicolon: return ";";
        case kVK_ANSI_Backslash: return "\\";
        case kVK_ANSI_Comma: return ",";
        case kVK_ANSI_Slash: return "/";
        case kVK_ANSI_Period: return ".";
        case kVK_ANSI_Grave: return "`";
        case kVK_Return: return "Return";
        case kVK_Space: return "Space";
        case kVK_Escape: return "Escape";
        case kVK_Delete: return "Backspace";
        case kVK_ForwardDelete: return "Delete";
        case kVK_Tab: return "Tab";
        case kVK_Home: return "Home";
        case kVK_End: return "End";
        case kVK_PageUp: return "PageUp";
        case kVK_PageDown: return "PageDown";
        case kVK_LeftArrow: return "Left";
        case kVK_RightArrow: return "Right";
        case kVK_UpArrow: return "Up";
        case kVK_DownArrow: return "Down";
        case kVK_ANSI_KeypadEnter: return "Keypad Enter";
        case kVK_ANSI_KeypadDecimal: return "Keypad .";
        case kVK_ANSI_KeypadMultiply: return "Keypad *";
        case kVK_ANSI_KeypadPlus: return "Keypad +";
        case kVK_ANSI_KeypadDivide: return "Keypad /";
        case kVK_ANSI_KeypadMinus: return "Keypad -";
        case kVK_ANSI_KeypadEquals: return "Keypad =";
        case kVK_ANSI_Keypad0: return "Keypad 0";
        case kVK_ANSI_Keypad1: return "Keypad 1";
        case kVK_ANSI_Keypad2: return "Keypad 2";
        case kVK_ANSI_Keypad3: return "Keypad 3";
        case kVK_ANSI_Keypad4: return "Keypad 4";
        case kVK_ANSI_Keypad5: return "Keypad 5";
        case kVK_ANSI_Keypad6: return "Keypad 6";
        case kVK_ANSI_Keypad7: return "Keypad 7";
        case kVK_ANSI_Keypad8: return "Keypad 8";
        case kVK_ANSI_Keypad9: return "Keypad 9";
        case kVK_F1: return "F1";
        case kVK_F2: return "F2";
        case kVK_F3: return "F3";
        case kVK_F4: return "F4";
        case kVK_F5: return "F5";
        case kVK_F6: return "F6";
        case kVK_F7: return "F7";
        case kVK_F8: return "F8";
        case kVK_F9: return "F9";
        case kVK_F10: return "F10";
        case kVK_F11: return "F11";
        case kVK_F12: return "F12";
        case kVK_F13: return "F13";
        case kVK_F14: return "F14";
        case kVK_F15: return "F15";
        case kVK_F16: return "F16";
        case kVK_F17: return "F17";
        case kVK_F18: return "F18";
        case kVK_F19: return "F19";
        case kVK_F20: return "F20";
    }
    return nullptr;
}

} // namespace

@interface NwiiuBindingsList : NSView
@end

@implementation NwiiuBindingsList
- (BOOL)isFlipped { return YES; }
@end

@interface NwiiuMenuControls : NSObject <NSWindowDelegate>
@property(nonatomic, strong) NSMenuItem* gamepad;
@property(nonatomic, strong) NSMenuItem* upscale;
@property(nonatomic, strong) NSMenuItem* audio;
@property(nonatomic, strong) NSMenuItem* inputs;
@property(nonatomic, assign) void* context;
@property(nonatomic, assign) MacMenuControls::Action action;
@property(nonatomic, assign) MacMenuControls::InputAction inputAction;
@property(nonatomic, strong) NSPanel* inputPanel;
@property(nonatomic, weak) NSWindow* windowBeforeControls;
@property(nonatomic, strong) NSPopUpButton* sourcePicker;
@property(nonatomic, strong) NSPopUpButton* devicePicker;
@property(nonatomic, strong) NSScrollView* bindingScroll;
@property(nonatomic, strong) NSTextField* bindingStatus;
@property(nonatomic, strong) NSTextField* bindingFile;
@property(nonatomic, strong) NSButton* cancelButton;
@property(nonatomic, strong) id keyMonitor;
@property(nonatomic, assign) NSInteger keyboardRow;
@property(nonatomic, assign) NSInteger gamepadRow;
- (void)chooseGamePad:(NSMenuItem*)item;
- (void)chooseUpscale:(NSMenuItem*)item;
- (void)toggleMute:(NSMenuItem*)item;
- (void)showInputs:(id)sender;
- (void)editBindings:(id)sender;
- (void)reloadBindings:(id)sender;
- (void)refreshDevices:(id)sender;
- (void)stopKeyCapture;
- (void)captureGamepad:(const char*)name;
@end

@implementation NwiiuMenuControls
- (void)chooseGamePad:(NSMenuItem*)item {
    if (self.action) self.action(self.context, MenuControl::gamepad, int(item.tag));
}

- (void)chooseUpscale:(NSMenuItem*)item {
    if (self.action) self.action(self.context, MenuControl::upscale, int(item.tag));
}

- (void)toggleMute:(NSMenuItem*)item {
    if (self.action) self.action(self.context, MenuControl::toggle_mute, int(item.tag));
}

- (void)stopKeyCapture {
    self.keyboardRow = -1;
    self.gamepadRow = -1;
    if (self.keyMonitor) {
        [NSEvent removeMonitor:self.keyMonitor];
        self.keyMonitor = nil;
    }
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    [self stopKeyCapture];
    if (self.inputAction && self.inputPanel.isKeyWindow) {
        __weak NSWindow* previous = self.windowBeforeControls;
        dispatch_async(dispatch_get_main_queue(), ^{
            NSWindow* window = previous;
            if (NSApp.isActive && window.isVisible && !window.isMiniaturized && !NSApp.keyWindow) {
                [window makeKeyWindow];
            }
        });
    }
    self.windowBeforeControls = nil;
}

- (void)showView:(const InputControlsView&)view {
    if (!self.inputPanel) return;
    if (view.source >= 0 && view.source < self.sourcePicker.numberOfItems) {
        [self.sourcePicker selectItemAtIndex:view.source];
    }
    [self.devicePicker removeAllItems];
    for (const auto& device : view.devices) {
        auto* item = [[NSMenuItem alloc] initWithTitle:display_text(device)
                                               action:nil keyEquivalent:@""];
        [self.devicePicker.menu addItem:item];
    }
    self.devicePicker.enabled = !view.devices.empty();
    if (view.devices.empty()) {
        [self.devicePicker addItemWithTitle:@"No SDL controllers connected"];
    } else if (view.device >= 0 && view.device < self.devicePicker.numberOfItems) {
        [self.devicePicker selectItemAtIndex:view.device];
    }
    self.bindingStatus.stringValue = view.status.empty()
        ? @"Click a binding, then press a key or controller button." : display_text(view.status);
    self.bindingFile.stringValue = display_text(view.file);
    self.bindingFile.toolTip = self.bindingFile.stringValue;
    self.cancelButton.hidden = YES;

    NSClipView* clip = self.bindingScroll.contentView;
    const NSPoint scroll = clip.bounds.origin;
    const CGFloat rowHeight = 31;
    const CGFloat height = static_cast<CGFloat>(view.rows.size()) * rowHeight + 8;
    auto* rows = [[NwiiuBindingsList alloc]
        initWithFrame:NSMakeRect(0, 0, NSWidth(clip.bounds), height)];
    NSInteger index = 0;
    for (const auto& row : view.rows) {
        const CGFloat y = static_cast<CGFloat>(index) * rowHeight + 3;
        label(rows, NSMakeRect(10, y + 4, 139, 20), display_text(row.label));
        auto* key = button(rows, NSMakeRect(155, y, 152, 26),
                           row.keyboard.empty() ? @"Set key…" : display_text(row.keyboard),
                           self, @selector(waitForKey:), index);
        key.accessibilityLabel = [display_text(row.label) stringByAppendingString:@" Keyboard"];
        auto* clearKey = button(rows, NSMakeRect(309, y, 65, 26), @"Clear",
                                self, @selector(clearKey:), index);
        clearKey.accessibilityLabel = [@"Clear keyboard " stringByAppendingString:display_text(row.label)];
        clearKey.enabled = !row.keyboard.empty();
        auto* pad = button(rows, NSMakeRect(383, y, 166, 26),
                           row.gamepad.empty() ? @"Set button…" : display_text(row.gamepad),
                           self, @selector(waitForGamepad:), index);
        pad.accessibilityLabel = [display_text(row.label) stringByAppendingString:@" Gamepad"];
        pad.enabled = view.can_capture_gamepad;
        auto* clearPad = button(rows, NSMakeRect(551, y, 65, 26), @"Clear",
                                self, @selector(clearGamepad:), index);
        clearPad.accessibilityLabel = [@"Clear gamepad " stringByAppendingString:display_text(row.label)];
        clearPad.enabled = !row.gamepad.empty();
        ++index;
    }
    self.bindingScroll.documentView = rows;
    NSRect proposedBounds = clip.bounds;
    proposedBounds.origin = scroll;
    [clip scrollToPoint:[clip constrainBoundsRect:proposedBounds].origin];
    [self.bindingScroll reflectScrolledClipView:clip];
}

- (InputControlsView)performInput:(InputControlAction)action index:(NSInteger)index value:(const char*)value {
    InputControlsView view;
    if (!self.inputAction) return view;
    self.keyboardRow = -1;
    self.gamepadRow = -1;
    self.inputAction(self.context, action, static_cast<int>(index), value, view);
    [self showView:view];
    return view;
}

- (void)showInputs:(id)sender {
    (void)sender;
    if (!self.inputPanel) {
        auto* panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 696, 533)
            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
            backing:NSBackingStoreBuffered defer:NO];
        panel.title = @"Controls";
        panel.hidesOnDeactivate = NO;
        panel.releasedWhenClosed = NO;
        panel.delegate = self;
        panel.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary;
        self.inputPanel = panel;

        NSView* content = panel.contentView;
        auto* player = label(content, NSMakeRect(20, 492, 130, 25), @"Player 1");
        player.font = [NSFont boldSystemFontOfSize:16];
        label(content, NSMakeRect(20, 455, 86, 21), @"Input source");
        self.sourcePicker = [[NSPopUpButton alloc]
            initWithFrame:NSMakeRect(104, 451, 211, 28) pullsDown:NO];
        [self.sourcePicker addItemsWithTitles:@[@"Auto", @"Keyboard", @"SDL Gamepad",
                                                 @"Wii U GamePad (DSU)"]];
        self.sourcePicker.target = self;
        self.sourcePicker.action = @selector(chooseSource:);
        self.sourcePicker.accessibilityLabel = @"Input Source";
        [content addSubview:self.sourcePicker];

        label(content, NSMakeRect(20, 420, 86, 21), @"SDL device");
        self.devicePicker = [[NSPopUpButton alloc]
            initWithFrame:NSMakeRect(104, 416, 282, 28) pullsDown:NO];
        self.devicePicker.target = self;
        self.devicePicker.action = @selector(chooseDevice:);
        self.devicePicker.accessibilityLabel = @"SDL Device";
        [content addSubview:self.devicePicker];
        button(content, NSMakeRect(396, 417, 137, 26), @"Refresh Devices",
               self, @selector(refreshDevices:));

        label(content, NSMakeRect(30, 382, 155, 22), @"GamePad control");
        label(content, NSMakeRect(177, 382, 152, 22), @"Keyboard");
        label(content, NSMakeRect(405, 382, 166, 22), @"SDL gamepad");
        self.bindingScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 103, 656, 277)];
        self.bindingScroll.borderType = NSBezelBorder;
        self.bindingScroll.hasVerticalScroller = YES;
        [content addSubview:self.bindingScroll];

        self.bindingStatus = label(content, NSMakeRect(20, 73, 552, 20), @"");
        self.cancelButton = button(content, NSMakeRect(577, 69, 99, 26), @"Cancel",
                                   self, @selector(refreshDevices:));
        self.bindingFile = label(content, NSMakeRect(20, 48, 653, 18), @"");
        self.bindingFile.textColor = NSColor.secondaryLabelColor;
        button(content, NSMakeRect(20, 13, 108, 28), @"Edit File…",
               self, @selector(editBindings:));
        button(content, NSMakeRect(133, 13, 118, 28), @"Reload File",
               self, @selector(reloadBindings:));
        button(content, NSMakeRect(543, 13, 133, 28), @"Restore Defaults",
               self, @selector(restoreDefaults:));
        [panel center];
    }
    [self performInput:InputControlAction::refresh index:0 value:nullptr];
    if (!self.keyMonitor) {
        __weak NwiiuMenuControls* weakSelf = self;
        self.keyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
            handler:^NSEvent* (NSEvent* event) {
                NwiiuMenuControls* controls = weakSelf;
                if (!controls || event.window != controls.inputPanel || controls.keyboardRow < 0) {
                    return event;
                }
                if (event.isARepeat) return nil;
                if (const char* name = scancode_name(event.keyCode)) {
                    [controls performInput:InputControlAction::key index:controls.keyboardRow
                                     value:name];
                } else {
                    controls.bindingStatus.stringValue = @"This key is unavailable. Press another key.";
                }
                return nil;
            }];
    }
    if (!self.inputPanel.isKeyWindow) {
        self.windowBeforeControls = NSApp.keyWindow ?: NSApp.mainWindow;
    }
    [self.inputPanel makeKeyAndOrderFront:nil];
}

- (void)waitForKey:(NSButton*)sender {
    self.keyboardRow = sender.tag;
    self.gamepadRow = -1;
    self.bindingStatus.stringValue = @"Press the key to assign.";
    self.cancelButton.hidden = NO;
}

- (void)waitForGamepad:(NSButton*)sender {
    self.gamepadRow = sender.tag;
    self.keyboardRow = -1;
    self.bindingStatus.stringValue = @"Press a button or move an axis on the selected controller.";
    self.cancelButton.hidden = NO;
}

- (void)captureGamepad:(const char*)name {
    if (self.gamepadRow >= 0 && self.inputPanel.isKeyWindow && name && *name) {
        [self performInput:InputControlAction::gamepad index:self.gamepadRow value:name];
    }
}

- (void)clearKey:(NSButton*)sender {
    [self performInput:InputControlAction::clear_key index:sender.tag value:nullptr];
}

- (void)clearGamepad:(NSButton*)sender {
    [self performInput:InputControlAction::clear_gamepad index:sender.tag value:nullptr];
}

- (void)chooseSource:(NSPopUpButton*)sender {
    [self performInput:InputControlAction::source index:sender.indexOfSelectedItem value:nullptr];
}

- (void)chooseDevice:(NSPopUpButton*)sender {
    [self performInput:InputControlAction::device index:sender.indexOfSelectedItem value:nullptr];
}

- (void)refreshDevices:(id)sender {
    (void)sender;
    [self performInput:InputControlAction::refresh index:0 value:nullptr];
}

- (void)restoreDefaults:(id)sender {
    (void)sender;
    [self performInput:InputControlAction::reset index:0 value:nullptr];
}

- (void)editBindings:(id)sender {
    (void)sender;
    const auto view = [self performInput:InputControlAction::edit_file index:0 value:nullptr];
    if (!view.status.empty()) {
        [self showBindingFileError:display_text(view.status)];
        return;
    }
    if (view.file.empty()) {
        [self showBindingFileError:@"The controls file path is unavailable."];
        return;
    }
    auto* file = [NSURL fileURLWithPath:display_text(view.file)];
    auto* workspace = NSWorkspace.sharedWorkspace;
    auto* textEdit = [workspace URLForApplicationWithBundleIdentifier:@"com.apple.TextEdit"];
    auto* configuration = [NSWorkspaceOpenConfiguration configuration];
    __weak NwiiuMenuControls* weakSelf = self;
    auto completion = ^(NSRunningApplication* app, NSError* error) {
        (void)app;
        if (error) {
            dispatch_async(dispatch_get_main_queue(), ^{
                [weakSelf showBindingFileError:error.localizedDescription];
            });
        }
    };
    if (textEdit) {
        [workspace openURLs:@[file] withApplicationAtURL:textEdit configuration:configuration
           completionHandler:completion];
    } else {
        [workspace openURL:file configuration:configuration completionHandler:completion];
    }
}

- (void)showBindingFileError:(NSString*)message {
    if (self.inputPanel.isVisible) {
        self.bindingStatus.stringValue = message;
    } else {
        auto* alert = [[NSAlert alloc] init];
        alert.messageText = @"Couldn’t open bindings file";
        alert.informativeText = message;
        [alert runModal];
    }
}

- (void)reloadBindings:(id)sender {
    (void)sender;
    if (!self.inputPanel.isVisible) [self showInputs:nil];
    [self performInput:InputControlAction::reload index:0 value:nullptr];
}
@end

namespace nwii::runtime {
namespace {

NSMenuItem* make_menu(NSString* title, NSArray<NSString*>* choices, int first_tag,
                      NwiiuMenuControls* target, SEL action, bool enabled) {
    auto* root = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    auto* menu = [[NSMenu alloc] initWithTitle:title];
    menu.autoenablesItems = NO;
    int tag = first_tag;
    for (NSString* choice in choices) {
        auto* item = [[NSMenuItem alloc] initWithTitle:choice action:action keyEquivalent:@""];
        item.tag = tag++;
        item.enabled = enabled;
        item.target = target;
        [menu addItem:item];
    }
    root.submenu = menu;
    return root;
}

void mark(NSMenuItem* root, int selected) {
    for (NSMenuItem* item in root.submenu.itemArray) {
        item.state = item.tag == selected ? NSControlStateValueOn : NSControlStateValueOff;
    }
}

} // namespace

MacMenuControls::~MacMenuControls() { detach(); }

void MacMenuControls::attach(void* context, Action action, int layout, int scale, bool can_upscale,
                             InputAction input_action) {
    NSMenu* menu = NSApp.mainMenu;
    if (!menu || attached()) return;
    @autoreleasepool {
        auto* controls = [[NwiiuMenuControls alloc] init];
        controls.context = context;
        controls.action = action;
        controls.inputAction = input_action;
        controls.keyboardRow = -1;
        controls.gamepadRow = -1;
        controls.gamepad = make_menu(@"GamePad", @[@"Corner Inset", @"Separate Window", @"Hidden"],
                                     0, controls, @selector(chooseGamePad:), true);
        controls.upscale = make_menu(@"Upscaler", @[@"Native (1×)", @"MetalFX (2×)",
                                                    @"MetalFX (3× / 4K for 720p)"],
                                     1, controls, @selector(chooseUpscale:), can_upscale);
        controls.audio = make_menu(@"Audio", @[@"Mute"], 0, controls, @selector(toggleMute:), true);

        NSMenu* window_menu = NSApp.windowsMenu;
        const NSInteger window_index = window_menu ? [menu indexOfItemWithSubmenu:window_menu] : -1;
        const NSInteger index = window_index < 0 ? menu.numberOfItems : window_index + 1;
        [menu insertItem:controls.gamepad atIndex:index];
        [menu insertItem:controls.upscale atIndex:index + 1];
        [menu insertItem:controls.audio atIndex:index + 2];
        if (input_action) {
            controls.inputs = make_menu(@"Controls", @[], 0, controls, nil, true);
            for (NSMenuItem* item in @[
                [[NSMenuItem alloc] initWithTitle:@"Configure…" action:@selector(showInputs:)
                                   keyEquivalent:@""],
                [[NSMenuItem alloc] initWithTitle:@"Edit Bindings File…" action:@selector(editBindings:)
                                   keyEquivalent:@""],
                [[NSMenuItem alloc] initWithTitle:@"Reload Bindings" action:@selector(reloadBindings:)
                                   keyEquivalent:@""],
            ]) {
                item.target = controls;
                [controls.inputs.submenu addItem:item];
            }
            [menu insertItem:controls.inputs atIndex:index + 3];
        }
        controls_ = (__bridge_retained void*)controls;
        update(layout, scale);
    }
}

void MacMenuControls::update(int layout, int scale) {
    if (!controls_) return;
    auto* controls = (__bridge NwiiuMenuControls*)controls_;
    mark(controls.gamepad, layout);
    mark(controls.upscale, scale);
}

void MacMenuControls::set_muted(bool muted) {
    if (!controls_) return;
    auto* controls = (__bridge NwiiuMenuControls*)controls_;
    NSMenuItem* item = [controls.audio.submenu itemAtIndex:0];
    item.state = muted ? NSControlStateValueOn : NSControlStateValueOff;
}

void MacMenuControls::capture_gamepad(const char* value) {
    if (!controls_) return;
    auto* controls = (__bridge NwiiuMenuControls*)controls_;
    [controls captureGamepad:value];
}

void MacMenuControls::input_devices_changed() {
    if (!controls_) return;
    auto* controls = (__bridge NwiiuMenuControls*)controls_;
    if (controls.inputPanel.isVisible) [controls refreshDevices:nil];
}

bool MacMenuControls::wants_gamepad_capture() const {
    if (!controls_) return false;
    auto* controls = (__bridge NwiiuMenuControls*)controls_;
    return controls.gamepadRow >= 0 && controls.inputPanel.isKeyWindow;
}

bool MacMenuControls::editing_input() const {
    if (!controls_) return false;
    auto* controls = (__bridge NwiiuMenuControls*)controls_;
    return controls.inputPanel.isKeyWindow;
}

void MacMenuControls::detach() {
    if (!controls_) return;
    auto* controls = (__bridge_transfer NwiiuMenuControls*)controls_;
    controls_ = nullptr;
    controls.action = nullptr;
    controls.inputAction = nullptr;
    [controls stopKeyCapture];
    [controls.inputPanel close];
    [controls.gamepad.menu removeItem:controls.gamepad];
    [controls.upscale.menu removeItem:controls.upscale];
    [controls.audio.menu removeItem:controls.audio];
    [controls.inputs.menu removeItem:controls.inputs];
}

} // namespace nwii::runtime
