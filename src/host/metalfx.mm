// The Metal side of upscale.cpp: motion of every point of the picture from its depth and the camera, then MetalFX's temporal scaler.
#include "metalfx.h"
#include <TargetConditionals.h>
#if TARGET_OS_SIMULATOR  // has no MetalFX: plain stretching there
float g_fx[5];
int g_fx_dump = 0;
bool FxReady(void*, void*) { return false; }
bool FxRun(void*, void*, void*, const FxFrame&, bool, bool) { return false; }
bool FxGather(void*, void*, void*, const FxFrame&, bool, bool) { return false; }
bool FxMiddle(void*, void*, void*, void*, void*, const FxFrame&, float, bool, bool) { return false; }
#else
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <dlfcn.h>
#include <cstdlib>
#include <string>
#if TARGET_OS_IPHONE  // linked in
extern "C" void vkGetMTLDeviceMVK(void*, id<MTLDevice> __unsafe_unretained*);
extern "C" void vkGetMTLCommandQueueMVK(void*, id<MTLCommandQueue> __unsafe_unretained*);
extern "C" void vkGetMTLTextureMVK(void*, id<MTLTexture> __unsafe_unretained*);
#endif
namespace native { void Log(const char* fmt, ...); }
using native::Log;
float g_fx[5] = {1, 1, 1, 0, 0.8f};
namespace {
// ---- Metal ----
id<MTLDevice> g_device;
id<MTLCommandQueue> g_queue;
id<MTLComputePipelineState> g_motion_pipeline;
id<MTLFXTemporalScaler> g_scaler;
id<MTLRenderPipelineState> g_sharpen;
id<MTLTexture> g_motion, g_result;
id<MTLLibrary> g_library;
typedef void (*GetTexture)(void*, id<MTLTexture> __unsafe_unretained*);
GetTexture g_get_texture;

const char* const kKernel = R"(
#include <metal_stdlib>
using namespace metal;
struct P { float4x4 back; float2 size, jitter; float near_w; float a, b; float sharp; };
kernel void motion(depth2d<float, access::read> depth [[texture(0)]], texture2d<float, access::write> out [[texture(1)]],
                   constant P& p [[buffer(0)]], uint2 at [[thread_position_in_grid]]) {
    const float z = depth.read(at);
    const float2 here = float2(at) + 0.5 - p.jitter;
    const float2 ndc = float2(here.x / p.size.x * 2 - 1, 1 - here.y / p.size.y * 2);
    const float4 was = p.back * float4(ndc, z, 1);
    float2 there = was.xy / was.w;
    there = float2((there.x + 1) / 2, (1 - there.y) / 2) * p.size;
    // The hands and what they hold go with the camera.
    const float w = p.b / (p.a - z);
    out.write(float4(w < p.near_w ? float2(0) : there - here, 0, 0), at);
}
// The last step: contrast between neighbours brought back, never past the brightest and darkest of them (after AMD's RCAS, MIT).
struct V { float4 at [[position]]; };
vertex V whole(uint i [[vertex_id]]) { return {float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1)}; }
fragment float4 sharpen(V v [[stage_in]], texture2d<float, access::read> t [[texture(0)]], constant float& amount [[buffer(0)]]) {
    const int2 m = int2(t.get_width(), t.get_height()) - 1, p = int2(v.at.xy);
    const float4 e = t.read(uint2(p));
    const float3 b = t.read(uint2(p.x, max(p.y - 1, 0))).rgb, d = t.read(uint2(max(p.x - 1, 0), p.y)).rgb;
    const float3 f = t.read(uint2(min(p.x + 1, m.x), p.y)).rgb, h = t.read(uint2(p.x, min(p.y + 1, m.y))).rgb;
    const float3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h));
    const float3 low = min(lo, e.rgb) / (4 * hi + 1e-4), high = (1 - max(hi, e.rgb)) / min(4 * lo - 4, -1e-4);
    const float3 l = max(-low, high);
    const float k = clamp(max(l.r, max(l.g, l.b)), -0.1875f, 0.f) * amount;
    return float4(max(float3(0), (k * (b + d + f + h) + e.rgb) / (4 * k + 1)), e.a);
}
// While MetalFX costs too much: several frames gathered into one large picture in a single pass, for about a third of the price.
// The camera is moved by a part of a pixel every frame; each point takes from the new frame what fell near it and the rest from
// the gathered picture, brought to where the camera is now and kept within the colours that are around the point today.
struct Both { float4 out [[color(0)]], kept [[color(1)]]; };
static half3 tone(half3 c) { return sqrt(max(c, 0)); }
fragment Both gather(V v [[stage_in]], texture2d<half> now [[texture(0)]], depth2d<float, access::read> depth [[texture(1)]], texture2d<half> kept [[texture(2)]],
                     constant P& p [[buffer(0)]], constant float2& scale [[buffer(1)]], constant int& fresh [[buffer(2)]]) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    const float2 uv = v.at.xy * scale, at = uv * p.size;
    const int2 last = int2(p.size) - 1, mid = int2(floor(at + p.jitter));
    const half4 own = now.read(uint2(clamp(mid, int2(0), last)));
    const half3 c0 = tone(own.rgb);
    half3 sum = 0, m1 = 0, m2 = 0, lo = 0, hi = 0;  // all as differences from the middle one: exact enough in half
    const half2 off = half2(float2(mid) + 0.5 - p.jitter - at);
    half n = 0, nearest = 0;
    float z = 1, back = 0;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        const uint2 q = uint2(clamp(mid + int2(x, y), int2(0), last));
        const half3 c = x == 0 && y == 0 ? half3(0) : tone(now.read(q).rgb) - c0;
        const half2 d = half2(x, y) + off;
        const half w = exp2(-4.328h * dot(d, d));
        sum += c * w; n += w; nearest = max(nearest, w);
        m1 += c; m2 += c * c; lo = min(lo, c); hi = max(hi, c);
        if (x == 0 || y == 0) { const float d = depth.read(q); z = min(z, d); back = max(back, d); }  // edges go with what is in front
    }
    const half3 fine = sum / n;
    m1 /= 9;
    half3 made = fine;
    const float4 was = p.back * float4(uv.x * 2 - 1, 1 - uv.y * 2, z, 1);
    const float w = p.b / (p.a - z);
    const float2 old = w < p.near_w ? uv : float2(was.x / was.w + 1, 1 - was.y / was.w) / 2;
    if (!fresh && all(old > 0) && all(old < 1)) {
        const float2 size = float2(kept.get_width(), kept.get_height()), o = old * size, c1 = floor(o - 0.5) + 0.5;
        const half2 f = half2(o - c1), f2 = f * f, f3 = f2 * f, wa = 0.5h * (-f3 + 2 * f2 - f), wd = 0.5h * (f3 - f2), wc = -1.5h * f3 + 2 * f2 + 0.5h * f, wb = 1 - wa - wd - wc, wm = wb + wc;
        const float2 near = (c1 + float2(wc / wm)) / size, low = (c1 - 1) / size, high = (c1 + 2) / size;
        half3 h = kept.sample(s, near, level(0)).rgb * wm.x * wm.y;
        h += kept.sample(s, float2(low.x, near.y), level(0)).rgb * wa.x * wm.y + kept.sample(s, float2(high.x, near.y), level(0)).rgb * wd.x * wm.y;
        h += kept.sample(s, float2(near.x, low.y), level(0)).rgb * wm.x * wa.y + kept.sample(s, float2(near.x, high.y), level(0)).rgb * wm.x * wd.y;
        h /= wm.x * wm.y + (wa.x + wd.x) * wm.y + wm.x * (wa.y + wd.y);
        // Something stood here that is gone (a cannibal ran past): what was gathered shows it, not what is behind. Leaves do the same
        // from frame to frame, so the old picture is not thrown away, only held closer and outweighed sooner.
        // And a body that moves by itself: on an even surface the distance is not what a still point's would have been. Its face and
        // shadows would be seen twice.
        const float then = kept.read(uint2(clamp(o, float2(0), size - 1))).a, due = was.w * w;
        const bool gone = w >= p.near_w && (then < 0.85 * due || abs(then - due) > 0.006 * due + 1.5 * (p.b / (p.a - back) - w));
        const half3 dev = (gone ? 0.3h : 1.25h) * sqrt(max(m2 / 9 - m1 * m1, 0));
        h = clamp(h - c0, max(lo, m1 - dev), min(hi, m1 + dev));
        made = mix(h, fine, gone ? 0.45h : 0.03h + 0.12h * nearest);
    }
    const half3 crisp = c0 + clamp(made + 0.35h * (made - m1), min(lo, made), max(hi, made));  // for the eye only, not kept
    return {float4(half4(crisp * crisp, own.a)), float4(float3(made + c0), min(w, 6e4))};
}
// What goes with the camera though it is further off than the hands: the player's body and legs, an axe held out. Found by
// looking at the picture before: does this place (its neighbours at the same distance with it) look more like the same place of
// the screen, or like where a still point of the world would have been? 1: goes with the camera. Half the game's size.
kernel void still(depth2d<float, access::read> depth [[texture(0)]], texture2d<float> scene [[texture(1)]], texture2d<float> before [[texture(2)]],
                  texture2d<float, access::write> out [[texture(3)]], constant P& p [[buffer(0)]], uint2 at [[thread_position_in_grid]]) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    const float2 here = (float2(at) * 2 + 1) / p.size;
    const float z = depth.read(uint2(here * p.size)), w = p.b / (p.a - z);
    if (w < p.near_w || w > 3.5) { out.write(float4(w < p.near_w), at); return; }
    const float4 was = p.back * float4(here.x * 2 - 1, 1 - here.y * 2, z, 1);
    const float2 m = float2(was.x / was.w + 1, 1 - was.y / was.w) / 2 - here;
    if (length(m * p.size) < 0.4) { out.write(float4(0), at); return; }
    float world = 0, screen = 0, n = 0;
    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
        const float2 q = here + float2(x, y) * 2 / p.size;
        if (any(q < 0) || any(q >= 1)) continue;
        const float d = p.b / (p.a - depth.read(uint2(q * p.size)));
        if (abs(d - w) > 0.12 * w) continue;
        const float3 now = sqrt(max(scene.sample(s, q, level(0)).rgb, 0));
        ++n;
        world += dot(abs(now - sqrt(max(before.sample(s, q + m, level(0)).rgb, 0))), 1);
        screen += dot(abs(now - sqrt(max(before.sample(s, q, level(0)).rgb, 0))), 1);
    }
    // Waves move by themselves and look like neither for certain: a clear answer or none, else patches of water jump about.
    out.write(float4(smoothstep(0.75f, 0.5f, (screen + 0.02f * n) / (world + 0.02f * n))), at);
}
// Hands seen through water have no distance of their own, only the surface has: the answers above change from wave to wave
// there. Evened out among neighbours on the same surface, so that the picture bends softly where it would tear.
kernel void soften(depth2d<float, access::read> depth [[texture(0)]], texture2d<float, access::read> in [[texture(1)]],
                   texture2d<float, access::write> out [[texture(2)]], constant P& p [[buffer(0)]], constant int& step [[buffer(1)]], uint2 at [[thread_position_in_grid]]) {
    const int2 last = int2(in.get_width(), in.get_height()) - 1;
    const uint2 deep = uint2(p.size) - 1;
    const float w = p.b / (p.a - depth.read(min(at * 2, deep)));
    if (w < p.near_w || w > 3.5) { out.write(in.read(at), at); return; }
    float sum = 0, n = 0;
    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
        const uint2 q = uint2(clamp(int2(at) + int2(x, y) * step, int2(0), last));
        const float d = p.b / (p.a - depth.read(min(q * 2, deep)));
        if (d < p.near_w || abs(d - w) > 0.03 * w * float(max(abs(x), abs(y)) * step + 1)) continue;
        const float k = 1 / float(1 + x * x + y * y);
        sum += k * in.read(q).r; n += k;
    }
    out.write(float4(sum / max(n, 1e-3f)), at);
}
// The picture between two: a still point of the world seen at `at` now was `way` further one frame ago. Looked for is the point
// that passed this pixel `part` of a frame ago. What only the earlier picture shows (the edge the camera turns away from, the
// ground behind a trunk) comes from there. Things that move by themselves stand as they are now.
float2 way(float2 at, depth2d<float, access::read> depth, texture2d<float> still, constant P& p) {
    const float z = depth.read(uint2(clamp(at, 0.f, 0.9999f) * p.size));
    const float w = p.b / (p.a - z);
    constexpr sampler l(filter::linear, address::clamp_to_edge);
    if (w < p.near_w) return 0;
    const float2 here = at - p.jitter / p.size;
    const float4 was = p.back * float4(here.x * 2 - 1, 1 - here.y * 2, z, 1);
    const float2 m = float2(was.x / was.w + 1, 1 - was.y / was.w) / 2 - here;
    return w < 3.5 ? m * (1 - still.sample(l, at, level(0)).r) * smoothstep(p.near_w, 1.3f * p.near_w, w) : m;  // water comes nearer than the hands' limit: no step there
}
// The game's last copy turns the scene over and writes it for an sRGB screen; this one takes its place.
float4 shown(float4 c) {
    const float3 l = saturate(c.rgb);
    return float4(select(1.055 * pow(l, 1 / 2.4) - 0.055, 12.92 * l, l <= 0.0031308), 1);
}
// Between the points, as crisp as the frames beside it: a plain mix of four is softer, and crisp and soft in turns is a flicker.
// Cubic, the four corners left out, never far past what is around. sharp: measured, so that both have the same contrast between
// neighbours: a picture that was stretched has less to lose than one drawn point for point.
float3 crisp(texture2d<float> t, float2 at, float2 size, float sharp) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    const float A = -sharp;
    const float2 o = at * size, c = floor(o - 0.5) + 0.5, f = o - c, f2 = f * f, f3 = f2 * f;
    const float2 wa = A * (f3 - 2 * f2 + f), wd = A * (f2 - f3), wb = (A + 2) * f3 - (A + 3) * f2 + 1, wc = 1 - wa - wb - wd, wm = wb + wc;
    const float2 near = (c + wc / wm) / size, low = (c - 1) / size, high = (c + 2) / size;
    const float3 m = t.sample(s, near, level(0)).rgb, l = t.sample(s, float2(low.x, near.y), level(0)).rgb, r = t.sample(s, float2(high.x, near.y), level(0)).rgb,
                 u = t.sample(s, float2(near.x, low.y), level(0)).rgb, d = t.sample(s, float2(near.x, high.y), level(0)).rgb;
    const float3 sum = (m * wm.x * wm.y + (l * wa.x + r * wd.x) * wm.y + (u * wa.y + d * wd.y) * wm.x) / (wm.x * wm.y + (wa.x + wd.x) * wm.y + wm.x * (wa.y + wd.y));
    return clamp(sum, min(m, min(min(l, r), min(u, d))) * 0.8, max(m, max(max(l, r), max(u, d))) * 1.2);
}
fragment float4 middle(V v [[stage_in]], texture2d<float> scene [[texture(0)]], texture2d<float> before [[texture(1)]], texture2d<float> whole [[texture(2)]],
                       depth2d<float, access::read> depth [[texture(3)]], texture2d<float> still [[texture(4)]], constant P& p [[buffer(0)]], constant float& part [[buffer(1)]]) {
    constexpr sampler s(filter::linear, address::clamp_to_edge);
    const float2 size = float2(whole.get_width(), whole.get_height()), here = float2(v.at.x, size.y - v.at.y), at = here / size;
    const float4 full = whole.read(uint2(here));
    if (any(abs(full.rgb - scene.read(uint2(here)).rgb) > 0.002)) return shown(full);
    float2 from = at, m = 0;
    bool by_hand = false;  // a hand, or what goes with the camera like one, came in the way
    for (int i = 0; i < 3; ++i) { m = way(from, depth, still, p); by_hand = by_hand || all(m == 0); from = at - part * m; }
    const float2 off = (from + part * way(from, depth, still, p) - at) * size, old = at + (1 - part) * m;
    const bool hidden = dot(off, off) > 2.25 || any(from < 0) || any(from > 1);
    if (hidden && all(old >= 0) && all(old <= 1)) {
        // Beside a hand that moves (swimming, a blow) the earlier picture shows the hand itself there: then rather what is here now.
        const float4 then = before.sample(s, old, level(0));
        const float3 d = abs(sqrt(max(then.rgb, 0)) - sqrt(max(full.rgb, 0)));
        for (int i = 0; i < 4; ++i) by_hand = by_hand || all(way(at + float2(i % 2 ? 16 : -16, i / 2 ? 16 : -16) / size, depth, still, p) == 0);
        return shown(by_hand && max(d.r, max(d.g, d.b)) > 0.04 ? full : then);
    }
    return shown(float4(crisp(scene, from, size, p.sharp), 1));
})";

