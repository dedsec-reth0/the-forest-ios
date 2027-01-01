// A small Zstandard decoder written from RFC 8878. The input comes from the network, so every length is checked.
#include "codec.h"
#include <stdlib.h>
#include <string.h>

#define FAIL return -1
enum { kBlockMax = 128 * 1024, kFseMax = 512, kHufMax = 2048 };

static int highbit(uint32_t v) { return 31 - __builtin_clz(v); } // v != 0

// ---- bits read from the end of a buffer to its start
typedef struct { const uint8_t *p; size_t n; int64_t bit; } Back;

static int back_init(Back *b, const uint8_t *p, size_t n) {
    if (!n || !p[n - 1]) FAIL;
    b->p = p; b->n = n;
    b->bit = (int64_t)(n - 1) * 8 + highbit(p[n - 1]);
    return 0;
}

// The `count` (0...32) bits below the position; bits before the start of the buffer read as 0.
static inline uint64_t back_peek(const Back *b, int count) {
    int64_t at = b->bit - count;
    int below = 0;
    if (at < 0) { below = (int)-at; at = 0; if (below >= count) return 0; }
    size_t i = (size_t)(at >> 3);
    uint64_t v = 0;
    if (i + 8 <= b->n) memcpy(&v, b->p + i, 8);
    else for (size_t k = 0; i + k < b->n; k++) v |= (uint64_t)b->p[i + k] << (8 * k);
    v >>= at & 7;
    return (v & ((1ull << (count - below)) - 1)) << below;
}

static inline uint64_t back_read(Back *b, int count) {
    uint64_t v = back_peek(b, count);
    b->bit -= count;
    return v;
}

// ---- FSE
typedef struct { uint8_t sym, bits; uint16_t base; } FseCell;
typedef struct { FseCell cell[kFseMax]; int log; int valid; } Fse;

static int fse_build(Fse *t, const int16_t *freq, int symbols, int log) {
    int size = 1 << log, high = size, pos = 0, step = (size >> 1) + (size >> 3) + 3;
    uint16_t next[256];
    for (int s = 0; s < symbols; s++) if (freq[s] == -1) { t->cell[--high].sym = (uint8_t)s; next[s] = 1; }
    for (int s = 0; s < symbols; s++) {
        if (freq[s] <= 0) continue;
        next[s] = (uint16_t)freq[s];
        for (int i = 0; i < freq[s]; i++) {
            t->cell[pos].sym = (uint8_t)s;
            do pos = (pos + step) & (size - 1); while (pos >= high);
        }
    }
    if (pos) FAIL;
    for (int i = 0; i < size; i++) {
        uint32_t n = next[t->cell[i].sym]++;
        int bits = log - highbit(n);
        t->cell[i].bits = (uint8_t)bits;
        t->cell[i].base = (uint16_t)((n << bits) - (uint32_t)size);
    }
    t->log = log; t->valid = 1;
    return 0;
}

// Reads a table description; returns the bytes used.
static long fse_read(Fse *t, const uint8_t *p, size_t n, int max_log, int max_symbol) {
    size_t bit = 0, total = n * 8;
    int16_t freq[256] = {0};
#define PEEK(c) ({ uint32_t v_ = 0; for (int k_ = 0; k_ < 4; k_++) { size_t i_ = (bit >> 3) + (size_t)k_; \
        if (i_ < n) v_ |= (uint32_t)p[i_] << (8 * k_); } (v_ >> (bit & 7)) & ((1u << (c)) - 1); })
    int log = (int)PEEK(4) + 5; bit += 4;
    if (log > max_log) FAIL;
    int remaining = 1 << log, s = 0;
    while (remaining > 0 && s <= max_symbol) {
        int bits = highbit((uint32_t)remaining + 1) + 1;
        uint32_t v = PEEK(bits), mask = (1u << (bits - 1)) - 1, threshold = (1u << bits) - 1 - ((uint32_t)remaining + 1);
        if ((v & mask) < threshold) { v &= mask; bit += (size_t)bits - 1; }
        else { if (v > mask) v -= threshold; bit += (size_t)bits; }
        int f = (int)v - 1;
        remaining -= f < 0 ? -f : f;
        freq[s++] = (int16_t)f;
        if (f == 0) for (;;) {
            uint32_t r = PEEK(2); bit += 2;
            s += (int)r;
            if (s > max_symbol + 1 || bit > total) FAIL;
            if (r != 3) break;
        }
        if (bit > total) FAIL;
    }
