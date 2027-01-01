// Copies the picture does not need. Every image effect of the game that has nothing to do right now (above water, no
// clouds, no particles) still hands the picture on: a whole pass that copies 5 MB, four or five of them in a row. Such a
// copy is not made. It is remembered that the copy looks like its source, and whoever reads the copy gets the source.
// Before either of the two is painted over, the other gets what it should hold. Included by d3d9.cpp; render thread only.
struct TexturePair { IDirect3DTexture9 *copy, *source; };
std::vector<TexturePair> g_same;                    // a source is never itself a copy here; no references are held
IDirect3DBaseTexture9* g_bound[16];                 // pixel shader's textures as the game set them
IDirect3DSurface9* g_target[4];                     // colour targets as the game set them
IDirect3DTexture9* g_geometry_target;               // the scene's colour, bound with the geometry pass's others in this frame
bool g_target_checked = false;                      // the bound targets have been painted since they or g_same changed
std::set<const void*> g_painted;                    // what has been a target of a draw in this frame
uint64_t g_copies_left_out = 0, g_copies_late = 0;  // for the log

bool CopiesOn() { static const bool on = SettingInt("skip_copies", 1) != 0; return on; }
IDirect3DTexture9* TextureOf(IDirect3DSurface9* s) {  // the texture a surface is the first level of
    IDirect3DTexture9* t = nullptr;
    if (!s || FAILED(s->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&t))) || !t) return nullptr;
    t->Release();
    return t;
}
IDirect3DTexture9* SourceOf(const void* t) {
    for (const TexturePair& p : g_same) if (p.copy == t) return p.source;
    return nullptr;
}
bool IsSource(const void* t) { return std::any_of(g_same.begin(), g_same.end(), [&](const TexturePair& p) { return p.source == t; }); }
void ForgetCopy(IDirect3DDevice9* dev, const void* copy) {  // the copy stands for itself again
    std::erase_if(g_same, [&](const TexturePair& p) { return p.copy == copy; });
    for (DWORD i = 0; i < 16; ++i) if (g_bound[i] == copy) dev->SetTexture(i, UpTexture(dev, i, g_bound[i]));
}
void RealCopy(IDirect3DDevice9* dev, IDirect3DTexture9* from, IDirect3DTexture9* to) {
    IDirect3DSurface9 *a = nullptr, *b = nullptr;
    if (SUCCEEDED(from->GetSurfaceLevel(0, &a)) && SUCCEEDED(to->GetSurfaceLevel(0, &b))) dev->StretchRect(a, nullptr, b, nullptr, D3DTEXF_NONE);
    if (a) a->Release();
    if (b) b->Release();
    ++g_copies_late;
}
// upscale.cpp keeps the scene's own pointers during a frame and hands out a larger picture in its place: no tricks with it.
bool Followed(const void* t) {
    static const bool on = getenv("FOREST_UPSCALE") || getenv("FOREST_EDGES") || (getenv("FOREST_SMOOTH") && atoi(getenv("FOREST_SMOOTH")));
    return on && t == g_geometry_target;
}
// The game's names of two textures of one kind change places: what the game calls `a` is from now on where `b` was.
bool SwapNames(IDirect3DDevice9* dev, IDirect3DTexture9* a, IDirect3DTexture9* b) {
    if (Followed(a) || Followed(b)) return false;
    IDirect3DSurface9 *sa = nullptr, *sb = nullptr;
    a->GetSurfaceLevel(0, &sa); b->GetSurfaceLevel(0, &sb);
    if (sa) sa->Release();
    if (sb) sb->Release();
    if (!sa || !sb) return false;
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    const auto ga = g_guest_of.find(a), gb = g_guest_of.find(b), gsa = g_guest_of.find(sa), gsb = g_guest_of.find(sb);
    if (ga == g_guest_of.end() || gb == g_guest_of.end() || gsa == g_guest_of.end() || gsb == g_guest_of.end()) {
        static int said = 0;
        if (said++ < 8) Log("copies: no name for one of %p, %p", a, b);
        return false;
    }
    // The game's own references go with the names.
    if (RefCount(a) != RefCount(b) || RefCount(sa) != RefCount(sb)) {
        static int said = 0;
        if (said++ < 8) Log("copies: %p has %u and %u references, %p %u and %u", a, uint32_t(RefCount(a)), uint32_t(RefCount(sa)), b, uint32_t(RefCount(b)), uint32_t(RefCount(sb)));
        return false;
    }
    auto swap = [&](auto x, auto y, void* hx, void* hy) {
        g_hosts.Set(R32(x->second + 4), hy); g_hosts.Set(R32(y->second + 4), hx);
        std::swap(x->second, y->second);
    };
    swap(ga, gb, a, b);
    swap(gsa, gsb, sa, sb);
    for (auto& t : g_bound) t = t == a ? b : t == b ? static_cast<IDirect3DBaseTexture9*>(a) : t;
    for (DWORD i = 0; i < 4; ++i) {
        if (g_target[i] != sa && g_target[i] != sb) continue;
        g_target[i] = g_target[i] == sa ? sb : sa;
        D3DVIEWPORT9 v; RECT r;  // a new target resets both
        dev->GetViewport(&v); dev->GetScissorRect(&r);
        dev->SetRenderTarget(i, g_target[i]);
        dev->SetViewport(&v); dev->SetScissorRect(&r);
    }
    return true;
}
// `t` is about to be painted, all of it (whole) or a part. True: it now goes by another host object.
void BeforePainting(IDirect3DDevice9* dev, IDirect3DTexture9* t, bool whole) {
    if (!t || g_same.empty()) return;
    if (IDirect3DTexture9* source = SourceOf(t)) {
        if (!whole) RealCopy(dev, source, t);
        ForgetCopy(dev, t);
        return;
    }
    if (!IsSource(t)) return;
    IDirect3DTexture9* heir = nullptr;
    for (const TexturePair& p : g_same) if (p.source == t && (!heir || p.copy != g_geometry_target)) heir = p.copy;
    if (whole && SwapNames(dev, t, heir)) {  // the picture stays where it is and is now the heir's; `t` gets the heir's old place
        ForgetCopy(dev, heir);
        return;
    }
    RealCopy(dev, t, heir);
    ForgetCopy(dev, heir);
    for (TexturePair& p : g_same) if (p.source == t) p.source = heir;
    for (DWORD i = 0; i < 16; ++i) if (g_bound[i] && SourceOf(g_bound[i]) == heir) dev->SetTexture(i, UpTexture(dev, i, heir));
}
void BeforePaintingTargets(IDirect3DDevice9* dev, bool whole) {
    if (g_target_checked) return;
    g_target_checked = true;
    if (g_rt_desc.Format == D3DFMT_A16B16G16R16F && g_target[0]) g_painted.insert(TextureOf(g_target[0]));
    if (g_same.empty()) return;
    for (int i = 0; i < 4; ++i) if (g_target[i]) BeforePainting(dev, TextureOf(g_target[i]), whole && i == 0);
}
// A draw that has been found to paint the whole target (FreshTarget): is it Unity's plain copy, pixel for pixel?
bool PlainCopy(IDirect3DDevice9* dev, UINT first, UINT vertices) {
    const uint32_t ps = g_shader_hash.count(g_cur_ps) ? g_shader_hash[g_cur_ps] : 0, vs = g_shader_hash.count(g_cur_vs) ? g_shader_hash[g_cur_vs] : 0;
    if ((ps != 0xbebc2eb3 && ps != 0xfa533e07) || (vs != 0xfd80d5ef && vs != 0xe6b683bf)) return false;  // Hidden/BlitCopy, with and without a colour
    float k[36], tint[4], offset[4];
    if (FAILED(dev->GetVertexShaderConstantF(0, k, 9)) || FAILED(dev->GetVertexShaderConstantF(255, offset, 1)) || FAILED(dev->GetPixelShaderConstantF(0, tint, 1))) return false;
    if (ps == 0xbebc2eb3 && (tint[0] != 1 || tint[1] != 1 || tint[2] != 1 || tint[3] != 1)) return false;
    DWORD z = 0, zw = 0;
    dev->GetRenderState(D3DRS_ZENABLE, &z); dev->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    if (z && zw && g_ds_desc.Width) return false;
    IDirect3DVertexDeclaration9* decl = nullptr;
    D3DVERTEXELEMENT9 e[MAXD3DDECLLENGTH + 1];
    UINT n = 0;
    if (FAILED(dev->GetVertexDeclaration(&decl)) || !decl) return false;
    const bool have = SUCCEEDED(decl->GetDeclaration(e, &n));
    decl->Release();
    int at_pos = -1, at_uv = -1;
    for (UINT i = 0; have && i < n && e[i].Stream != 0xff; ++i) {
        if (e[i].Stream || e[i].UsageIndex) continue;
        if (e[i].Usage == D3DDECLUSAGE_POSITION && e[i].Type == D3DDECLTYPE_FLOAT3) at_pos = e[i].Offset;
        if (e[i].Usage == D3DDECLUSAGE_TEXCOORD && e[i].Type >= D3DDECLTYPE_FLOAT2 && e[i].Type <= D3DDECLTYPE_FLOAT4) at_uv = e[i].Offset;
    }
    IDirect3DVertexBuffer9* vb = nullptr;
    UINT start = 0, stride = 0;
    if (at_pos < 0 || at_uv < 0 || FAILED(dev->GetStreamSource(0, &vb, &start, &stride)) || !vb) return false;
    bool same = false;
    void* data = nullptr;
    if (vertices >= 3 && vertices <= 6 && SUCCEEDED(vb->Lock(start + first * stride, vertices * stride, &data, D3DLOCK_NOOVERWRITE))) {
        same = true;
        for (UINT i = 0; i < vertices && same; ++i) {
            float p[4], uv[2], w[4], c[4];
            memcpy(p, static_cast<char*>(data) + i * stride + at_pos, 12); p[3] = 1;
            memcpy(uv, static_cast<char*>(data) + i * stride + at_uv, 8);
            for (int r = 0; r < 4; ++r) w[r] = k[4 * r] * p[0] + k[4 * r + 1] * p[1] + k[4 * r + 2] * p[2] + k[4 * r + 3];
            for (int r = 0; r < 4; ++r) c[r] = k[16 + 4 * r] * w[0] + k[17 + 4 * r] * w[1] + k[18 + 4 * r] * w[2] + k[19 + 4 * r] * w[3];
            if (c[3] == 0) { same = false; break; }
            const float x = (c[0] / c[3] + offset[0] + 1) / 2 * float(g_rt_desc.Width), y = (1 - c[1] / c[3] - offset[1]) / 2 * float(g_rt_desc.Height);
            // Direct3D 9: a pixel's middle is at a whole number, a texel's half a one further.
            same = std::abs((uv[0] * k[32] + k[34]) * float(g_rt_desc.Width) - x - 0.5f) < 0.02f && std::abs((uv[1] * k[33] + k[35]) * float(g_rt_desc.Height) - y - 0.5f) < 0.02f;
        }
        vb->Unlock();
    }
    vb->Release();
    return same;
}
// True: the draw is a copy that can wait, perhaps for ever.
bool LeaveOutCopy(IDirect3DDevice9* dev, UINT first, UINT vertices) {
    if (!CopiesOn() || g_rt_desc.Format != D3DFMT_A16B16G16R16F || !g_bound[0] || g_bound[0]->GetType() != D3DRTYPE_TEXTURE) return false;
    auto* from = static_cast<IDirect3DTexture9*>(g_bound[0]);
    D3DSURFACE_DESC d{};
    if (FAILED(from->GetLevelDesc(0, &d)) || d.Width != g_rt_desc.Width || d.Height != g_rt_desc.Height || d.Format != g_rt_desc.Format ||
        !(d.Usage & D3DUSAGE_RENDERTARGET) || from->GetLevelCount() != 1 || !PlainCopy(dev, first, vertices)) return false;
    IDirect3DTexture9* to = TextureOf(g_target[0]);
    if (IDirect3DTexture9* s = SourceOf(from)) from = s;
    if (!to || to == from || to->GetLevelCount() != 1 || Followed(from) || Followed(to)) return false;
    BeforePainting(dev, to, true);
    to = TextureOf(g_target[0]);  // its name may have moved
    if (to == from) return false;
    ForgetCopy(dev, to);
    g_same.push_back({to, from});
    for (DWORD i = 0; i < 16; ++i) if (g_bound[i] == to) dev->SetTexture(i, UpTexture(dev, i, from));
    g_target_checked = false;
    ++g_copies_left_out;
    return true;
}
// ---- the bridge's calls (d3d9_gen.inc) ----
IDirect3DBaseTexture9* SeenTexture(uint32_t stage, IDirect3DBaseTexture9* t) {
    if (stage < 16) g_bound[stage] = t;
    if (!g_same.empty() && t) if (IDirect3DTexture9* s = SourceOf(t)) return s;
    return t;
}
void SeenTarget(IDirect3DDevice9* dev, uint32_t index, IDirect3DSurface9* s) {
    if (index > 3) return;
    g_target[index] = s;
    g_target_checked = false;
    // The geometry pass begins with the scene's colour as the last game frame left it, and paints or sees sky over every
    // pixel: cleared, 5 MB need not be read back.
    if (index != 3 || !s) return;
    IDirect3DTexture9* t = TextureOf(s);
    if (t && !g_geometry_target && CopiesOn() && !g_painted.count(t)) {
        BeforePainting(dev, t, true);
        t = TextureOf(g_target[3]);  // its name may have moved
        D3DVIEWPORT9 v; RECT r;      // a new target resets both
        dev->GetViewport(&v); dev->GetScissorRect(&r);
        IDirect3DSurface9* was[3] = {};
        for (DWORD i = 0; i < 3; ++i) { dev->GetRenderTarget(i, &was[i]); dev->SetRenderTarget(i, i ? nullptr : g_target[3]); }
        dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0);
        for (DWORD i = 0; i < 3; ++i) { dev->SetRenderTarget(i, was[i]); if (was[i]) was[i]->Release(); }
        dev->SetViewport(&v); dev->SetScissorRect(&r);
    }
    g_geometry_target = t;
}
void BeforeClear(IDirect3DDevice9* dev, uint32_t rects, uint32_t flags) {
    if (!(flags & D3DCLEAR_TARGET)) return;
    D3DVIEWPORT9 v{};
    dev->GetViewport(&v);
    DWORD cut = FALSE;
    dev->GetRenderState(D3DRS_SCISSORTESTENABLE, &cut);
    BeforePaintingTargets(dev, !rects && !cut && !v.X && !v.Y && v.Width == g_rt_desc.Width && v.Height == g_rt_desc.Height);
}
void BeforeCopying(IDirect3DDevice9* dev, IDirect3DSurface9* from, IDirect3DSurface9* to, const RECT* part = nullptr) {  // StretchRect and its like: rare
    if (g_same.empty()) return;
    D3DSURFACE_DESC d{};
    if (to) to->GetDesc(&d);
    const bool whole = !part || (part->left <= 0 && part->top <= 0 && part->right >= LONG(d.Width) && part->bottom >= LONG(d.Height));
    for (IDirect3DSurface9* s : {from, to}) {
        IDirect3DTexture9* t = TextureOf(s);
        if (t && (s == to || SourceOf(t))) BeforePainting(dev, t, whole && s == to);
    }
}
void BeforeRelease(IUnknown* last, IDirect3DTexture9* t) {  // perhaps the last reference: no pointer to it may stay here
    if (g_same.empty() || RefCount(last) != 1) return;
    IDirect3DDevice9* dev = nullptr;
    if (!t || (!SourceOf(t) && !IsSource(t)) || FAILED(t->GetDevice(&dev)) || !dev) return;
    dev->Release();
    BeforePainting(dev, t, false);
}
void BeforeRelease(IDirect3DTexture9* t) { BeforeRelease(t, t); }
void BeforeRelease(IDirect3DSurface9* s) { if (!g_same.empty()) BeforeRelease(s, TextureOf(s)); }
void CopiesFrame() { g_geometry_target = nullptr; g_painted.clear(); }
void CopiesLog() {
    Log("perf: %llu copies of the picture left out, %llu made after all", (unsigned long long)std::exchange(g_copies_left_out, 0), (unsigned long long)std::exchange(g_copies_late, 0));
}