id<MTLTexture> TextureOf(void* image) {
    __unsafe_unretained id<MTLTexture> r = nil;
    if (image && g_get_texture) g_get_texture(image, &r);
    return r;
}

template <class T> T Symbol(const char* name) {
    if (void* p = dlsym(RTLD_DEFAULT, name)) return reinterpret_cast<T>(p);
    for (const char* lib : {"libMoltenVK.dylib", "/opt/homebrew/lib/libMoltenVK.dylib", "/usr/local/lib/libMoltenVK.dylib"})
        if (void* h = dlopen(lib, RTLD_NOLOAD | RTLD_LAZY)) if (void* p = dlsym(h, name)) return reinterpret_cast<T>(p);
    return nullptr;
}

}  // namespace
bool FxReady(void* phys, void* queue) {
    static int state = 0;  // 1 ready, -1 cannot
    if (state) return state > 0;
    state = -1;
#if TARGET_OS_IPHONE
    auto device_of = vkGetMTLDeviceMVK;
    auto queue_of = vkGetMTLCommandQueueMVK;
    g_get_texture = vkGetMTLTextureMVK;
#else
    auto device_of = Symbol<void (*)(void*, id<MTLDevice> __unsafe_unretained*)>("vkGetMTLDeviceMVK");
    auto queue_of = Symbol<void (*)(void*, id<MTLCommandQueue> __unsafe_unretained*)>("vkGetMTLCommandQueueMVK");
    g_get_texture = Symbol<GetTexture>("vkGetMTLTextureMVK");
#endif
    if (!device_of || !queue_of || !g_get_texture) { Log("upscale: MoltenVK does not give its Metal objects"); return false; }
    __unsafe_unretained id<MTLDevice> d = nil;
    __unsafe_unretained id<MTLCommandQueue> q = nil;
    device_of(phys, &d);
    queue_of(queue, &q);
    g_device = d; g_queue = q;
    NSError* e = nil;
    id<MTLLibrary> lib = g_library = [g_device newLibraryWithSource:@(kKernel) options:nil error:&e];
    if (lib) g_motion_pipeline = [g_device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"motion"] error:&e];
    if (!g_motion_pipeline) { Log("upscale: %s", e.localizedDescription.UTF8String); return false; }
    state = 1;
    return true;
}

