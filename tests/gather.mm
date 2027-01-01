// What a thing that ran past leaves behind in gathered frames, and what the gathering does to grass (src/host/metalfx.mm, "gather").
// clang++ -std=c++20 -O2 -fobjc-arc -Isrc/host -o build/tests/gather tests/gather.mm -framework Metal -framework MetalFX -framework Foundation && build/tests/gather
#include "../src/host/metalfx.mm"
#include <cstdarg>
#include <cstdio>
#include <vector>
#include <random>
namespace native { void Log(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); puts(""); } }
typedef simd_float3 F3;
static const int W = 392, H = 180;
static float hash(int x, int y, int k) { uint32_t h = x * 374761393u + y * 668265263u + k * 2147483647u; h = (h ^ h >> 13) * 1274126177u; return float((h ^ h >> 16) & 0xffff) / 65535.f; }
struct Pt { F3 c; float w; };
static Pt world(float x, float y, float t, float sway) {  // in points of the small picture
    const float body = 20 + t * 5;
    if (x > body - 14 && x < body && y > 30 && y < 150) { const float k = .8 + .4 * hash(int((x - body) * .5 + 99), int(y * .5), 3); const float u = (body - 7 - x) / 7; return {F3{.30f, .13f, .09f} * k, 6.f - t * .05f - .25f * sqrtf(fmaxf(0, 1 - u * u))}; }
    x += sway * sinf(t * .7f + y * .05f);
    const int ix = floorf(x / 2.2f), iy = floorf(y / 2.6f);
    const float h = hash(ix, iy, 1);
    if (h < .45) return {F3{.02f, .025f, .02f} * (.5f + hash(ix / 6, iy / 6, 2)), 20.f};   // the dark between
    const float k = .3f + 1.2f * hash(ix, iy, 5) ;
    return {F3{.10f, .16f, .05f} * k, 6.f + 2.f * hash(ix, iy, 7)};
}
int main() {
    bool bad = false;
    g_device = MTLCreateSystemDefaultDevice(); g_queue = [g_device newCommandQueue];
    NSError* e = nil;
    g_library = [g_device newLibraryWithSource:@(kKernel) options:nil error:&e];
    if (!g_library) { puts(e.localizedDescription.UTF8String); return 1; }
    MTLRenderPipelineDescriptor* r = [MTLRenderPipelineDescriptor new];
    r.vertexFunction = [g_library newFunctionWithName:@"whole"]; r.fragmentFunction = [g_library newFunctionWithName:@"gather"];
    r.colorAttachments[0].pixelFormat = r.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
    id<MTLRenderPipelineState> st = [g_device newRenderPipelineStateWithDescriptor:r error:&e];
    auto tex = [&](MTLPixelFormat f, int w, int h) { MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
        t.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget; t.storageMode = MTLStorageModeShared; return [g_device newTextureWithDescriptor:t]; };
    for (int scale2 : {2, 3}) for (float sway : {0.f, 1.2f}) {
        const int OW = W * scale2 / 2, OH = H * scale2 / 2;
        id<MTLTexture> color = tex(MTLPixelFormatRGBA16Float, W, H), depth = tex(MTLPixelFormatDepth32Float, W, H), kept[2] = {tex(MTLPixelFormatRGBA16Float, OW, OH), tex(MTLPixelFormatRGBA16Float, OW, OH)}, out = tex(MTLPixelFormatRGBA16Float, OW, OH);
        FxFrame p = {}; p.back = matrix_identity_float4x4; p.size = simd_make_float2(W, H); p.near_w = .9f; p.a = 1.0003f; p.b = .3f;
        auto hal = [](uint32_t i, uint32_t b) { float f = 1, r = 0; for (; i; i /= b) { f /= b; r += f * (i % b); } return r; };
        std::vector<float> last; double trail = 0, tn = 0, luma = 0, flick = 0, fn = 0, err = 0, skin = 0, sn = 0;
        for (int n = 0; n < 60; ++n) {
            p.jitter = simd_make_float2(hal(n % 8 + 1, 2) - .5f, hal(n % 8 + 1, 3) - .5f);
            std::vector<__fp16> c(W * H * 4); std::vector<float> d(W * H);
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { Pt q = world(x + .5f - p.jitter.x, y + .5f - p.jitter.y, n, sway); for (int k = 0; k < 3; ++k) c[(y * W + x) * 4 + k] = q.c[k]; c[(y * W + x) * 4 + 3] = 1; d[y * W + x] = p.a - p.b / q.w; }
            [color replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:c.data() bytesPerRow:W * 8];
            [depth replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:d.data() bytesPerRow:W * 4];
            id<MTLCommandBuffer> b = [g_queue commandBuffer];
            MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = out; pass.colorAttachments[1].texture = kept[n & 1];
            pass.colorAttachments[0].storeAction = pass.colorAttachments[1].storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> en = [b renderCommandEncoderWithDescriptor:pass];
            const simd_float2 s = simd_make_float2(1.f / OW, 1.f / OH); const int fresh = !n;
            [en setRenderPipelineState:st]; id<MTLTexture> in[] = {color, depth, kept[~n & 1]};
            [en setFragmentTextures:in withRange:NSMakeRange(0, 3)];
            [en setFragmentBytes:&p length:sizeof p atIndex:0]; [en setFragmentBytes:&s length:sizeof s atIndex:1]; [en setFragmentBytes:&fresh length:4 atIndex:2];
            [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [en endEncoding]; [b commit]; [b waitUntilCompleted];
            std::vector<__fp16> o(OW * OH * 4); [out getBytes:o.data() bytesPerRow:OW * 8 fromRegion:MTLRegionMake2D(0, 0, OW, OH) mipmapLevel:0];
            std::vector<float> now(OW * OH * 3); for (size_t i = 0; i < now.size(); ++i) now[i] = sqrtf(fmaxf(o[i / 3 * 4 + i % 3], 0));
            if (n >= 20) for (int y = 40 * scale2 / 2; y < 140 * scale2 / 2; ++y) for (int x = 0; x < OW; ++x) {
                const float sx = (x + .5f) * 2 / scale2, sy = (y + .5f) * 2 / scale2, behind = 20 + n * 5 - 14 - sx;
                const float* q = &now[(y * OW + x) * 3];
                F3 ref = 0; for (int j = 0; j < 9; ++j) ref += world(sx + (j % 3 - 1) * .33f * 2 / scale2, sy + (j / 3 - 1) * .33f * 2 / scale2, n, sway).c; ref = simd_make_float3(sqrtf(ref.x / 9), sqrtf(ref.y / 9), sqrtf(ref.z / 9));
                if (behind > 1 && behind < 30) { trail += (q[0] - q[1]) - (ref.x - ref.y); luma += q[1] - ref.y; ++tn; }
                if (behind < -2 && behind > -12) { for (int k = 0; k < 3; ++k) skin += fabsf(q[k] - ref[k]); sn += 3; }
                if (behind > 80 || behind < -40) { for (int k = 0; k < 3; ++k) { flick += fabsf(q[k] - last[(y * OW + x) * 3 + k]); err += fabsf(q[k] - ref[k]); } fn += 3; }
            }
            last = now;
        }
        bad |= trail / tn > 0.005 || luma / tn > 0.01 || flick / fn > 0.0095 || err / fn > 0.036;
        printf("scale %.1f sway %.1f: pink left behind %+.4f, brightness %+.4f; grass elsewhere: change per frame %.4f, away from the truth %.4f; on the body %.4f\n", scale2 / 2., sway, trail / tn, luma / tn, flick / fn, err / fn, skin / sn);
    }
    puts(bad ? "WRONG" : "ok");
    return bad;
}
