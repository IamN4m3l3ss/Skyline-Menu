#pragma once
// BLAKE3, plain hash (from the specification, https://github.com/BLAKE3-team/BLAKE3-specs). the host names a title
// shader by the first 16 hex digits of its container's BLAKE3.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace blake3 {

inline constexpr uint32_t kIv[8] = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
                                    0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};

inline void Compress(const uint32_t cv[8], const uint8_t* block, uint32_t len, uint64_t counter, uint32_t flags,
                     uint32_t out[8]) {
    static constexpr uint8_t s[7][16] = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8},
        {3, 4, 10, 12, 13, 2, 7, 14, 6, 5, 9, 0, 11, 15, 8, 1}, {10, 7, 12, 9, 14, 3, 13, 15, 4, 0, 11, 2, 5, 8, 1, 6},
        {12, 13, 9, 11, 15, 10, 14, 8, 7, 2, 5, 3, 0, 1, 6, 4}, {9, 14, 11, 5, 8, 12, 15, 1, 13, 3, 0, 10, 2, 6, 4, 7},
        {11, 15, 5, 0, 1, 9, 8, 6, 14, 10, 2, 12, 3, 4, 7, 13}};
    uint32_t m[16], v[16];
    uint8_t pad[64];
    if (len < 64) {
        memset(pad, 0, 64), memcpy(pad, block, len);
        block = pad;
    }
    memcpy(m, block, 64);
    for (int i = 0; i < 8; ++i)
        v[i] = cv[i];
    v[8] = kIv[0], v[9] = kIv[1], v[10] = kIv[2], v[11] = kIv[3];
    v[12] = uint32_t(counter), v[13] = uint32_t(counter >> 32), v[14] = len, v[15] = flags;
    auto rot = [](uint32_t x, int n) { return x >> n | x << (32 - n); };
    auto g = [&](int a, int b, int c, int d, uint32_t x, uint32_t y) {
        v[a] += v[b] + x, v[d] = rot(v[d] ^ v[a], 16), v[c] += v[d], v[b] = rot(v[b] ^ v[c], 12);
        v[a] += v[b] + y, v[d] = rot(v[d] ^ v[a], 8), v[c] += v[d], v[b] = rot(v[b] ^ v[c], 7);
    };
    for (const auto& r : s) {
        g(0, 4, 8, 12, m[r[0]], m[r[1]]), g(1, 5, 9, 13, m[r[2]], m[r[3]]);
        g(2, 6, 10, 14, m[r[4]], m[r[5]]), g(3, 7, 11, 15, m[r[6]], m[r[7]]);
        g(0, 5, 10, 15, m[r[8]], m[r[9]]), g(1, 6, 11, 12, m[r[10]], m[r[11]]);
        g(2, 7, 8, 13, m[r[12]], m[r[13]]), g(3, 4, 9, 14, m[r[14]], m[r[15]]);
    }
    for (int i = 0; i < 8; ++i)
        out[i] = v[i] ^ v[i + 8];
}

inline void Node(const uint8_t* d, size_t len, uint64_t chunk, bool root, uint32_t out[8]) {
    if (len <= 1024) {
        uint32_t cv[8];
        memcpy(cv, kIv, 32);
        for (size_t at = 0;; at += 64) {
            bool last = len - at <= 64;
            uint32_t n = uint32_t(last ? len - at : 64);
            Compress(cv, d + at, n, chunk, (at ? 0 : 1) | (last ? 2u | (root ? 8u : 0u) : 0u), cv);
            if (last)
                break;
        }
        memcpy(out, cv, 32);
        return;
    }
    size_t left = 1024;
    while (left * 2 < len)
        left *= 2;
    uint32_t pair[16];
    Node(d, left, chunk, false, pair);
    Node(d + left, len - left, chunk + left / 1024, false, pair + 8);
    Compress(kIv, reinterpret_cast<const uint8_t*>(pair), 64, 0, 4u | (root ? 8u : 0u), out);
}

inline void Hash(const void* data, size_t len, uint8_t out[32]) {
    uint32_t w[8];
    Node(static_cast<const uint8_t*>(data), len, 0, true, w);
    memcpy(out, w, 32);
}

}  // namespace blake3