#undef PEEK
    if (remaining != 0 || fse_build(t, freq, s, log)) FAIL;
    return (long)((bit + 7) / 8);
}

// ---- Huffman
typedef struct { uint8_t sym[kHufMax], bits[kHufMax]; int log; int valid; } Huf;

static int huf_build(Huf *h, uint8_t *w, int count) {
    uint32_t sum = 0;
    for (int i = 0; i < count; i++) { if (w[i] > 11) FAIL; if (w[i]) sum += 1u << (w[i] - 1); }
    if (!sum || count > 255) FAIL;
    int log = highbit(sum) + 1;
    uint32_t left = (1u << log) - sum;
    if (log > 11 || (left & (left - 1))) FAIL;
    w[count++] = (uint8_t)(highbit(left) + 1);
    int at = 0;
    for (int weight = 1; weight <= log; weight++)
        for (int s = 0; s < count; s++) if (w[s] == weight) {
            int len = 1 << (weight - 1);
            if (at + len > 1 << log) FAIL;
            memset(h->sym + at, s, (size_t)len);
            memset(h->bits + at, log + 1 - weight, (size_t)len);
            at += len;
        }
    if (at != 1 << log) FAIL;
    h->log = log; h->valid = 1;
    return 0;
}

static long huf_read(Huf *h, Fse *t, const uint8_t *p, size_t n) {
    if (!n) FAIL;
    uint8_t w[257]; int count = 0; int hb = p[0];
    if (hb >= 128) {
        count = hb - 127;
        size_t bytes = (size_t)(count + 1) / 2;
        if (1 + bytes > n) FAIL;
        for (int i = 0; i < count; i++) w[i] = i & 1 ? p[1 + i / 2] & 15 : p[1 + i / 2] >> 4;
        return huf_build(h, w, count) ? -1 : (long)(1 + bytes);
    }
    if ((size_t)hb + 1 > n) FAIL;
    long used = fse_read(t, p + 1, (size_t)hb, 6, 255);
    Back b;
    if (used < 0 || back_init(&b, p + 1 + used, (size_t)(hb - used))) FAIL;
    uint32_t s[2];
    s[0] = (uint32_t)back_read(&b, t->log); s[1] = (uint32_t)back_read(&b, t->log);
    if (b.bit < 0) FAIL;
    for (int k = 0;; k ^= 1) {
        FseCell c = t->cell[s[k]];
        if (count > 253) FAIL;
        w[count++] = c.sym;
        s[k] = c.base + (uint32_t)back_read(&b, c.bits);
        if (b.bit < 0) { w[count++] = t->cell[s[k ^ 1]].sym; break; } // the other state still holds one weight
    }
    return huf_build(h, w, count) ? -1 : 1 + hb;
}

static int huf_stream(const Huf *h, const uint8_t *p, size_t n, uint8_t *out, size_t len) {
    Back b;
    if (back_init(&b, p, n)) FAIL;
    for (size_t i = 0; i < len; i++) {
        uint32_t v = (uint32_t)back_peek(&b, h->log);
        out[i] = h->sym[v];
        b.bit -= h->bits[v];
    }
    return b.bit == 0 ? 0 : -1;
}

// ---- sequences
static const int16_t kLLFreq[36] = {4,3,2,2,2,2,2,2,2,2,2,2,2,1,1,1,2,2,2,2,2,2,2,2,2,3,2,1,1,1,1,1,-1,-1,-1,-1};
static const int16_t kMLFreq[53] = {1,4,3,2,2,2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,-1,-1,-1,-1,-1,-1,-1};
static const int16_t kOFFreq[29] = {1,1,1,1,1,1,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,-1,-1,-1,-1,-1};
static const uint32_t kLLBase[36] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,18,20,22,24,28,32,40,48,64,128,256,512,1024,2048,4096,8192,16384,32768,65536};
static const uint8_t kLLBits[36] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,2,2,3,3,4,6,7,8,9,10,11,12,13,14,15,16};
static const uint32_t kMLBase[53] = {3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,37,39,41,43,47,51,59,67,83,99,131,259,515,1027,2051,4099,8195,16387,32771,65539};
static const uint8_t kMLBits[53] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,2,2,3,3,4,4,5,7,8,9,10,11,12,13,14,15,16};

