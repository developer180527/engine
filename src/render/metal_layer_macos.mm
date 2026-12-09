// metal_layer_macos — a CAMetalLayer on the engine's NSWindow, for the renderers that present into one.
#include "render/metal_layer.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

namespace metallayer {

Surface attach(void* nativeWindow) {
    if (!nativeWindow) return {};
    NSWindow* window = (__bridge NSWindow*)nativeWindow;
    NSView* view = window.contentView;
    if (!view) return {};
    // The layer the view already has when it is a Metal one (the HDR surface
    // code finds it there either way), else a new one the view then owns.
    view.wantsLayer = YES;
    CAMetalLayer* layer = [view.layer isKindOfClass:[CAMetalLayer class]] ? (CAMetalLayer*)view.layer : nil;
    if (!layer) {
        layer = [CAMetalLayer layer];
        view.layer = layer;
    }
    // Pixels, not points: a Retina window is twice the size it reports.
    const CGFloat scale = window.backingScaleFactor;
    layer.contentsScale = scale;
    const NSSize points = view.bounds.size;
    Surface s;
    s.layer = (__bridge void*)layer;
    s.width = uint32_t(points.width * scale + 0.5);
    s.height = uint32_t(points.height * scale + 0.5);
    return s;
}

}  // namespace metallayer
