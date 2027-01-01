// See upscale.h.
//
// One frame of the game: geometry into three G-buffer targets and the scene's colour (target 3, RGBA16F) with the scene's
// depth; lights, water, the effects, all at the game's size; then a camera for the interface clears depth only and draws
// over the finished scene; at last the scene's colour is copied into the back buffer. MetalFX runs right before that clear.
// From there the scene's colour stands for a larger texture: the interface is drawn into it, the last copy reads it.
#include "upscale.h"
#include "guest.h"
#include "win.h"
#include "metalfx.h"
#include "metalwatch.h"
#include <d3d9_interfaces.h>
#include <simd/simd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

using native::Log;
// Work on the queue in its place between the device's own commands, on DXVK's submission thread: nobody waits for it here.
namespace dxvk { void HostSubmit(IDirect3DDevice9*, IDirect3DTexture9* const*, uint32_t, std::function<void()>&&); }
namespace native { extern int g_sun_every; }  // d3d9.cpp: it asks where the camera is
bool g_up_ended = true;  // the last frame went through Finish, or had no scene
int g_smooth;  // read in UpPresent: on the iPhone the launcher chooses long after the app was loaded
int g_up_mode = getenv("FOREST_UP_MODE") ? atoi(getenv("FOREST_UP_MODE")) : 1;
namespace {
UINT g_w, g_h, g_out_w, g_out_h;                       // the game's size and the screen's; g_out_w 0: off
IDirect3DSurface9 *g_back;                             // not owned
IDirect3DTexture9* g_big;                              // the upscaled scene
IDirect3DSurface9 *g_big_surface, *g_big_depth;
IDirect3DSurface9 *g_targets[4], *g_depth;             // as the game set them
IDirect3DSurface9 *g_scene, *g_scene_depth;            // this frame's, null until the geometry pass; not owned
IDirect3DTexture9* g_scene_texture;
bool g_done, g_large;                                  // upscaled already; the target bound now is larger than the game thinks
D3DVIEWPORT9 g_view;
bool g_view_set;
float g_half[4];                                       // c255: Direct3D 9's half a pixel, by which Unity moves every vertex. As the game set it
bool g_half_set;

struct Seen { float m[16]; int n; };                   // camera matrices seen in the geometry pass
Seen g_seen[8];
int g_seen_n;
simd_float4x4 g_vp, g_vp_before;                       // rows as columns: transposed
bool g_have_before;
uint64_t g_frame;
simd_float2 g_jitter;                                  // pixels of the game's size

// Smooth motion: the scene without the interface, this frame's and the one before, and the picture in between.
IDirect3DTexture9 *g_clean[2], *g_mid[2];
IDirect3DSurface9 *g_clean_surface[2], *g_mid_surface[2];
simd_float4x4 g_cam, g_cam_before;
float g_cam_a, g_cam_b;                                // see FxFrame
int g_clean_n;                                         // frames in a row with a clean scene; the latest is in g_clean[g_clean_n & 1]
std::atomic<bool> g_fx_bad;                            // it could not be done: a plain stretch from now on
// Drawn point for point the leaves and the grass glitter at every step, so there frames are gathered as well (FOREST_EDGES, the launcher).
bool Edges() {
    static const bool on = getenv("FOREST_EDGES") && atoi(getenv("FOREST_EDGES"));  // read late, as g_smooth
    return on;
}
bool Scaling() { return g_up_mode && !g_fx_bad && (g_out_h != g_h || g_up_mode == 3 && Edges()); }

float Halton(uint32_t i, uint32_t base) {
    float f = 1, r = 0;
    for (; i; i /= base) { f /= float(base); r += f * float(i % base); }
    return r;
}

VkImage ImageOf(IDirect3DTexture9* t) {
    ID3D9VkInteropTexture* i = nullptr;
    if (!t || FAILED(t->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&i))) || !i) return VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    i->GetVulkanImageInfo(&image, nullptr, nullptr);
    i->Release();
    return image;
}
simd_float4x4 Rows(const float* m) {  // the shader's four rows
    simd_float4x4 r;
    for (int c = 0; c < 4; ++c) r.columns[c] = simd_make_float4(m[c], m[4 + c], m[8 + c], m[12 + c]);
    return r;
}

