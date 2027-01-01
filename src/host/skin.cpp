// Unity's inner loop for bodies that bend (position, normal and tangent, four bones), by hand: a quarter of its workers' time.
// The x86 code calls a function for every vertex and keeps the matrices in memory. Native_<address>: tools/recomp/player.py.
#include <arm_neon.h>
#include "guest.h"
namespace native {
// in, count, offsets of normal and tangent, stride, out, its stride, bones (4 columns each), weights (4 weights, 4 numbers of bones)
extern "C" void Native_007a8b40(Ctx* c) {
    const uint8_t* in = G(Arg(c, 0));
    const int32_t n = int32_t(Arg(c, 1));
    const uint32_t normal = Arg(c, 2), tangent = Arg(c, 3), step = Arg(c, 4), out_step = Arg(c, 6);
    uint8_t* out = G(Arg(c, 5));
    const uint8_t *bones = G(Arg(c, 7)), *weights = G(Arg(c, 8));
    auto load = [](const uint8_t* p) { return vreinterpretq_f32_u8(vld1q_u8(p)); };
    auto store = [](uint8_t* p, float32x4_t v) { vst1q_u8(p, vreinterpretq_u8_f32(v)); };
    for (int32_t i = 0; i < n; ++i, in += step, out += out_step, weights += 32) {
        const float32x4_t w = load(weights);
        uint32_t b[4];
        memcpy(b, weights + 16, 16);
        const uint8_t *m0 = bones + (b[0] << 6), *m1 = bones + (b[1] << 6), *m2 = bones + (b[2] << 6), *m3 = bones + (b[3] << 6);
        float32x4_t k[4];
        for (int j = 0; j < 4; ++j)
            k[j] = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(load(m0 + 16 * j), w, 0), load(m1 + 16 * j), w, 1), load(m2 + 16 * j), w, 2), load(m3 + 16 * j), w, 3);
        const float32x4_t p = load(in), q = load(in + normal), t = load(in + tangent);  // read before anything is written, as there
        auto turn = [&](float32x4_t v) { return vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(k[0], v, 0), k[1], v, 1), k[2], v, 2); };
        store(out, vcopyq_laneq_f32(vaddq_f32(turn(p), k[3]), 3, p, 3));  // the fourth number stays what it was
        store(out + normal, vcopyq_laneq_f32(turn(q), 3, q, 3));
        store(out + tangent, vcopyq_laneq_f32(turn(t), 3, t, 3));
    }
    Return(c, uint32_t(n), 0);
}
}
