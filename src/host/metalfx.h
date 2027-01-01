// MetalFX's temporal scaler (metalfx.mm) as upscale.cpp uses it: Vulkan handles in, no Direct3D and Metal types in one file.
#pragma once
#include <simd/simd.h>
struct FxFrame { simd_float4x4 back; simd_float2 size, jitter; float near_w, a, b, sharp; };  // also what the shader in metalfx.mm reads
bool FxReady(void* physical_device, void* queue);
// Between a flush of the device's commands and the next one: goes to the same Metal queue.
bool FxRun(void* color, void* depth, void* out, const FxFrame& p, bool reset, bool time_it);
// The picture halfway (UpMiddle in upscale.cpp): the scene as it was `part` of a frame before now. All images as large as
// the finished picture but the depth. `whole` has the interface drawn over `scene`; where the two differ it stands still.
// `out` is what the screen gets, turned over and in sRGB.
bool FxGather(void* color, void* depth, void* out, const FxFrame& p, bool reset, bool time_it);  // the same without MetalFX: cheaper, plainer
bool FxMiddle(void* scene, void* scene_before, void* whole, void* depth, void* out, const FxFrame& p, float part, bool first, bool time_it);
extern float g_fx[5];  // tests, `fx 1 1 1 0 0.8`: signs of the jitter and the motion, coarser textures, sharpening
extern int g_fx_dump;
