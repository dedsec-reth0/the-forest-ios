// How right the pictures in between are (metalfx.mm `middle`), from what `fxdump N` wrote: shifted by a whole frame, the
// newest picture must be the one before. Where it comes from the earlier picture itself is switched off for that.
//   clang++ -std=c++17 -O2 -fobjc-arc tests/middle.mm -framework Metal -framework Foundation -o build/middle
//   build/middle src/host/metalfx.mm <folder> <n> <out prefix>
#import <Metal/Metal.h>
#include <cstdio>
#include <fstream>
#include <regex>
#include <simd/simd.h>
#include <sstream>
#include <string>
#include <vector>
struct P { simd_float4x4 back; simd_float2 size, jitter; float near_w, a, b, sharp; };
static std::vector<char> Read(const std::string& f) { std::ifstream i(f, std::ios::binary); return {std::istreambuf_iterator<char>(i), {}}; }
int main(int, char** v) {
    std::stringstream t; t << std::ifstream(v[1]).rdbuf();
    std::string k = t.str(); const size_t from = k.find("R\"(") + 3; k = k.substr(from, k.find(")\"", from) - from);
    const bool marks = k.find("kernel void still") != std::string::npos;
    std::string whole = k;
    const std::string h = "const bool hidden = ";
    k.replace(k.find(h), h.size(), h + "false && ");
    id<MTLDevice> d = MTLCreateSystemDefaultDevice(); id<MTLCommandQueue> q = [d newCommandQueue];
    const std::string dir = std::string(v[2]) + "/fx" + v[3] + "_";
    P p; memcpy(&p, Read(dir + "p.raw").data(), sizeof p);
    const NSUInteger W = 1768, H = 810, w = NSUInteger(p.size.x), g = NSUInteger(p.size.y);
    auto tex = [&](MTLPixelFormat f, NSUInteger x, NSUInteger y, const char* n) {
        MTLTextureDescriptor* e = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:x height:y mipmapped:NO];
        e.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
        if (f == MTLPixelFormatDepth32Float) { e.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget; e.storageMode = MTLStorageModePrivate; }
        id<MTLTexture> r = [d newTextureWithDescriptor:e];
        if (n) {
            auto b = Read(dir + n + "_" + std::to_string(x) + "x" + std::to_string(y) + ".raw");
            id<MTLBuffer> u = [d newBufferWithBytes:b.data() length:b.size() options:0];
            id<MTLCommandBuffer> c = [q commandBuffer]; id<MTLBlitCommandEncoder> e2 = [c blitCommandEncoder];
            [e2 copyFromBuffer:u sourceOffset:0 sourceBytesPerRow:b.size() / y sourceBytesPerImage:0 sourceSize:MTLSizeMake(x, y, 1) toTexture:r destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [e2 endEncoding]; [c commit]; [c waitUntilCompleted];
        }
        return r;
    };
    id<MTLTexture> scene = tex(MTLPixelFormatRGBA16Float, W, H, "scene"), before = tex(MTLPixelFormatRGBA16Float, W, H, "before"), all = tex(MTLPixelFormatRGBA16Float, W, H, "whole"),
                   depth = tex(MTLPixelFormatDepth32Float, w, g, "depth"), still = tex(MTLPixelFormatR8Unorm, (w + 1) / 2, (g + 1) / 2, nullptr), rough = tex(MTLPixelFormatR8Unorm, (w + 1) / 2, (g + 1) / 2, nullptr);
    auto run = [&](const std::string& code, id<MTLTexture> a, float part) {  // a: taken for the newest and for the whole one
        NSError* e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:@(code.c_str()) options:nil error:&e];
        if (!l) { puts(e.localizedDescription.UTF8String); exit(1); }
        id<MTLCommandBuffer> b = [q commandBuffer];
        if (marks) {
            id<MTLComputeCommandEncoder> c = [b computeCommandEncoder];
            [c setComputePipelineState:[d newComputePipelineStateWithFunction:[l newFunctionWithName:@"still"] error:&e]];
            id<MTLTexture> in[] = {depth, scene, before, still}; [c setTextures:in withRange:NSMakeRange(0, 4)];
            [c setBytes:&p length:sizeof p atIndex:0];
            [c dispatchThreads:MTLSizeMake(still.width, still.height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            if (id<MTLFunction> f = [l newFunctionWithName:@"soften"]) {
                [c setComputePipelineState:[d newComputePipelineStateWithFunction:f error:&e]];
                for (int step : {2, 6}) {
                    id<MTLTexture> way[] = {depth, step == 2 ? still : rough, step == 2 ? rough : still}; [c setTextures:way withRange:NSMakeRange(0, 3)];
                    [c setBytes:&step length:sizeof step atIndex:1];
                    [c dispatchThreads:MTLSizeMake(still.width, still.height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                }
            }
            [c endEncoding];
        }
        MTLRenderPipelineDescriptor* r = [MTLRenderPipelineDescriptor new];
        r.vertexFunction = [l newFunctionWithName:@"whole"]; r.fragmentFunction = [l newFunctionWithName:@"middle"]; r.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLTexture> out = tex(MTLPixelFormatRGBA8Unorm, W, H, nullptr);
        MTLRenderPassDescriptor* s = [MTLRenderPassDescriptor renderPassDescriptor];
        s.colorAttachments[0].texture = out; s.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> c = [b renderCommandEncoderWithDescriptor:s];
        [c setRenderPipelineState:[d newRenderPipelineStateWithDescriptor:r error:&e]];
        id<MTLTexture> in[] = {a, before, a, depth, still}; [c setFragmentTextures:in withRange:NSMakeRange(0, 5)];
        [c setFragmentBytes:&p length:sizeof p atIndex:0]; [c setFragmentBytes:&part length:4 atIndex:1];
        [c drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [c endEncoding]; [b commit]; [b waitUntilCompleted];
        std::vector<uint8_t> x(W * H * 4); [out getBytes:x.data() bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
        return x;
    };
    auto save = [&](const std::vector<uint8_t>& x, const char* n) { FILE* f = fopen((std::string(v[4]) + n + ".ppm").c_str(), "wb"); fprintf(f, "P6 %lu %lu 255\n", W, H); for (size_t i = 0; i < x.size(); i += 4) fwrite(&x[i], 1, 3, f); fclose(f); };
    const auto truth = run(k, before, 0), made = run(k, scene, 1), now = run(k, scene, 0), half = run(whole, scene, 0.5f);
    auto z = Read(dir + "depth_" + std::to_string(w) + "x" + std::to_string(g) + ".raw"); const float* zs = reinterpret_cast<const float*>(z.data());
    double sum[4] = {}, none[4] = {}; size_t n[4] = {};
    std::vector<uint8_t> diff(W * H * 4);
    for (size_t y = 0; y < H; ++y) for (size_t x = 0; x < W; ++x) {
        const size_t i = (y * W + x) * 4;
        const float ww = p.b / (p.a - zs[((H - 1 - y) * g / H) * w + x * w / W]); const int c = ww < 0.9f ? 0 : ww < 2.6f ? 1 : ww < 12 ? 2 : 3;
        int e = 0, o = 0; for (int j = 0; j < 3; ++j) { e += abs(made[i + j] - truth[i + j]); o += abs(now[i + j] - truth[i + j]); }
        sum[c] += e / 3.; none[c] += o / 3.; ++n[c];
        diff[i] = uint8_t(std::min(255, e)); diff[i + 1] = uint8_t(std::min(255, o)); diff[i + 2] = c == 1 ? 90 : 0;
    }
    const char* names[] = {"under 0.9 m", "0.9-2.6 m", "2.6-12 m", "further"};
    for (int c = 0; c < 4; ++c) if (n[c]) printf("%-12s %5.1f%% of the picture: off by %.2f of 255, unmoved %.2f\n", names[c], 100. * n[c] / (W * H), sum[c] / n[c], none[c] / n[c]);
    save(truth, "_truth"); save(made, "_made"); save(now, "_now"); save(half, "_half"); save(diff, "_diff");
}
