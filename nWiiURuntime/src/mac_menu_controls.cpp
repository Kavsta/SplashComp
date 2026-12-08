#include "runtime/mac_menu_controls.h"

#import <AppKit/AppKit.h>

using nwii::runtime::MacMenuControls;
using nwii::runtime::MenuControl;

@interface NwiiuMenuControls : NSObject
@property(nonatomic, strong) NSMenuItem* gamepad;
@property(nonatomic, strong) NSMenuItem* upscale;
@property(nonatomic, strong) NSMenuItem* audio;
@property(nonatomic, assign) void* context;
@property(nonatomic, assign) MacMenuControls::Action action;
- (void)chooseGamePad:(NSMenuItem*)item;
- (void)chooseUpscale:(NSMenuItem*)item;
- (void)toggleMute:(NSMenuItem*)item;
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

void MacMenuControls::attach(void* context, Action action, int layout, int scale, bool can_upscale) {
    NSMenu* menu = NSApp.mainMenu;
    if (!menu || attached()) return;
    @autoreleasepool {
        auto* controls = [[NwiiuMenuControls alloc] init];
        controls.context = context;
        controls.action = action;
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

void MacMenuControls::detach() {
    if (!controls_) return;
    auto* controls = (__bridge_transfer NwiiuMenuControls*)controls_;
    controls_ = nullptr;
    controls.action = nullptr;
    [controls.gamepad.menu removeItem:controls.gamepad];
    [controls.upscale.menu removeItem:controls.upscale];
    [controls.audio.menu removeItem:controls.audio];
}

} // namespace nwii::runtime
