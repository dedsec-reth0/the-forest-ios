// LZMA1 through the system's liblzma. The SDK ships the library without its header, so the few declarations it needs
// (public liblzma API, stable since 5.0) are repeated here.
#include "codec.h"
#include <string.h>

typedef struct {
    const uint8_t *next_in; size_t avail_in; uint64_t total_in;
    uint8_t *next_out; size_t avail_out; uint64_t total_out;
    const void *allocator; void *internal;
    void *reserved_ptr[4];
    uint64_t seek_pos, reserved_int2; size_t reserved_int3, reserved_int4;
    int reserved_enum1, reserved_enum2;
} lzma_stream;
extern int lzma_alone_decoder(lzma_stream *, uint64_t memlimit);
extern int lzma_code(lzma_stream *, int action);
extern void lzma_end(lzma_stream *);

long forest_lzma_decode(const uint8_t props[5], const uint8_t *src, size_t n, uint8_t *dst, size_t size) {
    uint8_t head[13];
    uint64_t size64 = size;
    memcpy(head, props, 5);
    memcpy(head + 5, &size64, 8);
    lzma_stream s;
    memset(&s, 0, sizeof s);
    if (lzma_alone_decoder(&s, 128u << 20)) return -1;
    s.next_out = dst; s.avail_out = size;
    s.next_in = head; s.avail_in = sizeof head;
    int r = lzma_code(&s, 0);
    if (r == 0) { s.next_in = src; s.avail_in = n; r = lzma_code(&s, 0); }
    size_t left = s.avail_out;
    lzma_end(&s);
    return (r == 0 || r == 1) && left == 0 ? (long)size : -1;
}

uint32_t forest_adler32(const uint8_t *p, size_t n) {
    uint32_t a = 0, b = 0;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521; b %= 65521;
    }
    return b << 16 | a;
}
