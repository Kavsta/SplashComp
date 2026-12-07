#include "runtime/mac_window_controls.h"

#import <AppKit/AppKit.h>

using nwii::runtime::MacWindowControls;
using nwii::runtime::WindowControl;

@interface NwiiuWindowControls : NSTitlebarAccessoryViewController
@property(nonatomic, weak) NSWindow* window;
@property(nonatomic, strong) NSPopUpButton* gamepad;
@property(nonatomic, strong) NSPopUpButton* upscale;
@property(nonatomic, assign) void* context;
@property(nonatomic, assign) MacWindowControls::Action action;
- (void)chooseGamePad:(NSPopUpButton*)button;
- (void)chooseUpscale:(NSPopUpButton*)button;
@end

@implementation NwiiuWindowControls
- (void)chooseGamePad:(NSPopUpButton*)button {
    if (self.action && button.indexOfSelectedItem > 0) {
        self.action(self.context, WindowControl::gamepad, int(button.selectedItem.tag));
    }
}

- (void)chooseUpscale:(NSPopUpButton*)button {
    if (self.action && button.indexOfSelectedItem > 0) {
        self.action(self.context, WindowControl::upscale, int(button.selectedItem.tag));
    }
}
@end

namespace nwii::runtime {
namespace {

NSPopUpButton* make_button(NSString* title, NSArray<NSString*>* choices, int first_tag,
                           NwiiuWindowControls* target, SEL action) {
    NSPopUpButton* button = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:YES];
    button.controlSize = NSControlSizeSmall;
    [button addItemWithTitle:title];
    [button addItemsWithTitles:choices];
    for (NSInteger index = 1; index < button.numberOfItems; ++index) {
        [button itemAtIndex:index].tag = first_tag + index - 1;
    }
    button.target = target;
    button.action = action;
    [button sizeToFit];
    return button;
}

void mark(NSPopUpButton* button, int selected) {
    for (NSInteger index = 1; index < button.numberOfItems; ++index) {
        NSMenuItem* item = [button itemAtIndex:index];
        item.state = item.tag == selected ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [button selectItemAtIndex:0];
}

} // namespace

MacWindowControls::~MacWindowControls() { detach(); }

void MacWindowControls::attach(void* window, void* context, Action action, int layout,
                               int scale, bool can_upscale) {
    if (!window || attached()) return;
    @autoreleasepool {
        NSWindow* host = (__bridge NSWindow*)window;
        auto* controls = [[NwiiuWindowControls alloc] init];
        controls.window = host;
        controls.context = context;
        controls.action = action;
        controls.gamepad = make_button(@"GamePad", @[@"Corner Inset", @"Separate Window", @"Hidden"],
                                       0, controls, @selector(chooseGamePad:));
        controls.upscale = make_button(@"Upscaler", @[@"Native (1×)", @"MetalFX (2×)",
                                                        @"MetalFX (3× / 4K for 720p)"],
                                       1, controls, @selector(chooseUpscale:));
        controls.upscale.enabled = can_upscale;

        NSStackView* row = [NSStackView stackViewWithViews:@[controls.gamepad, controls.upscale]];
        row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        row.alignment = NSLayoutAttributeCenterY;
        row.spacing = 4;
        row.edgeInsets = NSEdgeInsetsMake(0, 3, 0, 7);
        const NSSize size = row.fittingSize;
        row.frame = NSMakeRect(0, 0, size.width, size.height);
        controls.view = row;
        controls.layoutAttribute = NSLayoutAttributeRight;
        [host addTitlebarAccessoryViewController:controls];
        controls_ = (__bridge_retained void*)controls;
        update(layout, scale);
    }
}

void MacWindowControls::update(int layout, int scale) {
    if (!controls_) return;
    auto* controls = (__bridge NwiiuWindowControls*)controls_;
    mark(controls.gamepad, layout);
    mark(controls.upscale, scale);
}

void MacWindowControls::detach() {
    if (!controls_) return;
    auto* controls = (__bridge_transfer NwiiuWindowControls*)controls_;
    controls_ = nullptr;
    controls.action = nullptr;
    NSWindow* host = controls.window;
    const NSUInteger index = [host.titlebarAccessoryViewControllers indexOfObjectIdenticalTo:controls];
    if (host && index != NSNotFound) {
        [host removeTitlebarAccessoryViewControllerAtIndex:index];
    }
}

} // namespace nwii::runtime