namespace {
bool ScalerReady(id<MTLTexture> color, id<MTLTexture> depth, id<MTLTexture> out, bool& fresh) {
    if (g_scaler && g_scaler.inputWidth == color.width && g_scaler.inputHeight == color.height && g_scaler.outputWidth == out.width && g_scaler.outputHeight == out.height)
        return true;
    static bool failed = false;
    if (failed) return false;
    MTLFXTemporalScalerDescriptor* d = [MTLFXTemporalScalerDescriptor new];
    d.colorTextureFormat = color.pixelFormat;
    d.depthTextureFormat = depth.pixelFormat;
    d.motionTextureFormat = MTLPixelFormatRG16Float;
    d.outputTextureFormat = out.pixelFormat;
    d.inputWidth = color.width; d.inputHeight = color.height;
    d.outputWidth = out.width; d.outputHeight = out.height;
    d.autoExposureEnabled = NO;
    if ([MTLFXTemporalScalerDescriptor supportsDevice:g_device]) g_scaler = [d newTemporalScalerWithDevice:g_device];
    Log("upscale: %lux%lu -> %lux%lu, colour %lu, depth %lu, out %lu, usages %lx %lx %lx (has %lx %lx %lx), tracking %lu %lu heap %d: %s",
        (unsigned long)color.width, (unsigned long)color.height, (unsigned long)out.width, (unsigned long)out.height, (unsigned long)color.pixelFormat,
        (unsigned long)depth.pixelFormat, (unsigned long)out.pixelFormat, (unsigned long)g_scaler.colorTextureUsage, (unsigned long)g_scaler.depthTextureUsage,
        (unsigned long)g_scaler.outputTextureUsage, (unsigned long)color.usage, (unsigned long)depth.usage, (unsigned long)out.usage,
        (unsigned long)color.hazardTrackingMode, (unsigned long)out.hazardTrackingMode, color.heap != nil, g_scaler ? "ready" : "failed");
    MTLRenderPipelineDescriptor* r = [MTLRenderPipelineDescriptor new];
    r.vertexFunction = [g_library newFunctionWithName:@"whole"];
    r.fragmentFunction = [g_library newFunctionWithName:@"sharpen"];
    r.colorAttachments[0].pixelFormat = out.pixelFormat;
    NSError* e = nil;
    g_sharpen = [g_device newRenderPipelineStateWithDescriptor:r error:&e];
    if (e) Log("upscale: %s", e.localizedDescription.UTF8String);
    if (!g_scaler || !g_sharpen) { failed = true; return false; }
    MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG16Float width:color.width height:color.height mipmapped:NO];
    t.usage = MTLTextureUsageShaderWrite | g_scaler.motionTextureUsage;
    t.storageMode = MTLStorageModePrivate;
    g_motion = [g_device newTextureWithDescriptor:t];
    t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:out.pixelFormat width:out.width height:out.height mipmapped:NO];
    t.usage = g_scaler.outputTextureUsage | MTLTextureUsageShaderRead;
    t.storageMode = MTLStorageModePrivate;
    g_result = [g_device newTextureWithDescriptor:t];
    fresh = true;
    return true;
}

}  // namespace
bool FxRun(void* color_image, void* depth_image, void* out_image, const FxFrame& p, bool reset, bool time_it) {
    @autoreleasepool {
        bool fresh = false;
        id<MTLTexture> color = TextureOf(color_image), depth = TextureOf(depth_image), out = TextureOf(out_image);
        if (!color || !depth || !out || !ScalerReady(color, depth, out, fresh)) return false;
        id<MTLCommandBuffer> b = [g_queue commandBuffer];
        id<MTLComputeCommandEncoder> e = [b computeCommandEncoder];
        [e setComputePipelineState:g_motion_pipeline];
        [e setTexture:depth atIndex:0];
        [e setTexture:g_motion atIndex:1];
        [e setBytes:&p length:sizeof p atIndex:0];
        [e dispatchThreads:MTLSizeMake(color.width, color.height, 1) threadsPerThreadgroup:MTLSizeMake(16, 8, 1)];
        [e endEncoding];
        g_scaler.colorTexture = color;
        g_scaler.depthTexture = depth;
        g_scaler.motionTexture = g_motion;
        g_scaler.outputTexture = g_result;
        g_scaler.jitterOffsetX = g_fx[0] * p.jitter.x;
        g_scaler.jitterOffsetY = g_fx[1] * p.jitter.y;
        g_scaler.motionVectorScaleX = g_fx[2];
        g_scaler.motionVectorScaleY = g_fx[2];
        g_scaler.depthReversed = NO;
        g_scaler.reset = reset || fresh;
        [g_scaler encodeToCommandBuffer:b];
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = out;
        pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        id<MTLRenderCommandEncoder> last = [b renderCommandEncoderWithDescriptor:pass];
        [last setRenderPipelineState:g_sharpen];
        [last setFragmentTexture:g_result atIndex:0];
        [last setFragmentBytes:&g_fx[4] length:4 atIndex:0];
        [last drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [last endEncoding];
        static const bool timed = getenv("FOREST_UP_TIME") != nullptr;
        if (timed && time_it) [b addCompletedHandler:^(id<MTLCommandBuffer> d) { Log("upscale: %.2f ms on the GPU", (d.GPUEndTime - d.GPUStartTime) * 1000); }];
        [b commit];
    }
    return true;
}
bool FxGather(void* color_image, void* depth_image, void* out_image, const FxFrame& p, bool reset, bool time_it) {
    @autoreleasepool {
        id<MTLTexture> color = TextureOf(color_image), depth = TextureOf(depth_image), out = TextureOf(out_image);
        static id<MTLRenderPipelineState> state;
        static id<MTLTexture> kept[2];
        static int n = 0;
        static bool failed = false;
        if (!color || !depth || !out || failed) return false;
        if (!state) {
            MTLRenderPipelineDescriptor* r = [MTLRenderPipelineDescriptor new];
            r.vertexFunction = [g_library newFunctionWithName:@"whole"];
            r.fragmentFunction = [g_library newFunctionWithName:@"gather"];
            r.colorAttachments[0].pixelFormat = out.pixelFormat;
            r.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;  // the distance in alpha
            NSError* e = nil;
            state = [g_device newRenderPipelineStateWithDescriptor:r error:&e];
            Log("upscale: frames gathered: %s", state ? "ready" : e.localizedDescription.UTF8String);
        }
        if (!kept[0] || kept[0].width != out.width || kept[0].height != out.height) {
            MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:out.width height:out.height mipmapped:NO];
            t.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            t.storageMode = MTLStorageModePrivate;
            for (auto& k : kept) k = [g_device newTextureWithDescriptor:t];
            reset = true;
        }
        if (!state || !kept[0] || !kept[1]) { failed = true; return false; }
        n ^= 1;
        id<MTLCommandBuffer> b = [g_queue commandBuffer];
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = out;
        pass.colorAttachments[1].texture = kept[n];
        for (int i = 0; i < 2; ++i) { pass.colorAttachments[i].loadAction = MTLLoadActionDontCare; pass.colorAttachments[i].storeAction = MTLStoreActionStore; }
        id<MTLRenderCommandEncoder> e = [b renderCommandEncoderWithDescriptor:pass];
        const simd_float2 scale = simd_make_float2(1.f / float(out.width), 1.f / float(out.height));
        const int fresh = reset;
        [e setRenderPipelineState:state];
        id<MTLTexture> in[] = {color, depth, kept[n ^ 1]};
        [e setFragmentTextures:in withRange:NSMakeRange(0, 3)];
        [e setFragmentBytes:&p length:sizeof p atIndex:0];
        [e setFragmentBytes:&scale length:sizeof scale atIndex:1];
        [e setFragmentBytes:&fresh length:sizeof fresh atIndex:2];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
        static const bool timed = getenv("FOREST_UP_TIME") != nullptr;
        if (timed || time_it) [b addCompletedHandler:^(id<MTLCommandBuffer> d) { Log("upscale: %.2f ms on the GPU for gathering", (d.GPUEndTime - d.GPUStartTime) * 1000); }];
        [b commit];
    }
    return true;
}
int g_fx_dump = 0;
namespace {
// Tests (`fxdump N` in input_now): what the next N pictures in between are made of, as files for tests/middle.mm.
void Dump(id<MTLCommandBuffer> b, id<MTLTexture> t, const char* name, int n) {
    const bool d = t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8 || t.pixelFormat == MTLPixelFormatDepth32Float;
    const NSUInteger row = t.width * (d ? 4 : 8);
    id<MTLBuffer> to = [g_device newBufferWithLength:row * t.height options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> e = [b blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(t.width, t.height, 1)
              toBuffer:to destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:0
               options:t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8 ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone];
    [e endEncoding];
    const std::string file = "fx" + std::to_string(n) + "_" + name + "_" + std::to_string(t.width) + "x" + std::to_string(t.height) + ".raw";
    [b addCompletedHandler:^(id<MTLCommandBuffer>) { if (FILE* f = fopen(file.c_str(), "wb")) { fwrite(to.contents, 1, to.length, f); fclose(f); } }];
}
}
bool FxMiddle(void* scene_image, void* before_image, void* whole_image, void* depth_image, void* out_image, const FxFrame& p, float part, bool first, bool time_it) {
    @autoreleasepool {
        id<MTLTexture> scene = TextureOf(scene_image), before = TextureOf(before_image), whole = TextureOf(whole_image), depth = TextureOf(depth_image), out = TextureOf(out_image);
        if (!scene || !before || !whole || !depth || !out) return false;
        static id<MTLRenderPipelineState> state;
        static bool failed = false;
        if (failed) return false;
        if (!state) {
            MTLRenderPipelineDescriptor* r = [MTLRenderPipelineDescriptor new];
            r.vertexFunction = [g_library newFunctionWithName:@"whole"];
            r.fragmentFunction = [g_library newFunctionWithName:@"middle"];
            r.colorAttachments[0].pixelFormat = out.pixelFormat;
            NSError* e = nil;
            state = [g_device newRenderPipelineStateWithDescriptor:r error:&e];
            Log("smooth: pictures in between, %lux%lu: %s", (unsigned long)out.width, (unsigned long)out.height, state ? "ready" : e.localizedDescription.UTF8String);
            if (!state) { failed = true; return false; }
        }
        id<MTLCommandBuffer> b = [g_queue commandBuffer];
        if (g_fx_dump > 0) {
            static int n = 0;
            --g_fx_dump;
            Dump(b, scene, "scene", n); Dump(b, before, "before", n); Dump(b, whole, "whole", n); Dump(b, depth, "depth", n);
            if (FILE* f = fopen(("fx" + std::to_string(n) + "_p.raw").c_str(), "wb")) { fwrite(&p, sizeof p, 1, f); fclose(f); }
            Log("smooth: picture %d written for tests, part %.2f", n++, part);
        }
        const NSUInteger sw = (NSUInteger(p.size.x) + 1) / 2, sh = (NSUInteger(p.size.y) + 1) / 2;
        static id<MTLTexture> still;
        if (!still || still.width != sw || still.height != sh) {
            MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm width:sw height:sh mipmapped:NO];
            t.storageMode = MTLStorageModePrivate;
            t.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
            still = [g_device newTextureWithDescriptor:t];
        }
        static id<MTLComputePipelineState> finder = [g_device newComputePipelineStateWithFunction:[g_library newFunctionWithName:@"still"] error:nil];
        if (!still || !finder) { failed = true; return false; }
        static id<MTLTexture> rough;
        static id<MTLComputePipelineState> soften = [g_device newComputePipelineStateWithFunction:[g_library newFunctionWithName:@"soften"] error:nil];
        if (!rough || rough.width != sw || rough.height != sh) {
            MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm width:sw height:sh mipmapped:NO];
            t.storageMode = MTLStorageModePrivate;
            t.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
            rough = [g_device newTextureWithDescriptor:t];
        }
        if (!rough || !soften) { failed = true; return false; }
        if (first) {  // two pictures in between: the same answer for both
            id<MTLComputeCommandEncoder> c = [b computeCommandEncoder];
            [c setComputePipelineState:finder];
            id<MTLTexture> look[] = {depth, scene, before, still};
            [c setTextures:look withRange:NSMakeRange(0, 4)];
            [c setBytes:&p length:sizeof p atIndex:0];
            [c dispatchThreads:MTLSizeMake(sw, sh, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            [c setComputePipelineState:soften];
            for (int step : {2, 6}) {  // there and back
                id<MTLTexture> way[] = {depth, step == 2 ? still : rough, step == 2 ? rough : still};
                [c setTextures:way withRange:NSMakeRange(0, 3)];
                [c setBytes:&step length:sizeof step atIndex:1];
                [c dispatchThreads:MTLSizeMake(sw, sh, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            }
            [c endEncoding];
        }
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = out;
        pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        id<MTLRenderCommandEncoder> e = [b renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:state];
        id<MTLTexture> in[] = {scene, before, whole, depth, still};
        [e setFragmentTextures:in withRange:NSMakeRange(0, 5)];
        [e setFragmentBytes:&p length:sizeof p atIndex:0];
        [e setFragmentBytes:&part length:sizeof part atIndex:1];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
        if (time_it) [b addCompletedHandler:^(id<MTLCommandBuffer> d) { Log("smooth: %.2f ms on the GPU for a picture in between", (d.GPUEndTime - d.GPUStartTime) * 1000); }];
        [b commit];
    }
    return true;
}
#endif
