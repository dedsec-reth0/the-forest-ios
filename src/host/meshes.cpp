#include "meshes.h"
#include "thin.h"
#include <d3d9_interfaces.h>
#include <pthread.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
namespace native {
void Log(const char* fmt, ...);
std::atomic<int> g_thin{getenv("FOREST_THIN") ? atoi(getenv("FOREST_THIN")) : 1};
namespace {
using Clock = std::chrono::steady_clock;
constexpr UINT kFew = 300;         // smaller models are left alone
constexpr int kSeenBefore = 8;     // draws before a model is read: parts of joined models come and go
constexpr float kMain = 0.6f, kShadow = 0.7f;  // wrong by at most so many pixels of the target
struct Key {
    void *vb, *ib;
    UINT start, prims, min_index, off; INT base;
    bool operator<(const Key& o) const { return std::tie(vb, ib, start, prims, base, min_index, off) < std::tie(o.vb, o.ib, o.start, o.prims, o.base, o.min_index, o.off); }
};
struct Model {
    int draws = 0;
    bool read = false, dead = false;
    thin::Box box{};
    std::vector<thin::Level> levels;
    IDirect3DIndexBuffer9* index = nullptr;
    uint64_t used = 0, job = 0;
};
struct Job {
    Key key; uint64_t number;  // the model waits for just this one: it may have been written over and read again
    std::vector<uint8_t> vertices; std::vector<uint32_t> index;
    UINT stride, position, normal, uv; bool half_uv; D3DFORMAT format;
    thin::Result made; double ms = 0;
};
std::map<Key, Model> g_models;                 // render thread
std::map<IDirect3DVertexShader9*, std::unique_ptr<thin::Place>> g_places;
std::mutex g_lock;
std::condition_variable g_more;
std::deque<std::unique_ptr<Job>> g_todo, g_done;
std::vector<void*> g_written;                  // since the last frame
std::set<void*> g_ours;                        // buffers a model was read from
std::atomic<bool> g_any_written{false};
uint64_t g_frame = 0, g_jobs = 0;
uint64_t g_was = 0, g_now = 0, g_beside = 0, g_frames = 0;  // triangles, for the log
double g_work = 0, g_worst_read = 0; int g_made = 0;
float Half(uint16_t h) {
    const int e = h >> 10 & 31, m = h & 1023;
    const float v = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? 0.f : std::ldexp(float(m + 1024), e - 25);
    return h & 0x8000 ? -v : v;
}
void Work(Job& j) {
    const size_t n = j.vertices.size() / j.stride;
    std::vector<thin::Vertex> v(n);
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, r = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* p = &j.vertices[i * j.stride];
        memset(&v[i], 0, sizeof v[i]);
        memcpy(v[i].v, p + j.position, 12);
        if (j.normal != ~0u) memcpy(v[i].v + 3, p + j.normal, 12);
        if (j.uv != ~0u) {
            if (j.half_uv) { uint16_t h[2]; memcpy(h, p + j.uv, 4); v[i].v[6] = Half(h[0]); v[i].v[7] = Half(h[1]); }
            else memcpy(v[i].v + 6, p + j.uv, 8);
        }
        for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v[i].v[k]); hi[k] = std::max(hi[k], v[i].v[k]); }
    }
    for (int k = 0; k < 3; ++k) r += (hi[k] - lo[k]) * (hi[k] - lo[k]) / 4;
    r = std::sqrt(r);
    // A picture shifted on the surface counts by the distance it is shifted; a normal turned by 60 degrees like a hundredth of the size.
    double area = 0, on_picture = 0;
    for (size_t t = 0; t + 2 < j.index.size(); t += 3) {
        const thin::Vertex &a = v[j.index[t]], &b = v[j.index[t + 1]], &c = v[j.index[t + 2]];
        double x[3];
        thin::Cross(a.v, b.v, c.v, x);
        area += std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        on_picture += std::fabs((double(b.v[6]) - a.v[6]) * (double(c.v[7]) - a.v[7]) - (double(c.v[6]) - a.v[6]) * (double(b.v[7]) - a.v[7]));
    }
    const float u = on_picture > 0 ? float(std::sqrt(area / on_picture)) : 0;
    for (auto& p : v) { for (int k = 3; k < 6; ++k) p.v[k] *= 0.01f * r; p.v[6] *= u; p.v[7] *= u; }
    if (std::isfinite(r) && std::isfinite(u)) j.made = thin::Thin(v, j.index, r * 0.06f);
}
void Worker() {
    pthread_setname_np("thin");
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
    std::unique_lock<std::mutex> l(g_lock);
    for (;;) {
        g_more.wait(l, [] { return !g_todo.empty(); });
        std::unique_ptr<Job> j = std::move(g_todo.front());
        g_todo.pop_front();
        l.unlock();
        const auto t0 = Clock::now();
        Work(*j);
        j->ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        j->vertices = {}; j->index = {};
        l.lock();
        g_done.push_back(std::move(j));
    }
}
const thin::Place* PlaceOf(IDirect3DDevice9* dev) {
    IDirect3DVertexShader9* vs = nullptr;
    if (FAILED(dev->GetVertexShader(&vs)) || !vs) return nullptr;
    auto& p = g_places[vs];
    if (p) { vs->Release(); return p.get(); }  // the first reference is kept: the address must not come back as another shader
    UINT size = 0;
    std::vector<uint32_t> code;
    if (SUCCEEDED(vs->GetFunction(nullptr, &size))) { code.resize(size / 4); vs->GetFunction(code.data(), &size); }
    p = std::make_unique<thin::Place>(code);
    return p.get();
}
bool Read(IDirect3DDevice9* dev, const Key& k, Model& m, IDirect3DVertexBuffer9* vb, IDirect3DIndexBuffer9* ib, UINT stride, UINT vertices) {
    D3DVERTEXBUFFER_DESC vd{}; D3DINDEXBUFFER_DESC id{};
    vb->GetDesc(&vd); ib->GetDesc(&id);
    if ((vd.Usage | id.Usage) & D3DUSAGE_DYNAMIC) return false;
    IDirect3DVertexDeclaration9* decl = nullptr;
    D3DVERTEXELEMENT9 el[MAXD3DDECLLENGTH + 1];
    UINT n = 0;
    if (FAILED(dev->GetVertexDeclaration(&decl)) || !decl) return false;
    decl->GetDeclaration(el, &n);
    decl->Release();
    auto j = std::make_unique<Job>();
    j->key = k; j->format = id.Format; j->stride = stride; j->position = j->normal = j->uv = ~0u; j->half_uv = false;
    for (UINT i = 0; i < n && el[i].Stream != 0xff; ++i) {
        const auto& e = el[i];
        if (e.UsageIndex) continue;
        if (e.Usage == D3DDECLUSAGE_POSITION && e.Type == D3DDECLTYPE_FLOAT3 && !e.Stream) j->position = e.Offset;
        if (e.Usage == D3DDECLUSAGE_NORMAL && e.Type == D3DDECLTYPE_FLOAT3 && !e.Stream) j->normal = e.Offset;
        if (e.Usage == D3DDECLUSAGE_TEXCOORD && !e.Stream && ((e.Type >= D3DDECLTYPE_FLOAT2 && e.Type <= D3DDECLTYPE_FLOAT4) || e.Type == D3DDECLTYPE_FLOAT16_2)) { j->uv = e.Offset; j->half_uv = e.Type == D3DDECLTYPE_FLOAT16_2; }
    }
    const UINT size = id.Format == D3DFMT_INDEX32 ? 4 : 2, from = k.off + UINT(k.base + INT(k.min_index)) * stride;
    if (j->position == ~0u || (k.start + k.prims * 3) * size > id.Size || from + vertices * stride > vd.Size) return false;
    void* p = nullptr;
    if (FAILED(vb->Lock(from, vertices * stride, &p, D3DLOCK_READONLY)) || !p) return false;
    j->vertices.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + vertices * stride);
    vb->Unlock();
    p = nullptr;
    if (FAILED(ib->Lock(k.start * size, k.prims * 3 * size, &p, D3DLOCK_READONLY)) || !p) return false;
    j->index.resize(k.prims * 3);
    for (size_t i = 0; i < j->index.size(); ++i) j->index[i] = (size == 2 ? static_cast<uint16_t*>(p)[i] : static_cast<uint32_t*>(p)[i]) - k.min_index;
    ib->Unlock();
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (UINT i = 0; i < vertices; ++i) {
        float v[3];
        memcpy(v, &j->vertices[i * stride + j->position], 12);
        for (int c = 0; c < 3; ++c) { lo[c] = std::min(lo[c], v[c]); hi[c] = std::max(hi[c], v[c]); }
    }
    for (int c = 0; c < 3; ++c) { m.box.mid[c] = (lo[c] + hi[c]) / 2; m.box.half[c] = (hi[c] - lo[c]) / 2; if (!std::isfinite(m.box.half[c]) || m.box.half[c] < 0) return false; }
    for (uint32_t i : j->index) if (i >= vertices) return false;
    static bool started = false;
    if (!started) { started = true; std::thread(Worker).detach(); }
    std::lock_guard<std::mutex> l(g_lock);
    g_ours.insert(k.vb); g_ours.insert(k.ib);
    j->number = m.job = ++g_jobs;
    g_todo.push_back(std::move(j));
    g_more.notify_one();
    return true;
}
void Drop(Model& m) { if (m.index) m.index->Release(); m.index = nullptr; }
}  // namespace
void ThinForget(void* buffer) {
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_ours.count(buffer)) return;
    g_written.push_back(buffer);
    g_any_written = true;
}
// What the game wrote over is forgotten before the next draw, not only between frames.
static void Forget() {
    std::vector<void*> gone;
    { std::lock_guard<std::mutex> l(g_lock); gone.swap(g_written); g_any_written = false; for (void* b : gone) g_ours.erase(b); }
    for (auto it = g_models.begin(); it != g_models.end();) {
        if (std::find(gone.begin(), gone.end(), it->first.vb) == gone.end() && std::find(gone.begin(), gone.end(), it->first.ib) == gone.end()) { ++it; continue; }
        Drop(it->second);
        it = g_models.erase(it);
    }
    // Jobs under way for other buffers go on: only those of the forgotten ones find no model any more.
}
void ThinFrame(IDirect3DDevice9* dev) {
    ++g_frame; ++g_frames;
    if (g_any_written) Forget();
    // At most one new model a frame, and between frames: every pass of a frame draws the same triangles.
    std::unique_ptr<Job> j;
    { std::lock_guard<std::mutex> l(g_lock); if (!g_done.empty()) { j = std::move(g_done.front()); g_done.pop_front(); } }
    if (j) {
        g_work += j->ms;
        const auto it = g_models.find(j->key);
        if (it != g_models.end() && it->second.job == j->number && !it->second.index && !j->made.levels.empty()) {
            const UINT size = j->format == D3DFMT_INDEX32 ? 4 : 2, bytes = UINT(j->made.index.size()) * size;
            void* p = nullptr;
            Model& m = it->second;
            if (SUCCEEDED(dev->CreateIndexBuffer(bytes, D3DUSAGE_WRITEONLY, j->format, D3DPOOL_DEFAULT, &m.index, nullptr)) && SUCCEEDED(m.index->Lock(0, bytes, &p, 0))) {
                for (size_t i = 0; i < j->made.index.size(); ++i) {
                    const uint32_t v = j->made.index[i] + j->key.min_index;
                    if (size == 2) static_cast<uint16_t*>(p)[i] = uint16_t(v); else static_cast<uint32_t*>(p)[i] = v;
                }
                m.index->Unlock();
                m.levels = std::move(j->made.levels);
                ++g_made;
            } else Drop(m);
        }
    }
    if (g_frame % 600 == 0) for (auto it = g_models.begin(); it != g_models.end();) {  // not seen for a minute
        if (g_frame - it->second.used < 3600) { ++it; continue; }
        Drop(it->second);
        it = g_models.erase(it);
    }
    static auto last = Clock::now();
    if (std::chrono::duration<double>(Clock::now() - last).count() < 10 || !g_was) return;
    last = Clock::now();
    size_t waiting; { std::lock_guard<std::mutex> l(g_lock); waiting = g_todo.size(); }
    Log("thin: %.0fk of %.0fk triangles a frame drawn, %.0fk beside the picture; %zu models known, %d made, %zu waiting, %.0f ms of work, longest read %.1f ms",
        double(g_now) / double(g_frames) / 1000, double(g_was) / double(g_frames) / 1000, double(g_beside) / double(g_frames) / 1000, g_models.size(), g_made, waiting, g_work, g_worst_read);
    g_was = g_now = g_beside = g_frames = 0; g_worst_read = 0;
}
HRESULT ThinDraw(IDirect3DDevice9* dev, INT base, UINT min_index, UINT vertices, UINT start, UINT prims, UINT wide, UINT high, bool shadow) {
    auto whole = [&] { g_was += prims; g_now += prims; return dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, base, min_index, vertices, start, prims); };
    if (!g_thin || prims < kFew || !wide) return whole();
    if (g_any_written) Forget();
    const thin::Place* place = PlaceOf(dev);
    if (!place || !place->ok) return whole();
    IDirect3DVertexBuffer9* vb = nullptr; IDirect3DIndexBuffer9* ib = nullptr;
    UINT off = 0, stride = 0;
    dev->GetStreamSource(0, &vb, &off, &stride);
    dev->GetIndices(&ib);
    struct Let { IUnknown *a, *b; ~Let() { if (a) a->Release(); if (b) b->Release(); } } let{vb, ib};
    if (!vb || !ib || !stride) return whole();
    const Key key{vb, ib, start, prims, min_index, off, base};
    Model& m = g_models[key];
    m.used = g_frame;
    if (m.dead) return whole();
    if (!m.read) {
        static uint64_t read_in = 0;
        if (++m.draws < kSeenBefore || read_in == g_frame) return whole();
        read_in = g_frame;
        const auto t0 = Clock::now();
        m.read = Read(dev, key, m, vb, ib, stride, vertices);
        m.dead = !m.read;
        g_worst_read = std::max(g_worst_read, std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        if (m.dead) return whole();
    }
    if (m.levels.empty() && !place->exact) return whole();
    float c[256 * 4];
    if (FAILED(dev->GetVertexShaderConstantF(UINT(place->first), c, UINT(place->last - place->first + 1)))) return whole();
    const thin::Seen s = thin::Look(*place, c, m.box, float(wide), float(high));
    if (s.outside && place->exact) { g_was += prims; g_beside += prims; return D3D_OK; }
    const thin::Level* best = nullptr;
    if (s.scale > 0) for (const auto& l : m.levels) if (l.error * s.scale <= (shadow ? kShadow : kMain)) best = &l;
    if (!best) return whole();
    g_was += prims; g_now += best->prims;
    dev->SetIndices(m.index);
    const HRESULT r = dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, base, min_index, vertices, best->start, best->prims);
    dev->SetIndices(ib);
    return r;
}
}  // namespace native
