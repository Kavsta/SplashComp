// pm33: MacMenuControls (upstream 62f7442 GamePad / Upscaler menus, 0aa0ee5 Audio > Mute) driven
// through AppKit's own action dispatch on a synthetic main menu (no window, no game). Compiled as
// Objective-C++ (ARC). Skips (77) when no NSApplication can be created.
#include "runtime/mac_menu_controls.h"
#include "test_support.h"

#import <AppKit/AppKit.h>

#include <cstdio>
#include <vector>

using nwii::runtime::MacMenuControls;
using nwii::runtime::MenuControl;

namespace {
struct Call {
    void* context;
    MenuControl control;
    int value;
};
std::vector<Call> calls;
void record(void* context, MenuControl control, int value) { calls.push_back({context, control, value}); }

NSMenuItem* top(NSString* title) {
    for (NSMenuItem* item in NSApp.mainMenu.itemArray)
        if ([item.title isEqualToString:title]) return item;
    return nil;
}
int count_top(NSString* title) {
    int n = 0;
    for (NSMenuItem* item in NSApp.mainMenu.itemArray) n += [item.title isEqualToString:title];
    return n;
}
NSMenuItem* entry(NSString* menu, NSInteger tag) { return [top(menu).submenu itemWithTag:tag]; }
bool on(NSString* menu, NSInteger tag) { return entry(menu, tag).state == NSControlStateValueOn; }
int on_count(NSString* menu) {
    int n = 0;
    for (NSMenuItem* item in top(menu).submenu.itemArray) n += item.state == NSControlStateValueOn;
    return n;
}
bool click(NSMenuItem* item) { return [NSApp sendAction:item.action to:item.target from:item]; }
}  // namespace

int main() {
    @autoreleasepool {
        int context = 0;
        {   // headless (no NSApplication yet, as in tests and CLI tools): every call is a safe no-op
            MacMenuControls never;
            never.update(1, 2);
            never.set_muted(true);
            never.detach();
            MacMenuControls headless;
            headless.attach(&context, record, 0, 1, true);
            test::require(!never.attached() && !headless.attached() && calls.empty(),
                          "no menu bar: attach, update, set_muted and detach do nothing");
        }
        if ([NSApplication sharedApplication] == nil) {
            std::puts("skip: no NSApplication");
            return 77;
        }
        NSMenu* bar = [[NSMenu alloc] initWithTitle:@"Main"];
        NSMenu* windows = [[NSMenu alloc] initWithTitle:@"Window"];
        for (NSString* title in @[@"App", @"View", @"Window", @"Help"]) {
            NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
            item.submenu = [title isEqualToString:@"Window"] ? windows : [[NSMenu alloc] initWithTitle:title];
            [bar addItem:item];
        }
        NSApp.mainMenu = bar;
        NSApp.windowsMenu = windows;

        MacMenuControls controls;
        controls.attach(&context, record, /*hidden*/ 2, /*native*/ 1, /*can_upscale*/ false);
        test::require(controls.attached(), "attached to the menu bar");
        const NSInteger window_at = [bar indexOfItemWithSubmenu:windows];
        test::require([bar indexOfItem:top(@"GamePad")] == window_at + 1 &&
                          [bar indexOfItem:top(@"Upscaler")] == window_at + 2 &&
                          [bar indexOfItem:top(@"Audio")] == window_at + 3 &&
                          [bar indexOfItem:top(@"Help")] == window_at + 4,
                      "GamePad, Upscaler and Audio sit right after the Window menu");
        test::require(top(@"GamePad").submenu.numberOfItems == 3 && top(@"Upscaler").submenu.numberOfItems == 3 &&
                          top(@"Audio").submenu.numberOfItems == 1,
                      "three layouts, three scales, one Mute item");
        test::require(on(@"GamePad", 2) && on_count(@"GamePad") == 1 && on(@"Upscaler", 1) &&
                          on_count(@"Upscaler") == 1 && on_count(@"Audio") == 0,
                      "the initial layout (hidden) and scale (1x) are checked, Mute is not");
        test::require(!entry(@"Upscaler", 2).enabled && !entry(@"Upscaler", 3).enabled &&
                          entry(@"GamePad", 0).enabled && entry(@"Audio", 0).enabled,
                      "no MetalFX: the Upscaler choices are disabled, the others enabled");

        test::require(click(entry(@"GamePad", 1)) && click(entry(@"GamePad", 0)), "GamePad choices dispatch");
        test::require(click(entry(@"Upscaler", 3)), "Upscaler choice dispatches");
        test::require(click(entry(@"Audio", 0)), "Mute dispatches");
        test::require(calls.size() == 4 && calls[0].context == &context &&
                          calls[0].control == MenuControl::gamepad && calls[0].value == 1 &&
                          calls[1].control == MenuControl::gamepad && calls[1].value == 0 &&
                          calls[2].control == MenuControl::upscale && calls[2].value == 3 &&
                          calls[3].control == MenuControl::toggle_mute,
                      "each choice reaches the renderer callback with its context, control and value");
        test::require(on(@"GamePad", 2) && on(@"Upscaler", 1),
                      "a click only requests: the checks follow update(), not the click");
        controls.update(0, 3);
        test::require(on(@"GamePad", 0) && on_count(@"GamePad") == 1 && on(@"Upscaler", 3) &&
                          on_count(@"Upscaler") == 1,
                      "update() checks exactly the applied layout and scale");
        controls.set_muted(true);
        test::require(on(@"Audio", 0), "set_muted(true) checks Mute");
        controls.set_muted(false);
        test::require(!on(@"Audio", 0), "set_muted(false) clears it");

        controls.attach(&context, record, 0, 1, true);
        test::require(count_top(@"GamePad") == 1 && count_top(@"Audio") == 1, "a second attach adds nothing");
        controls.detach();
        test::require(!controls.attached() && count_top(@"GamePad") == 0 && count_top(@"Upscaler") == 0 &&
                          count_top(@"Audio") == 0 && top(@"Help") != nil && top(@"Window") != nil,
                      "detach removes exactly our three menus");
        controls.update(1, 2);
        controls.set_muted(true);
        controls.detach();
        test::require(calls.size() == 4, "calls after detach are no-ops");
        {
            MacMenuControls again;
            again.attach(&context, record, 1, 2, true);
            test::require(again.attached() && on(@"GamePad", 1) && on(@"Upscaler", 2) && entry(@"Upscaler", 2).enabled,
                          "re-attach after detach works (MetalFX available: choices enabled)");
        }
        test::require(count_top(@"GamePad") == 0, "the destructor detaches");
    }
    std::puts("mac_menu_controls_test: ok");
    return 0;
}
