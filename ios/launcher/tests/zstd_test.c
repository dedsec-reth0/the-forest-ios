// zstd_test packed plain: decodes the first file and compares it with the second; then damaged copies must not crash.
#include "../Launcher/Codec/codec.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t *load(const char *f, size_t *n) {
    FILE *h = fopen(f, "rb"); fseek(h, 0, SEEK_END); *n = (size_t)ftell(h); rewind(h);
    uint8_t *p = malloc(*n + 1); if (fread(p, 1, *n, h) != *n) abort(); fclose(h); return p;
}
int main(int c, char **v) {
    size_t n, m; uint8_t *p = load(v[1], &n), *q = load(v[2], &m), *out = malloc(m + 1);
    long r = forest_zstd_decode(p, n, out, m);
    if (r != (long)m || memcmp(out, q, m)) { printf("FAIL %s: %ld of %zu\n", v[1], r, m); return 1; }
    srand(1);
    for (int i = 0; i < 300 && n; i++) {
        uint8_t *bad = malloc(n); memcpy(bad, p, n);
        for (int k = 0; k < 3; k++) bad[rand() % n] ^= (uint8_t)(1 << rand() % 8);
        size_t cut = i % 3 ? n : (size_t)rand() % n;
        uint8_t *exact = malloc(cut + 1); memcpy(exact, bad, cut);
        forest_zstd_decode(exact, cut, out, m);
        free(exact); free(bad);
    }
    return 0;
}
