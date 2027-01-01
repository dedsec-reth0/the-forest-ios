#include "metalwatch.h"
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>
namespace native { void Log(const char* fmt, ...); }
int g_list_passes = 0;
namespace {
std::mutex g_mutex;
double g_total = 0, g_frames_shown = 0, g_busy = 0, g_until = 0, g_shown = 0, g_second_busy = 0, g_second_at = 0;
std::vector<double> g_gaps;
int g_second_frames = 0, g_drawn = 0, g_screen_n = 0;
double g_screen_ms = 0;  // buffers that paint onto the screen, since the last report
std::atomic<double> g_ms{0};
std::atomic<double> g_hold{0};
std::atomic<unsigned> g_held{0};  // pictures presented with a minimum time: 0 in the log means the hook is not reached
float g_odd = 0.5;  // a running average
void (*g_commit)(id, SEL);
void (*g_present)(id, SEL);
id (*g_render)(id, SEL, MTLRenderPassDescriptor*);
id (*g_blit)(id, SEL);
id (*g_compute)(id, SEL);
id (*g_compute_type)(id, SEL, MTLDispatchType);
id (*g_compute_with)(id, SEL, id);
id (*g_blit_with)(id, SEL, id);
void Attachment(std::string& line, const char* name, MTLRenderPassAttachmentDescriptor* a) {
    if (!a.texture) return;
    const char* load[] = {"-", "load", "clear"};
    const char* store[] = {"-", "store", "resolve", "store+resolve", "?", "?"};
    char b[160];
    snprintf(b, sizeof b, " | %s %p %zux%zu f%d %s/%s", name, a.texture, size_t(a.texture.width), size_t(a.texture.height), int(a.texture.pixelFormat), load[a.loadAction], store[a.storeAction]);
    line += b;
}
// What a pass keeps of each attachment is decided when it ends (MoltenVK begins every pass with "not known yet").
//
// DXVK keeps depth and stencil after every pass, 3 MB each time at 1176x540, though the lights, the water and the effects
// only test against them. A pass that loaded them and never had a state that writes leaves the memory as it was, so
// nothing needs to be written back. FOREST_KEEP_DEPTH=1: as before.
const char* const kStore[] = {"drop", "store", "resolve", "store+resolve", "?", "?"};
void (*g_store_color)(id, SEL, MTLStoreAction, NSUInteger);
void (*g_store_depth)(id, SEL, MTLStoreAction);
void (*g_store_stencil)(id, SEL, MTLStoreAction);
void (*g_set_state)(id, SEL, id);
id (*g_new_state)(id, SEL, MTLDepthStencilDescriptor*);
enum : unsigned { kDepth = 1, kStencil = 2 };
std::unordered_map<const void*, unsigned> g_state_writes;  // depth-stencil state -> what it writes; under g_state_mutex
std::mutex g_state_mutex;
struct Pass { const void* encoder; unsigned loaded, written; };
thread_local Pass g_pass;  // a thread fills one encoder at a time
bool Untouched(id self, unsigned what) { return g_pass.encoder == (__bridge const void*)self && (g_pass.loaded & what) && !(g_pass.written & what); }
id NewState(id self, SEL sel, MTLDepthStencilDescriptor* d) {
    id s = g_new_state(self, sel, d);
    auto writes = [](MTLStencilDescriptor* f) {
        return f && f.writeMask && (f.stencilFailureOperation != MTLStencilOperationKeep || f.depthFailureOperation != MTLStencilOperationKeep || f.depthStencilPassOperation != MTLStencilOperationKeep);
    };
    const unsigned w = (d.depthWriteEnabled ? kDepth : 0) | (writes(d.frontFaceStencil) || writes(d.backFaceStencil) ? kStencil : 0);
    std::lock_guard<std::mutex> l(g_state_mutex);
    g_state_writes[(__bridge const void*)s] = w;
    return s;
}
void SetState(id self, SEL sel, id state) {
    if (g_pass.encoder == (__bridge const void*)self) {
        std::lock_guard<std::mutex> l(g_state_mutex);
        const auto it = g_state_writes.find((__bridge const void*)state);
        g_pass.written |= it == g_state_writes.end() ? kDepth | kStencil : it->second;
    }
    g_set_state(self, sel, state);
}
void StoreColor(id self, SEL sel, MTLStoreAction a, NSUInteger i) {
    if (g_list_passes > 0) native::Log("pass:   end %p: c%zu %s", self, size_t(i), kStore[a]);
    g_store_color(self, sel, a, i);
}
void StoreDepth(id self, SEL sel, MTLStoreAction a) {
    if (a == MTLStoreActionStore && Untouched(self, kDepth)) a = MTLStoreActionDontCare;
    if (g_list_passes > 0) native::Log("pass:   end %p: d %s", self, kStore[a]);
    g_store_depth(self, sel, a);
}
void StoreStencil(id self, SEL sel, MTLStoreAction a) {
    if (a == MTLStoreActionStore && Untouched(self, kStencil)) a = MTLStoreActionDontCare;
    if (g_list_passes > 0) native::Log("pass:   end %p: s %s", self, kStore[a]);
    g_store_stencil(self, sel, a);
}
template <class W, class F> void Hook(Class c, SEL sel, W with, F* was) { if (Method m = class_getInstanceMethod(c, sel)) *was = reinterpret_cast<F>(method_setImplementation(m, reinterpret_cast<IMP>(with))); }
// A buffer that paints onto the screen's own picture first waits until the screen lets go of it (15 ms on the test phone for one
// quad), and the GPU is idle meanwhile: its time is no work and is reported by itself.
std::atomic<const void*> g_screens[4];  // the last pictures the screen gave out
const char kToScreen = 0;
bool OnScreen(id t) {
    for (const auto& s : g_screens) if (t && s == (__bridge const void*)t) return true;
    return false;
}
id Render(id self, SEL sel, MTLRenderPassDescriptor* d) {
    if (OnScreen(d.colorAttachments[0].texture)) objc_setAssociatedObject(self, &kToScreen, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (g_list_passes > 0) {
        std::string line = "pass: render";
        for (int i = 0; i < 8; ++i) Attachment(line, "c", d.colorAttachments[i]);
        Attachment(line, "d", d.depthAttachment); Attachment(line, "s", d.stencilAttachment);
        native::Log("%s", line.c_str());
    }
    id e = g_render(self, sel, d);
    static std::once_flag once;
    if (e) std::call_once(once, [&] {
        const Class c = [e class];
        Hook(c, @selector(setColorStoreAction:atIndex:), StoreColor, &g_store_color);
        Hook(c, @selector(setDepthStoreAction:), StoreDepth, &g_store_depth);
        Hook(c, @selector(setStencilStoreAction:), StoreStencil, &g_store_stencil);
        Hook(c, @selector(setDepthStencilState:), SetState, &g_set_state);
    });
    auto loaded = [](MTLRenderPassAttachmentDescriptor* a) { return a.texture && a.loadAction == MTLLoadActionLoad; };
    static const bool keep = getenv("FOREST_KEEP_DEPTH") != nullptr;
    g_pass = {(__bridge const void*)e, keep ? 0 : (loaded(d.depthAttachment) ? kDepth : 0) | (loaded(d.stencilAttachment) ? kStencil : 0), 0};
    return e;
}
void SayBlit() {
    std::string line = "pass: blit";
    NSArray<NSString*>* at = [NSThread callStackSymbols];
    for (NSUInteger i = 2; i < at.count && i < 9; ++i) { line += " < "; const std::string one = at[i].UTF8String; line += one.substr(std::min<size_t>(59, one.size()), 60); }
    native::Log("%s", line.c_str());
}
id Blit(id self, SEL sel) { if (g_list_passes > 0) SayBlit(); return g_blit(self, sel); }
id Compute(id self, SEL sel) { if (g_list_passes > 0) native::Log("pass: compute"); return g_compute(self, sel); }
id ComputeType(id self, SEL sel, MTLDispatchType t) { if (g_list_passes > 0) native::Log("pass: compute"); return g_compute_type(self, sel, t); }
id ComputeWith(id self, SEL sel, id d) { if (g_list_passes > 0) native::Log("pass: compute"); return g_compute_with(self, sel, d); }
id BlitWith(id self, SEL sel, id d) { if (g_list_passes > 0) SayBlit(); return g_blit_with(self, sel, d); }
typedef void (*BufBuf)(id, SEL, id<MTLBuffer>, NSUInteger, id<MTLBuffer>, NSUInteger, NSUInteger);
typedef void (*BufTex)(id, SEL, id<MTLBuffer>, NSUInteger, NSUInteger, NSUInteger, MTLSize, id<MTLTexture>, NSUInteger, NSUInteger, MTLOrigin, MTLBlitOption);
typedef void (*TexTex)(id, SEL, id<MTLTexture>, NSUInteger, NSUInteger, MTLOrigin, MTLSize, id<MTLTexture>, NSUInteger, NSUInteger, MTLOrigin);
BufBuf g_buf_buf; BufTex g_buf_tex; TexTex g_tex_tex;
void LogBufBuf(id self, SEL sel, id<MTLBuffer> a, NSUInteger ao, id<MTLBuffer> b, NSUInteger bo, NSUInteger n) {
    if (g_list_passes > 0) native::Log("pass:   buffer %p+%zu -> %p+%zu, %zu bytes, of %zu", a, size_t(ao), b, size_t(bo), size_t(n), size_t(b.length));
    g_buf_buf(self, sel, a, ao, b, bo, n);
}
void LogBufTex(id self, SEL sel, id<MTLBuffer> a, NSUInteger ao, NSUInteger row, NSUInteger image, MTLSize z, id<MTLTexture> t, NSUInteger slice, NSUInteger level, MTLOrigin o, MTLBlitOption opt) {
    if (g_list_passes > 0) native::Log("pass:   buffer -> texture %p %zux%zu f%d mip %zu, %zux%zu", t, size_t(t.width), size_t(t.height), int(t.pixelFormat), size_t(level), size_t(z.width), size_t(z.height));
    g_buf_tex(self, sel, a, ao, row, image, z, t, slice, level, o, opt);
}
void LogTexTex(id self, SEL sel, id<MTLTexture> a, NSUInteger as, NSUInteger al, MTLOrigin ao, MTLSize z, id<MTLTexture> t, NSUInteger slice, NSUInteger level, MTLOrigin o) {
    if (g_list_passes > 0) native::Log("pass:   texture %p f%d -> %p f%d, %zux%zu", a, int(a.pixelFormat), t, int(t.pixelFormat), size_t(z.width), size_t(z.height));
    g_tex_tex(self, sel, a, as, al, ao, z, t, slice, level, o);
}
id (*g_next)(id, SEL);
void Commit(id<MTLCommandBuffer> self, SEL sel) {
    const bool to_screen = objc_getAssociatedObject(self, &kToScreen) != nil;
    [self addCompletedHandler:^(id<MTLCommandBuffer> b) {
        std::lock_guard<std::mutex> l(g_mutex);
        if (to_screen) { g_screen_ms += (b.GPUEndTime - b.GPUStartTime) * 1000; ++g_screen_n; return; }
        // Command buffers overlap: only the time not yet counted.
        const double from = std::max(b.GPUStartTime, g_until), to = b.GPUEndTime;
        if (to > from) { g_busy += to - from; g_total += to - from; g_second_busy += to - from; g_until = to; }
    }];
    g_commit(self, sel);
}
void Present(id<CAMetalDrawable> self, SEL sel) {
    static thread_local bool inside = false;
    const double hold = g_hold;
    if (inside || hold <= 0) { g_present(self, sel); return; }
    inside = true;
    ++g_held;
    [self presentAfterMinimumDuration:hold];
    inside = false;
}
std::atomic<unsigned> g_extra;  // pictures in between (upscale.h)
id Next(id self, SEL sel) {
    if (g_list_passes > 0) { --g_list_passes; native::Log("pass: ==== next picture"); }
    { std::lock_guard<std::mutex> l(g_mutex); ++g_frames_shown; ++g_drawn; }  // counted here: a hidden window shows nothing
    id<CAMetalDrawable> d = g_next(self, sel);
    if (d) { static std::atomic<unsigned> n; g_screens[n++ % 4] = (__bridge const void*)d.texture; }
#if !TARGET_OS_SIMULATOR
    static std::once_flag once;
    if (d) std::call_once(once, [&] { if (Method m = class_getInstanceMethod([d class], @selector(present))) g_present = reinterpret_cast<void (*)(id, SEL)>(method_setImplementation(m, reinterpret_cast<IMP>(Present))); });
    [d addPresentedHandler:^(id<MTLDrawable> shown) {
        const double at = shown.presentedTime;
        if (at <= 0) return;  // never came on the screen
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_shown > 0 && at > g_shown) {
            g_gaps.push_back((at - g_shown) * 1000);
            g_odd += (float(int((at - g_shown) * 120 + 0.5) & 1) - g_odd) / 60;
        }
        g_shown = at;
        ++g_second_frames;
        if (at - g_second_at > 1) { static unsigned extra = 0; const unsigned e = g_extra; g_ms = g_second_busy * 1000 / std::max(1, int(g_second_frames) - int(e - extra)); extra = e; g_second_at = at; g_second_busy = 0; g_second_frames = 0; }
    }];
#endif
    return d;
}
}
void WatchMetal() {
    static bool done = false;
    if (done) return;
    done = true;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandBuffer> b = [[device newCommandQueue] commandBuffer];
    if (!b) return;
    const Class c = [b class];
    Hook(c, @selector(commit), Commit, &g_commit);
    Hook([CAMetalLayer class], @selector(nextDrawable), Next, &g_next);
    Hook([device class], @selector(newDepthStencilStateWithDescriptor:), NewState, &g_new_state);  // before MoltenVK makes its first
    Hook(c, @selector(renderCommandEncoderWithDescriptor:), Render, &g_render);
    if (!getenv("FOREST_PASSES")) return;
    Hook(c, @selector(blitCommandEncoder), Blit, &g_blit);
    Hook(c, @selector(blitCommandEncoderWithDescriptor:), BlitWith, &g_blit_with);
    id<MTLBlitCommandEncoder> e = [b blitCommandEncoder];
    const Class bc = [e class];
    [e endEncoding];
    Hook(bc, @selector(copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:), LogBufBuf, &g_buf_buf);
    Hook(bc, @selector(copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:options:), LogBufTex, &g_buf_tex);
    Hook(bc, @selector(copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:), LogTexTex, &g_tex_tex);
    Hook(c, @selector(computeCommandEncoder), Compute, &g_compute);
    Hook(c, @selector(computeCommandEncoderWithDispatchType:), ComputeType, &g_compute_type);
    Hook(c, @selector(computeCommandEncoderWithDescriptor:), ComputeWith, &g_compute_with);
}
std::string MetalReport() {
    std::vector<double> gaps;
    double busy, screen;
    int drawn;
    { std::lock_guard<std::mutex> l(g_mutex); gaps.swap(g_gaps); busy = g_busy; g_busy = 0; screen = g_screen_ms / std::max(g_screen_n, 1); g_screen_ms = 0; g_screen_n = 0; static unsigned extra = 0; const unsigned e = g_extra; drawn = std::max(g_drawn - int(e - extra), 1); extra = e; g_drawn = 0; }
    if (gaps.empty()) { char b[96]; snprintf(b, sizeof b, "GPU busy %.1f ms a frame, no frame came on the screen", busy * 1000 / drawn); return b; }
    // How long each picture stayed, in 120ths of a second: even numbers of one kind are smooth, a mixture is seen as jerks.
    int kinds[9] = {};
    double all = 0, worst = 0, uneven = 0;
    for (size_t i = 0; i < gaps.size(); ++i) {
        all += gaps[i]; worst = std::max(worst, gaps[i]);
        ++kinds[std::clamp(int(gaps[i] * 0.12 + 0.5), 0, 8)];
        if (i) uneven += std::abs(gaps[i] - gaps[i - 1]) > 4;
    }
    char line[320];
    int n = snprintf(line, sizeof line, "GPU busy %.1f ms a frame, %.0f%% of the time, and %.1f ms for the screen; %zu frames shown, %.0f%% unlike the one before, worst %.0f ms; shown for",
                     busy * 1000 / drawn, busy * 1e5 / all, screen, gaps.size(), uneven * 100 / double(gaps.size()), worst);
    for (int k = 0; k < 9; ++k) if (kinds[k]) n += snprintf(line + n, sizeof line - size_t(n), " %d%s/120 s: %d,", k, k == 8 ? "+" : "", kinds[k]);
    line[n - 1] = 0;
    return line;
}
void GpuTotals(double* busy_ms, double* frames) { std::lock_guard<std::mutex> l(g_mutex); *busy_ms = g_total * 1000; *frames = double(g_frames_shown) - g_extra; }
void ExtraPicture() { ++g_extra; }
unsigned ExtraPictures() { return g_extra; }
unsigned HeldPictures() { return g_held; }
// 40 a second needs a screen that refreshes 120 times. iOS lowers that by itself when little changes (the phone's logs: 40
// became 30 in the menu with the GPU at a fifth); a display link that asks for 120 keeps it up.
#if TARGET_OS_IPHONE
@interface ForestScreenRate : NSObject
@end
@implementation ForestScreenRate
- (void)tick:(CADisplayLink*)link {}
@end
static void AskFor120(bool yes) {
    static CADisplayLink* link;
    static bool asked = false;
    if (yes == asked) return;
    asked = yes;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!link) {
            link = [CADisplayLink displayLinkWithTarget:[ForestScreenRate new] selector:@selector(tick:)];
            link.preferredFrameRateRange = CAFrameRateRangeMake(80, 120, 120);
            [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        }
        link.paused = !yes;
    });
}
#else
static void AskFor120(bool) {}
#endif
void HoldPictures(double seconds) {
    g_hold = seconds;
    AskFor120(seconds > 0.018 && seconds < 0.028 || seconds > 0 && seconds < 0.01 || g_extra);  // 40, or more than 60
}
double OddShare() { std::lock_guard<std::mutex> l(g_mutex); return g_odd; }
double GpuBusyMs() { return g_ms; }
