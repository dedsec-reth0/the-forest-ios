#include "interp.h"

#include <cfenv>
#include <cmath>

#include "runtime_fp.h"

InterpHost g_interp_host = {};
volatile int g_interp_poll = 0;

namespace {

constexpr uint32_t kAccessViolation = 0xc0000005u, kDivideByZero = 0xc0000094u, kIntOverflow = 0xc0000095u,
                   kIllegal = 0xc000001du, kBreakpoint = 0x80000003u;

struct Fault { uint32_t code, address; };
struct Bad {};

inline uint32_t& Reg(Ctx* c, int i) { return (&c->eax)[i]; }
inline uint32_t Sx8(uint32_t v) { return uint32_t(int32_t(int8_t(v))); }

struct Insn {
    Ctx* c;
    uint32_t pc;       // next byte to fetch
    uint32_t seg = 0;  // segment base (fs)
    bool op16 = false, lock = false, rep = false, repne = false;
    // ModRM
    int mod = 0, reg = 0, rm = 0;
    uint32_t ea = 0;

    uint32_t F8() { return *G(pc++); }
    uint32_t F16() { uint16_t v; memcpy(&v, G(pc), 2); pc += 2; return v; }
    uint32_t F32() { uint32_t v; memcpy(&v, G(pc), 4); pc += 4; return v; }
    uint32_t Imm(int bits) { return bits == 8 ? F8() : bits == 16 ? F16() : F32(); }
    bool IsReg() const { return mod == 3; }

    void Modrm() {
        uint32_t b = F8();
        mod = b >> 6; reg = (b >> 3) & 7; rm = b & 7;
        if (mod == 3) return;
        uint32_t a = 0;
        if (rm == 4) {
            uint32_t s = F8();
            int base = s & 7, idx = (s >> 3) & 7;
            if (base == 5 && mod == 0) a = F32(); else a = Reg(c, base);
            if (idx != 4) a += Reg(c, idx) << (s >> 6);
        } else if (rm == 5 && mod == 0) {
            a = F32();
        } else {
            a = Reg(c, rm);
        }
        if (mod == 1) a += Sx8(F8()); else if (mod == 2) a += F32();
        ea = a + seg;
        seg_ok = true;
    }
    bool seg_ok = false;
    // The first 64 KiB are never mapped on Windows; Mono turns the access violation into NullReferenceException.
#ifdef INTERP_LOW_PAGES  // tests/interp_side.cpp: made-up memory everywhere
    uint32_t A() const { return ea; }
#else
    uint32_t A() const { if (ea < 0x10000u) throw Fault{kAccessViolation, ea}; return ea; }
#endif

    uint32_t GetReg(int i, int bits) const {
        if (bits == 8) return i < 4 ? Reg(c, i) & 0xff : (Reg(c, i - 4) >> 8) & 0xff;
        return bits == 16 ? Reg(c, i) & 0xffff : Reg(c, i);
    }
    void SetReg(int i, uint32_t v, int bits) {
        if (bits == 32) Reg(c, i) = v;
        else if (bits == 16) Reg(c, i) = (Reg(c, i) & 0xffff0000u) | (v & 0xffff);
        else if (i < 4) Reg(c, i) = (Reg(c, i) & 0xffffff00u) | (v & 0xff);
        else Reg(c, i - 4) = (Reg(c, i - 4) & 0xffff00ffu) | ((v & 0xff) << 8);
    }
    static uint32_t Load(uint32_t a, int bits) { return bits == 8 ? R8(a) : bits == 16 ? R16(a) : R32(a); }
    static void Store(uint32_t a, uint32_t v, int bits) {
        if (bits == 8) W8(a, uint8_t(v)); else if (bits == 16) W16(a, uint16_t(v)); else W32(a, v);
    }
    uint32_t Get(int bits) const { return IsReg() ? GetReg(rm, bits) : Load(A(), bits); }
    void Set(uint32_t v, int bits) { if (IsReg()) SetReg(rm, v, bits); else Store(A(), v, bits); }

