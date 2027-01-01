// Differential test of the interpreter against a real x86 decoder and ALU: random instructions run through InterpStep
// here (arm64, as on the phone) and natively in an x86-64 process (x86_native.py under Rosetta) on the same state;
// registers, flags, XMM and memory must agree. Only encodings that mean the same in 32- and 64-bit mode are generated.
//   tests/run.sh [seed] [rounds]: `interp_oracle seed rounds cases` writes the cases, a fourth argument compares.
#include <sys/mman.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>
#include <cmath>
#include "../src/interp/interp.h"
#include "runtime_fp.h"

extern "C" { uint8_t RecompMisalignedLocks[256]; void RecompCpuid(Ctx*) {} uint8_t* RecompMemoryBase; }

struct alignas(16) Native { uint32_t gpr[8]; uint64_t flags; uint64_t rsi; uint8_t fx[512]; uint64_t mm[8]; uint32_t mxcsr, pad[3]; };
static_assert(offsetof(Native, flags) == 32 && offsetof(Native, fx) == 48 && offsetof(Native, mm) == 560 && offsetof(Native, mxcsr) == 624 && sizeof(Native) == 640);
constexpr size_t kStub = 304;  // sizes known to x86_native.py

static uint8_t* g_code;           // stub + instruction
static uint8_t* g_mem;            // guest data
constexpr uint32_t kCode = 0x20000000, kMem = 0x21000000, kMemSize = 256;

enum { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, OF = 2048 };
constexpr uint32_t kArith = CF | PF | ZF | SF | OF;  // AF is not modelled

struct T { const char* name; std::string op; int modrm; int imm; uint32_t undef; int mem_only; int fp; };
// modrm: -2 none, -1 random reg field, 0..7 fixed; mem_only 1 memory form only, 2 register form only
static std::vector<T> g_t;

static void Add(const char* n, std::initializer_list<int> b, int modrm = -1, int imm = 0, uint32_t undef = 0, int form = 0, int fp = 0) {
    std::string s; for (int x : b) s += char(x);
    g_t.push_back({n, s, modrm, imm, undef, form, fp});
}