const Seen* Camera() {
    const Seen* best = nullptr;
    for (int i = 0; i < g_seen_n; ++i) if (!best || g_seen[i].n > best->n) best = &g_seen[i];
    return best;
}
// z = a - b / w along the view: from the matrix's rows, z row = a * w row, offset -b
void DepthOf(const float* m, float& a, float& b) {
    const float ww = m[12] * m[12] + m[13] * m[13] + m[14] * m[14];
    a = (m[8] * m[12] + m[9] * m[13] + m[10] * m[14]) / ww;
    b = a * m[15] - m[11];
}
IDirect3DTexture9* DepthTexture() {  // not owned
    IDirect3DTexture9* t = nullptr;
    if (!g_scene_depth || FAILED(g_scene_depth->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&t))) || !t) return nullptr;
    t->Release();
    return t;
}

// Scene colour and depth to g_big. False: nothing was done.
bool Upscale(IDirect3DDevice9* dev) {
    IDirect3DTexture9* depth_texture = DepthTexture();
    const Seen* best = Camera();
    if (!depth_texture || !best) return false;
    ID3D9VkInteropDevice* i = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&i))) || !i) return false;
    struct Free { ID3D9VkInteropDevice* i; ~Free() { i->Release(); } } free_it{i};
    VkInstance inst; VkPhysicalDevice phys; VkDevice vk; VkQueue queue; uint32_t index, family;
    i->GetVulkanHandles(&inst, &phys, &vk);
    i->GetSubmissionQueue(&queue, &index, &family);
    if (!FxReady(phys, queue)) return false;
    {
        const VkImage color = ImageOf(g_scene_texture), depth = ImageOf(depth_texture), out = ImageOf(g_big);
        if (!color || !depth || !out) return false;
        g_vp = Rows(best->m);
        FxFrame p;
        p.back = simd_mul(g_have_before ? g_vp_before : g_vp, simd_inverse(g_vp));
        p.size = simd_make_float2(g_w, g_h);
        p.jitter = g_jitter;
        DepthOf(best->m, p.a, p.b);
        p.near_w = 0.9f;
        static int mode = 0;
        const bool reset = !g_have_before || mode != g_up_mode;
        mode = g_up_mode;
        IDirect3DTexture9* const used[] = {g_scene_texture, depth_texture, g_big};
        dxvk::HostSubmit(dev, used, 3, [=, how = mode, frame = g_frame] {
            void *c = reinterpret_cast<void*>(color), *d = reinterpret_cast<void*>(depth), *o = reinterpret_cast<void*>(out);
            if (!(how == 3 ? FxGather(c, d, o, p, reset, frame % 1200 == 200) : FxRun(c, d, o, p, reset, frame % 100 == 0))) g_fx_bad = true;
        });
        g_vp_before = g_vp;
        g_have_before = true;
    }
    return true;
}

// Half a pixel of the size drawn to now. With the game's own, smaller size the last copy came out a quarter of a pixel off: every
// frame a little soft and moved, beside pictures in between that are neither, so that the picture trembled whenever the camera turned.
void HalfPixel(float out[4]) {
    memcpy(out, g_half, 16);
    if (g_large) { out[0] *= float(g_w) / float(g_out_w); out[1] *= float(g_h) / float(g_out_h); }
}
void SetHalfPixel(IDirect3DDevice9* dev) {
    float v[4];
    HalfPixel(v);
    if (g_half_set) dev->SetVertexShaderConstantF(255, v, 1);
}
void SetLargeView(IDirect3DDevice9* dev) {
    if (!g_view_set) return;
    D3DVIEWPORT9 v = g_view;
    v.X = v.X * g_out_w / g_w; v.Y = v.Y * g_out_h / g_h;
    v.Width = (g_view.X + g_view.Width) * g_out_w / g_w - v.X;
    v.Height = (g_view.Y + g_view.Height) * g_out_h / g_h - v.Y;
    dev->SetViewport(&v);
}

// Textures as sharp as the large picture needs them: the finer mip levels, which several frames together can show.
void Sharper(IDirect3DDevice9* dev, bool on) {
    float bias = on && (g_up_mode == 1 || g_up_mode == 3) && Scaling() ? std::log2(float(g_h) / float(g_out_h)) + g_fx[3] : 0;
    DWORD v;
    memcpy(&v, &bias, 4);
    for (DWORD i = 0; i < 16; ++i) dev->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, v);
}

