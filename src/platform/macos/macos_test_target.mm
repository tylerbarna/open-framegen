#include "core/qpc_clock.h"

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    double seconds = 3.5;
    double fps = 60.0;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--seconds" && i + 1 < argc) seconds = std::stod(argv[++i]);
        else if (arg == "--fps" && i + 1 < argc) fps = std::max(1.0, std::stod(argv[++i]));
    }

    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

        constexpr int kW = 320;
        constexpr int kH = 240;
        NSWindow* win = [[NSWindow alloc] initWithContentRect:NSMakeRect(60, 200, kW, kH)
                                                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        win.title = @"ofg-test-target-window";
        NSView* view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, kW, kH)];
        view.wantsLayer = YES;
        CAMetalLayer* layer = [CAMetalLayer layer];
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            std::cerr << "No Metal device available\n";
            return 1;
        }
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        layer.drawableSize = CGSizeMake(kW, kH);
        view.layer = layer;
        win.contentView = view;
        [win orderFrontRegardless];

        ofg::QpcClock clk;
        const uint64_t t0 = clk.now_us();
        const uint64_t period_us = static_cast<uint64_t>(1000000.0 / fps);
        uint64_t next_us = t0;
        int frame = 0;

        while (true) {
            NSEvent* ev = nil;
            while ((ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                            untilDate:[NSDate distantPast]
                                               inMode:NSDefaultRunLoopMode
                                              dequeue:YES]) != nil) {
                [NSApp sendEvent:ev];
            }

            const uint64_t now = clk.now_us();
            if (static_cast<double>(now - t0) / 1000000.0 >= seconds) break;

            @autoreleasepool {
                id<CAMetalDrawable> drw = [layer nextDrawable];
                if (drw) {
                    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                    rpd.colorAttachments[0].texture = drw.texture;
                    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
                    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.10, 0.16, 0.28, 1.0);

                    id<MTLCommandBuffer> cmd = [queue commandBuffer];
                    id<MTLRenderCommandEncoder> enc = [cmd renderCommandEncoderWithDescriptor:rpd];
                    [enc endEncoding];
                    [cmd presentDrawable:drw];
                    [cmd commit];
                }
            }
            ++frame;
            next_us += period_us;
            clk.sleep_until_us(next_us);
        }

        const double total_s = static_cast<double>(clk.now_us() - t0) / 1000000.0;
        std::cout << "ofg-test-target rendered " << frame << " frames in " << total_s << " s\n";
        [win close];
    }
    return 0;
}
