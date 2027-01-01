// Decompressors for Steam depot chunks that iOS has no public Swift API for.
#pragma once
#include <stddef.h>
#include <stdint.h>

/// One Zstandard frame (RFC 8878, no dictionary). Returns the number of bytes written, or -1.
long forest_zstd_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);
/// A raw LZMA1 stream with its 5 property bytes. Fills exactly `size` bytes; returns `size`, or -1.
long forest_lzma_decode(const uint8_t props[5], const uint8_t *src, size_t n, uint8_t *dst, size_t size);
/// Steam's chunk checksum: Adler-32 that starts from 0 instead of 1.
uint32_t forest_adler32(const uint8_t *p, size_t n);
