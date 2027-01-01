/*
* ========================================================================== *
*                                                                            *
*    This file is part of the Openterface Mini KVM App QT version            *
*                                                                            *
*    Copyright (C) 2024   <info@openterface.com>                             *
*                                                                            *
*    This program is free software: you can redistribute it and/or modify    *
*    it under the terms of the GNU General Public License as published by    *
*    the Free Software Foundation version 3.                                 *
*                                                                            *
*    This program is distributed in the hope that it will be useful, but     *
*    WITHOUT ANY WARRANTY; without even the implied warranty of              *
*    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU        *
*    General Public License for more details.                                *
*                                                                            *
*    You should have received a copy of the GNU General Public License       *
*    along with this program. If not, see <http://www.gnu.org/licenses/>.    *
*                                                                            *
* ========================================================================== *
*/

#include "rdCrypto.h"

#include <cstring>
#include <random>
#ifdef QT_CORE_LIB
#include <QRandomGenerator>
#endif

namespace rd {
namespace crypto {

// ===========================================================================
// Random helpers
// ===========================================================================

QByteArray randomBytes(int n)
{
    QByteArray out(n, '\0');
    if (n <= 0) return out;
#ifdef QT_CORE_LIB
    quint32* p = reinterpret_cast<quint32*>(out.data());
    int words = n / 4;
    for (int i = 0; i < words; ++i) p[i] = QRandomGenerator::system()->generate();
    if (n % 4) {
        quint32 v = QRandomGenerator::system()->generate();
        for (int i = words * 4; i < n; ++i) {
            out[i] = (char)(v & 0xFF);
            v >>= 8;
        }
    }
#else
    std::random_device rd;
    for (int i = 0; i < n; ++i) out[i] = (char)(rd() & 0xFF);
#endif
    return out;
}

bool constantTimeEquals(const QByteArray& a, const QByteArray& b)
{
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

QByteArray concat(const QByteArray& a, const QByteArray& b)
{
    QByteArray out;
    out.reserve(a.size() + b.size());
    out.append(a);
    out.append(b);
    return out;
}

// ===========================================================================
// SHA-256
// ===========================================================================

inline uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
inline uint64_t rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

inline uint32_t load32BE(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

inline void store32BE(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

inline uint64_t load64BE(const uint8_t* p)
{
    return ((uint64_t)load32BE(p) << 32) | (uint64_t)load32BE(p + 4);
}

inline void store64BE(uint8_t* p, uint64_t v)
{
    store32BE(p, (uint32_t)(v >> 32));
    store32BE(p + 4, (uint32_t)v);
}

const uint32_t kK256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

void sha256Block(uint32_t h[8], const uint8_t* p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = load32BE(p + i * 4);
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = hh + S1 + ch + kK256[i] + w[i];
        const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

QByteArray sha256Impl(const uint8_t* data, size_t len)
{
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    size_t pos = 0;
    while (pos + 64 <= len) {
        sha256Block(h, data + pos);
        pos += 64;
    }
    uint8_t tail[128];
    const size_t rem = len - pos;
    std::memset(tail, 0, sizeof(tail));
    if (rem) std::memcpy(tail, data + pos, rem);
    tail[rem] = 0x80;
    const size_t total = (rem + 1 + 8 <= 64) ? 64 : 128;
    const uint64_t bits = (uint64_t)len * 8ULL;
    store64BE(tail + total - 8, bits);
    sha256Block(h, tail);
    if (total == 128) sha256Block(h, tail + 64);
    QByteArray out(32, '\0');
    uint8_t* o = reinterpret_cast<uint8_t*>(out.data());
    for (int i = 0; i < 8; ++i) store32BE(o + i * 4, h[i]);
    return out;
}

// ===========================================================================
// SHA-512
// ===========================================================================

const uint64_t kK512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

void sha512Block(uint64_t h[8], const uint8_t* p)
{
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = load64BE(p + i * 8);
    for (int i = 16; i < 80; ++i) {
        const uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        const uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint64_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 80; ++i) {
        const uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const uint64_t ch = (e & f) ^ (~e & g);
        const uint64_t t1 = hh + S1 + ch + kK512[i] + w[i];
        const uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint64_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

QByteArray sha512Impl(const uint8_t* data, size_t len)
{
    uint64_t h[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
    };
    size_t pos = 0;
    while (pos + 128 <= len) {
        sha512Block(h, data + pos);
        pos += 128;
    }
    uint8_t tail[256];
    const size_t rem = len - pos;
    std::memset(tail, 0, sizeof(tail));
    if (rem) std::memcpy(tail, data + pos, rem);
    tail[rem] = 0x80;
    const size_t total = (rem + 1 + 16 <= 128) ? 128 : 256;
    const uint64_t bits = (uint64_t)len * 8ULL;
    store64BE(tail + total - 16, 0);
    store64BE(tail + total - 8, bits);
    sha512Block(h, tail);
    if (total == 256) sha512Block(h, tail + 128);
    QByteArray out(64, '\0');
    uint8_t* o = reinterpret_cast<uint8_t*>(out.data());
    for (int i = 0; i < 8; ++i) store64BE(o + i * 8, h[i]);
    return out;
}

// ===========================================================================
// Salsa20 / HSalsa20 / XSalsa20-Poly1305
// ===========================================================================

inline uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

inline uint32_t load32LE(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

inline void store32LE(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

inline void salsaRounds(uint32_t x[16])
{
    for (int i = 0; i < 10; ++i) {
        x[4] ^= rotl32(x[0] + x[12], 7);
        x[8] ^= rotl32(x[4] + x[0], 9);
        x[12] ^= rotl32(x[8] + x[4], 13);
        x[0] ^= rotl32(x[12] + x[8], 18);

        x[9] ^= rotl32(x[5] + x[1], 7);
        x[13] ^= rotl32(x[9] + x[5], 9);
        x[1] ^= rotl32(x[13] + x[9], 13);
        x[5] ^= rotl32(x[1] + x[13], 18);

        x[14] ^= rotl32(x[10] + x[6], 7);
        x[2] ^= rotl32(x[14] + x[10], 9);
        x[6] ^= rotl32(x[2] + x[14], 13);
        x[10] ^= rotl32(x[6] + x[2], 18);

        x[3] ^= rotl32(x[15] + x[11], 7);
        x[7] ^= rotl32(x[3] + x[15], 9);
        x[11] ^= rotl32(x[7] + x[3], 13);
        x[15] ^= rotl32(x[11] + x[7], 18);

        x[1] ^= rotl32(x[0] + x[3], 7);
        x[2] ^= rotl32(x[1] + x[0], 9);
        x[3] ^= rotl32(x[2] + x[1], 13);
        x[0] ^= rotl32(x[3] + x[2], 18);

        x[6] ^= rotl32(x[5] + x[4], 7);
        x[7] ^= rotl32(x[6] + x[5], 9);
        x[4] ^= rotl32(x[7] + x[6], 13);
        x[5] ^= rotl32(x[4] + x[7], 18);

        x[11] ^= rotl32(x[10] + x[9], 7);
        x[8] ^= rotl32(x[11] + x[10], 9);
        x[9] ^= rotl32(x[8] + x[11], 13);
        x[10] ^= rotl32(x[9] + x[8], 18);

        x[12] ^= rotl32(x[15] + x[14], 7);
        x[13] ^= rotl32(x[12] + x[15], 9);
        x[14] ^= rotl32(x[13] + x[12], 13);
        x[15] ^= rotl32(x[14] + x[13], 18);
    }
}

const uint32_t kSigma0 = 0x61707865u; // "expa"
const uint32_t kSigma1 = 0x3320646eu; // "nd 3"
const uint32_t kSigma2 = 0x79622d32u; // "2-by"
const uint32_t kSigma3 = 0x6b206574u; // "te k"

void salsaInit(uint32_t st[16], const uint8_t* key, const uint8_t* in8)
{
    st[0] = kSigma0; st[5] = kSigma1; st[10] = kSigma2; st[15] = kSigma3;
    for (int i = 0; i < 4; ++i) st[1 + i] = load32LE(key + i * 4);
    for (int i = 0; i < 4; ++i) st[11 + i] = load32LE(key + 16 + i * 4);
    st[6] = load32LE(in8);
    st[7] = load32LE(in8 + 4);
}

QByteArray hsalsa20(const QByteArray& key32, const QByteArray& in16)
{
    uint32_t st[16];
    salsaInit(st, reinterpret_cast<const uint8_t*>(key32.constData()),
              reinterpret_cast<const uint8_t*>(key32.constData()) + 16);
    // st[6..9] = in16 LE words
    const uint8_t* in = reinterpret_cast<const uint8_t*>(in16.constData());
    for (int i = 0; i < 4; ++i) st[6 + i] = load32LE(in + i * 4);
    uint32_t x[16];
    std::memcpy(x, st, sizeof(x));
    salsaRounds(x);
    QByteArray out(32, '\0');
    uint8_t* o = reinterpret_cast<uint8_t*>(out.data());
    store32LE(o + 0, x[0]);
    store32LE(o + 4, x[5]);
    store32LE(o + 8, x[10]);
    store32LE(o + 12, x[15]);
    store32LE(o + 16, x[6]);
    store32LE(o + 20, x[7]);
    store32LE(o + 24, x[8]);
    store32LE(o + 28, x[9]);
    return out;
}

void salsa20Block(const uint8_t* key, const uint8_t* nonce8, uint64_t counter, uint8_t out[64])
{
    uint32_t st[16];
    salsaInit(st, key, nonce8);
    st[8] = (uint32_t)counter;
    st[9] = (uint32_t)(counter >> 32);
    uint32_t x[16];
    std::memcpy(x, st, sizeof(x));
    salsaRounds(x);
    for (int i = 0; i < 16; ++i) store32LE(out + i * 4, x[i] + st[i]);
}

void xorSalsa20Stream(const uint8_t* subkey, const uint8_t* nonce8,
                      const uint8_t* in, uint8_t* out, size_t len)
{
    uint64_t blockIdx = 1;
    size_t pos = 0;
    uint8_t block[64];
    while (pos < len) {
        salsa20Block(subkey, nonce8, blockIdx++, block);
        const size_t n = (len - pos < 64) ? (len - pos) : 64;
        for (size_t i = 0; i < n; ++i) out[pos + i] = (uint8_t)(in[pos + i] ^ block[i]);
        pos += n;
    }
}

void poly1305Auth(uint8_t out[16], const uint8_t* m, size_t inlen, const uint8_t* key)
{
    const uint32_t hibit = 1u << 24;
    uint32_t r0 = load32LE(key + 0) & 0x3ffffffu;
    uint32_t r1 = (load32LE(key + 3) >> 2) & 0x3ffff03u;
    uint32_t r2 = (load32LE(key + 6) >> 4) & 0x3ffc0ffu;
    uint32_t r3 = (load32LE(key + 9) >> 6) & 0x3f03fffu;
    uint32_t r4 = (load32LE(key + 12) >> 8) & 0x00fffffu;
    const uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;

    uint32_t h0 = 0, h1 = 0, h2 = 0, h3 = 0, h4 = 0;
    uint64_t d0, d1, d2, d3, d4;
    uint32_t c;

    while (inlen >= 16) {
        h0 += load32LE(m + 0) & 0x3ffffffu;
        h1 += (load32LE(m + 3) >> 2) & 0x3ffffffu;
        h2 += (load32LE(m + 6) >> 4) & 0x3ffffffu;
        h3 += (load32LE(m + 9) >> 6) & 0x3ffffffu;
        h4 += (load32LE(m + 12) >> 8) | hibit;

        d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu; d1 += c;
        c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu; d2 += c;
        c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu; d3 += c;
        c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu; d4 += c;
        c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu; h0 += c * 5;
        c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

        m += 16;
        inlen -= 16;
    }

    if (inlen > 0) {
        uint8_t buf[16];
        std::memset(buf, 0, sizeof(buf));
        std::memcpy(buf, m, inlen);
        buf[inlen] = 1;
        h0 += load32LE(buf + 0) & 0x3ffffffu;
        h1 += (load32LE(buf + 3) >> 2) & 0x3ffffffu;
        h2 += (load32LE(buf + 6) >> 4) & 0x3ffffffu;
        h3 += (load32LE(buf + 9) >> 6) & 0x3ffffffu;
        h4 += (load32LE(buf + 12) >> 8);

        d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu; d1 += c;
        c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu; d2 += c;
        c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu; d3 += c;
        c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu; d4 += c;
        c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu; h0 += c * 5;
        c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;
    }

    // fully carry h
    c = h1 >> 26; h1 &= 0x3ffffffu; h2 += c;
    c = h2 >> 26; h2 &= 0x3ffffffu; h3 += c;
    c = h3 >> 26; h3 &= 0x3ffffffu; h4 += c;
    c = h4 >> 26; h4 &= 0x3ffffffu; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

    // compute h + -p
    uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffffu;
    uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffffu;
    uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffffu;
    uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffffu;
    uint32_t g4 = h4 + c - (1u << 26);

    // select h if h < p, or h + -p if h >= p
    uint32_t mask = (g4 >> 31) - 1; // 0xffffffff when g4 >= 0, 0 when negative
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;

    // h = (h + pad) mod 2^128
    h0 = (h0 | (h1 << 26)) & 0xffffffffu;
    h1 = ((h1 >> 6) | (h2 << 20)) & 0xffffffffu;
    h2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffu;
    h3 = ((h3 >> 18) | (h4 << 8)) & 0xffffffffu;

    uint64_t f;
    f = (uint64_t)h0 + load32LE(key + 16); h0 = (uint32_t)f;
    f = (uint64_t)h1 + load32LE(key + 20) + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + load32LE(key + 24) + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + load32LE(key + 28) + (f >> 32); h3 = (uint32_t)f;

    store32LE(out + 0, h0);
    store32LE(out + 4, h1);
    store32LE(out + 8, h2);
    store32LE(out + 12, h3);
}

QByteArray poly1305(const QByteArray& key32, const QByteArray& data)
{
    QByteArray tag(16, '\0');
    if (key32.size() != 32) return QByteArray();
    poly1305Auth(reinterpret_cast<uint8_t*>(tag.data()),
                 reinterpret_cast<const uint8_t*>(data.constData()),
                 (size_t)data.size(),
                 reinterpret_cast<const uint8_t*>(key32.constData()));
    return tag;
}

QByteArray secretboxSeal(const QByteArray& key32, const QByteArray& nonce24, const QByteArray& plaintext)
{
    if (key32.size() != 32 || nonce24.size() != 24) return QByteArray();
    const QByteArray subkey = hsalsa20(key32, nonce24.left(16));
    const uint8_t* n8 = reinterpret_cast<const uint8_t*>(nonce24.constData()) + 16;
    uint8_t block0[64];
    salsa20Block(reinterpret_cast<const uint8_t*>(subkey.constData()), n8, 0, block0);

    const int len = plaintext.size();
    QByteArray out(16 + len, '\0');
    uint8_t* o = reinterpret_cast<uint8_t*>(out.data());
    const uint8_t* pt = reinterpret_cast<const uint8_t*>(plaintext.constData());

    const int first = (len < 32) ? len : 32;
    for (int i = 0; i < first; ++i) o[16 + i] = (uint8_t)(pt[i] ^ block0[32 + i]);
    if (len > 32) {
        xorSalsa20Stream(reinterpret_cast<const uint8_t*>(subkey.constData()), n8,
                         pt + 32, o + 16 + 32, (size_t)(len - 32));
    }
    uint8_t tag[16];
    poly1305Auth(tag, o + 16, (size_t)len, block0);
    std::memcpy(o, tag, 16);
    return out;
}

QByteArray secretboxOpen(const QByteArray& key32, const QByteArray& nonce24, const QByteArray& sealed, bool* ok)
{
    if (ok) *ok = false;
    if (key32.size() != 32 || nonce24.size() != 24 || sealed.size() < 16) return QByteArray();
    const QByteArray subkey = hsalsa20(key32, nonce24.left(16));
    const uint8_t* n8 = reinterpret_cast<const uint8_t*>(nonce24.constData()) + 16;
    uint8_t block0[64];
    salsa20Block(reinterpret_cast<const uint8_t*>(subkey.constData()), n8, 0, block0);

    const uint8_t* s = reinterpret_cast<const uint8_t*>(sealed.constData());
    const int ctLen = sealed.size() - 16;
    uint8_t tag[16];
    poly1305Auth(tag, s + 16, (size_t)ctLen, block0);
    if (std::memcmp(tag, s, 16) != 0) return QByteArray();

    QByteArray out(ctLen, '\0');
    uint8_t* o = reinterpret_cast<uint8_t*>(out.data());
    const int first = (ctLen < 32) ? ctLen : 32;
    for (int i = 0; i < first; ++i) o[i] = (uint8_t)(s[16 + i] ^ block0[32 + i]);
    if (ctLen > 32) {
        xorSalsa20Stream(reinterpret_cast<const uint8_t*>(subkey.constData()), n8,
                         s + 16 + 32, o + 32, (size_t)(ctLen - 32));
    }
    if (ok) *ok = true;
    return out;
}

// ===========================================================================
// Field arithmetic modulo p = 2^255 - 19 (8 x 32-bit limbs, fully reduced)
// ===========================================================================

struct Fe {
    uint32_t v[8];
};

const uint32_t kP[8] = {
    0xFFFFFFEDu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFu
};

inline Fe feZero() { Fe r = {{0, 0, 0, 0, 0, 0, 0, 0}}; return r; }
inline Fe feOne() { Fe r = {{1, 0, 0, 0, 0, 0, 0, 0}}; return r; }
inline Fe feU32(uint32_t x) { Fe r = {{x, 0, 0, 0, 0, 0, 0, 0}}; return r; }

inline bool feGteP(const Fe& r)
{
    for (int i = 7; i >= 0; --i) {
        if (r.v[i] != kP[i]) return r.v[i] > kP[i];
    }
    return true;
}

inline Fe feSubRaw(const Fe& a, const Fe& b)
{
    Fe r;
    uint64_t borrow = 0;
    for (int i = 0; i < 8; ++i) {
        const uint64_t bi = (uint64_t)b.v[i] + borrow;
        if ((uint64_t)a.v[i] >= bi) {
            r.v[i] = (uint32_t)((uint64_t)a.v[i] - bi);
            borrow = 0;
        } else {
            r.v[i] = (uint32_t)(((uint64_t)1 << 32) + a.v[i] - bi);
            borrow = 1;
        }
    }
    return r;
}

const Fe kPFe = {{0xFFFFFFEDu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                  0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFu}};

inline Fe feReduceOnce(Fe r)
{
    if (feGteP(r)) r = feSubRaw(r, kPFe);
    return r;
}

Fe feFromBytes(const uint8_t* b)
{
    Fe r;
    for (int i = 0; i < 8; ++i) r.v[i] = load32LE(b + i * 4);
    return feReduceOnce(r);
}

void feToBytes(const Fe& a, uint8_t* out)
{
    for (int i = 0; i < 8; ++i) store32LE(out + i * 4, a.v[i]);
}

Fe feAdd(const Fe& a, const Fe& b)
{
    Fe r;
    uint64_t c = 0;
    for (int i = 0; i < 8; ++i) {
        c += (uint64_t)a.v[i] + b.v[i];
        r.v[i] = (uint32_t)c;
        c >>= 32;
    }
    if (c) {
        uint64_t cc = 38;
        for (int i = 0; i < 8; ++i) {
            cc += (uint64_t)r.v[i];
            r.v[i] = (uint32_t)cc;
            cc >>= 32;
        }
    }
    return feReduceOnce(r);
}

Fe feSub(const Fe& a, const Fe& b)
{
    Fe r;
    uint64_t borrow = 0;
    for (int i = 0; i < 8; ++i) {
        const uint64_t bi = (uint64_t)b.v[i] + borrow;
        if ((uint64_t)a.v[i] >= bi) {
            r.v[i] = (uint32_t)((uint64_t)a.v[i] - bi);
            borrow = 0;
        } else {
            r.v[i] = (uint32_t)(((uint64_t)1 << 32) + a.v[i] - bi);
            borrow = 1;
        }
    }
    if (borrow) {
        uint64_t c = 0;
        for (int i = 0; i < 8; ++i) {
            c += (uint64_t)r.v[i] + kP[i];
            r.v[i] = (uint32_t)c;
            c >>= 32;
        }
    }
    return r;
}

Fe feNeg(const Fe& a)
{
    return feSub(feZero(), a);
}

Fe feMul(const Fe& a, const Fe& b)
{
    uint64_t t[18];
    for (int i = 0; i < 18; ++i) t[i] = 0;
    for (int i = 0; i < 8; ++i) {
        uint64_t c = 0;
        for (int j = 0; j < 8; ++j) {
            const uint64_t uv = t[i + j] + (uint64_t)a.v[i] * b.v[j] + c;
            t[i + j] = uv & 0xFFFFFFFFULL;
            c = uv >> 32;
        }
        int k = i + 8;
        while (c) {
            const uint64_t uv = t[k] + c;
            t[k] = uv & 0xFFFFFFFFULL;
            c = uv >> 32;
            ++k;
        }
    }
    // fold limbs 15..8 with 2^256 = 38 (mod p)
    for (int i = 15; i >= 8; --i) {
        t[i - 8] += 38ULL * t[i];
        t[i] = 0;
    }
    uint64_t c = 0;
    for (int i = 0; i < 8; ++i) {
        const uint64_t uv = t[i] + c;
        t[i] = uv & 0xFFFFFFFFULL;
        c = uv >> 32;
    }
    while (c) {
        uint64_t cc = c * 38ULL;
        for (int i = 0; i < 8 && cc; ++i) {
            const uint64_t uv = t[i] + cc;
            t[i] = uv & 0xFFFFFFFFULL;
            cc = uv >> 32;
        }
        c = cc;
    }
    Fe r;
    for (int i = 0; i < 8; ++i) r.v[i] = (uint32_t)t[i];
    return feReduceOnce(r);
}

Fe feMulSmall(const Fe& a, uint32_t s)
{
    uint64_t t[9];
    uint64_t c = 0;
    for (int i = 0; i < 8; ++i) {
        const uint64_t uv = (uint64_t)a.v[i] * s + c;
        t[i] = uv & 0xFFFFFFFFULL;
        c = uv >> 32;
    }
    t[8] = c;
    uint64_t cc = t[8] * 38ULL;
    for (int i = 0; i < 8 && cc; ++i) {
        const uint64_t uv = t[i] + cc;
        t[i] = uv & 0xFFFFFFFFULL;
        cc = uv >> 32;
    }
    Fe r;
    for (int i = 0; i < 8; ++i) r.v[i] = (uint32_t)t[i];
    return feReduceOnce(r);
}

inline Fe feSq(const Fe& a) { return feMul(a, a); }

inline bool feEqual(const Fe& a, const Fe& b)
{
    for (int i = 0; i < 8; ++i) if (a.v[i] != b.v[i]) return false;
    return true;
}

void feCswap(Fe& a, Fe& b, int swap)
{
    const uint32_t mask = (uint32_t)(-(int32_t)swap);
    for (int i = 0; i < 8; ++i) {
        const uint32_t x = mask & (a.v[i] ^ b.v[i]);
        a.v[i] ^= x;
        b.v[i] ^= x;
    }
}

const uint32_t kExpInv[8] = {0xFFFFFFEBu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                             0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFu}; // p - 2
const uint32_t kExpPow22523[8] = {0xFFFFFFFDu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                  0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x0FFFFFFFu}; // (p - 5) / 8 = 2^252 - 3
const uint32_t kExpSqrtM1[8] = {0xFFFFFFFBu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x1FFFFFFFu}; // (p - 1) / 4 = 2^253 - 5

Fe fePow(const Fe& base, const uint32_t exp[8])
{
    Fe r = feOne();
    for (int bit = 255; bit >= 0; --bit) {
        r = feSq(r);
        if ((exp[bit >> 5] >> (bit & 31)) & 1u) r = feMul(r, base);
    }
    return r;
}

Fe feInv(const Fe& a)
{
    return fePow(a, kExpInv);
}

bool feSqrtUv(const Fe& u, const Fe& v, Fe* out)
{
    const Fe v3 = feMul(feSq(v), v);
    const Fe v7 = feMul(feSq(v3), v);
    const Fe uv7 = feMul(u, v7);
    Fe r = feMul(feMul(u, v3), fePow(uv7, kExpPow22523));
    Fe check = feMul(v, feSq(r));
    if (!feEqual(check, u)) {
        const Fe sqrtm1 = fePow(feU32(2), kExpSqrtM1);
        r = feMul(r, sqrtm1);
        check = feMul(v, feSq(r));
        if (!feEqual(check, u)) return false;
    }
    *out = r;
    return true;
}

// ===========================================================================
// X25519 (RFC 7748)
// ===========================================================================

QByteArray x25519(const QByteArray& scalar32, const QByteArray& u32)
{
    if (scalar32.size() != 32 || u32.size() != 32) return QByteArray();
    uint8_t z[32];
    std::memcpy(z, scalar32.constData(), 32);
    z[0] &= 248;
    z[31] &= 127;
    z[31] |= 64;
    uint8_t uu[32];
    std::memcpy(uu, u32.constData(), 32);
    uu[31] &= 127;

    const Fe x1 = feFromBytes(uu);
    Fe x2 = feOne(), z2 = feZero(), x3 = x1, z3 = feOne();
    int swap = 0;
    for (int t = 254; t >= 0; --t) {
        const int kt = (z[t >> 3] >> (t & 7)) & 1;
        swap ^= kt;
        feCswap(x2, x3, swap);
        feCswap(z2, z3, swap);
        swap = kt;

        const Fe A = feAdd(x2, z2);
        const Fe AA = feSq(A);
        const Fe B = feSub(x2, z2);
        const Fe BB = feSq(B);
        const Fe E = feSub(AA, BB);
        const Fe C = feAdd(x3, z3);
        const Fe D = feSub(x3, z3);
        const Fe DA = feMul(D, A);
        const Fe CB = feMul(C, B);
        x3 = feSq(feAdd(DA, CB));
        z3 = feMul(x1, feSq(feSub(DA, CB)));
        x2 = feMul(AA, BB);
        const Fe a24E = feMulSmall(E, 121665);
        z2 = feMul(E, feAdd(AA, a24E));
    }
    feCswap(x2, x3, swap);
    feCswap(z2, z3, swap);
    const Fe res = feMul(x2, feInv(z2));
    QByteArray out(32, '\0');
    feToBytes(res, reinterpret_cast<uint8_t*>(out.data()));
    return out;
}

QByteArray boxPublicFromSecret(const QByteArray& sk32)
{
    QByteArray base(32, '\0');
    base[0] = 9;
    return x25519(sk32, base);
}

QPair<QByteArray, QByteArray> boxKeypair()
{
    const QByteArray sk = randomBytes(32);
    return qMakePair(boxPublicFromSecret(sk), sk);
}

QByteArray boxBeforenm(const QByteArray& pk32, const QByteArray& sk32)
{
    const QByteArray shared = x25519(sk32, pk32);
    QByteArray zero16(16, '\0');
    return hsalsa20(shared, zero16);
}

QByteArray boxSeal(const QByteArray& pk32, const QByteArray& nonce24, const QByteArray& plaintext, const QByteArray& sk32)
{
    return secretboxSeal(boxBeforenm(pk32, sk32), nonce24, plaintext);
}

QByteArray boxOpen(const QByteArray& pk32, const QByteArray& nonce24, const QByteArray& ciphertext, const QByteArray& sk32, bool* ok)
{
    return secretboxOpen(boxBeforenm(pk32, sk32), nonce24, ciphertext, ok);
}

// ===========================================================================
// Ed25519 (RFC 8032)
// ===========================================================================

struct U256 {
    uint64_t w[4];
};

const U256 kL = {{0x5812631a5cf5d3edULL, 0x14def9dea2f79cd6ULL, 0x0000000000000000ULL, 0x1000000000000000ULL}};

int u256Cmp(const U256& a, const U256& b)
{
    for (int i = 3; i >= 0; --i) {
        if (a.w[i] != b.w[i]) return a.w[i] > b.w[i] ? 1 : -1;
    }
    return 0;
}

U256 u256Sub(const U256& a, const U256& b)
{
    U256 r;
    uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        const uint64_t ai = a.w[i];
        const uint64_t bi = b.w[i];
        const uint64_t d1 = ai - bi;
        const uint64_t b1 = (ai < bi) ? 1 : 0;
        const uint64_t d2 = d1 - borrow;
        const uint64_t b2 = (d1 < borrow) ? 1 : 0;
        r.w[i] = d2;
        borrow = b1 | b2;
    }
    return r;
}

U256 u256FromLE(const uint8_t* p)
{
    U256 r;
    for (int i = 0; i < 4; ++i) {
        r.w[i] = (uint64_t)p[i * 8] | ((uint64_t)p[i * 8 + 1] << 8) | ((uint64_t)p[i * 8 + 2] << 16) | ((uint64_t)p[i * 8 + 3] << 24)
               | ((uint64_t)p[i * 8 + 4] << 32) | ((uint64_t)p[i * 8 + 5] << 40) | ((uint64_t)p[i * 8 + 6] << 48) | ((uint64_t)p[i * 8 + 7] << 56);
    }
    return r;
}

void u256ToLE(const U256& a, uint8_t* p)
{
    for (int i = 0; i < 4; ++i) {
        for (int b = 0; b < 8; ++b) p[i * 8 + b] = (uint8_t)(a.w[i] >> (8 * b));
    }
}

U256 scalarReduce512(const uint8_t bytes64[64])
{
    U256 r = {{0, 0, 0, 0}};
    for (int bit = 511; bit >= 0; --bit) {
        const uint64_t inBit = (bytes64[bit >> 3] >> (bit & 7)) & 1;
        uint64_t c = inBit;
        for (int i = 0; i < 4; ++i) {
            const uint64_t nc = r.w[i] >> 63;
            r.w[i] = (r.w[i] << 1) | c;
            c = nc;
        }
        if (u256Cmp(r, kL) >= 0) r = u256Sub(r, kL);
    }
    return r;
}

U256 scalarMulModL(const U256& a, const U256& b)
{
    uint32_t al[8], bl[8], t[16];
    for (int i = 0; i < 4; ++i) {
        al[i * 2] = (uint32_t)a.w[i];
        al[i * 2 + 1] = (uint32_t)(a.w[i] >> 32);
        bl[i * 2] = (uint32_t)b.w[i];
        bl[i * 2 + 1] = (uint32_t)(b.w[i] >> 32);
    }
    for (int i = 0; i < 16; ++i) t[i] = 0;
    for (int i = 0; i < 8; ++i) {
        uint64_t carry = 0;
        for (int j = 0; j < 8; ++j) {
            const uint64_t uv = (uint64_t)al[i] * bl[j] + t[i + j] + carry;
            t[i + j] = (uint32_t)uv;
            carry = uv >> 32;
        }
        t[i + 8] = (uint32_t)carry;
    }
    uint8_t bytes64[64];
    for (int i = 0; i < 16; ++i) {
        for (int b = 0; b < 4; ++b) bytes64[i * 4 + b] = (uint8_t)(t[i] >> (8 * b));
    }
    return scalarReduce512(bytes64);
}

U256 scalarAddModL(const U256& a, const U256& b)
{
    U256 r;
    uint64_t carry = 0;
    for (int i = 0; i < 4; ++i) {
        const uint64_t s = a.w[i] + b.w[i];
        const uint64_t c1 = (s < a.w[i]) ? 1 : 0;
        const uint64_t s2 = s + carry;
        const uint64_t c2 = (s2 < s) ? 1 : 0;
        r.w[i] = s2;
        carry = c1 | c2;
    }
    // a, b < L < 2^253 so no 256-bit overflow; sum < 2L
    if (u256Cmp(r, kL) >= 0) r = u256Sub(r, kL);
    return r;
}

U256 clampScalar(const uint8_t h32[32])
{
    uint8_t a[32];
    std::memcpy(a, h32, 32);
    a[0] &= 248;
    a[31] &= 127;
    a[31] |= 64;
    return u256FromLE(a);
}

struct EdPoint {
    Fe X, Y, Z, T;
};

EdPoint edIdentity()
{
    EdPoint p;
    p.X = feZero(); p.Y = feOne(); p.Z = feOne(); p.T = feZero();
    return p;
}

EdPoint edBasePoint()
{
    // y = 4/5, x = sqrt((y^2 - 1) / (d*y^2 + 1)) with sign bit 0.
    const Fe d = feMul(feNeg(feU32(121665)), feInv(feU32(121666)));
    const Fe y = feMul(feU32(4), feInv(feU32(5)));
    const Fe y2 = feSq(y);
    const Fe u = feSub(y2, feOne());
    const Fe v = feAdd(feMul(d, y2), feOne());
    Fe x = feZero();
    feSqrtUv(u, v, &x);
    if (x.v[0] & 1u) x = feNeg(x);
    EdPoint p;
    p.X = x; p.Y = y; p.Z = feOne(); p.T = feMul(x, y);
    return p;
}

const Fe& edD()
{
    static const Fe d = feMul(feNeg(feU32(121665)), feInv(feU32(121666)));
    return d;
}

EdPoint edAdd(const EdPoint& p, const EdPoint& q)
{
    const Fe twoD = feAdd(edD(), edD());
    const Fe A = feMul(feSub(p.Y, p.X), feSub(q.Y, q.X));
    const Fe B = feMul(feAdd(p.Y, p.X), feAdd(q.Y, q.X));
    const Fe C = feMul(feMul(p.T, twoD), q.T);
    const Fe D = feMul(feAdd(p.Z, p.Z), q.Z);
    const Fe E = feSub(B, A);
    const Fe F = feSub(D, C);
    const Fe G = feAdd(D, C);
    const Fe H = feAdd(B, A);
    EdPoint r;
    r.X = feMul(E, F);
    r.Y = feMul(G, H);
    r.T = feMul(E, H);
    r.Z = feMul(F, G);
    return r;
}

EdPoint edScalarMult(const EdPoint& p, const U256& scalar)
{
    EdPoint r = edIdentity();
    for (int bit = 255; bit >= 0; --bit) {
        r = edAdd(r, r);
        if ((scalar.w[bit >> 6] >> (bit & 63)) & 1ULL) r = edAdd(r, p);
    }
    return r;
}

QByteArray edEncode(const EdPoint& p)
{
    const Fe zinv = feInv(p.Z);
    const Fe x = feMul(p.X, zinv);
    const Fe y = feMul(p.Y, zinv);
    QByteArray out(32, '\0');
    uint8_t* o = reinterpret_cast<uint8_t*>(out.data());
    feToBytes(y, o);
    if (x.v[0] & 1u) o[31] |= 0x80;
    return out;
}

QByteArray ed25519PublicKey(const QByteArray& seed32)
{
    if (seed32.size() != 32) return QByteArray();
    const QByteArray h = sha512(seed32);
    const U256 a = clampScalar(reinterpret_cast<const uint8_t*>(h.constData()));
    return edEncode(edScalarMult(edBasePoint(), a));
}

QByteArray ed25519Sign(const QByteArray& seed32, const QByteArray& message)
{
    if (seed32.size() != 32) return QByteArray();
    const QByteArray h = sha512(seed32);
    const uint8_t* hp = reinterpret_cast<const uint8_t*>(h.constData());
    const U256 a = clampScalar(hp);
    const QByteArray prefix = h.mid(32, 32);
    const QByteArray pub = edEncode(edScalarMult(edBasePoint(), a));

    const QByteArray rHash = sha512(concat(prefix, message));
    const U256 r = scalarReduce512(reinterpret_cast<const uint8_t*>(rHash.constData()));
    const QByteArray rEnc = edEncode(edScalarMult(edBasePoint(), r));

    const QByteArray kHash = sha512(concat(concat(rEnc, pub), message));
    const U256 k = scalarReduce512(reinterpret_cast<const uint8_t*>(kHash.constData()));
    const U256 ka = scalarMulModL(k, a);
    const U256 s = scalarAddModL(r, ka);

    QByteArray sig(64, '\0');
    std::memcpy(sig.data(), rEnc.constData(), 32);
    u256ToLE(s, reinterpret_cast<uint8_t*>(sig.data()) + 32);
    return sig;
}

QByteArray sha256(const QByteArray& data)
{
    return sha256Impl(reinterpret_cast<const uint8_t*>(data.constData()), (size_t)data.size());
}

QByteArray sha512(const QByteArray& data)
{
    return sha512Impl(reinterpret_cast<const uint8_t*>(data.constData()), (size_t)data.size());
}

} // namespace crypto
} // namespace rd