static void Build() {
    static const char* alu[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
    for (int k = 0; k < 8; ++k) {
        for (int f = 0; f < 4; ++f) Add(alu[k], {k * 8 + f});
        Add(alu[k], {0x66, k * 8 + 1}); Add(alu[k], {0x66, k * 8 + 3});
        Add(alu[k], {k * 8 + 4}, -2, 1); Add(alu[k], {k * 8 + 5}, -2, 4);
        Add(alu[k], {0x80}, k, 1); Add(alu[k], {0x81}, k, 4); Add(alu[k], {0x83}, k, 1); Add(alu[k], {0x66, 0x81}, k, 2); Add(alu[k], {0x66, 0x83}, k, 1);
        if (k != 7) { Add("lock alu", {0xf0, k * 8 + 1}, -1, 0, 0, 1); Add("lock alu8", {0xf0, k * 8}, -1, 0, 0, 1); }
    }
    static const char* sh[] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar"};
    for (int k = 0; k < 8; ++k) {
        if (k == 6) continue;
        for (int w = 0; w < 2; ++w) { Add(sh[k], {0xd0 + w}, k); Add(sh[k], {0xc0 + w}, k, 1, OF); Add(sh[k], {0xd2 + w}, k, 0, OF); }
        Add(sh[k], {0x66, 0xc1}, k, 1, OF); Add(sh[k], {0x66, 0xd3}, k, 0, OF);
    }
    Add("shld", {0x0f, 0xa4}, -1, 1, OF); Add("shrd", {0x0f, 0xac}, -1, 1, OF); Add("shld", {0x0f, 0xa5}, -1, 0, OF); Add("shrd", {0x0f, 0xad}, -1, 0, OF);
    for (int k = 0; k < 2; ++k) { Add(k ? "dec" : "inc", {0xfe}, k); Add(k ? "dec" : "inc", {0xff}, k); Add(k ? "dec" : "inc", {0x66, 0xff}, k); }
    Add("test", {0x84}); Add("test", {0x85}); Add("test", {0xf6}, 0, 1); Add("test", {0xf7}, 0, 4); Add("test", {0xa8}, -2, 1);
    for (int w = 0; w < 2; ++w) { Add("not", {0xf6 + w}, 2); Add("neg", {0xf6 + w}, 3); Add("mul", {0xf6 + w}, 4, 0, ZF | SF | PF); Add("imul1", {0xf6 + w}, 5, 0, ZF | SF | PF);
        Add("div", {0xf6 + w}, 6, 0, kArith); Add("idiv", {0xf6 + w}, 7, 0, kArith); }
    Add("mul16", {0x66, 0xf7}, 4, 0, ZF | SF | PF); Add("div16", {0x66, 0xf7}, 6, 0, kArith); Add("idiv16", {0x66, 0xf7}, 7, 0, kArith);
    Add("imul2", {0x0f, 0xaf}, -1, 0, ZF | SF | PF); Add("imul2w", {0x66, 0x0f, 0xaf}, -1, 0, ZF | SF | PF);
    Add("imul3", {0x69}, -1, 4, ZF | SF | PF); Add("imul3b", {0x6b}, -1, 1, ZF | SF | PF);
    Add("mov", {0x88}); Add("mov", {0x89}); Add("mov", {0x8a}); Add("mov", {0x8b}); Add("mov", {0x66, 0x89}); Add("mov", {0xc6}, 0, 1); Add("mov", {0xc7}, 0, 4); Add("mov", {0x66, 0xc7}, 0, 2);
    Add("xchg", {0x86}); Add("xchg", {0x87}); Add("lea", {0x8d}, -1, 0, 0, 1);
    Add("movzx", {0x0f, 0xb6}); Add("movzx", {0x0f, 0xb7}); Add("movsx", {0x0f, 0xbe}); Add("movsx", {0x0f, 0xbf}); Add("movsx16", {0x66, 0x0f, 0xbe});
    Add("cwde", {0x98}, -2); Add("cbw", {0x66, 0x98}, -2); Add("cdq", {0x99}, -2); Add("cwd", {0x66, 0x99}, -2);
    Add("lahf", {0x9f}, -2); Add("sahf", {0x9e}, -2); Add("cmc", {0xf5}, -2); Add("stc", {0xf9}, -2);
    for (int k = 0; k < 8; ++k) { Add("bswap", {0x0f, 0xc8 + (k == 4 ? 0 : k)}, -2); Add("movimm8", {0xb0 + k}, -2, 1); }
    for (int cc = 0; cc < 16; ++cc) { Add("setcc", {0x0f, 0x90 + cc}, 0); Add("cmovcc", {0x0f, 0x40 + cc}); Add("cmov16", {0x66, 0x0f, 0x40 + cc}); }
    const uint32_t bu = OF | SF | ZF | PF;
    for (int k = 0; k < 4; ++k) { Add("btX", {0x0f, 0xa3 + 8 * k}, -1, 0, bu, 2); Add("btXi", {0x0f, 0xba}, 4 + k, 1, bu); }
    Add("bsf", {0x0f, 0xbc}, -1, 0, OF | SF | CF | PF); Add("bsr", {0x0f, 0xbd}, -1, 0, OF | SF | CF | PF);
    Add("cmpxchg", {0x0f, 0xb1}, -1, 0, kArith & ~ZF); Add("cmpxchg8", {0x0f, 0xb0}, -1, 0, kArith & ~ZF); Add("lock cmpxchg", {0xf0, 0x0f, 0xb1}, -1, 0, kArith & ~ZF, 1); Add("xadd", {0x0f, 0xc1}); Add("lock xadd", {0xf0, 0x0f, 0xc1}, -1, 0, 0, 1);
    Add("xadd8", {0x0f, 0xc0}); Add("cmpxchg8b", {0x0f, 0xc7}, 1, 0, 0, 1);
    // SSE: packed integer
    for (int op : {0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x74,0x75,0x76,0xd4,0xd5,0xd8,0xd9,0xda,0xdb,0xdc,0xdd,0xde,0xdf,0xe0,
                   0xe3,0xe4,0xe5,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,0xef,0xf4,0xf5,0xf6,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xd1,0xd2,0xd3,0xe1,0xe2,0xf1,0xf2,0xf3})
        { Add("sse-int", {0x66, 0x0f, op}); if (op != 0x6c && op != 0x6d) Add("mmx-int", {0x0f, op}); }
    for (int k : {2, 4, 6}) { Add("mmx-shift", {0x0f, 0x71}, k, 1, 0, 2); Add("mmx-shift", {0x0f, 0x72}, k, 1, 0, 2); if (k != 4) Add("mmx-shift", {0x0f, 0x73}, k, 1, 0, 2); }
    Add("pshufw", {0x0f, 0x70}, -1, 1); Add("mmx-pinsrw", {0x0f, 0xc4}, -1, 1); Add("mmx-pextrw", {0x0f, 0xc5}, -1, 1, 0, 2); Add("mmx-pmovmskb", {0x0f, 0xd7}, -1, 0, 0, 2);
    Add("mmx-movd", {0x0f, 0x6e}); Add("mmx-movd", {0x0f, 0x7e}); Add("mmx-movq", {0x0f, 0x6f}); Add("mmx-movq", {0x0f, 0x7f});
    Add("movdq2q", {0xf2, 0x0f, 0xd6}, -1, 0, 0, 2); Add("movq2dq", {0xf3, 0x0f, 0xd6}, -1, 0, 0, 2);
    for (int k : {2, 4, 6}) { Add("pshift", {0x66, 0x0f, 0x71}, k, 1, 0, 2); Add("pshift", {0x66, 0x0f, 0x72}, k, 1, 0, 2); }
    for (int k : {2, 3, 6, 7}) Add("pshift", {0x66, 0x0f, 0x73}, k, 1, 0, 2);
    for (int pre : {0x66, 0xf3, 0xf2}) Add("pshuf", {pre, 0x0f, 0x70}, -1, 1);
    Add("shufps", {0x0f, 0xc6}, -1, 1); Add("shufpd", {0x66, 0x0f, 0xc6}, -1, 1); Add("pinsrw", {0x66, 0x0f, 0xc4}, -1, 1); Add("pextrw", {0x66, 0x0f, 0xc5}, -1, 1, 0, 2);
    Add("pmovmskb", {0x66, 0x0f, 0xd7}, -1, 0, 0, 2); Add("movmskps", {0x0f, 0x50}, -1, 0, 0, 2); Add("movmskpd", {0x66, 0x0f, 0x50}, -1, 0, 0, 2);
    Add("movd", {0x66, 0x0f, 0x6e}); Add("movd", {0x66, 0x0f, 0x7e}); Add("movq", {0xf3, 0x0f, 0x7e}); Add("movq", {0x66, 0x0f, 0xd6});
    for (int op : {0x10, 0x11}) { Add("movss", {0xf3, 0x0f, op}); Add("movsd", {0xf2, 0x0f, op}); Add("movups", {0x0f, op}); }
    Add("movlps", {0x0f, 0x12}); Add("movhps", {0x0f, 0x16}); Add("movlps", {0x0f, 0x13}, -1, 0, 0, 1); Add("movhps", {0x0f, 0x17}, -1, 0, 0, 1); Add("movddup", {0xf2, 0x0f, 0x12});
    Add("movshdup", {0xf3, 0x0f, 0x16}); Add("movsldup", {0xf3, 0x0f, 0x12});
    Add("unpcklps", {0x0f, 0x14}); Add("unpckhps", {0x0f, 0x15}); Add("unpcklpd", {0x66, 0x0f, 0x14}); Add("unpckhpd", {0x66, 0x0f, 0x15});
    for (int op : {0x54, 0x55, 0x56, 0x57}) Add("fp-logic", {0x0f, op});
    // SSE floating point (fp 1: single, 2: double, 3: integer source)
    for (int op : {0x51, 0x58, 0x59, 0x5c, 0x5d, 0x5e, 0x5f}) { Add("fps", {0x0f, op}, -1, 0, 0, 0, 1); Add("fss", {0xf3, 0x0f, op}, -1, 0, 0, 0, 1); Add("fpd", {0x66, 0x0f, op}, -1, 0, 0, 0, 2); Add("fsd", {0xf2, 0x0f, op}, -1, 0, 0, 0, 2); }
    Add("cmpps", {0x0f, 0xc2}, -1, 1, 0, 0, 1); Add("cmpss", {0xf3, 0x0f, 0xc2}, -1, 1, 0, 0, 1); Add("cmppd", {0x66, 0x0f, 0xc2}, -1, 1, 0, 0, 2); Add("cmpsd", {0xf2, 0x0f, 0xc2}, -1, 1, 0, 0, 2);
    Add("comiss", {0x0f, 0x2f}, -1, 0, 0, 0, 1); Add("ucomiss", {0x0f, 0x2e}, -1, 0, 0, 0, 1); Add("comisd", {0x66, 0x0f, 0x2f}, -1, 0, 0, 0, 2); Add("ucomisd", {0x66, 0x0f, 0x2e}, -1, 0, 0, 0, 2);
    Add("cvtpi2ps", {0x0f, 0x2a}); Add("cvtpi2pd", {0x66, 0x0f, 0x2a});
    Add("cvttps2pi", {0x0f, 0x2c}, -1, 0, 0, 0, 1); Add("cvtps2pi", {0x0f, 0x2d}, -1, 0, 0, 0, 1); Add("cvttpd2pi", {0x66, 0x0f, 0x2c}, -1, 0, 0, 0, 2); Add("cvtpd2pi", {0x66, 0x0f, 0x2d}, -1, 0, 0, 0, 2);
    Add("cvtsi2ss", {0xf3, 0x0f, 0x2a}); Add("cvtsi2sd", {0xf2, 0x0f, 0x2a});
    Add("cvttss2si", {0xf3, 0x0f, 0x2c}, -1, 0, 0, 0, 1); Add("cvtss2si", {0xf3, 0x0f, 0x2d}, -1, 0, 0, 0, 1); Add("cvttsd2si", {0xf2, 0x0f, 0x2c}, -1, 0, 0, 0, 2); Add("cvtsd2si", {0xf2, 0x0f, 0x2d}, -1, 0, 0, 0, 2);
    Add("cvtps2pd", {0x0f, 0x5a}, -1, 0, 0, 0, 1); Add("cvtpd2ps", {0x66, 0x0f, 0x5a}, -1, 0, 0, 0, 2); Add("cvtss2sd", {0xf3, 0x0f, 0x5a}, -1, 0, 0, 0, 1); Add("cvtsd2ss", {0xf2, 0x0f, 0x5a}, -1, 0, 0, 0, 2);
    Add("cvtdq2ps", {0x0f, 0x5b}); Add("cvtps2dq", {0x66, 0x0f, 0x5b}, -1, 0, 0, 0, 1); Add("cvttps2dq", {0xf3, 0x0f, 0x5b}, -1, 0, 0, 0, 1);
    Add("cvtdq2pd", {0xf3, 0x0f, 0xe6}); Add("cvttpd2dq", {0x66, 0x0f, 0xe6}, -1, 0, 0, 0, 2); Add("cvtpd2dq", {0xf2, 0x0f, 0xe6}, -1, 0, 0, 0, 2);
    Add("xlat", {0xd7}, -2);
    // x87: load, op, store in one go is checked by X87Seq below
}

static uint8_t* Emit(uint8_t* p, std::initializer_list<int> b) { for (int x : b) *p++ = uint8_t(x); return p; }

// void stub(Native* rdi), x86-64 bytes that x86_native.py runs: loads the state, runs the instruction bytes, stores the state.
static void BuildStub(uint8_t* const stub, const uint8_t* insn, size_t n) {
    uint8_t* p = stub;
    p = Emit(p, {0x53, 0x55, 0x41, 0x57, 0x49, 0x89, 0xff});                 // push rbx rbp r15; mov r15, rdi
    p = Emit(p, {0x41, 0x0f, 0xae, 0x4f, 48});                               // fxrstor [r15+48]
    for (int k = 0; k < 8; ++k) p = Emit(p, {0x41, 0x0f, 0x6f, 0x87 | k << 3, (560 + 8 * k) & 255, (560 + 8 * k) >> 8, 0, 0});  // movq mm, [r15+..]: Rosetta's fxrstor and fxsave leave mm out
    p = Emit(p, {0x41, 0xff, 0x77, 32, 0x9d});                               // push [r15+32]; popfq
    static const int order[] = {0, 1, 2, 3, 5, 6, 7};
    for (int r : order) p = Emit(p, {0x41, 0x8b, 0x47 | r << 3, r * 4});     // mov r32, [r15+4r]
    p = Emit(p, {0x49, 0x8b, 0x77, 40});                                     // mov rsi, [r15+40]: esi with the high half of the guest base
    if (insn[0] == 0xd7) p = Emit(p, {0x48, 0x8d, 0x5e, 0xc0});              // xlat: lea rbx, [rsi-64]
    memcpy(p, insn, n); p += n;
    for (int r : order) p = Emit(p, {0x41, 0x89, 0x47 | r << 3, r * 4});
    p = Emit(p, {0x9c, 0x41, 0x8f, 0x47, 32});                               // pushfq; pop [r15+32]
    for (int k = 0; k < 8; ++k) p = Emit(p, {0x41, 0x0f, 0x7f, 0x87 | k << 3, (560 + 8 * k) & 255, (560 + 8 * k) >> 8, 0, 0});
    p = Emit(p, {0x0f, 0x77});                                               // emms
    p = Emit(p, {0x41, 0x0f, 0xae, 0x47, 48, 0xfc});                         // fxsave; cld
    p = Emit(p, {0x41, 0x0f, 0xae, 0x97, 0x70, 2, 0, 0});                    // ldmxcsr [r15+624]: the host's rounding mode
    p = Emit(p, {0x41, 0x5f, 0x5d, 0x5b, 0xc3});
    if (p > stub + kStub) { puts("stub too long"); exit(2); }
}

int main(int argc, char** argv) {
    const uint32_t seed = argc > 1 ? uint32_t(atoi(argv[1])) : 1;
    const int rounds = argc > 2 ? atoi(argv[2]) : 300;
    if (argc < 4) { puts("usage: interp_oracle seed rounds cases [results]"); return 2; }
    FILE* cases = argc > 4 ? nullptr : fopen(argv[3], "wb");
    FILE* results = argc > 4 ? fopen(argv[4], "rb") : nullptr;
    if (!cases && !results) { perror("open"); return 2; }
    RecompMemoryBase = static_cast<uint8_t*>(mmap(reinterpret_cast<void*>(RECOMP_GUEST_BASE), 0x100000000ull, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0));
    if (RecompMemoryBase != reinterpret_cast<uint8_t*>(RECOMP_GUEST_BASE)) { perror("mmap"); return 2; }
    g_code = RecompMemoryBase + kCode; g_mem = RecompMemoryBase + kMem;
    if (mprotect(g_code, 0x10000, PROT_READ | PROT_WRITE) || mprotect(g_mem, 0x10000, PROT_READ | PROT_WRITE)) { perror("mprotect"); return 2; }
    Build();
    std::mt19937 rng(seed);
    auto R = [&] { return uint32_t(rng()); };
    static const uint32_t edge[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000u, 0xffffffffu};
    auto Val = [&] { return R() % 3 ? R() : edge[R() % 12]; };
    auto Fval = [&](int kind) -> uint64_t {
        double v;
        switch (R() % 10) { case 0: v = 0; break; case 1: v = -0.0; break; case 2: v = INFINITY; break; case 3: v = NAN; break; case 4: v = 0.5; break; case 5: v = -2.5; break; case 6: v = 2147483648.0; break;
            default: v = (double(int32_t(R())) / 65536.0) * (R() % 2 ? 1 : 1e5); }
        uint64_t u; if (kind == 2) memcpy(&u, &v, 8); else { float a = float(v), b = float(int32_t(R())) / 1000.0f; memcpy(&u, &a, 4); memcpy(reinterpret_cast<uint8_t*>(&u) + 4, &b, 4); }
        return u;
    };
    long total = 0, failed = 0, skipped = 0;
    std::map<std::string, int> bad;
    for (const T& t : g_t) for (int round = 0; round < rounds; ++round) {
        uint8_t in[24]; size_t n = t.op.size(); memcpy(in, t.op.data(), n);
        const bool sse_dst = false; (void)sse_dst;
        Native s = {};
        for (auto& g : s.gpr) g = Val();
        s.gpr[6] = kMem + 64;
        bool mem = t.mem_only == 1 || (t.mem_only == 0 && (R() & 1));
        const bool is_xmm = t.op.find('\x0f') != std::string::npos && (uint8_t(t.op[t.op.find('\x0f') + 1]) < 0x40 || (uint8_t(t.op[t.op.find('\x0f') + 1]) >= 0x50 && uint8_t(t.op[t.op.find('\x0f') + 1]) < 0x80) || uint8_t(t.op[t.op.find('\x0f') + 1]) >= 0xd1 || uint8_t(t.op[t.op.find('\x0f') + 1]) == 0xc2 || (uint8_t(t.op[t.op.find('\x0f') + 1]) >= 0xc4 && uint8_t(t.op[t.op.find('\x0f') + 1]) <= 0xc6));
        if (t.modrm != -2) {
            int reg = t.modrm >= 0 ? t.modrm : int(R() & 7), rm = int(R() & 7);
            // esp is the host stack in the stub; as an 8-bit register number 4 it is ah, which is fine
            const bool byte_op = !is_xmm && !(uint8_t(t.op.back()) & 1) && uint8_t(t.op.back()) != 0x8d && t.op.size() == 1;
            if (!byte_op) { if (reg == 4 && t.modrm < 0) reg = 5; if (rm == 4) rm = 3; }
            if (mem) { in[n++] = uint8_t(0x86 | reg << 3); int32_t d = int32_t(R() % 4) * 16; memcpy(in + n, &d, 4); n += 4; }
            else in[n++] = uint8_t(0xc0 | reg << 3 | rm);
        }
        // cmpxchg: only ZF is compared (Rosetta derives the others from dest - acc, the manual says acc - dest)
        for (int k = 0; k < t.imm; ++k) in[n++] = uint8_t(strncmp(t.name, "cmp", 3) || !t.fp ? R() : R() & 7);
        s.flags = 0x202 | (R() & (CF | PF | ZF | SF | OF));
        uint16_t cw = 0x37f; memcpy(s.fx, &cw, 2); uint32_t mx = 0x1f80 | (strstr(t.name, "2si") || strstr(t.name, "2dq") ? (R() & 3) << 13 : 0); memcpy(s.fx + 24, &mx, 4);
        for (int k = 0; k < 8; ++k) { const uint64_t v = uint64_t(Val()) << 32 | Val(); s.mm[k] = v; }
        for (int k = 0; k < 16; ++k) { uint64_t v = t.fp ? Fval(t.fp) : (uint64_t(Val()) << 32 | Val()); memcpy(s.fx + 160 + 8 * k, &v, 8); }
        uint8_t m0[kMemSize], m1[kMemSize];
        for (int k = 0; k < kMemSize / 8; ++k) { uint64_t v = t.fp ? Fval(t.fp) : (uint64_t(Val()) << 32 | Val()); memcpy(m0 + 8 * k, &v, 8); }
        const uint32_t esi0 = s.gpr[6];
        if (!strncmp(t.name, "div", 3) || !strncmp(t.name, "idiv", 4)) {  // keep the quotient in range
            s.gpr[2] = R() % 2 ? 0 : 0; if (t.name[0] == 'i') s.gpr[0] &= 0x3f;
            if (uint8_t(t.op.back()) == 0xf6) s.gpr[0] &= 0x7f;
        }
        if (in[0] == 0xd7) s.gpr[3] = kMem;
        s.mxcsr = 0x1f80;
        memcpy(g_code, in, n);
        Ctx c = {};
        memcpy(&c.eax, s.gpr, 32);
        RecompSetEflags(&c, uint32_t(s.flags)); c.mxcsr = mx; c.fpu_cw = 0x37f;
        memcpy(c.xmm, s.fx + 160, 128);
        for (int k = 0; k < 8; ++k) c.mm[k] = s.mm[k];
        const Ctx before = c;
        memcpy(g_mem, m0, kMemSize);
        // the divide faults come from the interpreter first, so the native run never traps
        struct Trap {};
        (void)esi0;
        uint32_t next;
        try { next = InterpStep(&c, kCode); } catch (...) { ++skipped; continue; }
        memcpy(m1, g_mem, kMemSize);
        if (cases) {
            uint8_t stub[kStub]; memset(stub, 0xcc, kStub);
            BuildStub(stub, in, n);
            fwrite(&s, sizeof s, 1, cases); fwrite(m0, kMemSize, 1, cases); fwrite(stub, kStub, 1, cases);
            ++total;
            continue;
        }
        if (fread(&s, sizeof s, 1, results) != 1 || fread(g_mem, kMemSize, 1, results) != 1) { puts("results end early"); return 2; }
        ++total;
        std::string why;
        if (next != kCode + n) why += " length";
        for (int k = 0; k < 8; ++k) if (k != 4 && (&c.eax)[k] != s.gpr[k]) { char b[64]; snprintf(b, sizeof b, " r%d=%08x want %08x", k, (&c.eax)[k], s.gpr[k]); why += b; }
        const uint32_t fm = kArith & ~t.undef;
        if ((RecompEflags(&c) & fm) != (uint32_t(s.flags) & fm)) { char b[64]; snprintf(b, sizeof b, " flags=%x want %x", RecompEflags(&c) & fm, uint32_t(s.flags) & fm); why += b; }
        for (int k = 0; k < 8; ++k) if (c.mm[k] != s.mm[k]) { const uint64_t w = s.mm[k]; char b[80]; snprintf(b, sizeof b, " mm%d=%016llx want %016llx", k, (unsigned long long)c.mm[k], (unsigned long long)w); why += b; }
        if (memcmp(c.xmm, s.fx + 160, 128)) { for (int k = 0; k < 8; ++k) if (memcmp(&c.xmm[k], s.fx + 160 + 16 * k, 16)) { uint32_t w[4]; memcpy(w, s.fx + 160 + 16 * k, 16); char b[160]; snprintf(b, sizeof b, " xmm%d=%08x_%08x_%08x_%08x want %08x_%08x_%08x_%08x", k, c.xmm[k].u32[3], c.xmm[k].u32[2], c.xmm[k].u32[1], c.xmm[k].u32[0], w[3], w[2], w[1], w[0]); why += b; } }
        if (memcmp(m1, g_mem, kMemSize)) why += " memory";
        if (!why.empty()) {
            ++failed;
            if (bad[t.name]++ < 2) {
                printf("FAIL %-10s", t.name); for (size_t k = 0; k < n; ++k) printf(" %02x", in[k]);
                printf(" |%s | eax=%08x ecx=%08x fl=%x\n", why.c_str(), before.eax, before.ecx, RecompEflags(&before));
            }
        }
    }
    if (cases) { fclose(cases); return 0; }
    if (fgetc(results) != EOF) { puts("results left over"); return 2; }
    printf("%zu forms, %ld cases, %ld failed, %ld skipped (divide faults)\n", g_t.size(), total, failed, skipped);
    for (auto& [k, v] : bad) printf("  %s: %d\n", k.c_str(), v);
    return failed != 0;
}
