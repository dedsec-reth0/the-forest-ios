// The busiest loops of fmod.dll's mixer, by hand: its x86 code keeps every filter's state in memory between samples and calls a
// function per filter and sample. Same operations in the same order, so the same samples come out (tests/fmod_dsp.cpp compares
// them with the recompiled originals). Native_<address in the DLL>: tools/recomp/fmod.py names them.
#include <arm_neon.h>

#include <algorithm>
#include <cmath>

#include "guest.h"

namespace native {
namespace {
template <typename T> inline T* At(uint32_t va) { return reinterpret_cast<T*>(G(va)); }
constexpr uint32_t kBase = 0x10240000u;  // tools/regen.sh

// ---- the low pass (two resonant filters in a row, FMOD_DSP_TYPE_LOWPASS) ----
template <int N> using Vec = float __attribute__((ext_vector_type(N)));
template <int N> void LowPass(uint32_t self, const float* in, float* out, uint32_t frames, uint32_t channels, uint32_t first, float tiny) {
    typedef Vec<N> V;
    const float* k = At<float>(self + 0x34c);
    const V k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3], k4 = k[4], k5 = k[5], k6 = k[6], k7 = k[7], k8 = k[8];
    float* state = At<float>(self + 0x14c) + 4 * first;
    V a1, a2, b1, b2;
    for (int c = 0; c < N; ++c) { a1[c] = state[4 * c]; a2[c] = state[4 * c + 1]; b1[c] = state[4 * c + 2]; b2[c] = state[4 * c + 3]; }
    in += first; out += first;
    for (uint32_t i = 0; i < frames; ++i, in += channels, out += channels) {
        V x;
        for (int c = 0; c < N; ++c) x[c] = in[c];
        const V a = (x + tiny) * k0 - a1 * k1 - a2 * k2;
        const V b = a2 * k4 + a1 * k3 - b1 * k5 - b2 * k6 + a;
        const V y = b + (b2 * k8 + b1 * k7);
        a2 = a1; a1 = a; b2 = b1; b1 = b;
        for (int c = 0; c < N; ++c) out[c] = y[c];
        tiny = -tiny;
    }
    for (int c = 0; c < N; ++c) { state[4 * c] = a1[c]; state[4 * c + 1] = a2[c]; state[4 * c + 2] = b1[c]; state[4 * c + 3] = b2[c]; }
}

// Any other number of channels: one after the other, summed in another order and with a tiny number of its own.
void LowPassAny(uint32_t self, const float* in, float* out, uint32_t frames, uint32_t channels, float& tiny) {
    const float* k = At<float>(self + 0x34c);
    for (uint32_t c = 0; c < channels; ++c) {
        float* h = At<float>(self + 0x14c) + 4 * c;
        float a1 = h[0], a2 = h[1], b1 = h[2], b2 = h[3];
        for (uint32_t i = c, n = frames; n; --n, i += channels) {
            const float a = (in[i] + tiny) * k[0] - a1 * k[1] - a2 * k[2];
            const float b = k[3] * a1 + a + k[4] * a2 - k[5] * b1 - k[6] * b2;
            out[i] = k[7] * b1 + b + k[8] * b2;
            a2 = a1; a1 = a; b2 = b1; b1 = b;
            tiny = -tiny;
        }
        h[0] = a1; h[1] = a2; h[2] = b1; h[3] = b2;
    }
}

// ---- 5.1 to stereo (f_10098460): seven filters, two pairs of all-pass chains, and a gain that follows how one-sided the sound is ----
// x87 code: single results are rounded to float at every store, so float arithmetic gives the same; where it keeps a product
// for the next addition, the product is exact in double and a fused operation rounds once, like it.
inline float32x4_t Sum(float32x4_t x, float32x4_t k, float32x4_t m) {  // float(double(x) * k + m)
    const float64x2_t lo = vfmaq_f64(vcvt_f64_f32(vget_low_f32(m)), vcvt_f64_f32(vget_low_f32(x)), vcvt_f64_f32(vget_low_f32(k)));
    return vcvt_high_f32_f64(vcvt_f32_f64(lo), vfmaq_f64(vcvt_high_f64_f32(m), vcvt_high_f64_f32(x), vcvt_high_f64_f32(k)));
}
struct Filters {  // four channels side by side
    float32x4_t k[5], h0, h1;
    inline float32x4_t Run(float32x4_t x) {
        const float32x4_t zero = vdupq_n_f32(0), t = vaddq_f32(vaddq_f32(h0, vmulq_f32(k[0], x)), zero);
        h0 = vaddq_f32(vaddq_f32(h1, Sum(x, k[2], vmulq_f32(k[1], t))), zero);
        h1 = vaddq_f32(Sum(x, k[4], vmulq_f32(k[3], t)), zero);
        return t;
    }
};
struct AllPass {
    float32x4_t k0, k1, h;
    inline float32x4_t Run(float32x4_t x) {
        const float32x4_t zero = vdupq_n_f32(0), t = vaddq_f32(vaddq_f32(vmulq_f32(k0, x), h), zero);
        h = vaddq_f32(vaddq_f32(x, vmulq_f32(k1, t)), zero);
        return t;
    }
};
// The original clears one tiny value of the state per sample, in turns; here all of them once per block, in the same places.
void Flush(uint32_t list, uint32_t index, uint32_t count, uint32_t frames) {
    const uint32_t n = R32(count);
    if (!n || n > 64) return;
    for (uint32_t i = 0; i < n; ++i) {
        float* v = At<float>(R32(R32(list) + 4 * i));
        if (*v < 1.0000000036274937e-15f && *v > -1.0000000036274937e-15f) *v = 0;
    }
    W32(index, (R32(index) + frames) % n);
}
void Surround(uint32_t st, const float* in, float* out, uint32_t frames) {
    const bool six = R32(st) != 0;
    const float gain = *At<float>(st + 4);
    const float *kMain = At<float>(R32(st + 0x70)), *kLow = At<float>(R32(st + 0x74)), *kFollow = At<float>(R32(st + 0x78));
    float* hist = At<float>(R32(st + 8) + 0x60);  // pairs; the channels in the order below
    static constexpr int kSlot[8] = {0, 1, 3, 4, 2, 6, 5, -1};  // of L R SL SR | C LFE - , nothing
    Filters f[2];
    for (int v = 0; v < 2; ++v) {
        float h[2][4] = {}, k[5][4] = {};
        for (int l = 0; l < 4; ++l) {
            const int slot = kSlot[4 * v + l];
            if (slot < 0) continue;
            h[0][l] = hist[2 * slot]; h[1][l] = hist[2 * slot + 1];
            for (int j = 0; j < 5; ++j) k[j][l] = (slot == 6 ? kLow : kMain)[j];
        }
        f[v].h0 = vld1q_f32(h[0]); f[v].h1 = vld1q_f32(h[1]);
        for (int j = 0; j < 5; ++j) f[v].k[j] = vld1q_f32(k[j]);
    }
    const uint32_t chain[2] = {st + 0x18, st + 0x44};
    AllPass a[3];
    for (int j = 0; j < 3; ++j) {
        float k0[4], k1[4], h[4];
        for (int l = 0; l < 4; ++l) {  // left, surround left, right, surround right
            const uint32_t c = chain[l / 2], n = uint32_t(j + 3 * (l & 1));
            const float* k = At<float>(R32(c + 0x10 + 4 * n));
            k0[l] = k[0]; k1[l] = k[1]; h[l] = At<float>(R32(c))[n];
        }
        a[j] = {vld1q_f32(k0), vld1q_f32(k1), vld1q_f32(h)};
    }
    float left = *At<float>(st + 0x80), right = *At<float>(st + 0x84);
    const double follow = kFollow[0], rise = kFollow[1];
    constexpr double k71 = 0.7099999785423279, k355 = 0.35499998927116394;
    for (uint32_t i = 0; i < frames; ++i, in += 6, out += 2) {
        const float32x4_t zero = vdupq_n_f32(0);
        const float front[4] = {in[0], in[1], in[4], in[5]}, middle[4] = {in[2], in[3], 0, 0};
        float32x4_t x = vaddq_f32(vmulq_n_f32(vld1q_f32(front), gain), zero), c = vaddq_f32(vmulq_n_f32(vld1q_f32(middle), gain), zero);
        if (six) {
            x = f[0].Run(x);
            c = f[1].Run(c);
        } else {  // only the low channel's
            const Filters was = f[1];
            c = vsetq_lane_f32(vgetq_lane_f32(f[1].Run(c), 1), c, 1);
            f[1].h0 = vsetq_lane_f32(vgetq_lane_f32(f[1].h0, 1), was.h0, 1);
            f[1].h1 = vsetq_lane_f32(vgetq_lane_f32(f[1].h1, 1), was.h1, 1);
        }
        const float low = float(double(vgetq_lane_f32(c, 1)) * k71 + 0.0);
        const double centre = double(vgetq_lane_f32(c, 0)) * k71 + 0.0;
        const float back = float(double(vgetq_lane_f32(c, 2)) * k355 + 0.0);
        const float sl = vgetq_lane_f32(x, 2) + back, sr = back + vgetq_lane_f32(x, 3);
        const float fl = float(double(vgetq_lane_f32(x, 0) + low) + centre), fr = float(double(low + vgetq_lane_f32(x, 1)) + centre);
        const float mix[4] = {fl, sl, fr, sr};
        float32x4_t m = vld1q_f32(mix);
        for (AllPass& p : a) m = p.Run(m);
        const float asl = sl < 0 ? -sl : sl, asr = sr < 0 ? -sr : sr;
        left = float((follow * left + 0.0) + (rise * asl + 0.0));
        right = float((follow * right + 0.0) + (rise * asr + 0.0));
        float r = float(double(right) * 0.25 + 0.0) / float(double(left) + 9.999999717180685e-10);
        if (r < 0.0625f) r = 0.0625f;
        float g = 0.7099999785423279f, h = 0.7099999785423279f;
        if (r < 0.25f) {
            const float y = float(double(r) * 4.0 + 0.0), y2 = y * y + 0.0f;
            const float v = float(double(y) * 0.48249998688697815 + 0.0);
            g = float(double(float((double(y2) * -0.1738000065088272 + 0.0) + v)) + 0.3953000009059906);
        } else {
            if (r > 0.9994000196456909) r = 0.9994000196456909f;
            const float r2 = r * r + 0.0f, a1 = float(double(r) * -1.0 + 0.0);
            const float a2 = float(double(a1) + (double(r2) * 0.9775999784469604 + 0.0));
            const float r3 = float(double(r) * r2 + 0.0);
            const float a3 = float(double(a2) + (double(r3) * -0.37119999527931213 + 0.0));
            h = float(double(a3) + 0.8999999761581421);
        }
        const double pl = vgetq_lane_f32(m, 1), pr = vgetq_lane_f32(m, 3);
        const float s = float((g * pl + 0.0) + pr * k71);
        out[1] = float(double(vgetq_lane_f32(m, 2)) - s);
        const float t = float((0.0 + k71 * pl) + (pr * h + 0.0));
        out[0] = t + vgetq_lane_f32(m, 0);
    }
    *At<float>(st + 0x80) = left; *At<float>(st + 0x84) = right;
    for (int v = 0; v < 2; ++v) {
        float h[2][4];
        vst1q_f32(h[0], f[v].h0); vst1q_f32(h[1], f[v].h1);
        for (int l = 0; l < 4; ++l) if (const int slot = kSlot[4 * v + l]; slot >= 0) { hist[2 * slot] = h[0][l]; hist[2 * slot + 1] = h[1][l]; }
    }
    for (int j = 0; j < 3; ++j) {
        float h[4];
        vst1q_f32(h, a[j].h);
        for (int l = 0; l < 4; ++l) At<float>(R32(chain[l / 2]))[uint32_t(j + 3 * (l & 1))] = h[l];
    }
    for (const uint32_t c : chain) Flush(c + 4, c + 8, c + 0xc, frames);
    Flush(st + 0xc, st + 0x10, st + 0x14, frames);
}

// ---- Vorbis: the bit reader (a window of 128 bits) and the search for a codeword ----
typedef unsigned __int128 Bits;
inline Bits Window(uint32_t b) { Bits w; memcpy(&w, At<void>(b), 16); return w; }
inline void Skip(uint32_t b, uint32_t n) {
    Bits w = n > 0x7f ? 0 : Window(b) >> n;
    int32_t have = int32_t(R32(b + 0x10)) - int32_t(n), left = int32_t(R32(b + 0x40));
    if (have < 64 && left > 0) {  // eight more bytes; it reads sixteen at an address that ends in 0 and uses them in two halves
        const uint32_t from = R32(b + 0x20), half = R32(b + 0x30) ^ 1, by = uint32_t(64 - have);
        uint64_t next[2];
        memcpy(next, At<void>(from), 16);
        const Bits more = Bits(next[half ? 1 : 0]) << 64;
        if (by <= 0x7f) w |= more >> by;
        const int32_t bytes = std::min(left, 8);
        W32(b + 0x30, half); W32(b + 0x20, from + (half << 4)); W32(b + 0x40, uint32_t(left - bytes));
        have += 8 * bytes;
    }
    memcpy(At<void>(b), &w, 16);
    W32(b + 0x10, uint32_t(have));
}
inline uint32_t Low(uint32_t b, int32_t n) { return n > 0 ? R32(b) & (0xffffffffu >> (32 - n)) : 0; }
int32_t Codeword(uint32_t book, uint32_t b) {
    const int32_t have = int32_t(R32(b + 0x10)), first = int8_t(R8(book + 0x26));
    const uint32_t lengths = R32(book + 0xc);
    int32_t at = 0;
    if (have >= first && int32_t(Low(b, first)) >= 0) {
        const uint32_t e = R16(R32(book + 0x10) + 2 * Low(b, first));
        if (!(e & 0x8000)) { Skip(b, uint32_t(int32_t(int8_t(R8(lengths + e - 1))))); return int32_t(e) - 1; }
        at = int32_t(e & 0x7fff);
    }
    const uint32_t code = __builtin_bitreverse32(have > 0 ? Low(b, std::min<int32_t>(have, int8_t(R8(book + 0x21)))) : ~0u);
    const uint32_t list = R32(book + 8);
    if (R8(book + 0x24) == 2) {
        const uint16x8_t x = vdupq_n_u16(uint16_t(code >> 16));
        const int32_t used = int16_t(R16(book + 0x1e));
        for (at &= ~7;; at += 8) {
            const uint64_t over = vget_lane_u64(vreinterpret_u64_u8(vmovn_u16(vcgtq_u16(vld1q_u16(At<uint16_t>(list + 2 * uint32_t(at))), x))), 0);
            if (used - at < 0) { at = used - 1; break; }
            if (over) { at += int32_t(__builtin_ctzll(over) / 8) - 1; break; }
        }
    } else {
        const uint32x4_t x = vdupq_n_u32(code >> 1);
        for (at &= ~3;; at += 4) {
            const uint64_t over = vget_lane_u64(vreinterpret_u64_u16(vmovn_u32(vcgtq_u32(vshrq_n_u32(vld1q_u32(At<uint32_t>(list + 4 * uint32_t(at))), 1), x))), 0);
            if (over) { at += int32_t(__builtin_ctzll(over) / 16) - 1; break; }
        }
    }
    Skip(b, uint32_t(int32_t(int8_t(R8(lengths + uint32_t(at))))));
    return at;
}
}  // namespace
}  // namespace native