typedef struct {
    Huf huf; Fse ll, of, ml, weights;
    uint32_t rep[3];
    uint8_t literals[kBlockMax];
} State;

static long table_for(Fse *t, int mode, const uint8_t *p, size_t n, const int16_t *freq, int symbols, int log, int max_log, int max_symbol) {
    switch (mode) {
    case 0: return fse_build(t, freq, symbols, log);
    case 1:
        if (!n || p[0] > max_symbol) FAIL;
        t->cell[0] = (FseCell){p[0], 0, 0}; t->log = 0; t->valid = 1;
        return 1;
    case 2: return fse_read(t, p, n, max_log, max_symbol);
    default: return t->valid ? 0 : -1;
    }
}

static long block(State *st, const uint8_t *p, size_t n, uint8_t *dst, size_t at, size_t cap) {
    if (!n) FAIL;
    // Literals
    int type = p[0] & 3, format = (p[0] >> 2) & 3;
    size_t lit, used;
    if (type < 2) {
        if (!(format & 1)) { lit = p[0] >> 3; used = 1; }
        else if (format == 1) { if (n < 2) FAIL; lit = (size_t)(p[0] >> 4) | (size_t)p[1] << 4; used = 2; }
        else { if (n < 3) FAIL; lit = (size_t)(p[0] >> 4) | (size_t)p[1] << 4 | (size_t)p[2] << 12; used = 3; }
        if (lit > kBlockMax) FAIL;
        size_t take = type == 0 ? lit : 1;
        if (used + take > n) FAIL;
        if (type == 0) memcpy(st->literals, p + used, lit); else memset(st->literals, p[used], lit);
        used += take;
    } else {
        size_t head = format < 2 ? 3 : (size_t)format + 2;
        int width = format < 2 ? 10 : format == 2 ? 14 : 18;
        if (n < head) FAIL;
        uint64_t v = 0;
        for (size_t i = 0; i < head; i++) v |= (uint64_t)p[i] << (8 * i);
        lit = (v >> 4) & ((1u << width) - 1);
        size_t packed = (v >> (4 + width)) & ((1u << width) - 1);
        if (lit > kBlockMax || head + packed > n) FAIL;
        const uint8_t *q = p + head; size_t left = packed;
        if (type == 2) {
            long k = huf_read(&st->huf, &st->weights, q, left);
            if (k < 0) FAIL;
            q += k; left -= (size_t)k;
        } else if (!st->huf.valid) FAIL;
        if (format == 0) { if (huf_stream(&st->huf, q, left, st->literals, lit)) FAIL; }
        else {
            if (left < 6) FAIL;
            size_t size[4]; size_t sum = 0;
            for (int i = 0; i < 3; i++) { size[i] = (size_t)q[2 * i] | (size_t)q[2 * i + 1] << 8; sum += size[i]; }
            q += 6; left -= 6;
            size_t each = (lit + 3) / 4;
            if (sum > left || each * 3 > lit) FAIL;
            size[3] = left - sum;
            for (int i = 0; i < 4; i++) {
                if (huf_stream(&st->huf, q, size[i], st->literals + each * (size_t)i, i < 3 ? each : lit - each * 3)) FAIL;
                q += size[i];
            }
        }
        used = head + packed;
    }
    // Sequences
    p += used; n -= used;
    if (!n) FAIL;
    size_t count = p[0], start = at, lit_at = 0;
    if (count < 128) used = 1;
    else if (count < 255) { if (n < 2) FAIL; count = ((count - 128) << 8) + p[1]; used = 2; }
    else { if (n < 3) FAIL; count = (size_t)p[1] + ((size_t)p[2] << 8) + 0x7F00; used = 3; }
    if (count) {
        if (used >= n) FAIL;
        int modes = p[used++];
        if (modes & 3) FAIL;
        long k;
        if ((k = table_for(&st->ll, modes >> 6, p + used, n - used, kLLFreq, 36, 6, 9, 35)) < 0) FAIL; used += (size_t)k;
        if ((k = table_for(&st->of, (modes >> 4) & 3, p + used, n - used, kOFFreq, 29, 5, 8, 31)) < 0) FAIL; used += (size_t)k;
        if ((k = table_for(&st->ml, (modes >> 2) & 3, p + used, n - used, kMLFreq, 53, 6, 9, 52)) < 0) FAIL; used += (size_t)k;
        Back b;
        if (used > n || back_init(&b, p + used, n - used)) FAIL;
        uint32_t ll = (uint32_t)back_read(&b, st->ll.log), of = (uint32_t)back_read(&b, st->of.log), ml = (uint32_t)back_read(&b, st->ml.log);
        for (size_t i = 0; i < count; i++) {
            FseCell cl = st->ll.cell[ll], co = st->of.cell[of], cm = st->ml.cell[ml];
            uint64_t value = (1ull << co.sym) + back_read(&b, co.sym);
            size_t match = kMLBase[cm.sym] + (size_t)back_read(&b, kMLBits[cm.sym]);
            size_t run = kLLBase[cl.sym] + (size_t)back_read(&b, kLLBits[cl.sym]);
            uint64_t offset;
            if (value > 3) {
                offset = value - 3;
                st->rep[2] = st->rep[1]; st->rep[1] = st->rep[0]; st->rep[0] = (uint32_t)offset;
            } else {
                int which = (int)value - 1 + (run == 0);
                offset = which == 3 ? (uint64_t)st->rep[0] - 1 : st->rep[which];
                if (which) { if (which != 1) st->rep[2] = st->rep[1]; st->rep[1] = st->rep[0]; st->rep[0] = (uint32_t)offset; }
            }
            if (i + 1 < count) {
                ll = cl.base + (uint32_t)back_read(&b, cl.bits);
                ml = cm.base + (uint32_t)back_read(&b, cm.bits);
                of = co.base + (uint32_t)back_read(&b, co.bits);
            }
            if (b.bit < 0 || run > lit - lit_at || run + match > cap - at) FAIL;
            memcpy(dst + at, st->literals + lit_at, run);
            at += run; lit_at += run;
            if (!offset || offset > at) FAIL;
            if (offset >= match) memcpy(dst + at, dst + at - offset, match);
            else for (size_t j = 0; j < match; j++) dst[at + j] = dst[at + j - offset];
            at += match;
        }
        if (b.bit != 0) FAIL;
    }
    size_t rest = lit - lit_at;
    if (rest > cap - at) FAIL;
    memcpy(dst + at, st->literals + lit_at, rest);
    return (long)(at + rest - start);
}

