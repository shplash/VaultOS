#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <cstdio>
#include <cstring>

#include "engine_present.h"
#include "launcher/launcher.h"

@interface VaultPresentView : UIView
@end

@implementation VaultPresentView

+ (Class)layerClass
{
    return [CAMetalLayer class];
}

- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event
{
    UIView* hit = [super hitTest:point withEvent:event];
    return hit == self ? nil : hit;
}

@end

namespace {

NSString* const kPresentShaderSource =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "struct VaultPresentVertex {\n"
     "    float4 position [[position]];\n"
     "    float2 uv;\n"
     "};\n"
     "vertex VaultPresentVertex vault_present_vertex(uint vertexID [[vertex_id]]) {\n"
     "    float2 corner = float2((vertexID << 1) & 2, vertexID & 2);\n"
     "    VaultPresentVertex out;\n"
     "    out.position = float4(corner * 2.0 - 1.0, 0.0, 1.0);\n"
     "    out.uv = float2(corner.x, 1.0 - corner.y);\n"
     "    return out;\n"
     "}\n"
     "float3 vault_decode(float3 c) {\n"
     "    return c * c;\n"
     "}\n"
     "float3 vault_encode(float3 c) {\n"
     "    return sqrt(max(c, float3(0.0)));\n"
     "}\n"
     "float vault_mitchell(float x) {\n"
     "    x = fabs(x);\n"
     "    if (x < 1.0) {\n"
     "        return (7.0 * x * x * x - 12.0 * x * x + 5.3333333) * 0.1666667;\n"
     "    }\n"
     "    if (x < 2.0) {\n"
     "        return (-2.3333333 * x * x * x + 12.0 * x * x - 20.0 * x + 10.6666667) * 0.1666667;\n"
     "    }\n"
     "    return 0.0;\n"
     "}\n"
     "fragment float4 vault_present_fragment(VaultPresentVertex in [[stage_in]],\n"
     "                                       texture2d<float> source [[texture(0)]],\n"
     "                                       constant float2& scale [[buffer(0)]],\n"
     "                                       constant int& mode [[buffer(1)]],\n"
     "                                       constant int& effects [[buffer(2)]],\n"
     "                                       sampler nearestSampler [[sampler(0)]],\n"
     "                                       sampler linearSampler [[sampler(1)]]) {\n"
     "    float2 size = float2(source.get_width(), source.get_height());\n"
     "    float2 texel = in.uv * size;\n"
     "    float2 base = floor(texel);\n"
     "    float3 rgb = float3(0.0);\n"
     "    if (mode == 0) {\n"
     "        rgb = source.sample(nearestSampler, (base + 0.5) / size).rgb;\n"
     "    } else if (mode == 1) {\n"
     "        float2 c = texel - 0.5;\n"
     "        float2 fl = floor(c);\n"
     "        float fx = c.x - fl.x;\n"
     "        float fy = c.y - fl.y;\n"
     "        float wx0 = vault_mitchell(1.0 + fx);\n"
     "        float wx1 = vault_mitchell(fx);\n"
     "        float wx2 = vault_mitchell(1.0 - fx);\n"
     "        float wx3 = vault_mitchell(2.0 - fx);\n"
     "        float wy0 = vault_mitchell(1.0 + fy);\n"
     "        float wy1 = vault_mitchell(fy);\n"
     "        float wy2 = vault_mitchell(1.0 - fy);\n"
     "        float wy3 = vault_mitchell(2.0 - fy);\n"
     "        float sx = wx1 + wx2;\n"
     "        float sy = wy1 + wy2;\n"
     "        float ox = sx != 0.0 ? wx2 / sx : 0.0;\n"
     "        float oy = sy != 0.0 ? wy2 / sy : 0.0;\n"
     "        float px0 = (fl.x - 0.5) / size.x;\n"
     "        float px1 = (fl.x + 0.5 + ox) / size.x;\n"
     "        float px2 = (fl.x + 2.5) / size.x;\n"
     "        float py0 = (fl.y - 0.5) / size.y;\n"
     "        float py1 = (fl.y + 0.5 + oy) / size.y;\n"
     "        float py2 = (fl.y + 2.5) / size.y;\n"
     "        float3 blurred = float3(0.0);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px0, py0)).rgb) * (wx0 * wy0);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px1, py0)).rgb) * (sx * wy0);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px2, py0)).rgb) * (wx3 * wy0);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px0, py1)).rgb) * (wx0 * sy);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px1, py1)).rgb) * (sx * sy);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px2, py1)).rgb) * (wx3 * sy);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px0, py2)).rgb) * (wx0 * wy3);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px1, py2)).rgb) * (sx * wy3);\n"
     "        blurred += vault_decode(source.sample(linearSampler, float2(px2, py2)).rgb) * (wx3 * wy3);\n"
     "        rgb = vault_encode(blurred);\n"
     "    } else {\n"
     "        float2 sharpScale = max(scale, float2(1.0));\n"
     "        float2 pixelStep = 1.0 / (size * sharpScale);\n"
     "        float2 offsets[4] = { float2(-0.375, -0.125), float2(0.125, -0.375),\n"
     "                              float2(0.375, 0.125), float2(-0.125, 0.375) };\n"
     "        float3 sharp = float3(0.0);\n"
     "        for (int i = 0; i < 4; i++) {\n"
     "            float2 t = (in.uv + offsets[i] * pixelStep) * size;\n"
     "            float2 b = floor(t);\n"
     "            float2 phase = clamp((t - b - 0.5) / sharpScale + 0.5, float2(0.0), float2(1.0));\n"
     "            sharp += vault_decode(source.sample(linearSampler, (b + phase) / size).rgb);\n"
     "        }\n"
     "        rgb = vault_encode(sharp * 0.25);\n"
     "    }\n"
     "    if ((effects & 1) != 0) {\n"
     "        float luma = dot(rgb, float3(0.299, 0.587, 0.114));\n"
     "        float3 chroma = rgb - luma;\n"
     "        float peak = max(max(fabs(chroma.r), fabs(chroma.g)), fabs(chroma.b));\n"
     "        float weight = 1.0 - smoothstep(0.04, 0.40, peak);\n"
     "        rgb = luma + chroma * (1.0 + 0.1375 * weight);\n"
     "    }\n"
     "    return float4(clamp(rgb, float3(0.0), float3(1.0)), 1.0);\n"
     "}\n";

id<MTLDevice> gPresentDevice = nil;
id<MTLCommandQueue> gPresentQueue = nil;
id<MTLRenderPipelineState> gPresentPipeline = nil;
id<MTLSamplerState> gPresentNearestSampler = nil;
id<MTLSamplerState> gPresentLinearSampler = nil;
id<MTLTexture> gPresentTexture = nil;
VaultPresentView* gPresentView = nil;
CAMetalLayer* gPresentLayer = nil;
NSString* gPresentModeKey = nil;
NSString* gPresentFrameRateKey = nil;
NSString* gPresentVibranceKey = nil;
char gPresentGameId[32] = { 0 };
CFAbsoluteTime gPresentLast = 0;
int gPresentTextureWidth = 0;
int gPresentTextureHeight = 0;
// A transient Metal failure must not disable presentation for the rest of
// the process: retry resource creation after this deadline instead of
// latching unavailable forever (and instead of recompiling shaders on
// every frame while it keeps failing).
CFAbsoluteTime gPresentRetryAfter = 0;
double gPresentShift = 0;
// Last frame's aspect-fit rectangle in window points, for touch mapping.
CGRect gPresentFitRect = CGRectZero;
bool gPresentFitRectValid = false;

void presentPrepareKeys()
{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    NSString* game = [defaults stringForKey:@"launcher.game"];
    if (game.length == 0) {
        game = @"fallout1";
    }

    // The keys carry the game they were made for: when the launcher switches to
    // the other game in the same session, the next engine reads its own settings.
    if (gPresentModeKey != nil && std::strcmp(gPresentGameId, game.UTF8String) == 0) {
        return;
    }

    // A different game than the keys were made for: nothing paced, shifted
    // or fitted for the previous game may carry into this one.
    gPresentLast = 0;
    gPresentShift = 0;
    gPresentFitRectValid = false;

    std::snprintf(gPresentGameId, sizeof(gPresentGameId), "%s", game.UTF8String);

    gPresentModeKey = [NSString stringWithFormat:@"launcher.%@.imageScaling", game];
    gPresentFrameRateKey = [NSString stringWithFormat:@"launcher.%@.frameRate", game];
    gPresentVibranceKey = [NSString stringWithFormat:@"launcher.%@.shaderVibrant", game];
}

int presentMode()
{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    presentPrepareKeys();

    if ([defaults objectForKey:gPresentModeKey] == nil) {
        return 2;
    }

    NSInteger mode = [defaults integerForKey:gPresentModeKey];
    if (mode < 0 || mode > 2) {
        return 2;
    }

    return (int)mode;
}

int presentEffects()
{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    presentPrepareKeys();

    int mask = 0;
    if ([defaults boolForKey:gPresentVibranceKey]) {
        mask |= 1;
    }

    return mask;
}

int presentFrameRate()
{
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    presentPrepareKeys();

    if ([defaults objectForKey:gPresentFrameRateKey] == nil) {
        return 60;
    }

    return [defaults integerForKey:gPresentFrameRateKey] == 30 ? 30 : 60;
}

void presentPace()
{
    if (fallout_ios_screen() != 0 || fallout_ios_movie_state() != 0 || presentFrameRate() > 30) {
        gPresentLast = 0;
        return;
    }

    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (gPresentLast > 0) {
        // Pace to a deadline in short slices rather than one long sleep, so
        // a lifecycle change (backgrounding) is noticed within a few
        // milliseconds instead of after the whole frame interval.
        CFAbsoluteTime target = gPresentLast + (1.0 / 30.0);
        while (target > now) {
            if ([UIApplication sharedApplication].applicationState != UIApplicationStateActive) {
                gPresentLast = 0;
                return;
            }
            CFAbsoluteTime remaining = target - now;
            [NSThread sleepForTimeInterval:(NSTimeInterval)(remaining < 0.005 ? remaining : 0.005)];
            now = CFAbsoluteTimeGetCurrent();
        }
    }
    gPresentLast = now;
}

UIWindow* presentWindow()
{
    UIApplication* application = [UIApplication sharedApplication];
    for (UIWindow* window in application.windows) {
        if (window.hidden) {
            continue;
        }
        if (window.windowLevel != UIWindowLevelNormal) {
            continue;
        }
        return window;
    }

    return nil;
}

bool presentResourcesReady()
{
    if (gPresentRetryAfter > 0 && CFAbsoluteTimeGetCurrent() < gPresentRetryAfter) {
        return false;
    }

    // Each resource is created only while missing, so a failure part-way
    // (device made, pipeline failed) is retried from that stage on a later
    // frame instead of being skipped forever because the device exists.
    auto fail = []() {
        gPresentRetryAfter = CFAbsoluteTimeGetCurrent() + 5.0;
        return false;
    };

    if (gPresentDevice == nil) {
        gPresentDevice = MTLCreateSystemDefaultDevice();
        if (gPresentDevice == nil) {
            return fail();
        }
    }

    if (gPresentQueue == nil) {
        gPresentQueue = [gPresentDevice newCommandQueue];
        if (gPresentQueue == nil) {
            return fail();
        }
    }

    if (gPresentPipeline == nil) {
        NSError* error = nil;
        id<MTLLibrary> library = [gPresentDevice newLibraryWithSource:kPresentShaderSource
                                                              options:nil
                                                                error:&error];
        if (library == nil) {
            return fail();
        }

        MTLRenderPipelineDescriptor* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction = [library newFunctionWithName:@"vault_present_vertex"];
        descriptor.fragmentFunction = [library newFunctionWithName:@"vault_present_fragment"];
        if (descriptor.vertexFunction == nil || descriptor.fragmentFunction == nil) {
            return fail();
        }
        descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        gPresentPipeline = [gPresentDevice newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if (gPresentPipeline == nil) {
            return fail();
        }
    }

    if (gPresentNearestSampler == nil) {
        MTLSamplerDescriptor* nearest = [[MTLSamplerDescriptor alloc] init];
        nearest.minFilter = MTLSamplerMinMagFilterNearest;
        nearest.magFilter = MTLSamplerMinMagFilterNearest;
        nearest.sAddressMode = MTLSamplerAddressModeClampToEdge;
        nearest.tAddressMode = MTLSamplerAddressModeClampToEdge;
        gPresentNearestSampler = [gPresentDevice newSamplerStateWithDescriptor:nearest];
        if (gPresentNearestSampler == nil) {
            return fail();
        }
    }

    if (gPresentLinearSampler == nil) {
        MTLSamplerDescriptor* linear = [[MTLSamplerDescriptor alloc] init];
        linear.minFilter = MTLSamplerMinMagFilterLinear;
        linear.magFilter = MTLSamplerMinMagFilterLinear;
        linear.sAddressMode = MTLSamplerAddressModeClampToEdge;
        linear.tAddressMode = MTLSamplerAddressModeClampToEdge;
        gPresentLinearSampler = [gPresentDevice newSamplerStateWithDescriptor:linear];
        if (gPresentLinearSampler == nil) {
            return fail();
        }
    }

    gPresentRetryAfter = 0;

    UIWindow* window = presentWindow();
    if (window == nil) {
        return false;
    }

    if (gPresentView == nil) {
        gPresentView = [[VaultPresentView alloc] initWithFrame:window.bounds];
        gPresentView.userInteractionEnabled = YES;
        gPresentView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        gPresentView.backgroundColor = [UIColor blackColor];
        gPresentLayer = (CAMetalLayer*)gPresentView.layer;
        gPresentLayer.device = gPresentDevice;
        gPresentLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        gPresentLayer.framebufferOnly = YES;
        gPresentLayer.opaque = YES;
    }

    if (gPresentView.superview != window) {
        [gPresentView removeFromSuperview];

        NSUInteger position = 0;
        UIView* engineView = window.rootViewController.view;
        if (engineView != nil) {
            NSUInteger index = [window.subviews indexOfObject:engineView];
            if (index != NSNotFound) {
                position = index + 1;
            }
        }

        [window insertSubview:gPresentView atIndex:position];
    }

    gPresentView.transform = CGAffineTransformIdentity;
    gPresentView.frame = window.bounds;

    if (gPresentShift > 0.5) {
        gPresentView.transform = CGAffineTransformMakeTranslation(0, -gPresentShift);
    }

    return true;
}

}

void fallout_engine_present_reset(void)
{
    gPresentShift = 0;
    gPresentLast = 0;
    gPresentRetryAfter = 0;
    gPresentTexture = nil;
    gPresentTextureWidth = 0;
    gPresentTextureHeight = 0;
    gPresentFitRect = CGRectZero;
    gPresentFitRectValid = false;
    // Force the per-game setting keys to be re-read for the next engine.
    gPresentModeKey = nil;
    gPresentFrameRateKey = nil;
    gPresentVibranceKey = nil;
    gPresentGameId[0] = '\0';
    if (gPresentView != nil) {
        gPresentView.transform = CGAffineTransformIdentity;
        [gPresentView removeFromSuperview];
    }
}

int fallout_engine_present_fit_rect(double* x, double* y, double* width, double* height)
{
    if (!gPresentFitRectValid) {
        return 0;
    }
    if (x != NULL) {
        *x = gPresentFitRect.origin.x;
    }
    if (y != NULL) {
        *y = gPresentFitRect.origin.y;
    }
    if (width != NULL) {
        *width = gPresentFitRect.size.width;
    }
    if (height != NULL) {
        *height = gPresentFitRect.size.height;
    }
    return 1;
}

void fallout_ios_present_shift(double points)
{
    gPresentShift = points > 0.5 ? points : 0;

    if (gPresentView == nil) {
        return;
    }

    gPresentView.transform = gPresentShift > 0.5
        ? CGAffineTransformMakeTranslation(0, -gPresentShift)
        : CGAffineTransformIdentity;
}

int fallout_engine_present_frame(const void* pixels, int pitch, int width, int height)
{
    // replaceRegion reads pitch bytes per row: a pitch shorter than one row
    // of 32-bit pixels would read past the caller's buffer.
    if (pixels == NULL || width <= 0 || height <= 0
        || width > 16384 || height > 16384
        || pitch < width * 4) {
        return 0;
    }

    @autoreleasepool {
        presentPace();

        if (!presentResourcesReady()) {
            return 0;
        }

        UIWindow* window = gPresentView.window;
        if (window == nil) {
            return 0;
        }

        CGFloat scale = window.screen.nativeScale;
        if (scale <= 0) {
            scale = gPresentView.contentScaleFactor;
        }

        CGSize drawableSize = CGSizeMake(gPresentView.bounds.size.width * scale,
                                         gPresentView.bounds.size.height * scale);
        if (drawableSize.width < 1 || drawableSize.height < 1) {
            return 0;
        }

        if (!CGSizeEqualToSize(gPresentLayer.drawableSize, drawableSize)) {
            gPresentLayer.drawableSize = drawableSize;
            gPresentLayer.contentsScale = scale;
        }

        if (gPresentTexture == nil || gPresentTextureWidth != width || gPresentTextureHeight != height) {
            MTLTextureDescriptor* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                                  width:(NSUInteger)width
                                                                                                 height:(NSUInteger)height
                                                                                              mipmapped:NO];
            descriptor.usage = MTLTextureUsageShaderRead;
            gPresentTexture = [gPresentDevice newTextureWithDescriptor:descriptor];
            if (gPresentTexture == nil) {
                gPresentTextureWidth = 0;
                gPresentTextureHeight = 0;
                gPresentRetryAfter = CFAbsoluteTimeGetCurrent() + 5.0;
                return 0;
            }
            gPresentTextureWidth = width;
            gPresentTextureHeight = height;
        }

        id<CAMetalDrawable> drawable = [gPresentLayer nextDrawable];
        if (drawable == nil) {
            return 1;
        }

        [gPresentTexture replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)width, (NSUInteger)height)
                           mipmapLevel:0
                             withBytes:pixels
                           bytesPerRow:(NSUInteger)pitch];

        CGFloat gameAspect = (CGFloat)width / (CGFloat)height;
        CGFloat drawableAspect = drawableSize.width / drawableSize.height;
        CGFloat fitWidth = drawableSize.width;
        CGFloat fitHeight = drawableSize.height;
        if (drawableAspect > gameAspect) {
            fitWidth = drawableSize.height * gameAspect;
        } else {
            fitHeight = drawableSize.width / gameAspect;
        }

        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = drawable.texture;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);

        id<MTLCommandBuffer> commandBuffer = [gPresentQueue commandBuffer];
        id<MTLRenderCommandEncoder> encoder = [commandBuffer renderCommandEncoderWithDescriptor:pass];

        MTLViewport viewport;
        viewport.originX = (drawableSize.width - fitWidth) * 0.5;
        viewport.originY = (drawableSize.height - fitHeight) * 0.5;
        viewport.width = fitWidth;
        viewport.height = fitHeight;
        viewport.znear = 0.0;
        viewport.zfar = 1.0;
        [encoder setViewport:viewport];

        // The same fit in window points, for touch coordinate mapping.
        if (scale > 0) {
            gPresentFitRect = CGRectMake(gPresentView.frame.origin.x + viewport.originX / scale,
                gPresentView.frame.origin.y + viewport.originY / scale,
                viewport.width / scale,
                viewport.height / scale);
            gPresentFitRectValid = true;
        }

        [encoder setRenderPipelineState:gPresentPipeline];
        [encoder setFragmentTexture:gPresentTexture atIndex:0];
        [encoder setFragmentSamplerState:gPresentNearestSampler atIndex:0];
        [encoder setFragmentSamplerState:gPresentLinearSampler atIndex:1];
        float ratios[2] = { (float)(fitWidth / (CGFloat)width), (float)(fitHeight / (CGFloat)height) };
        [encoder setFragmentBytes:ratios length:sizeof(ratios) atIndex:0];
        int mode = presentMode();
        [encoder setFragmentBytes:&mode length:sizeof(mode) atIndex:1];
        int effects = presentEffects();
        [encoder setFragmentBytes:&effects length:sizeof(effects) atIndex:2];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encoder endEncoding];

        [commandBuffer presentDrawable:drawable];
        [commandBuffer commit];

        return 1;
    }
}