void Finish(IDirect3DDevice9* dev) {  // the scene is complete: from here on g_big stands for it
    g_done = true;
    Sharper(dev, false);
    if (!Scaling() || !Upscale(dev)) {
        g_have_before = false;
        dev->StretchRect(g_scene, nullptr, g_big_surface, nullptr, D3DTEXF_LINEAR);
    }
    const Seen* cam = g_smooth && g_mid[0] ? Camera() : nullptr;
    if (!cam) { g_clean_n = 0; return; }
    ++g_clean_n;
    dev->StretchRect(g_big_surface, nullptr, g_clean_surface[g_clean_n & 1], nullptr, D3DTEXF_POINT);
    g_cam_before = g_cam;
    g_cam = Rows(cam->m);
    DepthOf(cam->m, g_cam_a, g_cam_b);
}
}  // namespace

void UpPresent(D3DPRESENT_PARAMETERS& pp) {
    static const UINT h = getenv("FOREST_UPSCALE") ? UINT(atoi(getenv("FOREST_UPSCALE"))) : 0;  // lines of the finished picture
    static bool read = false;
    if (!read) {
        read = true;
        if (const char* v = getenv("FOREST_SMOOTH")) g_smooth = atoi(v);
        Log("smooth: %s", g_smooth ? "a picture in between" : "off");
        if (Edges() && pp.BackBufferHeight >= h) g_up_mode = 3;
    }
    g_out_w = 0;
    if (h > 2160 || pp.BackBufferWidth < 640 || pp.MultiSampleType || pp.BackBufferHeight >= h && !g_smooth && !Edges()) return;
    const bool larger = pp.BackBufferHeight < h;  // else only the pictures in between
    const UINT w = larger ? (pp.BackBufferWidth * h / pp.BackBufferHeight + 4) / 8 * 8 : pp.BackBufferWidth;
    g_w = pp.BackBufferWidth; g_h = pp.BackBufferHeight;
    g_out_w = w; g_out_h = larger ? h : g_h;
    pp.BackBufferWidth = w; pp.BackBufferHeight = g_out_h;
}
void UpCreated(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS& pp, bool ok) {
    if (!g_out_w) return;
    pp.BackBufferWidth = g_w; pp.BackBufferHeight = g_h;
    if (!ok) { g_out_w = 0; return; }
    g_back = nullptr;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &g_back)) && g_back) g_back->Release();
    if (FAILED(dev->CreateTexture(g_out_w, g_out_h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g_big, nullptr)) ||
        FAILED(g_big->GetSurfaceLevel(0, &g_big_surface)) ||
        FAILED(dev->CreateDepthStencilSurface(g_out_w, g_out_h, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &g_big_depth, nullptr)))
        Log("upscale: no room for the large picture");
    if (g_smooth) {
        IDirect3DTexture9** t[] = {&g_clean[0], &g_clean[1], &g_mid[0], &g_mid[1]};
        IDirect3DSurface9** f[] = {&g_clean_surface[0], &g_clean_surface[1], &g_mid_surface[0], &g_mid_surface[1]};
        D3DSURFACE_DESC back = {};
        if (g_back) g_back->GetDesc(&back);
        for (int i = 0; i < 4; ++i)
            if (FAILED(dev->CreateTexture(g_out_w, g_out_h, 1, D3DUSAGE_RENDERTARGET, i < 2 ? D3DFMT_A16B16G16R16F : back.Format, D3DPOOL_DEFAULT, t[i], nullptr)) || FAILED((*t[i])->GetSurfaceLevel(0, f[i]))) {
                Log("smooth: no room"); g_smooth = 0; break;
            }
        g_clean_n = 0;
    }
    g_targets[0] = g_back; g_depth = nullptr; g_large = true;
    Log("upscale: the game draws %ux%u, the screen is %ux%u", g_w, g_h, g_out_w, g_out_h);
}
void UpRelease() {
    for (IDirect3DSurface9** f : {&g_clean_surface[0], &g_clean_surface[1], &g_mid_surface[0], &g_mid_surface[1]}) if (*f) { (*f)->Release(); *f = nullptr; }
    for (IDirect3DTexture9** t : {&g_clean[0], &g_clean[1], &g_mid[0], &g_mid[1]}) if (*t) { (*t)->Release(); *t = nullptr; }
    if (g_big_surface) g_big_surface->Release();
    if (g_big) g_big->Release();
    if (g_big_depth) g_big_depth->Release();
    g_big = nullptr; g_big_surface = g_big_depth = nullptr;
    g_scene = g_scene_depth = nullptr; g_scene_texture = nullptr;
}
IDirect3DSurface9* UpTarget(IDirect3DDevice9* dev, uint32_t index, IDirect3DSurface9* s) {
    if (!g_out_w || index > 3) return s;
    g_targets[index] = s;
    if (index == 3 && s && !g_scene && !g_done) {  // the geometry pass: colour, normals, light and depth at once
        D3DSURFACE_DESC d;
        IDirect3DTexture9* t = nullptr;
        if (SUCCEEDED(s->GetDesc(&d)) && d.Width == g_w && d.Height == g_h && SUCCEEDED(s->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&t))) && t) {
            t->Release();
            g_scene = s; g_scene_texture = t; g_scene_depth = g_depth;
            Sharper(dev, true);
        }
    }
    if (index != 0) return s;
    if (g_done && s && s == g_scene) s = g_big_surface;
    const bool large = s && (s == g_back || s == g_big_surface);
    if (large != g_large && g_depth) dev->SetDepthStencilSurface(large ? g_big_depth : g_depth);  // as large as the target
    if (large != g_large) { g_large = large; SetHalfPixel(dev); }
    g_view_set = false;
    return s;
}
IDirect3DSurface9* UpDepth(IDirect3DSurface9* s) {
    if (!g_out_w) return s;
    g_depth = s;
    if (g_targets[3] && g_targets[3] == g_scene) g_scene_depth = s;
    return s && g_large ? g_big_depth : s;
}
void UpDesc(IDirect3DSurface9* s, D3DSURFACE_DESC* d) {
    if (g_out_w && d && s && s == g_back) { d->Width = g_w; d->Height = g_h; }
}
bool UpViewport(IDirect3DDevice9* dev, const D3DVIEWPORT9* v) {
    if (!g_out_w || !v) return false;
    g_view = *v; g_view_set = true;
    if (!g_large) return false;
    SetLargeView(dev);
    return true;
}
bool UpScissor(IDirect3DDevice9* dev, const RECT* r) {
    if (!g_out_w || !r || !g_large) return false;
    const LONG w = LONG(g_w), h = LONG(g_h), ow = LONG(g_out_w), oh = LONG(g_out_h);
    const RECT s = {r->left * ow / w, r->top * oh / h, (r->right * ow + w - 1) / w, (r->bottom * oh + h - 1) / h};
    dev->SetScissorRect(&s);
    return true;
}
void UpClear(IDirect3DDevice9* dev, uint32_t flags) {
    if (!g_out_w || !g_scene || g_done || g_targets[0] != g_scene || (flags & D3DCLEAR_TARGET) || !(flags & D3DCLEAR_ZBUFFER)) return;
    Finish(dev);
    dev->SetRenderTarget(0, g_big_surface);
    if (g_depth) dev->SetDepthStencilSurface(g_big_depth);
    g_large = true;
    SetHalfPixel(dev);
    SetLargeView(dev);
}
IDirect3DBaseTexture9* UpTexture(IDirect3DDevice9* dev, uint32_t stage, IDirect3DBaseTexture9* t) {
    if (!g_out_w || !t || !g_scene || t != g_scene_texture) return t;
    if (!g_done && g_targets[0] == g_back) Finish(dev);  // no interface was drawn
    return g_done ? g_big : t;
}
const float* UpConstants(uint32_t reg, const float* v, uint32_t n) {
    if (g_out_w && v && reg == 255 && n == 1) {
        static float half[4];
        static const bool old = getenv("FOREST_HALF_PIXEL") != nullptr;  // tests: as it was
        memcpy(g_half, v, 16); g_half_set = !old;
        if (old) return v;
        HalfPixel(half);
        return half;
    }
    if (!g_out_w || !g_scene || g_done || n < 4 || !v || !Scaling() && !g_smooth && native::g_sun_every < 2) return v;
    static float copy[256 * 4];
    const float* r = v;
    for (uint32_t i = 0; i + 4 <= n; ++i) {
        const float* m = v + 4 * i;  // rows x, y, z, w; along the view z = a * w - b with a a little over 1
        const float ww = m[12] * m[12] + m[13] * m[13] + m[14] * m[14];
        if (ww < 1e-6f || m[8] == 0 && m[9] == 0 && m[10] == 0) continue;
        const float a = (m[8] * m[12] + m[9] * m[13] + m[10] * m[14]) / ww;
        if (a < 1.f || a > 1.02f) continue;
        const float dx = m[8] - a * m[12], dy = m[9] - a * m[13], dz = m[10] - a * m[14];
        if (dx * dx + dy * dy + dz * dz > 1e-6f * ww) continue;
        if (g_targets[3] == g_scene && ww > 0.999f && ww < 1.001f) {
            int k = 0;
            while (k < g_seen_n && memcmp(g_seen[k].m, m, 64)) ++k;
            if (k == g_seen_n && k < 8) { memcpy(g_seen[k].m, m, 64); g_seen[k].n = 0; ++g_seen_n; }
            if (k < g_seen_n) ++g_seen[k].n;
        }
        if (!Scaling() || g_up_mode == 2 || (g_targets[0] != g_scene && g_targets[3] != g_scene)) continue;
        if (r == v) { if (n > 256) return v; memcpy(copy, v, size_t(n) * 16); r = copy; }
        for (int c = 0; c < 4; ++c) {
            copy[4 * i + c] += 2 * g_jitter.x / float(g_w) * m[12 + c];
            copy[4 * (i + 1) + c] -= 2 * g_jitter.y / float(g_h) * m[12 + c];
        }
        i += 3;
    }
    return r;
}
namespace {
// FOREST_UP_AUTO (the launcher): the best picture the GPU can afford. MetalFX; when it holds the game under 50 frames a second
// (25 with a limit of 30), our own gathering (3), less than half its price; a plain stretch (0) only when even that would cost the
// rate the game is at: 60, 40 or 30. Each change is logged with what it cost.
void Afford() {
    using Clock = std::chrono::steady_clock;
    static const bool on = getenv("FOREST_UP_AUTO") != nullptr;
    static Clock::time_point start = Clock::now();
    static int frames, scenes, windows, was;
    static double own_wait, before, own_cost = 2, next_wait = 30;
    if (!on || g_out_h == g_h && !Edges()) return;
    ++frames; scenes += g_done;
    const double secs = std::chrono::duration<double>(Clock::now() - start).count();
    if (secs < 3) return;
    const double frame = secs * 1000 / frames, gpu = GpuBusyMs();
    const bool world = scenes > frames / 2 && secs < 4;  // no menu, no loading
    start = Clock::now(); frames = scenes = 0; ++windows;
    if (!world) return;
    static const char* const names[] = {"plain", "MetalFX", "", "gathering"};
    if (before && windows > 1) {  // the first whole stretch after a change
        Log("upscale: %s instead of %s: GPU %.1f ms a frame, was %.1f, now %.0f fps", names[g_up_mode & 3], names[was & 3], gpu, before, 1000 / frame);
        if (g_up_mode + was == 3) own_cost = std::clamp(g_up_mode ? gpu - before : before - gpu, 0.5, 8.0);
        before = 0;
    }
    own_wait -= secs;
    static const int limit = getenv("MAFIA2RE_FPS_LIMIT") ? atoi(getenv("MAFIA2RE_FPS_LIMIT")) : 60;
    const double due = 1000.0 / std::clamp(limit, 20, 60);
    const double rate = frame < 18.5 ? due : frame < 27.5 ? std::max(due, 25.0) : 1000.0 / 30;  // what a frame may take at the rate the game is at
    int to = g_up_mode;
    if (g_up_mode == 1) { if (frame > 1.1 * due && gpu > 0.65 * frame) to = 3; }  // for good: on a hot phone it cost 5 to 12 ms, and each return a stumble
    else if (g_up_mode == 3) {  // a phone lowers its clocks until the work just fits: a full GPU alone, with every frame in time, is no reason
        if (gpu > 0.95 * rate && frame > 1.05 * due) { to = 0; own_wait = next_wait; next_wait = std::min(next_wait * 2, 960.0); }  // rarer and rarer: each change is seen
    }
    else if (own_wait <= 0 && gpu + own_cost < 0.88 * std::min(frame, rate)) to = 3;  // only into time that is idle now: frames come first
    if (to == g_up_mode) return;
    before = gpu; windows = 0; was = g_up_mode;
    g_up_mode = to;
    Log("upscale: to %s, GPU %.1f of %.1f ms", names[to & 3], gpu, frame);
}
}  // namespace
bool UpCamera(float eye[3], float view[3]) {
    const Seen* s = g_out_w ? Camera() : nullptr;
    if (!s) return false;
    const float* m = s->m;  // at the eye x, y and w are 0
    const simd_float3 x = simd_make_float3(m[0], m[1], m[2]), y = simd_make_float3(m[4], m[5], m[6]), w = simd_make_float3(m[12], m[13], m[14]);
    const float d = simd_dot(x, simd_cross(y, w));
    if (std::fabs(d) < 1e-9f) return false;
    const simd_float3 e = -(m[3] * simd_cross(y, w) + m[7] * simd_cross(w, x) + m[15] * simd_cross(x, y)) / d;
    for (int i = 0; i < 3; ++i) { eye[i] = e[i]; view[i] = w[i]; }
    return true;
}
bool UpSmooth() { return g_smooth && g_done && g_clean_n > 1; }
bool UpMiddle(IDirect3DDevice9* dev, float part, int which) {
    if (!g_smooth || !g_done || g_clean_n < 2 || !g_mid[which]) return false;
    IDirect3DTexture9* depth_texture = DepthTexture();
    if (!depth_texture) return false;
    FxFrame p;
    p.back = simd_mul(g_cam_before, simd_inverse(g_cam));
    p.size = simd_make_float2(g_w, g_h);
    p.jitter = g_jitter;
    p.a = g_cam_a; p.b = g_cam_b;
    p.near_w = 0.9f;
    p.sharp = g_out_h != g_h ? 0.75f : Scaling() ? 1.05f : 1.3f;
    // How far the picture's corners and middle went, near and far. A cut: nothing in between. A camera at rest: nothing to gain.
    float most = 0;
    for (const float w : {2.f, 1000.f})
        for (const simd_float2 at : {simd_make_float2(0, 0), simd_make_float2(-1, -1), simd_make_float2(1, -1), simd_make_float2(-1, 1), simd_make_float2(1, 1)}) {
            const simd_float4 was = simd_mul(p.back, simd_make_float4(at.x, at.y, p.a - p.b / w, 1));
            most = std::max(most, was.w > 0 ? simd_length(was.xy / was.w - at) : 10.f);
        }
    if (most > 0.8f || g_smooth != 2 && most * float(g_out_w) < 2.f) return false;  // of 2 across: a pixel. Less is not seen, but the resampled picture is a little softer, and every second one soft flickers
    ID3D9VkInteropDevice* i = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&i))) || !i) return false;
    struct Free { ID3D9VkInteropDevice* i; ~Free() { i->Release(); } } free_it{i};
    VkInstance inst; VkPhysicalDevice phys; VkDevice vk; VkQueue queue; uint32_t index, family;
    i->GetVulkanHandles(&inst, &phys, &vk);
    i->GetSubmissionQueue(&queue, &index, &family);
    if (!FxReady(phys, queue)) { g_smooth = 0; return false; }
    const VkImage scene = ImageOf(g_clean[g_clean_n & 1]), before = ImageOf(g_clean[~g_clean_n & 1]), whole = ImageOf(g_big), depth = ImageOf(depth_texture), out = ImageOf(g_mid[which]);
    if (!scene || !before || !whole || !depth || !out) return false;
    static uint32_t n = 0;
    IDirect3DTexture9* const used[] = {g_clean[g_clean_n & 1], g_clean[~g_clean_n & 1], g_big, depth_texture, g_mid[which]};
    dxvk::HostSubmit(dev, used, 5, [=, time_it = ++n % 1200 == 100] {
        auto h = [](VkImage v) { return reinterpret_cast<void*>(v); };
        if (!FxMiddle(h(scene), h(before), h(whole), h(depth), h(out), p, part, which == 0, time_it)) g_smooth = 0;
    });
    return true;
}
IDirect3DTexture9* UpPicture(int which) { return g_mid[which]; }
void UpShow(IDirect3DDevice9* dev) { dev->StretchRect(g_mid_surface[0], nullptr, g_back, nullptr, D3DTEXF_POINT); }
void UpFrame() {
    if (!g_out_w) return;
    Afford();
    if (!g_done) { g_have_before = false; g_clean_n = 0; }
    static uint32_t odd = 0, all = 0;  // a scene whose colour went to the screen by another way than Finish knows
    odd += g_scene && !g_done; g_up_ended = !g_scene || g_done;
    if (++all == 600) { if (odd) Log("upscale: %u of 600 frames without their end", odd); all = odd = 0; }
    g_scene = g_scene_depth = nullptr; g_scene_texture = nullptr;
    g_done = false; g_seen_n = 0;
    ++g_frame;
    const uint32_t i = uint32_t(g_frame % 32) + 1;
    // Nothing gathers a scene without its end (the crash): moved by a part of a pixel every frame it would only tremble.
    g_jitter = g_up_ended && (g_up_mode == 1 || g_up_mode == 3) && Scaling() ? simd_make_float2(Halton(i, 2) - 0.5f, Halton(i, 3) - 0.5f) : simd_make_float2(0, 0);
}