static long frame(State *st, const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
    static const uint8_t magic[4] = {0x28, 0xB5, 0x2F, 0xFD};
    if (n < 6 || memcmp(src, magic, 4)) FAIL;
    int d = src[4], single = (d >> 5) & 1;
    static const uint8_t dict[4] = {0, 1, 2, 4};
    size_t fcs = (d >> 6) ? (size_t)1 << (d >> 6) : (size_t)single;
    size_t at = 5 + (size_t)!single + dict[d & 3] + fcs, out = 0;
    if (d & 8) FAIL;
    st->rep[0] = 1; st->rep[1] = 4; st->rep[2] = 8;
    for (int last = 0; !last;) {
        if (at + 3 > n) FAIL;
        uint32_t h = (uint32_t)src[at] | (uint32_t)src[at + 1] << 8 | (uint32_t)src[at + 2] << 16;
        at += 3; last = h & 1;
        size_t size = h >> 3;
        int type = (h >> 1) & 3;
        size_t packed = type == 1 ? 1 : size;
        if (type == 3 || packed > n - at) FAIL;
        if (type == 2) {
            long k = block(st, src + at, size, dst, out, cap);
            if (k < 0) FAIL;
            out += (size_t)k;
        } else {
            if (size > cap - out) FAIL;
            if (type == 0) memcpy(dst + out, src + at, size); else memset(dst + out, src[at], size);
            out += size;
        }
        at += packed;
    }
    return (long)out;
}

long forest_zstd_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
    State *st = calloc(1, sizeof *st);
    if (!st) FAIL;
    long r = frame(st, src, n, dst, cap);
    free(st);
    return r;
}
