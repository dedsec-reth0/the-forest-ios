// Fewer triangles for what is far away. The game draws whole models where most triangles are smaller than a pixel (a village: 2.7
// million in a frame, 94% of the houses' under one). Here is the arithmetic, without Direct3D: where a vertex shader puts a
// position (Place), and a model with fewer and fewer triangles, each step with the distance by which it is wrong (Thin).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <queue>
#include <unordered_map>
#include <vector>
namespace thin {
struct Vec4 { float v[4]; };
// The instructions of a vs_2/vs_3 program that decide its position, run on the CPU. Everything a vertex brings besides its
// position counts as zero, so this is exact for plain models, and `exact` says whether it is.
struct Place {
    struct Src { uint8_t type; uint16_t num; uint8_t sw[4]; uint8_t mod; bool fixed; float value[4]; };
    struct Ins { uint8_t op, mask, n; bool sat, maybe; uint8_t to_type; uint16_t to; Src s[3]; };
    std::vector<Ins> ins;
    std::map<int, Vec4> defs;
    int position = -1, out = -1, out_type = 6, first = 256, last = -1;  // constants used
    bool ok = false, exact = true;
    explicit Place(const std::vector<uint32_t>& code) {
        std::vector<Ins> all;
        int deep = 0;
        const bool three = !code.empty() && (code[0] >> 8 & 0xff) >= 3;
        if (!three) { out = 0; out_type = 4; }
        for (size_t i = 1; i < code.size();) {
            const uint32_t t = code[i], op = t & 0xffff;
            if (op == 0xffff) break;
            if (op == 0xfffe) { i += 1 + (t >> 16 & 0x7fff); continue; }
            const size_t n = t >> 24 & 15;
            if (i + n >= code.size()) return;
            const uint32_t* p = &code[i + 1];
            if (op == 31) {
                const uint32_t use = p[0], ty = Type(p[1]), num = p[1] & 0x7ff;
                if ((use & 31) == 0 && (use >> 16 & 15) == 0) { if (ty == 1) position = int(num); else if (ty == 6) out = int(num); }
            } else if (op == 81) memcpy(defs[int(p[0] & 0x7ff)].v, p + 1, 16);
            else if (op != 0 && op != 48 && op != 47) {  // nop, defi, defb
                Ins x{};
                x.op = uint8_t(op);
                if (op == 27 || op == 38 || op == 40 || op == 41) ++deep;  // loop, rep, if, ifc
                if (op == 29 || op == 39 || op == 43) --deep;
                if (op == 25 || op == 26 || op == 28 || op == 30) return;  // calls
                if ((op >= 27 && op <= 29) || (op >= 38 && op <= 45) || op == 94 || !n) { i += 1 + n; continue; }
                x.to_type = uint8_t(Type(p[0])); x.to = p[0] & 0x7ff; x.mask = p[0] >> 16 & 15; x.sat = p[0] >> 20 & 1;
                bool odd = p[0] >> 13 & 1;
                for (size_t k = 1; k < n && x.n < 3; ++k) {
                    if (p[k] >> 13 & 1) odd = true;  // addressed through a register: only a fault if the position needs it
                    Src& s = x.s[x.n++];
                    s = {uint8_t(Type(p[k])), uint16_t(p[k] & 0x7ff), {}, uint8_t(p[k] >> 24 & 15), false, {}};
                    for (int c = 0; c < 4; ++c) s.sw[c] = p[k] >> (16 + 2 * c) & 3;
                }
                if (odd) x.op = 255;
                x.maybe = deep > 0;
                all.push_back(x);
            }
            i += 1 + n;
        }
        if (position < 0 || out < 0) return;
        std::map<int, int> want;
        want[out_type << 16 | out] = 15;
        for (size_t k = all.size(); k-- > 0;) {
            const Ins& x = all[k];
            int& w = want[x.to_type << 16 | x.to];
            const int m = w & x.mask;
            if (!m) continue;
            if (!Known(x.op)) return;
            if (x.maybe) exact = false;  // in a branch (the wind): taken as if it always ran
            w &= ~m;
            ins.push_back(x);
            const bool each = x.op == 1 || x.op == 2 || x.op == 3 || x.op == 4 || x.op == 5 || x.op == 10 || x.op == 11 || x.op == 12 || x.op == 13 || x.op == 18 || x.op == 19 || x.op == 35;
            if (!(x.op == 1 || x.op == 2 || x.op == 3 || x.op == 4 || x.op == 5 || x.op == 8 || x.op == 9)) exact = false;
            for (int a = 0; a < x.n; ++a) {
                const Src& s = x.s[a];
                int need = 0;
                for (int c = 0; c < (x.op == 8 || x.op == 36 || x.op == 33 ? 3 : 4); ++c) if (!each || m >> c & 1) need |= 1 << s.sw[c];
                want[s.type << 16 | s.num] |= need;
                if (s.type == 1 && s.num != position) exact = false;
                if (s.type == 2 && !defs.count(s.num)) { first = std::min(first, int(s.num)); last = std::max(last, int(s.num)); }
            }
        }
        std::reverse(ins.begin(), ins.end());
        for (Ins& i : ins) {
            for (Src& s : i.s) {
                if (const auto d = defs.find(s.num); s.type == 2 && d != defs.end()) { s.fixed = true; memcpy(s.value, d->second.v, 16); }
            }
        }
        ok = last >= first && last < 256 && !ins.empty() && ins.size() < 200 && Flatten();
    }
    // Four points at once, x[k], y[k], z[k] -> to[component][k]. constants: from c[first]. Sines are left out: they are the wind.
    typedef float Four __attribute__((ext_vector_type(4)));
    void At(const float* constants, Four x, Four y, Four z, Four to[4]) const {
        Four s[kSlots];
        s[kIn] = x; s[kIn + 1] = y; s[kIn + 2] = z; s[kIn + 3] = 1; s[kZero] = 0;
        for (const Fixed& f : fixed) s[f.slot] = f.value;
        for (const Taken& t : taken) s[t.slot] = constants[t.from];
        auto root = [](Four d) { return __builtin_elementwise_sqrt(__builtin_elementwise_max(d, Four(1e-20f))); };
        for (const Step& i : steps) {
            const Four a = s[i.a], b = s[i.b];
            Four& d = s[i.d];
            switch (i.op) {
                case 1: d = a; break;
                case 2: d = a + b; break;
                case 3: d = a - b; break;
                case 4: d = a * b + s[i.e]; break;
                case 5: d = a * b; break;
                case 6: for (int k = 0; k < 4; ++k) d[k] = a[k] ? 1 / a[k] : 0; break;
                case 7: d = 1 / root(__builtin_elementwise_abs(a)); break;
                case 10: d = __builtin_elementwise_min(a, b); break;
                case 11: d = __builtin_elementwise_max(a, b); break;
                case 12: for (int k = 0; k < 4; ++k) d[k] = a[k] < b[k]; break;
                case 13: for (int k = 0; k < 4; ++k) d[k] = a[k] >= b[k]; break;
                case 18: d = a * (b - s[i.e]) + s[i.e]; break;
                case 19: d = a - __builtin_elementwise_floor(a); break;
                case 35: d = __builtin_elementwise_abs(a); break;
                case kNegate: d = -a; break;
                case kUnit: d = __builtin_elementwise_min(__builtin_elementwise_max(a, Four(0)), Four(1)); break;
            }
        }
        for (int c = 0; c < 4; ++c) to[c] = s[result[c]];
    }
private:
    // The program once more, one number at a time: every value has its own slot, so nothing is written twice and what the
    // position does not need is not there. It runs for every draw.
    enum { kZero, kIn, kFirst = kIn + 4, kSlots = 1536, kNegate = 200, kUnit };
    struct Step { uint8_t op; uint16_t d, a, b, e; };
    struct Taken { uint16_t slot, from; };
    struct Fixed { uint16_t slot; float value; };
    std::vector<Step> steps;
    std::vector<Taken> taken;
    std::vector<Fixed> fixed;
    uint16_t result[4] = {};
    bool Flatten() {
        std::map<int, uint16_t> now, constant;  // register's component -> the slot of its value
        std::map<uint32_t, uint16_t> number;
        uint32_t top = kFirst;
        auto emit = [&](int op, uint16_t a, uint16_t b = kZero, uint16_t e = kZero) { steps.push_back({uint8_t(op), uint16_t(top), a, b, e}); return uint16_t(top++); };
        auto value = [&](float v) {
            uint32_t bits; memcpy(&bits, &v, 4);
            const auto [it, made] = number.emplace(bits, uint16_t(top));
            if (made) fixed.push_back({uint16_t(top++), v});
            return it->second;
        };
        auto src = [&](const Src& s, int c) {
            const int k = s.sw[c];
            uint16_t f = kZero;
            if (s.type == 0) { if (const auto it = now.find((s.num & 31) << 2 | k); it != now.end()) f = it->second; }
            else if (s.type == 1) { if (s.num == position) f = uint16_t(kIn + k); }
            else if (s.type == 2 && s.fixed) f = value(s.value[k]);
            else if (s.type == 2) {
                const auto [it, made] = constant.emplace(s.num << 2 | k, uint16_t(top));
                if (made) taken.push_back({uint16_t(top++), uint16_t(4 * (s.num - first) + k)});
                f = it->second;
            }
            if (s.mod == 11 || s.mod == 12) f = emit(35, f);
            if (s.mod == 1 || s.mod == 12) f = emit(kNegate, f);
            return f;
        };
        for (const Ins& i : ins) {
            if (top > kSlots - 100) return false;
            uint16_t t[4] = {};
            const Src *A = &i.s[0], *B = &i.s[1], *E = &i.s[2];
            if (i.op == 8 || i.op == 9 || i.op == 36) {
                uint16_t d = kZero;
                for (int c = 0; c < (i.op == 9 ? 4 : 3); ++c) { const uint16_t a = src(*A, c), b = i.op == 36 ? a : src(*B, c); d = c ? emit(4, a, b, d) : emit(5, a, b); }
                if (i.op == 36) { d = emit(7, d); for (int c = 0; c < 4; ++c) t[c] = emit(5, src(*A, c), d); }
                else for (uint16_t& f : t) f = d;
            } else for (int c = 0; c < 4; ++c) if (i.mask >> c & 1) {
                if (i.op == 37) { t[c] = value(c == 0); continue; }
                const uint16_t a = src(*A, c), b = i.n > 1 ? src(*B, c) : uint16_t(kZero), e = i.n > 2 ? src(*E, c) : uint16_t(kZero);
                t[c] = i.op == 1 ? a : emit(i.op, a, b, e);
            }
            const int to = i.to_type == out_type && int(i.to) == out ? 32 : i.to & 31;
            for (int c = 0; c < 4; ++c) if (i.mask >> c & 1) now[to << 2 | c] = i.sat ? emit(kUnit, t[c]) : t[c];
        }
        std::vector<char> want(top);
        for (int c = 0; c < 4; ++c) { const auto it = now.find(32 << 2 | c); result[c] = it == now.end() ? uint16_t(kZero) : it->second; want[result[c]] = 1; }
        std::vector<Step> kept;
        for (size_t k = steps.size(); k-- > 0;) if (const Step& i = steps[k]; want[i.d]) { want[i.a] = want[i.b] = want[i.e] = 1; kept.push_back(i); }
        steps.assign(kept.rbegin(), kept.rend());
        std::erase_if(taken, [&](const Taken& t) { return !want[t.slot]; });
        std::erase_if(fixed, [&](const Fixed& f) { return !want[f.slot]; });
        return true;
    }
    static uint32_t Type(uint32_t t) { return (t >> 28 & 7) | (t >> 8 & 0x18); }
    static bool Known(int op) { return (op >= 1 && op <= 13) || op == 18 || op == 19 || op == 35 || op == 36 || op == 37; }
};
struct Box { float mid[3], half[3]; };
// How the box lies on a picture of w x h: pixels per unit of the model at its nearest point (0: the eye may be inside or it
// cannot be said), and whether all of it is beside the picture.
struct Seen { float scale; bool outside; };
inline Seen Look(const Place& p, const float* constants, const Box& b, float w, float h) {
    float row[4][3], reach[4] = {}, left = 0, right = 0, up = 0, down = 0, step[3];
    for (int k = 0; k < 3; ++k) step[k] = std::max(b.half[k], 1e-4f);
    Place::Four x4 = b.mid[0], y4 = b.mid[1], z4 = b.mid[2], q[4];
    x4[1] += step[0]; y4[2] += step[1]; z4[3] += step[2];
    p.At(constants, x4, y4, z4, q);
    const Vec4 m = {{q[0][0], q[1][0], q[2][0], q[3][0]}};
    for (int k = 0; k < 3; ++k) {
        for (int c = 0; c < 4; ++c) { row[c][k] = (q[c][k + 1] - m.v[c]) / step[k]; reach[c] += std::fabs(row[c][k]) * b.half[k]; }
        left += std::fabs(row[3][k] + row[0][k]) * b.half[k]; right += std::fabs(row[3][k] - row[0][k]) * b.half[k];
        down += std::fabs(row[3][k] + row[1][k]) * b.half[k]; up += std::fabs(row[3][k] - row[1][k]) * b.half[k];
    }
    Seen s{0, false};
    s.outside = m.v[3] + m.v[0] + left < 0 || m.v[3] - m.v[0] + right < 0 || m.v[3] + m.v[1] + down < 0 || m.v[3] - m.v[1] + up < 0 || m.v[3] + reach[3] < 0;
    const float near = m.v[3] - reach[3];
    if (!(near > 1e-3f)) return s;
    // A point moves on the picture by (dx - x/w dw) / w: what turns it along the depth too counts by where it can lie.
    const float ex = std::min(1.f, (std::fabs(m.v[0]) + reach[0]) / near), ey = std::min(1.f, (std::fabs(m.v[1]) + reach[1]) / near);
    float x = 0, y = 0;
    for (int k = 0; k < 3; ++k) { const float a = std::fabs(row[0][k]) + ex * std::fabs(row[3][k]), c = std::fabs(row[1][k]) + ey * std::fabs(row[3][k]); x += a * a; y += c * c; }
    s.scale = std::max(std::sqrt(x) * w, std::sqrt(y) * h) / 2 / near;
    if (!std::isfinite(s.scale)) s.scale = 0;
    return s;
}
// One vertex: position, then what the surface wears, in units of length (see Weights).
constexpr int kDim = 8;  // xyz, normal, uv
struct Vertex { float v[kDim]; };
struct Level { uint32_t start, prims; float error; };  // indices into Result::index
struct Result { std::vector<uint32_t> index; std::vector<Level> levels; };
struct Quadric {
    double a[kDim * (kDim + 1) / 2] = {}, b[kDim] = {}, c = 0, w = 0;
    void operator+=(const Quadric& q) { for (int i = 0; i < kDim * (kDim + 1) / 2; ++i) a[i] += q.a[i]; for (int i = 0; i < kDim; ++i) b[i] += q.b[i]; c += q.c; w += q.w; }
    double At(const Vertex& p) const {
        double r = c;
        int k = 0;
        for (int i = 0; i < kDim; ++i) { double s = b[i] * 2; for (int j = 0; j < i; ++j) s += 2 * a[k++] * p.v[j]; s += a[k++] * p.v[i]; r += s * p.v[i]; }
        return std::max(r, 0.0);
    }
};
// The distance to the plane of a triangle in all its dimensions (Garland and Heckbert 1998).
inline Quadric Of(const Vertex& p, const Vertex& q, const Vertex& r, double weight) {
    double e1[kDim], e2[kDim], l = 0, d = 0, n = 0;
    for (int i = 0; i < kDim; ++i) { e1[i] = double(q.v[i]) - p.v[i]; l += e1[i] * e1[i]; }
    l = std::sqrt(l);
    for (double& x : e1) x = l > 0 ? x / l : 0;
    for (int i = 0; i < kDim; ++i) { e2[i] = double(r.v[i]) - p.v[i]; d += e2[i] * e1[i]; }
    for (int i = 0; i < kDim; ++i) { e2[i] -= d * e1[i]; n += e2[i] * e2[i]; }
    n = std::sqrt(n);
    for (double& x : e2) x = n > 0 ? x / n : 0;
    double p1 = 0, p2 = 0, pp = 0;
    for (int i = 0; i < kDim; ++i) { p1 += p.v[i] * e1[i]; p2 += p.v[i] * e2[i]; pp += double(p.v[i]) * p.v[i]; }
    Quadric s;
    int k = 0;
    for (int i = 0; i < kDim; ++i) {
        for (int j = 0; j <= i; ++j) s.a[k++] = weight * ((i == j) - e1[i] * e1[j] - e2[i] * e2[j]);
        s.b[i] = weight * (p1 * e1[i] + p2 * e2[i] - p.v[i]);
    }
    s.c = weight * (pp - p1 * p1 - p2 * p2);
    s.w = weight;
    return s;
}
inline void Cross(const float* a, const float* b, const float* c, double* n) {
    const double u[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]}, v[3] = {double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
    n[0] = u[1] * v[2] - u[2] * v[1]; n[1] = u[2] * v[0] - u[0] * v[2]; n[2] = u[0] * v[1] - u[1] * v[0];
}
// Edges are closed onto one of their ends, the cheapest first; only indices change. Vertices at one place (a seam of the
// texture, a sharp edge) move together, and only along the seam. `most`: no level worse than this.
inline Result Thin(const std::vector<Vertex>& vert, const std::vector<uint32_t>& index, float most) {
    Result out;
    const uint32_t nv = uint32_t(vert.size()), nt = uint32_t(index.size() / 3);
    if (nt < 16) return out;
    struct Key { float p[3]; bool operator==(const Key& o) const { return !memcmp(p, o.p, 12); } };
    struct Hash { size_t operator()(const Key& k) const { uint32_t h[3]; memcpy(h, k.p, 12); return (h[0] * 73856093u) ^ (h[1] * 19349663u) ^ (h[2] * 83492791u); } };
    std::unordered_map<Key, uint32_t, Hash> places;
    std::vector<uint32_t> at(nv);  // vertex -> place
    std::vector<uint32_t> face;    // the triangles left, by vertex
    std::vector<uint32_t> any;     // a vertex of each place
    for (uint32_t i = 0; i < nv; ++i) {
        Key k{{vert[i].v[0] + 0.f, vert[i].v[1] + 0.f, vert[i].v[2] + 0.f}};
        const auto [it, made] = places.emplace(k, uint32_t(any.size()));
        if (made) any.push_back(i);
        at[i] = it->second;
    }
    face.reserve(index.size());
    for (uint32_t t = 0; t < nt; ++t) {
        const uint32_t *f = &index[3 * t], a = at[f[0]], b = at[f[1]], c = at[f[2]];
        if (a != b && b != c && a != c) face.insert(face.end(), f, f + 3);
    }
    uint32_t left = uint32_t(face.size() / 3);
    const uint32_t np = uint32_t(any.size()), faces = left;
    std::vector<std::vector<uint32_t>> round(np);  // place -> its triangles
    std::vector<Quadric> q(nv);
    std::vector<char> dead(faces);
    std::unordered_map<uint64_t, int> edge;
    auto id = [](uint32_t a, uint32_t b) { return uint64_t(std::min(a, b)) << 32 | std::max(a, b); };
    for (uint32_t t = 0; t < faces; ++t) {
        const uint32_t* f = &face[3 * t];
        double n[3];
        Cross(vert[f[0]].v, vert[f[1]].v, vert[f[2]].v, n);
        const double area = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) / 2;
        const Quadric one = Of(vert[f[0]], vert[f[1]], vert[f[2]], std::max(area, 1e-12));
        for (int k = 0; k < 3; ++k) { q[f[k]] += one; round[at[f[k]]].push_back(t); ++edge[id(at[f[k]], at[f[(k + 1) % 3]])]; }
    }
    // An open edge keeps its line: a wall through it, across the triangle.
    for (uint32_t t = 0; t < faces; ++t) for (int k = 0; k < 3; ++k) {
        const uint32_t a = face[3 * t + k], b = face[3 * t + (k + 1) % 3];
        if (edge[id(at[a], at[b])] != 1) continue;
        double n[3], w[3], e[3], l = 0, d = 0;
        Cross(vert[face[3 * t]].v, vert[face[3 * t + 1]].v, vert[face[3 * t + 2]].v, n);
        for (int i = 0; i < 3; ++i) e[i] = double(vert[b].v[i]) - vert[a].v[i];
        w[0] = e[1] * n[2] - e[2] * n[1]; w[1] = e[2] * n[0] - e[0] * n[2]; w[2] = e[0] * n[1] - e[1] * n[0];
        for (double x : w) l += x * x;
        l = std::sqrt(l);
        if (l <= 0) continue;
        for (int i = 0; i < 3; ++i) { w[i] /= l; d -= w[i] * vert[a].v[i]; }
        const double weight = e[0] * e[0] + e[1] * e[1] + e[2] * e[2];
        Quadric s;
        for (int i = 0, m = 0; i < 3; ++i) { for (int j = 0; j <= i; ++j) s.a[m++] = weight * w[i] * w[j]; s.b[i] = weight * d * w[i]; }
        s.c = weight * d * d;
        q[a] += s; q[b] += s;  // its weight stays out of w: errors along the edge count in full
    }
    struct Move { double cost; uint32_t from, to, when; bool operator<(const Move& o) const { return cost > o.cost; } };
    std::priority_queue<Move> queue;
    std::vector<uint32_t> when(np);
    std::vector<std::pair<uint32_t, uint32_t>> pairs;  // vertex of `from` -> vertex of `to`
    auto price = [&](uint32_t from, uint32_t to) -> double {
        pairs.clear();
        for (uint32_t t : round[from]) {
            if (dead[t]) continue;
            const uint32_t* f = &face[3 * t];
            uint32_t a = ~0u, b = ~0u;
            for (int k = 0; k < 3; ++k) { if (at[f[k]] == from) a = f[k]; else if (at[f[k]] == to) b = f[k]; }
            auto it = std::find_if(pairs.begin(), pairs.end(), [&](auto& p) { return p.first == a; });
            if (it == pairs.end()) pairs.push_back({a, b}); else if (b != ~0u) { if (it->second != ~0u && it->second != b) return -1; it->second = b; }
        }
        double worst = 0;
        for (const auto& [a, b] : pairs) {
            if (b == ~0u) return -1;
            const Quadric& u = q[a];
            worst = std::max(worst, u.At(vert[b]) / std::max(u.w, 1e-12));
        }
        return pairs.empty() ? -1 : worst;
    };
    auto offer = [&](uint32_t a, uint32_t b) {
        const double x = price(a, b), y = price(b, a);
        if (x < 0 && y < 0) return;
        const bool first = y < 0 || (x >= 0 && x <= y);
        queue.push({first ? x : y, first ? a : b, first ? b : a, when[a] + when[b]});
    };
    for (const auto& [e, n] : edge) offer(uint32_t(e >> 32), uint32_t(e));
    double reached = 0;
    uint32_t next = left * 7 / 10;
    std::vector<uint32_t> near;
    auto keep = [&] {
        out.levels.push_back({uint32_t(out.index.size()), left, float(std::sqrt(reached))});
        for (uint32_t t = 0; t < faces; ++t) if (!dead[t]) out.index.insert(out.index.end(), &face[3 * t], &face[3 * t] + 3);
    };
    while (!queue.empty() && left > 8) {
        const Move m = queue.top();
        queue.pop();
        if (when[m.from] == ~0u || when[m.to] == ~0u || m.when != when[m.from] + when[m.to]) continue;
        if (std::sqrt(m.cost) > most) break;
        if (price(m.from, m.to) < 0) continue;
        bool turned = false;
        for (uint32_t t : round[m.from]) {
            if (dead[t]) continue;
            const uint32_t* f = &face[3 * t];
            if (at[f[0]] == m.to || at[f[1]] == m.to || at[f[2]] == m.to) continue;
            const float* p[3]; const float* n[3];
            for (int k = 0; k < 3; ++k) { p[k] = vert[f[k]].v; n[k] = at[f[k]] == m.from ? vert[any[m.to]].v : p[k]; }
            double a[3], b[3];
            Cross(p[0], p[1], p[2], a); Cross(n[0], n[1], n[2], b);
            const double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2], la = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
            if (dot <= 0.2 * std::sqrt(la * lb)) { turned = true; break; }
        }
        if (turned) continue;
        reached = std::max(reached, m.cost);
        for (const auto& [a, b] : pairs) q[b] += q[a];
        for (uint32_t t : round[m.from]) {
            if (dead[t]) continue;
            uint32_t* f = &face[3 * t];
            if (at[f[0]] == m.to || at[f[1]] == m.to || at[f[2]] == m.to) { dead[t] = 1; --left; continue; }
            for (int k = 0; k < 3; ++k) if (at[f[k]] == m.from) for (const auto& [a, b] : pairs) if (a == f[k]) { f[k] = b; break; }
            round[m.to].push_back(t);
        }
        round[m.from].clear();
        when[m.from] = ~0u;
        auto& r = round[m.to];
        r.erase(std::remove_if(r.begin(), r.end(), [&](uint32_t t) { return dead[t]; }), r.end());
        ++when[m.to];
        near.clear();
        for (uint32_t t : r) for (int k = 0; k < 3; ++k) if (at[face[3 * t + k]] != m.to) near.push_back(at[face[3 * t + k]]);
        std::sort(near.begin(), near.end());
        near.erase(std::unique(near.begin(), near.end()), near.end());
        for (uint32_t p : near) offer(p, m.to);
        if (left <= next) { keep(); next = left * 6 / 10; }
    }
    if (out.levels.empty() ? left < faces * 9 / 10 : left < out.levels.back().prims * 85 / 100) keep();
    return out;
}
}  // namespace thin