    // Compare-and-swap of a guest operand of any size; returns the old value.
    static uint32_t Cas(uint32_t a, uint32_t expect, uint32_t v, int bits) {
        if (bits == 32) return RecompCas32(a, expect, v);
        if (bits == 8) {
            uint8_t e = uint8_t(expect);
            __atomic_compare_exchange_n(G(a), &e, uint8_t(v), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            return e;
        }
        if (RECOMP_IS_ALIGNED(a, 2)) {
            uint16_t e = uint16_t(expect);
            __atomic_compare_exchange_n(reinterpret_cast<uint16_t*>(G(a)), &e, uint16_t(v), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            return e;
        }
        RecompLockAddr(a);
        uint16_t old, n = uint16_t(v);
        memcpy(&old, G(a), 2);
        if (old == uint16_t(expect)) memcpy(G(a), &n, 2);
        RecompUnlockAddr(a);
        return old;
    }
    // Read-modify-write of the r/m operand; atomic under a lock prefix (f may then run more than once).
    template <typename Fn>
    void Rmw(int bits, Fn f) {
        if (IsReg()) { SetReg(rm, f(GetReg(rm, bits)), bits); return; }
        uint32_t a = A();
        if (!lock) { Store(a, f(Load(a, bits)), bits); return; }
        const Ctx saved = *c;
        uint32_t old = Load(a, bits);
        for (;;) {
            uint32_t v = f(old);
            uint32_t seen = Cas(a, old, v, bits);
            if (seen == old) { RecompFence(); return; }
            old = seen;
            c->cf = saved.cf;
        }
    }
};

uint32_t Alu(Ctx* c, int op, uint32_t a, uint32_t b, int bits) {
    uint32_t r;
    switch (op) {
        case 0: return AddFlags(c, a, b, 0, bits);
        case 1: r = a | b; break;
        case 2: return AddFlags(c, a, b, c->cf, bits);
        case 3: return SubFlags(c, a, b, c->cf, bits);
        case 4: r = a & b; break;
        case 5: case 7: return SubFlags(c, a, b, 0, bits);
        default: r = a ^ b; break;
    }
    RECOMP_FLAGS_LOGIC(c, r, bits);
    return r;
}

uint32_t IncDec(Ctx* c, uint32_t a, bool dec, int bits) {
    uint8_t cf = c->cf;
    uint32_t r = dec ? SubFlags(c, a, 1, 0, bits) : AddFlags(c, a, 1, 0, bits);
    c->cf = cf;
    return r;
}

void Szp(Ctx* c, uint32_t r, int bits) {
    r &= Mask(bits);
    c->zf = r == 0; c->sf = (r >> (bits - 1)) & 1; c->pf = Parity(r);
}

uint32_t Shift(Ctx* c, int op, uint32_t a, uint32_t n, int bits) {
    n &= 31;
    if (!n) return a;
    const uint32_t m = Mask(bits), top = 1u << (bits - 1);
    a &= m;
    uint32_t r;
    switch (op) {
        case 0: { uint32_t k = n % bits; r = k ? ((a << k) | (a >> (bits - k))) & m : a;
                  c->cf = r & 1; c->of = ((r & top) != 0) ^ c->cf; return r; }
        case 1: { uint32_t k = n % bits; r = k ? ((a >> k) | (a << (bits - k))) & m : a;
                  c->cf = (r & top) != 0; c->of = ((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1; return r; }
        case 2: { uint32_t k = bits == 32 ? n : n % (bits + 1); uint64_t w = (uint64_t(c->cf) << bits) | a;
                  const uint64_t wm = (1ull << (bits + 1)) - 1;
                  if (k) w = ((w << k) | (w >> (bits + 1 - k))) & wm;
                  r = uint32_t(w) & m; c->cf = (w >> bits) & 1; c->of = ((r & top) != 0) ^ c->cf; return r; }
        case 3: { uint32_t k = bits == 32 ? n : n % (bits + 1); uint64_t w = (uint64_t(c->cf) << bits) | a;
                  const uint64_t wm = (1ull << (bits + 1)) - 1;
                  if (k) w = ((w >> k) | (w << (bits + 1 - k))) & wm;
                  r = uint32_t(w) & m; c->cf = (w >> bits) & 1; c->of = ((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1; return r; }
        case 5: r = a >> n; c->cf = (a >> (n - 1)) & 1; c->of = (a & top) != 0; break;
        case 7: { int32_t s = bits == 8 ? int8_t(a) : bits == 16 ? int16_t(a) : int32_t(a);
                  c->cf = (s >> (n - 1)) & 1; r = uint32_t(s >> n) & m; c->of = 0; break; }
        default: { uint64_t w = uint64_t(a) << n; r = uint32_t(w) & m; c->cf = (w >> bits) & 1;
                   c->of = ((r & top) != 0) ^ c->cf; break; }
    }
    Szp(c, r, bits);
    return r;
}

uint32_t ShiftD(Ctx* c, bool right, uint32_t a, uint32_t b, uint32_t n, int bits) {
    n &= 31;
    if (!n) return a;
    const uint32_t m = Mask(bits);
    uint32_t r;
    a &= m; b &= m;
    if (right) {
        uint64_t w = (uint64_t(b) << bits) | a;
        if (bits == 16) w |= uint64_t(a) << 32;
        c->cf = (w >> (n - 1)) & 1; r = uint32_t(w >> n) & m;
    } else if (bits == 32) {
        uint64_t w = (uint64_t(a) << 32) | b;
        c->cf = (a >> (32 - n)) & 1; r = uint32_t((w << n) >> 32);
    } else {
        uint64_t w = (uint64_t(a) << 32) | (uint64_t(b) << 16) | a;
        c->cf = (w >> (48 - n)) & 1; r = uint32_t((w << n) >> 32) & m;
    }
    c->of = ((a ^ r) >> (bits - 1)) & 1;
    Szp(c, r, bits);
    return r;
}

bool Cond(const Ctx* c, int cc) {
    bool r;
    switch (cc >> 1) {
        case 0: r = c->of; break;
        case 1: r = c->cf; break;
        case 2: r = c->zf; break;
        case 3: r = c->cf || c->zf; break;
        case 4: r = c->sf; break;
        case 5: r = c->pf; break;
        case 6: r = c->sf != c->of; break;
        default: r = c->zf || c->sf != c->of; break;
    }
    return r != bool(cc & 1);
}

void MulDiv(Insn& i, int bits) {
    Ctx* c = i.c;
    const uint32_t v = i.Get(bits);
    switch (i.reg) {
        case 4: case 5: {
            const bool sg = i.reg == 5;
            if (bits == 8) {
                uint32_t r = sg ? uint32_t(int32_t(int8_t(c->eax)) * int8_t(v)) : (c->eax & 0xff) * v;
                i.SetReg(0, r, 16);
                c->cf = c->of = sg ? int32_t(int16_t(r)) != int8_t(r) : (r >> 8 & 0xff) != 0;
            } else if (bits == 16) {
                uint32_t r = sg ? uint32_t(int32_t(int16_t(c->eax)) * int16_t(v)) : (c->eax & 0xffff) * v;
                i.SetReg(0, r, 16); i.SetReg(2, r >> 16, 16);
                c->cf = c->of = sg ? int32_t(r) != int16_t(r) : (r >> 16) != 0;
            } else {
                uint64_t r = sg ? uint64_t(int64_t(int32_t(c->eax)) * int32_t(v)) : uint64_t(c->eax) * v;
                c->eax = uint32_t(r); c->edx = uint32_t(r >> 32);
                c->cf = c->of = sg ? int64_t(r) != int32_t(r) : (r >> 32) != 0;
            }
            return;
        }
        case 6: {
            if (!v) throw Fault{kDivideByZero, 0};
            uint64_t n = bits == 8 ? c->eax & 0xffff : bits == 16 ? ((c->edx & 0xffff) << 16) | (c->eax & 0xffff)
                                                                  : (uint64_t(c->edx) << 32) | c->eax;
            uint64_t q = n / v, r = n % v;
            if (q > Mask(bits)) throw Fault{kIntOverflow, 0};
            if (bits == 8) i.SetReg(0, uint32_t(q | r << 8), 16);
            else { i.SetReg(0, uint32_t(q), bits); i.SetReg(2, uint32_t(r), bits); }
            return;
        }
        default: {
            if (!v) throw Fault{kDivideByZero, 0};
            int64_t d = bits == 8 ? int8_t(v) : bits == 16 ? int16_t(v) : int32_t(v);
            int64_t n = bits == 8 ? int16_t(c->eax) : bits == 16 ? int32_t(((c->edx & 0xffff) << 16) | (c->eax & 0xffff))
                                                                 : int64_t((uint64_t(c->edx) << 32) | c->eax);
            if (n == INT64_MIN && d == -1) throw Fault{kIntOverflow, 0};
            int64_t q = n / d, r = n % d;
            const int64_t hi = int64_t(Mask(bits) >> 1);
            if (q > hi || q < -hi - 1) throw Fault{kIntOverflow, 0};
            if (bits == 8) i.SetReg(0, (uint32_t(q) & 0xff) | (uint32_t(r) & 0xff) << 8, 16);
            else { i.SetReg(0, uint32_t(q), bits); i.SetReg(2, uint32_t(r), bits); }
        }
    }
}

void StringOp(Insn& i, uint32_t op) {
    Ctx* c = i.c;
    const int bits = (op & 1) ? (i.op16 ? 16 : 32) : 8;
    const uint32_t w = uint32_t(bits / 8), step = c->df ? 0u - w : w;
    const bool rep = i.rep || i.repne;
    const uint32_t kind = op & 0xfe;
    if (rep && !c->df && kind == 0xa4 && !i.seg) { RecompRepMovs(c, w); return; }
    if (rep && !c->df && kind == 0xaa) { RecompRepStos(c, w); return; }
    while (!rep || c->ecx) {
        switch (kind) {
            case 0xa4: Insn::Store(c->edi, Insn::Load(c->esi + i.seg, bits), bits); c->esi += step; c->edi += step; break;
            case 0xa6: SubFlags(c, Insn::Load(c->esi + i.seg, bits), Insn::Load(c->edi, bits), 0, bits);
                       c->esi += step; c->edi += step; break;
            case 0xaa: Insn::Store(c->edi, c->eax, bits); c->edi += step; break;
            case 0xac: i.SetReg(0, Insn::Load(c->esi + i.seg, bits), bits); c->esi += step; break;
            default: SubFlags(c, c->eax, Insn::Load(c->edi, bits), 0, bits); c->edi += step; break;
        }
        if (!rep) break;
        --c->ecx;
        if ((kind == 0xa6 || kind == 0xae) && bool(c->zf) == i.repne) break;
    }
}

double X87Arith(int op, double a, double b) {
    switch (op) {
        case 0: return a + b;
        case 1: return a * b;
        case 4: return a - b;
        case 5: return b - a;
        case 6: return a / b;
        default: return b / a;
    }
}

void X87Op(Insn& i, uint32_t op) {
    Ctx* c = i.c;
    i.Modrm();
    const int r = i.reg, k = i.rm;
    double& st0 = X87(c, 0);
    auto prec = [&](double v) { return X87Precision(c, v); };
    if (!i.IsReg()) {
        const uint32_t a = i.A();
        switch (op) {
            case 0xd8: case 0xda: case 0xdc: case 0xde: {
                const double v = op == 0xd8 ? double(RF32(a)) : op == 0xda ? double(int32_t(R32(a)))
                                : op == 0xdc ? RF64(a) : double(int16_t(R16(a)));
                if (r == 2 || r == 3) { X87CompareStatus(c, st0, v); if (r == 3) X87Pop(c); }
                else st0 = prec(X87Arith(r, st0, v));
                return;
            }
            case 0xd9:
                switch (r) {
                    case 0: X87Push(c, double(RF32(a))); return;
                    case 2: case 3: WF32(a, float(st0)); if (r == 3) X87Pop(c); return;
                    case 4: c->fpu_cw = R16(a); c->fpu_sw = R16(a + 4); c->st_top = (c->fpu_sw >> 11) & 7; return;
                    case 5: c->fpu_cw = R16(a); return;
                    case 6: W32(a, c->fpu_cw); W32(a + 4, X87StatusWord(c)); W32(a + 8, 0xffff);
                            for (int j = 3; j < 7; ++j) W32(a + 4u * unsigned(j), 0); return;
                    case 7: W16(a, c->fpu_cw); return;
                }
                break;
            case 0xdb:
                switch (r) {
                    case 0: X87Push(c, double(int32_t(R32(a)))); return;
                    case 1: { double t = trunc(st0); W32(a, (t >= -2147483648.0 && t <= 2147483647.0) ? uint32_t(int32_t(t)) : 0x80000000u);
                              X87Pop(c); return; }
                    case 2: case 3: W32(a, uint32_t(X87ToInt32(c, st0))); if (r == 3) X87Pop(c); return;
                    case 5: X87Push(c, RecompLoadF80(a)); return;
                    case 7: RecompStoreF80(a, st0); X87Pop(c); return;
                }
                break;
            case 0xdd:
                switch (r) {
                    case 0: X87Push(c, RF64(a)); return;
                    case 1: { double t = trunc(st0); W64(a, (t >= -9223372036854775808.0 && t < 9223372036854775808.0) ? uint64_t(int64_t(t)) : 1ull << 63);
                              X87Pop(c); return; }
                    case 2: case 3: WF64(a, st0); if (r == 3) X87Pop(c); return;
                    case 4: for (int j = 0; j < 8; ++j) { uint64_t u = R64(a + 8u * unsigned(j)); memcpy(&c->st[j], &u, 8); }
                            c->st_top = R32(a + 64); c->fpu_cw = R16(a + 68); c->fpu_sw = R16(a + 70); return;
                    case 6: for (int j = 0; j < 8; ++j) { uint64_t u; memcpy(&u, &c->st[j], 8); W64(a + 8u * unsigned(j), u); }
                            W32(a + 64, c->st_top); W16(a + 68, c->fpu_cw); W16(a + 70, c->fpu_sw); X87Init(c); return;
                    case 7: W16(a, X87StatusWord(c)); return;
                }
                break;
            case 0xdf:
                switch (r) {
                    case 0: X87Push(c, double(int16_t(R16(a)))); return;
                    case 1: { double t = trunc(st0); W16(a, (t >= -32768.0 && t <= 32767.0) ? uint16_t(int16_t(t)) : 0x8000);
                              X87Pop(c); return; }
                    case 2: case 3: W16(a, uint16_t(X87ToInt16(c, st0))); if (r == 3) X87Pop(c); return;
                    case 5: X87Push(c, double(int64_t(R64(a)))); return;
                    case 7: W64(a, uint64_t(X87ToInt64(c, st0))); X87Pop(c); return;
                }
                break;
        }
        throw Bad{};
    }
    double& sti = X87(c, k);
    switch (op) {
        case 0xd8:
            if (r == 2 || r == 3) { X87CompareStatus(c, st0, sti); if (r == 3) X87Pop(c); }
            else st0 = prec(X87Arith(r, st0, sti));
            return;
        case 0xd9:
            if (r == 0) { double v = sti; X87Push(c, v); return; }
            if (r == 1) { double t = st0; st0 = sti; sti = t; return; }
            switch (r * 8 + k) {
                case 0x10: return;
                case 0x20: st0 = -st0; return;
                case 0x21: st0 = fabs(st0); return;
                case 0x24: X87CompareStatus(c, st0, 0.0); return;
                case 0x25: X87Examine(c, st0); return;
                case 0x28: X87Push(c, 1.0); return;
                case 0x29: X87Push(c, 3.32192809488736234787); return;
                case 0x2a: X87Push(c, 1.44269504088896340736); return;
                case 0x2b: X87Push(c, 3.14159265358979323846); return;
                case 0x2c: X87Push(c, 0.30102999566398119521); return;
                case 0x2d: X87Push(c, 0.69314718055994530942); return;
                case 0x2e: X87Push(c, 0.0); return;
                case 0x30: st0 = prec(exp2(st0) - 1.0); return;
                case 0x31: { double v = X87(c, 1) * log2(st0); X87(c, 1) = prec(v); X87Pop(c); return; }
                case 0x32: st0 = prec(tan(st0)); c->fpu_sw &= uint16_t(~0x400u); X87Push(c, 1.0); return;
                case 0x33: { double v = atan2(X87(c, 1), st0); X87(c, 1) = prec(v); X87Pop(c); return; }
                case 0x35: { double o; X87Prem(c, st0, X87(c, 1), 1, &o); st0 = o; return; }
                case 0x36: c->st_top = (c->st_top - 1) & 7; return;
                case 0x37: c->st_top = (c->st_top + 1) & 7; return;
                case 0x38: { double o; X87Prem(c, st0, X87(c, 1), 0, &o); st0 = o; return; }
                case 0x39: { double v = X87(c, 1) * log2(st0 + 1.0); X87(c, 1) = prec(v); X87Pop(c); return; }
                case 0x3a: st0 = prec(sqrt(st0)); return;
                case 0x3b: { double v = st0; st0 = prec(sin(v)); c->fpu_sw &= uint16_t(~0x400u); X87Push(c, prec(cos(v))); return; }
                case 0x3c: st0 = prec(X87RoundRC(c, st0)); return;
                case 0x3d: st0 = prec(ldexp(st0, int(trunc(X87(c, 1))))); return;
                case 0x3e: st0 = prec(sin(st0)); c->fpu_sw &= uint16_t(~0x400u); return;
                case 0x3f: st0 = prec(cos(st0)); c->fpu_sw &= uint16_t(~0x400u); return;
            }
            break;
        case 0xda: case 0xdb: {
            const bool neg = op == 0xdb;
            if (r < 4) {
                const bool t = r == 0 ? c->cf : r == 1 ? c->zf : r == 2 ? (c->cf || c->zf) : c->pf;
                if (t != neg) st0 = sti;
                return;
            }
            if (!neg && r == 5 && k == 1) { X87CompareStatus(c, st0, sti); X87Pop(c); X87Pop(c); return; }
            if (neg && (r == 5 || r == 6)) { X87CompareFlags(c, st0, sti); return; }
            if (neg && r == 4) {
                if (k == 2) { c->fpu_sw &= 0x7f00u; return; }
                if (k == 3) { X87Init(c); return; }
                return;  // fneni, fndisi, fnsetpm
            }
            break;
        }
        case 0xdc: case 0xde: {  // register forms: sub/subr and div/divr are swapped in the encoding
            if (r == 2) break;
            if (r == 3) {
                if (op == 0xde && k == 1) { X87CompareStatus(c, st0, sti); X87Pop(c); X87Pop(c); return; }
                break;
            }
            sti = prec(X87Arith(r >= 4 ? r ^ 1 : r, sti, st0));
            if (op == 0xde) X87Pop(c);
            return;
        }
        case 0xdd:
            switch (r) {
                case 0: return;  // ffree: no tag word here
                case 2: sti = st0; return;
                case 3: sti = st0; X87Pop(c); return;
                case 4: X87CompareStatus(c, st0, sti); return;
                case 5: X87CompareStatus(c, st0, sti); X87Pop(c); return;
            }
            break;
        case 0xdf:
            if (r == 4 && k == 0) { i.SetReg(0, X87StatusWord(c), 16); return; }
            if (r == 5 || r == 6) { X87CompareFlags(c, st0, sti); X87Pop(c); return; }
            break;
    }
    throw Bad{};
}

// ---- SSE ----
double RoundMx(const Ctx* c, double v) {
    switch ((c->mxcsr >> 13) & 3) {
        case 1: return floor(v);
        case 2: return ceil(v);
        case 3: return trunc(v);
        default: return nearbyint(v);
    }
}
uint32_t ToI32(double r) { return (r >= -2147483648.0 && r <= 2147483647.0) ? uint32_t(int32_t(r)) : 0x80000000u; }

template <typename T>
T FArith(uint32_t op, T a, T b) {
    switch (op) {
        case 0x58: return a + b;
        case 0x59: return a * b;
        case 0x5c: return a - b;
        case 0x5d: return a < b ? a : b;
        case 0x5e: return a / b;
        default: return a > b ? a : b;
    }
}
// x86: a NaN operand comes through quieted, the first one first; an invalid operation gives the negative default NaN.
// ARM gives the positive default NaN.
template <typename T>
T FArithNan(uint32_t op, T a, T b) {
    T r = FArith(op, a, b);
    if (op == 0x5d || op == 0x5f || r == r) return r;
#ifdef INTERP_LOW_PAGES  // held against translated code: NaNs as this processor makes them
    return r;
#endif
    auto quiet = [](T v) {
        if constexpr (sizeof(T) == 4) { uint32_t u; memcpy(&u, &v, 4); u |= 0x400000u; memcpy(&v, &u, 4); }
        else { uint64_t u; memcpy(&u, &v, 8); u |= 1ull << 51; memcpy(&v, &u, 8); }
        return v;
    };
    if (a != a) return quiet(a);
    if (b != b) return quiet(b);
    if constexpr (sizeof(T) == 4) { uint32_t u = 0xffc00000u; memcpy(&r, &u, 4); }
    else { uint64_t u = 0xfff8000000000000ull; memcpy(&r, &u, 8); }
    return r;
}
#ifdef INTERP_LOW_PAGES
constexpr bool kNegativeNan = false;
#else
constexpr bool kNegativeNan = true;
#endif
// The same for square roots, as bits: in floating point clang drops the branch (it does not tell NaNs apart).
uint32_t FSqrtBits(float v) { uint32_t u; const float r = sqrtf(v); memcpy(&u, &r, 4); return v < 0 && kNegativeNan ? 0xffc00000u : u; }
uint64_t FSqrtBits(double v) { uint64_t u; const double r = sqrt(v); memcpy(&u, &r, 8); return v < 0 && kNegativeNan ? 0xfff8000000000000ull : u; }
template <typename T>
bool FCmp(int p, T a, T b) {
    bool un = a != a || b != b, r;
    switch (p & 3) {
        case 0: r = a == b; break;
        case 1: r = a < b; break;
        case 2: r = a <= b; break;
        default: r = un; break;
    }
    return (p & 4) ? !r : r;
}

using VFn = void (*)(uint8_t*, const uint8_t*, int);
VFn VTable(uint32_t op) {
    switch (op) {
        case 0x60: return VPunpcklBW; case 0x61: return VPunpcklWD; case 0x62: return VPunpcklDQ;
        case 0x63: return VPacksSWB; case 0x64: return VPcmpgtB; case 0x65: return VPcmpgtW; case 0x66: return VPcmpgtD;
        case 0x67: return VPackUSWB; case 0x68: return VPunpckhBW; case 0x69: return VPunpckhWD; case 0x6a: return VPunpckhDQ;
        case 0x6b: return VPacksSDW; case 0x6c: return VPunpcklQDQ; case 0x6d: return VPunpckhQDQ;
        case 0x74: return VPcmpeqB; case 0x75: return VPcmpeqW; case 0x76: return VPcmpeqD;
        case 0xd4: return VPaddQ; case 0xd5: return VPmullW; case 0xd8: return VPsubUSB; case 0xd9: return VPsubUSW;
        case 0xda: return VPminUB; case 0xdb: return VPand; case 0xdc: return VPaddUSB; case 0xdd: return VPaddUSW;
        case 0xde: return VPmaxUB; case 0xdf: return VPandn; case 0xe0: return VPavgB; case 0xe3: return VPavgW;
        case 0xe4: return VPmulhUW; case 0xe5: return VPmulhW; case 0xe8: return VPsubSB; case 0xe9: return VPsubSW;
        case 0xea: return VPminSW; case 0xeb: return VPor; case 0xec: return VPaddSB; case 0xed: return VPaddSW;
        case 0xee: return VPmaxSW; case 0xef: return VPxor; case 0xf4: return VPmulUDQ; case 0xf5: return VPmaddWD;
        case 0xf6: return VPsadBW; case 0xf8: return VPsubB; case 0xf9: return VPsubW; case 0xfa: return VPsubD;
        case 0xfb: return VPsubQ; case 0xfc: return VPaddB; case 0xfd: return VPaddW; case 0xfe: return VPaddD;
    }
    return nullptr;
}
using VSh = void (*)(uint8_t*, uint64_t, int);
VSh VShiftTable(uint32_t op) {
    switch (op) {
        case 0xd1: return VPsrlW; case 0xd2: return VPsrlD; case 0xd3: return VPsrlQ; case 0xe1: return VPsraW;
        case 0xe2: return VPsraD; case 0xf1: return VPsllW; case 0xf2: return VPsllD; case 0xf3: return VPsllQ;
    }
    return nullptr;
}

bool SseOp(Insn& i, uint32_t op) {
    Ctx* c = i.c;
    const int p = i.repne ? 3 : i.rep ? 2 : i.op16 ? 1 : 0;  // none, 66, F3, F2
    auto Xm = [&](int n) -> XmmValue& { return c->xmm[n]; };
    auto src = [&](int bytes) {
        XmmValue v = {};
        if (i.IsReg()) return Xm(i.rm);
        uint32_t a = i.A();
        if (bytes == 16) return RecompLoad128(a);
        if (bytes == 8) v.u64[0] = R64(a); else v.u32[0] = R32(a);
        return v;
    };
    switch (op) {
        case 0x10: i.Modrm();
            if (p < 2) Xm(i.reg) = src(16);
            else if (i.IsReg()) { if (p == 2) Xm(i.reg).u32[0] = Xm(i.rm).u32[0]; else Xm(i.reg).u64[0] = Xm(i.rm).u64[0]; }
            else Xm(i.reg) = src(p == 2 ? 4 : 8);
            return true;
        case 0x11: i.Modrm();
            if (i.IsReg()) { if (p < 2) Xm(i.rm) = Xm(i.reg); else if (p == 2) Xm(i.rm).u32[0] = Xm(i.reg).u32[0]; else Xm(i.rm).u64[0] = Xm(i.reg).u64[0]; }
            else if (p < 2) RecompStore128(i.A(), Xm(i.reg));
            else if (p == 2) W32(i.A(), Xm(i.reg).u32[0]); else W64(i.A(), Xm(i.reg).u64[0]);
            return true;
        case 0x12: i.Modrm();
            if (p == 2) { XmmValue v = src(16); v.u32[1] = v.u32[0]; v.u32[3] = v.u32[2]; Xm(i.reg) = v; }
            else if (p == 3) { XmmValue v = src(8); v.u64[1] = v.u64[0]; Xm(i.reg) = v; }
            else if (i.IsReg()) Xm(i.reg).u64[0] = Xm(i.rm).u64[1];
            else Xm(i.reg).u64[0] = R64(i.A());
            return true;
        case 0x13: i.Modrm(); W64(i.A(), Xm(i.reg).u64[0]); return true;
        case 0x14: i.Modrm(); { XmmValue s = src(16), &d = Xm(i.reg);
            if (p == 1) d.u64[1] = s.u64[0]; else { XmmValue o = d; d.u32[1] = s.u32[0]; d.u32[2] = o.u32[1]; d.u32[3] = s.u32[1]; } return true; }
        case 0x15: i.Modrm(); { XmmValue s = src(16), &d = Xm(i.reg);
            if (p == 1) { d.u64[0] = d.u64[1]; d.u64[1] = s.u64[1]; }
            else { XmmValue o = d; d.u32[0] = o.u32[2]; d.u32[1] = s.u32[2]; d.u32[2] = o.u32[3]; d.u32[3] = s.u32[3]; } return true; }
        case 0x16: i.Modrm();
            if (p == 2) { XmmValue v = src(16); v.u32[0] = v.u32[1]; v.u32[2] = v.u32[3]; Xm(i.reg) = v; }
            else Xm(i.reg).u64[1] = i.IsReg() ? Xm(i.rm).u64[0] : R64(i.A());
            return true;
        case 0x17: i.Modrm(); W64(i.A(), Xm(i.reg).u64[1]); return true;
        case 0x28: i.Modrm(); Xm(i.reg) = src(16); return true;
        case 0x29: i.Modrm(); if (i.IsReg()) Xm(i.rm) = Xm(i.reg); else RecompStore128(i.A(), Xm(i.reg)); return true;
        case 0x2a: i.Modrm();
            if (p >= 2) { int32_t v = int32_t(i.Get(32)); if (p == 2) Xm(i.reg).f[0] = float(v); else Xm(i.reg).d[0] = double(v); return true; }
            {  // cvtpi2ps, cvtpi2pd
                const uint64_t m = i.IsReg() ? c->mm[i.rm] : R64(i.A());
                for (int k = 0; k < 2; ++k) { const int32_t v = int32_t(m >> (32 * k)); if (p) Xm(i.reg).d[k] = double(v); else Xm(i.reg).f[k] = float(v); }
                return true;
            }
        case 0x2b: i.Modrm(); RecompStore128(i.A(), Xm(i.reg)); return true;
        case 0x2c: case 0x2d: i.Modrm();
            if (p >= 2) { XmmValue s = src(p == 2 ? 4 : 8); double v = p == 2 ? double(s.f[0]) : s.d[0];
                          i.SetReg(i.reg, ToI32(op == 0x2c ? trunc(v) : RoundMx(c, v)), 32); return true; }
            {  // cvt(t)ps2pi, cvt(t)pd2pi
                const XmmValue s = src(p ? 16 : 8);
                uint64_t m = 0;
                for (int k = 0; k < 2; ++k) { const double v = p ? s.d[k] : double(s.f[k]); m |= uint64_t(uint32_t(ToI32(op == 0x2c ? trunc(v) : RoundMx(c, v)))) << (32 * k); }
                c->mm[i.reg] = m;
                return true;
            }
        case 0x2e: case 0x2f: i.Modrm(); { XmmValue s = src(p == 1 ? 8 : 4);
            if (p == 1) X87CompareFlags(c, Xm(i.reg).d[0], s.d[0]); else X87CompareFlags(c, double(Xm(i.reg).f[0]), double(s.f[0]));
            return true; }
        case 0x50: i.Modrm(); { const XmmValue& s = Xm(i.rm); uint32_t m = 0;
            if (p == 1) m = uint32_t(s.u64[0] >> 63) | uint32_t(s.u64[1] >> 63) << 1;
            else for (int k = 0; k < 4; ++k) m |= (s.u32[k] >> 31) << k;
            i.SetReg(i.reg, m, 32); return true; }
        case 0x51: i.Modrm(); { XmmValue s = src(p < 2 ? 16 : p == 2 ? 4 : 8), &d = Xm(i.reg);
            if (p == 0) for (int k = 0; k < 4; ++k) d.u32[k] = FSqrtBits(s.f[k]);
            else if (p == 1) for (int k = 0; k < 2; ++k) d.u64[k] = FSqrtBits(s.d[k]);
            else if (p == 2) d.u32[0] = FSqrtBits(s.f[0]); else d.u64[0] = FSqrtBits(s.d[0]);
            return true; }
        case 0x52: case 0x53: i.Modrm(); { XmmValue s = src(p == 2 ? 4 : 16);
            for (int k = 0; k < (p == 2 ? 1 : 4); ++k) Xm(i.reg).f[k] = op == 0x52 ? VRsqrt(s.f[k]) : VRcp(s.f[k]); return true; }
        case 0x54: case 0x55: case 0x56: case 0x57: i.Modrm(); { XmmValue s = src(16), &d = Xm(i.reg);
            for (int k = 0; k < 2; ++k) d.u64[k] = op == 0x54 ? d.u64[k] & s.u64[k] : op == 0x55 ? ~d.u64[k] & s.u64[k]
                                                  : op == 0x56 ? d.u64[k] | s.u64[k] : d.u64[k] ^ s.u64[k];
            return true; }
        case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e: case 0x5f: i.Modrm(); {
            XmmValue s = src(p < 2 ? 16 : p == 2 ? 4 : 8), &d = Xm(i.reg);
            if (p == 0) for (int k = 0; k < 4; ++k) d.f[k] = FArithNan(op, d.f[k], s.f[k]);
            else if (p == 1) for (int k = 0; k < 2; ++k) d.d[k] = FArithNan(op, d.d[k], s.d[k]);
            else if (p == 2) d.f[0] = FArithNan(op, d.f[0], s.f[0]); else d.d[0] = FArithNan(op, d.d[0], s.d[0]);
            return true; }
        case 0x7c: case 0x7d: case 0xd0:  // SSE3 (FMOD): haddps/pd, hsubps/pd, addsubps/pd
            if (p != 1 && p != 3) return false;
            i.Modrm(); {
            const XmmValue s = src(16), o = Xm(i.reg);
            XmmValue& d = Xm(i.reg);
            const uint32_t f = op == 0x7c ? 0x58 : 0x5c;
            if (op == 0xd0) {
                if (p == 3) for (int k = 0; k < 4; ++k) d.f[k] = FArithNan(k & 1 ? 0x58u : 0x5cu, o.f[k], s.f[k]);
                else for (int k = 0; k < 2; ++k) d.d[k] = FArithNan(k & 1 ? 0x58u : 0x5cu, o.d[k], s.d[k]);
            } else if (p == 3) for (int k = 0; k < 2; ++k) { d.f[k] = FArithNan(f, o.f[2 * k], o.f[2 * k + 1]); d.f[2 + k] = FArithNan(f, s.f[2 * k], s.f[2 * k + 1]); }
            else { d.d[0] = FArithNan(f, o.d[0], o.d[1]); d.d[1] = FArithNan(f, s.d[0], s.d[1]); }
            return true; }
        case 0xf0: if (p != 3) return false; i.Modrm(); Xm(i.reg) = src(16); return true;  // lddqu
        case 0x5a: i.Modrm(); { XmmValue s = src(p == 1 ? 16 : p == 2 ? 4 : 8), &d = Xm(i.reg);
            if (p == 0) { d.d[0] = s.f[0]; d.d[1] = s.f[1]; }
            else if (p == 1) { d.f[0] = float(s.d[0]); d.f[1] = float(s.d[1]); d.u64[1] = 0; }
            else if (p == 2) d.d[0] = s.f[0]; else d.f[0] = float(s.d[0]);
            return true; }
        case 0x5b: i.Modrm(); { XmmValue s = src(16), &d = Xm(i.reg);
            for (int k = 0; k < 4; ++k) {
                if (p == 0) d.f[k] = float(int32_t(s.u32[k]));
                else d.u32[k] = ToI32(p == 2 ? double(truncf(s.f[k])) : RoundMx(c, s.f[k]));
            }
            return true; }
        case 0xe6: i.Modrm(); { XmmValue s = src(p == 2 ? 8 : 16), &d = Xm(i.reg);
            if (p == 2) { int32_t a = int32_t(s.u32[0]), b = int32_t(s.u32[1]); d.d[0] = a; d.d[1] = b; }
            else { uint32_t a = ToI32(p == 1 ? trunc(s.d[0]) : RoundMx(c, s.d[0])), b = ToI32(p == 1 ? trunc(s.d[1]) : RoundMx(c, s.d[1]));
                   d.u32[0] = a; d.u32[1] = b; d.u64[1] = 0; }
            return true; }
        case 0x6e: i.Modrm(); { uint32_t v = i.Get(32);
            if (p == 1) { Xm(i.reg).u64[0] = v; Xm(i.reg).u64[1] = 0; } else c->mm[i.reg] = v; return true; }
        case 0x7e: i.Modrm();
            if (p == 2) { XmmValue s = src(8); Xm(i.reg).u64[0] = s.u64[0]; Xm(i.reg).u64[1] = 0; }
            else i.Set(p == 1 ? Xm(i.reg).u32[0] : uint32_t(c->mm[i.reg]), 32);
            return true;
        case 0x6f: i.Modrm();
            if (p) Xm(i.reg) = src(16); else c->mm[i.reg] = i.IsReg() ? c->mm[i.rm] : R64(i.A());
            return true;
        case 0x7f: i.Modrm();
            if (p) { if (i.IsReg()) Xm(i.rm) = Xm(i.reg); else RecompStore128(i.A(), Xm(i.reg)); }
            else if (i.IsReg()) c->mm[i.rm] = c->mm[i.reg]; else W64(i.A(), c->mm[i.reg]);
            return true;
        case 0xd6: i.Modrm();
            if (p == 1) { if (i.IsReg()) { Xm(i.rm).u64[0] = Xm(i.reg).u64[0]; Xm(i.rm).u64[1] = 0; } else W64(i.A(), Xm(i.reg).u64[0]); }
            else if (p == 2) { Xm(i.reg).u64[0] = c->mm[i.rm]; Xm(i.reg).u64[1] = 0; }
            else c->mm[i.reg] = Xm(i.rm).u64[0];
            return true;
        case 0xe7: i.Modrm(); if (p) RecompStore128(i.A(), Xm(i.reg)); else W64(i.A(), c->mm[i.reg]); return true;
        case 0x70: i.Modrm(); {
            XmmValue s = {};
            if (p) s = src(16); else s.u64[0] = i.IsReg() ? c->mm[i.rm] : R64(i.A());
            uint8_t im = uint8_t(i.F8());
            if (p == 0) { uint8_t t[8]; memcpy(t, &s, 8); VPshufW(reinterpret_cast<uint8_t*>(&c->mm[i.reg]), t, im); return true; }
            XmmValue r = s;
            if (p == 1) for (int k = 0; k < 4; ++k) r.u32[k] = s.u32[(im >> (2 * k)) & 3];
            else VPshufW(reinterpret_cast<uint8_t*>(&r) + (p == 2 ? 8 : 0), reinterpret_cast<uint8_t*>(&s) + (p == 2 ? 8 : 0), im);
            Xm(i.reg) = r; return true; }
        case 0x71: case 0x72: case 0x73: i.Modrm(); {
            uint32_t im = i.F8();
            int n = p == 1 ? 16 : 8;
            uint8_t* d = p == 1 ? reinterpret_cast<uint8_t*>(&Xm(i.rm)) : reinterpret_cast<uint8_t*>(&c->mm[i.rm]);
            VSh f = nullptr;
            if (op == 0x71) f = i.reg == 2 ? VPsrlW : i.reg == 4 ? VPsraW : i.reg == 6 ? VPsllW : nullptr;
            else if (op == 0x72) f = i.reg == 2 ? VPsrlD : i.reg == 4 ? VPsraD : i.reg == 6 ? VPsllD : nullptr;
            else f = i.reg == 2 ? VPsrlQ : i.reg == 6 ? VPsllQ : i.reg == 3 ? VPsrlDQ : i.reg == 7 ? VPsllDQ : nullptr;
            if (!f) return false;
            f(d, im, n); return true; }
        case 0x77: return true;
        case 0xc2: i.Modrm(); { XmmValue s = src(p < 2 ? 16 : p == 2 ? 4 : 8), &d = Xm(i.reg); int im = int(i.F8()) & 7;
            if (p == 0) for (int k = 0; k < 4; ++k) d.u32[k] = FCmp(im, d.f[k], s.f[k]) ? ~0u : 0;
            else if (p == 1) for (int k = 0; k < 2; ++k) d.u64[k] = FCmp(im, d.d[k], s.d[k]) ? ~0ull : 0;
            else if (p == 2) d.u32[0] = FCmp(im, d.f[0], s.f[0]) ? ~0u : 0; else d.u64[0] = FCmp(im, d.d[0], s.d[0]) ? ~0ull : 0;
            return true; }
        case 0xc4: i.Modrm(); { uint32_t v = i.IsReg() ? Reg(c, i.rm) : R16(i.A()); uint32_t im = i.F8();
            if (p == 1) VLANE_SET(uint16_t, &Xm(i.reg), im & 7, v); else VLANE_SET(uint16_t, &c->mm[i.reg], im & 3, v); return true; }
        case 0xc5: i.Modrm(); { uint32_t im = i.F8();
            uint32_t v = p == 1 ? VLANE_GET(uint16_t, &Xm(i.rm), im & 7) : VLANE_GET(uint16_t, &c->mm[i.rm], im & 3);
            Reg(c, i.reg) = v; return true; }
        case 0xc6: i.Modrm(); { XmmValue s = src(16), d = Xm(i.reg), r; uint32_t im = i.F8();
            if (p == 1) { r.u64[0] = d.u64[im & 1]; r.u64[1] = s.u64[(im >> 1) & 1]; }
            else { r.u32[0] = d.u32[im & 3]; r.u32[1] = d.u32[(im >> 2) & 3]; r.u32[2] = s.u32[(im >> 4) & 3]; r.u32[3] = s.u32[im >> 6]; }
            Xm(i.reg) = r; return true; }
        case 0xd7: i.Modrm(); Reg(c, i.reg) = p == 1 ? VPmovmskB(reinterpret_cast<uint8_t*>(&Xm(i.rm)), 16)
                                                      : VPmovmskB(reinterpret_cast<uint8_t*>(&c->mm[i.rm]), 8); return true;
    }
    VFn f = VTable(op);
    VSh sh = f ? nullptr : VShiftTable(op);
    if (!f && !sh) return false;
    i.Modrm();
    uint8_t s[16] = {};
    const int n = p == 1 ? 16 : 8;
    if (p == 1) { XmmValue v = src(16); memcpy(s, &v, 16); }
    else { uint64_t v = i.IsReg() ? c->mm[i.rm] : R64(i.A()); memcpy(s, &v, 8); }
    uint8_t* d = p == 1 ? reinterpret_cast<uint8_t*>(&Xm(i.reg)) : reinterpret_cast<uint8_t*>(&c->mm[i.reg]);
    if (f) f(d, s, n); else sh(d, VLANE_GET(uint64_t, s, 0), n);
    return true;
}

void BitTest(Insn& i, int kind, uint32_t bit, bool from_reg, int bits) {  // kind 0 bt, 1 bts, 2 btr, 3 btc
    Ctx* c = i.c;
    if (!i.IsReg() && from_reg) {  // a register offset reaches beyond the operand
        int32_t off = bits == 16 ? int16_t(bit) : int32_t(bit);
        i.ea += uint32_t((off >> (bits == 16 ? 4 : 5)) * (bits / 8));
    }
    bit &= uint32_t(bits - 1);
    if (kind == 0) { c->cf = (i.Get(bits) >> bit) & 1; return; }
    i.Rmw(bits, [&](uint32_t v) {
        c->cf = (v >> bit) & 1;
        return kind == 1 ? v | 1u << bit : kind == 2 ? v & ~(1u << bit) : v ^ 1u << bit;
    });
}

enum Flow { kNext, kCall, kJump, kRet };

struct Result { uint32_t pc; Flow flow; };

Result TwoByte(Insn& i) {
    Ctx* c = i.c;
    const uint32_t op = i.F8();
    const int bits = i.op16 ? 16 : 32;
    if ((op & 0xf0) == 0x80) { uint32_t d = bits == 32 ? i.F32() : uint32_t(int32_t(int16_t(i.F16()))); return {Cond(c, op & 15) ? i.pc + d : i.pc, kNext}; }
    if ((op & 0xf0) == 0x90) { i.Modrm(); i.Set(Cond(c, op & 15), 8); return {i.pc, kNext}; }
    if ((op & 0xf0) == 0x40) { i.Modrm(); uint32_t v = i.Get(bits); if (Cond(c, op & 15)) i.SetReg(i.reg, v, bits); return {i.pc, kNext}; }
    if (op >= 0xc8 && op <= 0xcf) { uint32_t& r = Reg(c, op & 7); r = __builtin_bswap32(r); return {i.pc, kNext}; }
    switch (op) {
        case 0x0b: throw Fault{kIllegal, 0};
        case 0x0d: case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f: i.Modrm(); break;
        case 0x31: { uint64_t t = RecompRdtsc(); c->eax = uint32_t(t); c->edx = uint32_t(t >> 32); break; }
        case 0xa2: RecompCpuid(c); break;
        case 0xa3: i.Modrm(); BitTest(i, 0, i.GetReg(i.reg, bits), true, bits); break;
        case 0xab: i.Modrm(); BitTest(i, 1, i.GetReg(i.reg, bits), true, bits); break;
        case 0xb3: i.Modrm(); BitTest(i, 2, i.GetReg(i.reg, bits), true, bits); break;
        case 0xbb: i.Modrm(); BitTest(i, 3, i.GetReg(i.reg, bits), true, bits); break;
        case 0xba: i.Modrm(); { uint32_t im = i.F8(); if (i.reg < 4) throw Bad{}; BitTest(i, i.reg - 4, im, false, bits); break; }
        case 0xa4: case 0xac: i.Modrm(); { uint32_t n = i.F8(); i.Rmw(bits, [&](uint32_t v) { return ShiftD(c, op == 0xac, v, i.GetReg(i.reg, bits), n, bits); }); break; }
        case 0xa5: case 0xad: i.Modrm(); { uint32_t n = c->ecx & 0xff; i.Rmw(bits, [&](uint32_t v) { return ShiftD(c, op == 0xad, v, i.GetReg(i.reg, bits), n, bits); }); break; }
        case 0xae: i.Modrm();
            if (i.IsReg()) { __atomic_thread_fence(__ATOMIC_SEQ_CST); break; }
            if (i.reg == 2) c->mxcsr = R32(i.A());
            else if (i.reg == 3) W32(i.A(), c->mxcsr);
            else if (i.reg == 0) { uint32_t a = i.A(); W16(a, c->fpu_cw); W16(a + 2, X87StatusWord(c)); W32(a + 24, c->mxcsr);
                                   for (int k = 0; k < 8; ++k) { RecompStoreF80(a + 32u + 16u * unsigned(k), X87(c, k)); RecompStore128(a + 160u + 16u * unsigned(k), c->xmm[k]); } }
            else if (i.reg == 1) { uint32_t a = i.A(); c->fpu_cw = R16(a); c->fpu_sw = R16(a + 2); c->st_top = (c->fpu_sw >> 11) & 7; c->mxcsr = R32(a + 24);
                                   for (int k = 0; k < 8; ++k) { X87(c, k) = RecompLoadF80(a + 32u + 16u * unsigned(k)); c->xmm[k] = RecompLoad128(a + 160u + 16u * unsigned(k)); } }
            else if (i.reg != 7) throw Bad{};
            break;
        case 0xaf: i.Modrm(); { int64_t a = bits == 16 ? int16_t(i.GetReg(i.reg, 16)) : int32_t(Reg(c, i.reg)), b = bits == 16 ? int16_t(i.Get(16)) : int32_t(i.Get(32));
            int64_t r = a * b; i.SetReg(i.reg, uint32_t(r), bits); c->cf = c->of = bits == 16 ? r != int16_t(r) : r != int32_t(r); break; }
        case 0xb0: case 0xb1: i.Modrm(); { int b = op & 1 ? bits : 8; uint32_t want = i.GetReg(0, b), v = i.GetReg(i.reg, b), old;
            if (i.IsReg()) { old = i.GetReg(i.rm, b); if (old == want) i.SetReg(i.rm, v, b); } else old = Insn::Cas(i.A(), want, v, b);
            SubFlags(c, want, old, 0, b); if (old != want) i.SetReg(0, old, b); break; }
        case 0xc0: case 0xc1: i.Modrm(); { int b = op & 1 ? bits : 8; uint32_t add = i.GetReg(i.reg, b), old = 0;
            i.Rmw(b, [&](uint32_t v) { old = v; return AddFlags(c, v, add, 0, b); });
            if (!(i.IsReg() && i.rm == i.reg)) i.SetReg(i.reg, old, b); break; }
        case 0xc3: i.Modrm(); W32(i.A(), Reg(c, i.reg)); break;
        case 0xc7: i.Modrm(); if (i.reg != 1 || i.IsReg()) throw Bad{}; {
            uint64_t want = (uint64_t(c->edx) << 32) | c->eax, v = (uint64_t(c->ecx) << 32) | c->ebx;
            uint64_t old = RecompCas64(i.A(), want, v); c->zf = old == want;
            if (old != want) { c->eax = uint32_t(old); c->edx = uint32_t(old >> 32); } break; }
        case 0xb6: i.Modrm(); i.SetReg(i.reg, i.Get(8), bits); break;
        case 0xb7: i.Modrm(); i.SetReg(i.reg, i.Get(16), bits); break;
        case 0xbe: i.Modrm(); i.SetReg(i.reg, Sx8(i.Get(8)), bits); break;
        case 0xbf: i.Modrm(); i.SetReg(i.reg, uint32_t(int32_t(int16_t(i.Get(16)))), bits); break;
        case 0xbc: i.Modrm(); { uint32_t v = i.Get(bits); if (i.rep) { c->cf = !v; uint32_t r = v ? uint32_t(__builtin_ctz(v)) : uint32_t(bits); i.SetReg(i.reg, r, bits); c->zf = !r; }
            else { c->zf = !v; if (v) i.SetReg(i.reg, uint32_t(__builtin_ctz(v)), bits); } break; }
        case 0xbd: i.Modrm(); { uint32_t v = i.Get(bits); c->zf = !v; if (v) i.SetReg(i.reg, 31u - uint32_t(__builtin_clz(v)), bits); break; }
        default: if (!SseOp(i, op)) throw Bad{};
    }
    return {i.pc, kNext};
}

Result Exec(Ctx* c, uint32_t start) {
    Insn i;
    i.c = c;
    i.pc = start;
    uint32_t op;
    for (;;) {
        op = i.F8();
        switch (op) {
            case 0x66: i.op16 = true; continue;
            case 0xf0: i.lock = true; continue;
            case 0xf3: i.rep = true; i.repne = false; continue;
            case 0xf2: i.repne = true; i.rep = false; continue;
            case 0x64: i.seg = c->fs_base; continue;
            case 0x2e: case 0x36: case 0x3e: case 0x26: continue;
        }
        break;
    }
    const int bits = i.op16 ? 16 : 32;
    if (op < 0x40 && (op & 7) < 6) {
        const int k = int(op >> 3), form = int(op & 7), b = form & 1 ? bits : 8;
        if (form < 2) { i.Modrm(); uint32_t s = i.GetReg(i.reg, b); if (k == 7) Alu(c, 7, i.Get(b), s, b); else { uint8_t cf = c->cf; i.Rmw(b, [&](uint32_t v) { c->cf = cf; return Alu(c, k, v, s, b); }); } }
        else if (form < 4) { i.Modrm(); uint32_t r = Alu(c, k, i.GetReg(i.reg, b), i.Get(b), b); if (k != 7) i.SetReg(i.reg, r, b); }
        else { uint32_t im = i.Imm(b), r = Alu(c, k, i.GetReg(0, b), im, b); if (k != 7) i.SetReg(0, r, b); }
        return {i.pc, kNext};
    }
    auto push = [&](uint32_t v) { if (bits == 32) Push32(c, v); else { c->esp -= 2; SW16(c->esp, uint16_t(v)); } };
    auto pop = [&]() -> uint32_t { if (bits == 32) return Pop32(c); uint32_t v = SR16(c->esp); c->esp += 2; return v; };
    switch (op) {
        case 0x0f: return TwoByte(i);
        case 0x40 ... 0x4f: i.SetReg(op & 7, IncDec(c, i.GetReg(op & 7, bits), op & 8, bits), bits); break;
        case 0x50 ... 0x57: push(i.GetReg(op & 7, bits)); break;
        case 0x58 ... 0x5f: { uint32_t v = pop(); i.SetReg(op & 7, v, bits); break; }
        case 0x60: { uint32_t sp = c->esp; for (int k = 0; k < 8; ++k) push(k == 4 ? sp : Reg(c, k)); break; }
        case 0x61: for (int k = 7; k >= 0; --k) { uint32_t v = pop(); if (k != 4) i.SetReg(k, v, bits); } break;
        case 0x68: push(i.Imm(bits)); break;
        case 0x6a: push(Sx8(i.F8())); break;
        case 0x69: case 0x6b: i.Modrm(); { int64_t a = bits == 16 ? int16_t(i.Get(16)) : int32_t(i.Get(32));
            uint32_t im = op == 0x6b ? Sx8(i.F8()) : i.Imm(bits); int64_t r = a * (bits == 16 ? int64_t(int16_t(im)) : int64_t(int32_t(im)));
            i.SetReg(i.reg, uint32_t(r), bits); c->cf = c->of = bits == 16 ? r != int16_t(r) : r != int32_t(r); break; }
        case 0x70 ... 0x7f: { uint32_t d = Sx8(i.F8()); return {Cond(c, op & 15) ? i.pc + d : i.pc, kNext}; }
        case 0x80: case 0x81: case 0x82: case 0x83: i.Modrm(); { int b = op & 1 ? bits : 8; uint32_t im = op == 0x81 ? i.Imm(bits) : Sx8(i.F8()); int k = i.reg;
            if (k == 7) Alu(c, 7, i.Get(b), im, b); else { uint8_t cf = c->cf; i.Rmw(b, [&](uint32_t v) { c->cf = cf; return Alu(c, k, v, im, b); }); } break; }
        case 0x84: case 0x85: i.Modrm(); { int b = op & 1 ? bits : 8; Alu(c, 4, i.Get(b), i.GetReg(i.reg, b), b); break; }
        case 0x86: case 0x87: i.Modrm(); { int b = op & 1 ? bits : 8; uint32_t v = i.GetReg(i.reg, b), old = 0; i.lock = true;
            i.Rmw(b, [&](uint32_t o) { old = o; return v; }); i.SetReg(i.reg, old, b); break; }
        case 0x88: i.Modrm(); i.Set(i.GetReg(i.reg, 8), 8); break;
        case 0x89: i.Modrm(); i.Set(i.GetReg(i.reg, bits), bits); break;
        case 0x8a: i.Modrm(); i.SetReg(i.reg, i.Get(8), 8); break;
        case 0x8b: i.Modrm(); i.SetReg(i.reg, i.Get(bits), bits); break;
        case 0x8c: i.Modrm(); { static const uint16_t sel[8] = {0x23, 0x1b, 0x23, 0x23, 0x3b, 0, 0, 0}; if (i.IsReg()) i.SetReg(i.rm, sel[i.reg], bits); else W16(i.A(), sel[i.reg]); break; }
        case 0x8d: i.Modrm(); if (i.IsReg()) throw Bad{}; i.SetReg(i.reg, i.ea - i.seg, bits); break;
        case 0x8e: i.Modrm(); break;
        case 0x8f: { uint32_t v = pop(); i.Modrm(); i.Set(v, bits); break; }
        case 0x90: break;
        case 0x91 ... 0x97: { uint32_t a = i.GetReg(0, bits), b = i.GetReg(op & 7, bits); i.SetReg(0, b, bits); i.SetReg(op & 7, a, bits); break; }
        case 0x98: if (bits == 32) c->eax = uint32_t(int32_t(int16_t(c->eax))); else i.SetReg(0, Sx8(c->eax), 16); break;
        case 0x99: if (bits == 32) c->edx = uint32_t(int32_t(c->eax) >> 31); else i.SetReg(2, uint32_t(int16_t(c->eax) >> 15), 16); break;
        case 0x9b: break;
        case 0x9c: push(RecompEflags(c)); break;
        case 0x9d: RecompSetEflags(c, pop()); break;
        case 0x9e: RecompSahf(c, uint8_t(c->eax >> 8)); break;
        case 0x9f: i.SetReg(4, RecompLahf(c), 8); break;
        case 0xa0: case 0xa1: { i.ea = i.F32() + i.seg; int b = op & 1 ? bits : 8; i.SetReg(0, Insn::Load(i.A(), b), b); break; }
        case 0xa2: case 0xa3: { i.ea = i.F32() + i.seg; int b = op & 1 ? bits : 8; Insn::Store(i.A(), i.GetReg(0, b), b); break; }
        case 0xa8: Alu(c, 4, c->eax, i.F8(), 8); break;
        case 0xa9: Alu(c, 4, c->eax, i.Imm(bits), bits); break;
        case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa ... 0xaf: StringOp(i, op); break;
        case 0xb0 ... 0xb7: i.SetReg(op & 7, i.F8(), 8); break;
        case 0xb8 ... 0xbf: i.SetReg(op & 7, i.Imm(bits), bits); break;
        case 0xc0: case 0xc1: i.Modrm(); { int b = op & 1 ? bits : 8, k = i.reg; uint32_t n = i.F8(); i.Rmw(b, [&](uint32_t v) { return Shift(c, k, v, n, b); }); break; }
        case 0xd0: case 0xd1: i.Modrm(); { int b = op & 1 ? bits : 8, k = i.reg; i.Rmw(b, [&](uint32_t v) { return Shift(c, k, v, 1, b); }); break; }
        case 0xd2: case 0xd3: i.Modrm(); { int b = op & 1 ? bits : 8, k = i.reg; uint32_t n = c->ecx & 0xff; i.Rmw(b, [&](uint32_t v) { return Shift(c, k, v, n, b); }); break; }
        case 0xc2: { uint32_t n = i.F16(); c->ret_target = Pop32(c); c->esp += n; return {c->ret_target, kRet}; }
        case 0xc3: c->ret_target = Pop32(c); return {c->ret_target, kRet};
        case 0xc6: i.Modrm(); { uint32_t v = i.F8(); i.Set(v, 8); break; }
        case 0xc7: i.Modrm(); { uint32_t v = i.Imm(bits); i.Set(v, bits); break; }
        case 0xc8: { uint32_t n = i.F16(); if (i.F8()) throw Bad{}; Push32(c, c->ebp); c->ebp = c->esp; c->esp -= n; break; }
        case 0xc9: c->esp = c->ebp; c->ebp = pop(); break;
        case 0xcc: throw Fault{kBreakpoint, 0};
        case 0xd7: i.SetReg(0, Insn::Load(c->ebx + (c->eax & 0xff) + i.seg, 8), 8); break;  // xlat
        case 0xd8 ... 0xdf: X87Op(i, op); break;
        case 0xe0: case 0xe1: { uint32_t d = Sx8(i.F8()); --c->ecx; return {c->ecx && bool(c->zf) == (op == 0xe1) ? i.pc + d : i.pc, kNext}; }
        case 0xe2: { uint32_t d = Sx8(i.F8()); return {--c->ecx ? i.pc + d : i.pc, kNext}; }
        case 0xe3: { uint32_t d = Sx8(i.F8()); return {c->ecx ? i.pc : i.pc + d, kNext}; }
        case 0xe8: { uint32_t d = i.F32(); Push32(c, i.pc); return {i.pc + d, kCall}; }
        case 0xe9: { uint32_t d = i.F32(); return {i.pc + d, kJump}; }
        case 0xeb: { uint32_t d = Sx8(i.F8()); return {i.pc + d, kNext}; }
        case 0xf5: c->cf = !c->cf; break;
        case 0xf8: c->cf = 0; break;
        case 0xf9: c->cf = 1; break;
        case 0xfc: c->df = 0; break;
        case 0xfd: c->df = 1; break;
        case 0xf6: case 0xf7: i.Modrm(); { int b = op & 1 ? bits : 8;
            if (i.reg < 2) Alu(c, 4, i.Get(b), i.Imm(b), b);
            else if (i.reg == 2) i.Rmw(b, [&](uint32_t v) { return ~v; });
            else if (i.reg == 3) i.Rmw(b, [&](uint32_t v) { return SubFlags(c, 0, v, 0, b); });
            else MulDiv(i, b);
            break; }
        case 0xfe: i.Modrm(); if (i.reg > 1) throw Bad{}; i.Rmw(8, [&](uint32_t v) { return IncDec(c, v, i.reg == 1, 8); }); break;
        case 0xff: i.Modrm();
            switch (i.reg) {
                case 0: case 1: i.Rmw(bits, [&](uint32_t v) { return IncDec(c, v, i.reg == 1, bits); }); break;
                case 2: { uint32_t t = i.Get(32); Push32(c, i.pc); return {t, kCall}; }
                case 4: return {i.Get(32), kJump};
                case 6: push(i.Get(bits)); break;
                default: throw Bad{};
            }
            break;
        default: throw Bad{};
    }
    return {i.pc, kNext};
}

}  // namespace

#ifdef INTERP_TRACE
void InterpTrace(Ctx* c, uint32_t pc);
#endif
uint32_t InterpStep(Ctx* c, uint32_t pc) { return Exec(c, pc).pc; }

void InterpRun(Ctx* c, uint32_t pc) { InterpEnter(c, pc, false); }

void InterpEnter(Ctx* c, uint32_t pc, bool external) {
    const uint32_t entry = c->esp, home = R32(entry);
    const InterpHost& h = g_interp_host;
    Fault pending = {};
    bool faulted = false;
    for (;;) {
        uint32_t at = pc;
        try {
            if (faulted) {  // delivered inside the try: the handler may leave through InterpNonLocal
                faulted = false;
                pc = h.fault(c, pc, pending.code, pending.address);
                if (c->esp > entry) throw InterpNonLocal{*c, pc};
            }
            if (external) {  // recompiled code called by the host: an activation all the same, for InterpNonLocal
                external = false;
                h.call(c, pc);
                if (c->ret_target == home) return;
                pc = c->ret_target;
            }
            for (;;) {
                at = pc;
#ifdef INTERP_TRACE  // debug builds: watch addresses or registers
                InterpTrace(c, pc);
#endif
                Result r = Exec(c, pc);
                pc = r.pc;
                if (__builtin_expect(g_interp_poll != 0, 0) && (r.flow != kNext || pc <= at)) h.poll(c, pc);
                if (__builtin_expect(r.flow == kNext, 1)) continue;
                if (r.flow != kRet && h.external(c, pc)) {
                    h.call(c, pc);  // consumed the return address: goes on like a ret
                    pc = c->ret_target;
                    r.flow = kRet;
                }
                if (c->esp > entry) {
                    if (r.flow == kRet && pc == home) return;
                    throw InterpNonLocal{*c, pc};
                }
                // Mono's trampolines enter a method with a ret: it may have C too.
                if (r.flow == kRet && h.entry(c, pc)) {
                    h.call(c, pc);
                    pc = c->ret_target;
                    if (c->esp > entry) {
                        if (pc == home) return;
                        throw InterpNonLocal{*c, pc};
                    }
                }
            }
        } catch (const Fault& f) {
            pc = at;
            pending = f;
            faulted = true;
        } catch (const InterpNonLocal& n) {
            if (n.state.esp > entry) throw;
            *c = n.state;
            pc = n.pc;
        } catch (const Bad&) {
            h.unsupported(c, at);
            return;
        }
    }
}