using namespace native;
extern "C" void Native_1005d1f0(Ctx* c) {  // thiscall (in, out, frames, channels)
    const float* in = At<float>(Arg(c, 0));
    float* out = At<float>(Arg(c, 1));
    const uint32_t frames = Arg(c, 2), channels = Arg(c, 3);
    float* tiny = At<float>(kBase + 0x147370);  // against denormals: added with alternating sign
    if (channels == 1) LowPass<1>(c->ecx, in, out, frames, channels, 0, *tiny);
    else if (channels == 2 || channels == 6 || channels == 8) for (uint32_t n = 0; n < channels; n += 2) LowPass<2>(c->ecx, in, out, frames, channels, n, *tiny);
    else return LowPassAny(c->ecx, in, out, frames, channels, *At<float>(kBase + 0x14736c)), Return(c, 0, 4);
    if (frames & 1) *tiny = -*tiny;
    Return(c, 0, 4);
}
extern "C" void Native_10098460(Ctx* c) {  // thiscall (in, out, frames)
    if (Arg(c, 2)) Surround(R32(c->ecx + 0x7c), At<float>(Arg(c, 0)), At<float>(Arg(c, 1)), Arg(c, 2));
    Return(c, 0, 3);
}
extern "C" void Native_10002070(Ctx* c) { Skip(Arg(c, 0), Arg(c, 1)); Return(c, 0, 0); }
extern "C" void Native_10004dd0(Ctx* c) { Return(c, uint32_t(Codeword(Arg(c, 0), Arg(c, 1))), 0); }
extern "C" void Native_10003bb0(Ctx* c) {  // read
    const uint32_t b = Arg(c, 0), n = Arg(c, 1), low = Low(b, int32_t(n));
    const bool enough = int32_t(R32(b + 0x10)) >= int32_t(n);
    Skip(b, n);
    Return(c, enough ? low : ~0u, 0);
}
