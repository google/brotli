/* Copyright 2015 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Function for fast encoding of an input fragment, independently from the input
   history. This function uses one-pass processing: when we find a backward
   match, we immediately emit the corresponding command and literal codes to
   the bit stream.

   Adapted from the CompressFragment() function in
   https://github.com/google/snappy/blob/master/snappy.cc */

#include "compress_fragment.h"

#include "common/constants.h"
#include "common/platform.h"
#include "brotli_bit_stream.h"
#include "entropy_encode.h"
#include "fast_log.h"
#include "find_match_length.h"
#include "hash_base.h"
#include "write_bits.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

#define MAX_DISTANCE (long)BROTLI_MAX_BACKWARD_LIMIT(18)

#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)

#define BROTLI_BW_MASK56 BROTLI_MAKE_UINT64_T(0x00FFFFFFu, 0xFFFFFFFFu)
#if BROTLI_GNUC_HAS_BUILTIN(__builtin_prefetch, 3, 1, 0)
#define BROTLI_CF_PREFETCH_W(p) __builtin_prefetch((p), 1, 3)
#define BROTLI_CF_PREFETCH_R(p) __builtin_prefetch((p), 0, 3)
#else
#define BROTLI_CF_PREFETCH_W(p) ((void)0)
#define BROTLI_CF_PREFETCH_R(p) ((void)0)
#endif

static BROTLI_INLINE uint32_t HashBytesAtOffset1(uint64_t v, size_t shift) {
  return (uint32_t)((((v >> 8) << 24) * kHashMul32) >> shift);
}

static BROTLI_INLINE uint32_t HashBytesAtOffset2(uint64_t v, size_t shift) {
  return (uint32_t)((((v >> 16) << 24) * kHashMul32) >> shift);
}

static BROTLI_INLINE uint32_t HashBytesAtOffset3(uint64_t v, size_t shift) {
  return (uint32_t)((((v >> 24) << 24) * kHashMul32) >> shift);
}

static BROTLI_INLINE size_t FindMatchLengthFast(
    const uint8_t* s1, const uint8_t* s2, size_t limit) {
#if defined(BROTLI_TZCNT64)
  const uint8_t* s1_orig = s1;
  if (BROTLI_PREDICT_TRUE(limit >= 8)) {
    uint64_t x = BROTLI_UNALIGNED_LOAD64LE(s2) ^ BROTLI_UNALIGNED_LOAD64LE(s1);
    if (BROTLI_PREDICT_TRUE(x != 0)) {
      return (size_t)BROTLI_TZCNT64(x) >> 3;
    }
    s1 += 8;
    s2 += 8;
    limit -= 8;
    while (limit >= 16) {
      x = BROTLI_UNALIGNED_LOAD64LE(s2) ^ BROTLI_UNALIGNED_LOAD64LE(s1);
      if (x != 0) {
        return (size_t)(s1 - s1_orig) + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      x = BROTLI_UNALIGNED_LOAD64LE(s2 + 8) ^
          BROTLI_UNALIGNED_LOAD64LE(s1 + 8);
      if (x != 0) {
        return (size_t)(s1 - s1_orig) + 8u + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      s1 += 16;
      s2 += 16;
      limit -= 16;
    }
    if (limit >= 8) {
      x = BROTLI_UNALIGNED_LOAD64LE(s2) ^ BROTLI_UNALIGNED_LOAD64LE(s1);
      if (x != 0) {
        return (size_t)(s1 - s1_orig) + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      s1 += 8;
      s2 += 8;
      limit -= 8;
    }
  }
  while (limit && *s1 == *s2) {
    --limit;
    ++s2;
    ++s1;
  }
  return (size_t)(s1 - s1_orig);
#else
  return FindMatchLengthWithLimit(s1, s2, limit);
#endif
}

static BROTLI_INLINE size_t HashBytes(uint64_t v, size_t shift) {
  const uint64_t h = (v << 24) * kHashMul32;
  return (size_t)(h >> shift);
}

static BROTLI_INLINE void FastPutBits(
    uint32_t n_bits, uint64_t bits, uint8_t** bw_pos, uint32_t* bw_bit,
    uint64_t* bit_buf) {
  const uint32_t sh = *bw_bit;
  const uint32_t tot = sh + n_bits;
  const uint64_t buf = *bit_buf | (bits << sh);
  BROTLI_UNALIGNED_STORE64LE(*bw_pos, buf);
  *bw_pos += tot >> 3;
  *bit_buf = buf >> (tot & ~7u);
  *bw_bit = tot & 7u;
}

/* REQUIRES: insertlen < 6210 */
static BROTLI_INLINE void EmitInsertLenFast(
    size_t insertlen, const uint8_t* cmd_sym,
    uint32_t histo[128], uint8_t** bw_pos, uint32_t* bw_bit,
    uint64_t* bit_buf) {
  if (insertlen < 6) {
    const size_t code = (insertlen + 40) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    ++histo[code];
    FastPutBits(sym & 0xFFu, sym >> 8, bw_pos, bw_bit, bit_buf);
  } else if (insertlen < 130) {
    const size_t tail = insertlen - 2;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const size_t prefix = tail >> nbits;
    const size_t inscode = ((nbits << 1) + prefix + 42) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(inscode) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[inscode];
    FastPutBits(
        d + nbits,
        (uint64_t)(sym >> 8) | ((uint64_t)(tail - (prefix << nbits)) << d),
        bw_pos, bw_bit, bit_buf);
  } else if (insertlen < 2114) {
    const size_t tail = insertlen - 66;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const size_t code = (nbits + 50) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    FastPutBits(
        d + nbits,
        (uint64_t)(sym >> 8) | ((uint64_t)(tail - ((size_t)1 << nbits)) << d),
        bw_pos, bw_bit, bit_buf);
  } else {
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(61) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[61];
    FastPutBits(
        d + 12u,
        (uint64_t)(sym >> 8) | ((uint64_t)(insertlen - 2114) << d),
        bw_pos, bw_bit, bit_buf);
  }
}

static BROTLI_INLINE void EmitLongInsertLenFast(
    size_t insertlen, const uint8_t* cmd_sym,
    uint32_t histo[128], uint8_t** bw_pos, uint32_t* bw_bit,
    uint64_t* bit_buf) {
  if (insertlen < 22594) {
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(62) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[62];
    FastPutBits(
        d + 14u,
        (uint64_t)(sym >> 8) | ((uint64_t)(insertlen - 6210) << d),
        bw_pos, bw_bit, bit_buf);
  } else {
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(63) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[63];
    FastPutBits(
        d + 24u,
        (uint64_t)(sym >> 8) | ((uint64_t)(insertlen - 22594) << d),
        bw_pos, bw_bit, bit_buf);
  }
}

static BROTLI_INLINE void EmitCopyLenFast(
    size_t copylen, const uint8_t* cmd_sym,
    uint32_t histo[128], uint8_t** bw_pos, uint32_t* bw_bit,
    uint64_t* bit_buf) {
  if (copylen < 10) {
    const size_t code = (copylen + 14) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    ++histo[code];
    FastPutBits(sym & 0xFFu, sym >> 8, bw_pos, bw_bit, bit_buf);
  } else if (copylen < 134) {
    const size_t tail = copylen - 6;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const size_t prefix = tail >> nbits;
    const size_t code = ((nbits << 1) + prefix + 20) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    FastPutBits(
        d + nbits,
        (uint64_t)(sym >> 8) | ((uint64_t)(tail - (prefix << nbits)) << d),
        bw_pos, bw_bit, bit_buf);
  } else if (copylen < 2118) {
    const size_t tail = copylen - 70;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const size_t code = (nbits + 28) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    FastPutBits(
        d + nbits,
        (uint64_t)(sym >> 8) | ((uint64_t)(tail - ((size_t)1 << nbits)) << d),
        bw_pos, bw_bit, bit_buf);
  } else {
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(39) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[39];
    FastPutBits(
        d + 24u,
        (uint64_t)(sym >> 8) | ((uint64_t)(copylen - 2118) << d),
        bw_pos, bw_bit, bit_buf);
  }
}

static BROTLI_INLINE void EmitCopyLenLastDistanceFast(
    size_t copylen, const uint8_t* cmd_sym,
    uint32_t histo[128], uint8_t** bw_pos, uint32_t* bw_bit,
    uint64_t* bit_buf) {
  if (copylen < 12) {
    const size_t code = (copylen - 4) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    ++histo[code];
    FastPutBits(sym & 0xFFu, sym >> 8, bw_pos, bw_bit, bit_buf);
  } else if (copylen < 72) {
    const size_t tail = copylen - 8;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const size_t prefix = tail >> nbits;
    const size_t code = ((nbits << 1) + prefix + 4) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    FastPutBits(
        d + nbits,
        (uint64_t)(sym >> 8) | ((uint64_t)(tail - (prefix << nbits)) << d),
        bw_pos, bw_bit, bit_buf);
  } else if (copylen < 136) {
    const size_t tail = copylen - 8;
    const size_t code = ((tail >> 5) + 30) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t sym64 = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(64) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    ++histo[64];
    FastPutBits(
        d + 5u + (sym64 & 0xFFu),
        (uint64_t)(sym >> 8) | ((uint64_t)(tail & 31u) << d) |
            ((uint64_t)(sym64 >> 8) << (d + 5u)),
        bw_pos, bw_bit, bit_buf);
  } else if (copylen < 2120) {
    const size_t tail = copylen - 72;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const size_t code = (nbits + 28) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t sym64 = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(64) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    ++histo[64];
    FastPutBits(
        d + nbits + (sym64 & 0xFFu),
        (uint64_t)(sym >> 8) |
            ((uint64_t)(tail - ((size_t)1 << nbits)) << d) |
            ((uint64_t)(sym64 >> 8) << (d + nbits)),
        bw_pos, bw_bit, bit_buf);
  } else {
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(39) << 2]);
    const uint32_t sym64 = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(64) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[39];
    ++histo[64];
    FastPutBits(
        d + 24u + (sym64 & 0xFFu),
        (uint64_t)(sym >> 8) | ((uint64_t)(copylen - 2120) << d) |
            ((uint64_t)(sym64 >> 8) << (d + 24u)),
        bw_pos, bw_bit, bit_buf);
  }
}

static BROTLI_INLINE void EmitDistanceFast(
    size_t distance, const uint8_t* cmd_sym,
    uint32_t histo[128], uint8_t** bw_pos, uint32_t* bw_bit,
    uint64_t* bit_buf) {
  const size_t d = distance + 3;
  const uint32_t nbits = Log2FloorNonZero(d) - 1u;
  const size_t prefix = (d >> nbits) & 1;
  const size_t offset = (2 + prefix) << nbits;
  const size_t distcode = (2 * (nbits - 1) + prefix + 80) & 127u;
  const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(distcode) << 2]);
  const uint32_t dep = sym & 0xFFu;
  ++histo[distcode];
  FastPutBits(
      dep + nbits,
      (uint64_t)(sym >> 8) | ((uint64_t)(d - offset) << dep),
      bw_pos, bw_bit, bit_buf);
}

static BROTLI_INLINE void EmitDistAndShortCopyFast(
    size_t distance, BROTLI_BOOL same_dist, size_t copylen,
    const uint8_t* cmd_sym, uint32_t histo[128],
    uint8_t** bw_pos, uint32_t* bw_bit, uint64_t* bit_buf) {
  uint64_t val;
  uint32_t n;
  if (same_dist) {
    const uint32_t sym64 = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(64) << 2]);
    n = sym64 & 0xFFu;
    val = sym64 >> 8;
    ++histo[64];
  } else {
    const size_t d = distance + 3;
    const uint32_t nbits = Log2FloorNonZero(d) - 1u;
    const size_t prefix = (d >> nbits) & 1;
    const size_t offset = (2 + prefix) << nbits;
    const size_t distcode = (2 * (nbits - 1) + prefix + 80) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(distcode) << 2]);
    const uint32_t dep = sym & 0xFFu;
    ++histo[distcode];
    val = (uint64_t)(sym >> 8) | ((uint64_t)(d - offset) << dep);
    n = dep + nbits;
  }
  if (copylen < 12) {
    const size_t code = (copylen - 4) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    ++histo[code];
    val |= (uint64_t)(sym >> 8) << n;
    n += sym & 0xFFu;
  } else {
    const size_t tail = copylen - 8;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const size_t prefix = tail >> nbits;
    const size_t code = ((nbits << 1) + prefix + 4) & 127u;
    const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
    const uint32_t d = sym & 0xFFu;
    ++histo[code];
    val |= ((uint64_t)(sym >> 8) | ((uint64_t)(tail - (prefix << nbits)) << d)) << n;
    n += d + nbits;
  }
  FastPutBits(n, val, bw_pos, bw_bit, bit_buf);
}

static BROTLI_INLINE void EmitCopyAndDistMergedFast(
    size_t copylen, size_t distance,
    const uint8_t* cmd_sym, uint32_t histo[128],
    uint8_t** bw_pos, uint32_t* bw_bit, uint64_t* bit_buf) {
  if (BROTLI_PREDICT_TRUE(copylen < 134)) {
    uint64_t val;
    uint32_t n;
    if (copylen < 10) {
      const size_t code = (copylen + 14) & 127u;
      const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
      ++histo[code];
      val = sym >> 8;
      n = sym & 0xFFu;
    } else {
      const size_t tail = copylen - 6;
      const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
      const size_t prefix = tail >> nbits;
      const size_t code = ((nbits << 1) + prefix + 20) & 127u;
      const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(code) << 2]);
      const uint32_t d = sym & 0xFFu;
      ++histo[code];
      val = (uint64_t)(sym >> 8) | ((uint64_t)(tail - (prefix << nbits)) << d);
      n = d + nbits;
    }
    {
      const size_t d = distance + 3;
      const uint32_t nbits = Log2FloorNonZero(d) - 1u;
      const size_t prefix = (d >> nbits) & 1;
      const size_t offset = (2 + prefix) << nbits;
      const size_t distcode = (2 * (nbits - 1) + prefix + 80) & 127u;
      const uint32_t sym = BROTLI_UNALIGNED_LOAD32LE(&cmd_sym[(size_t)(distcode) << 2]);
      const uint32_t dep = sym & 0xFFu;
      ++histo[distcode];
      val |= ((uint64_t)(sym >> 8) | ((uint64_t)(d - offset) << dep)) << n;
      n += dep + nbits;
    }
    FastPutBits(n, val, bw_pos, bw_bit, bit_buf);
  } else {
    EmitCopyLenFast(copylen, cmd_sym, histo, bw_pos, bw_bit, bit_buf);
    EmitDistanceFast(distance, cmd_sym, histo, bw_pos, bw_bit, bit_buf);
  }
}

#else  /* !(BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN) */

static BROTLI_INLINE uint32_t HashBytesAtOffset(
    uint64_t v, int offset, size_t shift) {
  BROTLI_DCHECK(offset >= 0);
  BROTLI_DCHECK(offset <= 3);
  {
    const uint64_t h = ((v >> (8 * offset)) << 24) * kHashMul32;
    return (uint32_t)(h >> shift);
  }
}

static BROTLI_INLINE size_t Hash(const uint8_t* p, size_t shift) {
  const uint64_t h = (BROTLI_UNALIGNED_LOAD64LE(p) << 24) * kHashMul32;
  return (size_t)(h >> shift);
}

static BROTLI_INLINE BROTLI_BOOL IsMatch(const uint8_t* p1, const uint8_t* p2) {
  return TO_BROTLI_BOOL(
      BrotliUnalignedRead32(p1) == BrotliUnalignedRead32(p2) &&
      p1[4] == p2[4]);
}



/* REQUIRES: insertlen < 6210 */
static BROTLI_INLINE void EmitInsertLen(size_t insertlen,
                                        const uint8_t depth[128],
                                        const uint16_t bits[128],
                                        uint32_t histo[128],
                                        size_t* storage_ix,
                                        uint8_t* storage) {
  if (insertlen < 6) {
    const size_t code = insertlen + 40;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    ++histo[(code) & 127u];
  } else if (insertlen < 130) {
    const size_t tail = insertlen - 2;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const size_t prefix = tail >> nbits;
    const size_t inscode = (nbits << 1) + prefix + 42;
    BrotliWriteBits(depth[(inscode) & 127u], bits[(inscode) & 127u], storage_ix, storage);
    BrotliWriteBits(nbits, tail - (prefix << nbits), storage_ix, storage);
    ++histo[(inscode) & 127u];
  } else if (insertlen < 2114) {
    const size_t tail = insertlen - 66;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const size_t code = nbits + 50;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    BrotliWriteBits(nbits, tail - ((size_t)1 << nbits), storage_ix, storage);
    ++histo[(code) & 127u];
  } else {
    BrotliWriteBits(depth[61], bits[61], storage_ix, storage);
    BrotliWriteBits(12, insertlen - 2114, storage_ix, storage);
    ++histo[61];
  }
}

static BROTLI_INLINE void EmitLongInsertLen(size_t insertlen,
                                            const uint8_t depth[128],
                                            const uint16_t bits[128],
                                            uint32_t histo[128],
                                            size_t* storage_ix,
                                            uint8_t* storage) {
  if (insertlen < 22594) {
    BrotliWriteBits(depth[62], bits[62], storage_ix, storage);
    BrotliWriteBits(14, insertlen - 6210, storage_ix, storage);
    ++histo[62];
  } else {
    BrotliWriteBits(depth[63], bits[63], storage_ix, storage);
    BrotliWriteBits(24, insertlen - 22594, storage_ix, storage);
    ++histo[63];
  }
}

static BROTLI_INLINE void EmitCopyLen(size_t copylen,
                                      const uint8_t depth[128],
                                      const uint16_t bits[128],
                                      uint32_t histo[128],
                                      size_t* storage_ix,
                                      uint8_t* storage) {
  if (copylen < 10) {
    BrotliWriteBits(
        depth[copylen + 14], bits[copylen + 14], storage_ix, storage);
    ++histo[copylen + 14];
  } else if (copylen < 134) {
    const size_t tail = copylen - 6;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const size_t prefix = tail >> nbits;
    const size_t code = (nbits << 1) + prefix + 20;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    BrotliWriteBits(nbits, tail - (prefix << nbits), storage_ix, storage);
    ++histo[(code) & 127u];
  } else if (copylen < 2118) {
    const size_t tail = copylen - 70;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const size_t code = nbits + 28;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    BrotliWriteBits(nbits, tail - ((size_t)1 << nbits), storage_ix, storage);
    ++histo[(code) & 127u];
  } else {
    BrotliWriteBits(depth[39], bits[39], storage_ix, storage);
    BrotliWriteBits(24, copylen - 2118, storage_ix, storage);
    ++histo[39];
  }
}

static BROTLI_INLINE void EmitCopyLenLastDistance(size_t copylen,
                                                  const uint8_t depth[128],
                                                  const uint16_t bits[128],
                                                  uint32_t histo[128],
                                                  size_t* storage_ix,
                                                  uint8_t* storage) {
  if (copylen < 12) {
    BrotliWriteBits(depth[copylen - 4], bits[copylen - 4], storage_ix, storage);
    ++histo[copylen - 4];
  } else if (copylen < 72) {
    const size_t tail = copylen - 8;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1;
    const size_t prefix = tail >> nbits;
    const size_t code = (nbits << 1) + prefix + 4;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    BrotliWriteBits(nbits, tail - (prefix << nbits), storage_ix, storage);
    ++histo[(code) & 127u];
  } else if (copylen < 136) {
    const size_t tail = copylen - 8;
    const size_t code = (tail >> 5) + 30;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    BrotliWriteBits(5, tail & 31, storage_ix, storage);
    BrotliWriteBits(depth[64], bits[64], storage_ix, storage);
    ++histo[(code) & 127u];
    ++histo[64];
  } else if (copylen < 2120) {
    const size_t tail = copylen - 72;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const size_t code = nbits + 28;
    BrotliWriteBits(depth[(code) & 127u], bits[(code) & 127u], storage_ix, storage);
    BrotliWriteBits(nbits, tail - ((size_t)1 << nbits), storage_ix, storage);
    BrotliWriteBits(depth[64], bits[64], storage_ix, storage);
    ++histo[(code) & 127u];
    ++histo[64];
  } else {
    BrotliWriteBits(depth[39], bits[39], storage_ix, storage);
    BrotliWriteBits(24, copylen - 2120, storage_ix, storage);
    BrotliWriteBits(depth[64], bits[64], storage_ix, storage);
    ++histo[39];
    ++histo[64];
  }
}

static BROTLI_INLINE void EmitDistance(size_t distance,
                                       const uint8_t depth[128],
                                       const uint16_t bits[128],
                                       uint32_t histo[128],
                                       size_t* storage_ix, uint8_t* storage) {
  const size_t d = distance + 3;
  const uint32_t nbits = Log2FloorNonZero(d) - 1u;
  const size_t prefix = (d >> nbits) & 1;
  const size_t offset = (2 + prefix) << nbits;
  const size_t distcode = 2 * (nbits - 1) + prefix + 80;
  BrotliWriteBits(depth[(distcode) & 127u], bits[(distcode) & 127u], storage_ix, storage);
  BrotliWriteBits(nbits, d - offset, storage_ix, storage);
  ++histo[(distcode) & 127u];
}

static BROTLI_INLINE void EmitLiterals(const uint8_t* input, const size_t len,
                                       const uint8_t depth[256],
                                       const uint16_t bits[256],
                                       size_t* storage_ix, uint8_t* storage) {
  size_t j;
  for (j = 0; j < len; j++) {
    const uint8_t lit = input[j];
    BrotliWriteBits(depth[lit], bits[lit], storage_ix, storage);
  }
}

#endif  /* BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN */

/* Builds a literal prefix code into "depths" and "bits" based on the statistics
   of the "input" string and stores it into the bit stream. */
static BROTLI_NOINLINE size_t BuildAndStoreLiteralPrefixCode(
    BrotliOnePassArena* s, const uint8_t* input, const size_t input_size,
    uint8_t depths[256], uint16_t bits[256], size_t* storage_ix,
    uint8_t* storage) {
  uint32_t* BROTLI_RESTRICT const histogram = s->histogram;
  size_t histogram_total;
  size_t i;
  memset(histogram, 0, sizeof(s->histogram));

  if (input_size < (1 << 15)) {
    for (i = 0; i < input_size; ++i) {
      ++histogram[input[i]];
    }
    histogram_total = input_size;
    for (i = 0; i < 256; ++i) {
      const uint32_t adjust = 2 * BROTLI_MIN(uint32_t, histogram[i], 11u);
      histogram[i] += adjust;
      histogram_total += adjust;
    }
  } else {
    static const size_t kSampleRate = 29;
    for (i = 0; i < input_size; i += kSampleRate) {
      ++histogram[input[i]];
    }
    histogram_total = (input_size + kSampleRate - 1) / kSampleRate;
    for (i = 0; i < 256; ++i) {
      const uint32_t adjust = 1 + 2 * BROTLI_MIN(uint32_t, histogram[i], 11u);
      histogram[i] += adjust;
      histogram_total += adjust;
    }
  }
  BrotliBuildAndStoreHuffmanTreeFast(s->tree, histogram, histogram_total,
                                     /* max_bits = */ 8,
                                     depths, bits, storage_ix, storage);
  {
    size_t literal_ratio = 0;
    for (i = 0; i < 256; ++i) {
      const uint32_t h = histogram[i];
      if (h) {
        const uint32_t d = depths[i];
        literal_ratio += (size_t)(h * d);

      }
    }
    return (literal_ratio * 125) / histogram_total;
  }
}

/* Builds a command and distance prefix code (each 64 symbols) into "depth" and
   "bits" based on "histogram" and stores it into the bit stream. */
static BROTLI_NOINLINE void BuildAndStoreCommandPrefixCode(
    BrotliOnePassArena* s, size_t* storage_ix, uint8_t* storage) {
  const uint32_t* const histogram = s->cmd_histo;
  uint8_t* const depth = s->cmd_depth;
  uint16_t* const bits = s->cmd_bits;
  uint8_t* BROTLI_RESTRICT const tmp_depth = s->tmp_depth;
  uint16_t* BROTLI_RESTRICT const tmp_bits = s->tmp_bits;
  /* TODO(eustas): do only once on initialization. */
  memset(tmp_depth, 0, BROTLI_NUM_COMMAND_SYMBOLS);

  BrotliCreateHuffmanTree(histogram, 64, 15, s->tree, depth);
  BrotliCreateHuffmanTree(&histogram[64], 64, 14, s->tree, &depth[64]);
  memcpy(tmp_depth, depth, 24);
  memcpy(tmp_depth + 24, depth + 40, 8);
  memcpy(tmp_depth + 32, depth + 24, 8);
  memcpy(tmp_depth + 40, depth + 48, 8);
  memcpy(tmp_depth + 48, depth + 32, 8);
  memcpy(tmp_depth + 56, depth + 56, 8);
  BrotliConvertBitDepthsToSymbols(tmp_depth, 64, tmp_bits);
  memcpy(bits, tmp_bits, 48);
  memcpy(bits + 24, tmp_bits + 32, 16);
  memcpy(bits + 32, tmp_bits + 48, 16);
  memcpy(bits + 40, tmp_bits + 24, 16);
  memcpy(bits + 48, tmp_bits + 40, 16);
  memcpy(bits + 56, tmp_bits + 56, 16);
  BrotliConvertBitDepthsToSymbols(&depth[64], 64, &bits[64]);
  {
    size_t i;
    memset(tmp_depth, 0, 64);  /* only 64 first values were used */
    memcpy(tmp_depth, depth, 8);
    memcpy(tmp_depth + 64, depth + 8, 8);
    memcpy(tmp_depth + 128, depth + 16, 8);
    memcpy(tmp_depth + 192, depth + 24, 8);
    memcpy(tmp_depth + 384, depth + 32, 8);
    for (i = 0; i < 8; ++i) {
      tmp_depth[128 + 8 * i] = depth[40 + i];
      tmp_depth[256 + 8 * i] = depth[48 + i];
      tmp_depth[448 + 8 * i] = depth[56 + i];
    }
    BrotliStoreHuffmanTree(
        tmp_depth, BROTLI_NUM_COMMAND_SYMBOLS, s->tree, storage_ix, storage);
  }
  BrotliStoreHuffmanTree(&depth[64], 64, s->tree, storage_ix, storage);
}

/* REQUIRES: len <= 1 << 24. */
static BROTLI_INLINE void BrotliStoreMetaBlockHeader(
    size_t len, BROTLI_BOOL is_uncompressed, size_t* storage_ix,
    uint8_t* storage) {
  size_t nibbles = 6;
  BrotliWriteBits(1, 0, storage_ix, storage);
  if (len <= (1U << 16)) {
    nibbles = 4;
  } else if (len <= (1U << 20)) {
    nibbles = 5;
  }
  BrotliWriteBits(2, nibbles - 4, storage_ix, storage);
  BrotliWriteBits(nibbles * 4, len - 1, storage_ix, storage);
  BrotliWriteBits(1, (uint64_t)is_uncompressed, storage_ix, storage);
}

static BROTLI_INLINE void UpdateBits(size_t n_bits, uint32_t bits, size_t pos,
    uint8_t* array) {
  while (n_bits > 0) {
    size_t byte_pos = pos >> 3;
    size_t n_unchanged_bits = pos & 7;
    size_t n_changed_bits = BROTLI_MIN(size_t, n_bits, 8 - n_unchanged_bits);
    size_t total_bits = n_unchanged_bits + n_changed_bits;
    uint32_t mask =
        (~((1u << total_bits) - 1u)) | ((1u << n_unchanged_bits) - 1u);
    uint32_t unchanged_bits = array[byte_pos] & mask;
    uint32_t changed_bits = bits & ((1u << n_changed_bits) - 1u);
    array[byte_pos] =
        (uint8_t)((changed_bits << n_unchanged_bits) | unchanged_bits);
    n_bits -= n_changed_bits;
    bits >>= n_changed_bits;
    pos += n_changed_bits;
  }
}

static BROTLI_INLINE void RewindBitPosition(const size_t new_storage_ix,
                                            size_t* storage_ix,
                                            uint8_t* storage) {
  const size_t bitpos = new_storage_ix & 7;
  const size_t mask = (1u << bitpos) - 1;
  storage[new_storage_ix >> 3] &= (uint8_t)mask;
  *storage_ix = new_storage_ix;
}

static BROTLI_INLINE BROTLI_BOOL ShouldMergeBlock(
    BrotliOnePassArena* s, const uint8_t* data, size_t len) {
  static const size_t kSampleRate = 43;
  size_t i;
  for (i = 0; i < 256; ++i) {
    s->tree[i].total_count_ = 0;
  }
  for (i = 0; i < len; i += kSampleRate) {
    ++s->tree[data[i]].total_count_;
  }
  {
    const size_t total = (len + kSampleRate - 1) / kSampleRate;
    double r = (FastLog2(total) + 0.5) * (double)total + 200;
    for (i = 0; i < 256; ++i) {
      const uint32_t c = s->tree[i].total_count_;
      if (c != 0) {
        r -= (double)c * (s->lit_depth[i] + FastLog2(c));
      }
    }
    return TO_BROTLI_BOOL(r >= 0.0);
  }
}

/* Acceptable loss for uncompressible speedup is 2% */
#define MIN_RATIO 980

static BROTLI_INLINE BROTLI_BOOL ShouldUseUncompressedMode(
    const uint8_t* metablock_start, const uint8_t* next_emit,
    const size_t insertlen, const size_t literal_ratio) {
  const size_t compressed = (size_t)(next_emit - metablock_start);
  if (compressed * 50 > insertlen) {
    return BROTLI_FALSE;
  } else {
    return TO_BROTLI_BOOL(literal_ratio > MIN_RATIO);
  }
}

static BROTLI_NOINLINE void EmitUncompressedMetaBlock(
    const uint8_t* begin, const uint8_t* end, const size_t storage_ix_start,
    size_t* storage_ix, uint8_t* storage) {
  const size_t len = (size_t)(end - begin);
  RewindBitPosition(storage_ix_start, storage_ix, storage);
  BrotliStoreMetaBlockHeader(len, 1, storage_ix, storage);
  *storage_ix = (*storage_ix + 7u) & ~7u;
  memcpy(&storage[*storage_ix >> 3], begin, len);
  *storage_ix += len << 3;
  storage[*storage_ix >> 3] = 0;
}

static BROTLI_INLINE void InitCmdHistoSeed(uint32_t cmd_histo[128]) {
  size_t i;
  for (i = 0; i < 128; ++i) {
    cmd_histo[i] = 1u;
  }
  cmd_histo[0] = 0u;
  cmd_histo[16] = 0u;
  cmd_histo[17] = 0u;
  cmd_histo[18] = 0u;
  cmd_histo[40] = 0u;
  memset(&cmd_histo[65], 0, 15 * sizeof(uint32_t));
  memset(&cmd_histo[124], 0, 4 * sizeof(uint32_t));
}

static BROTLI_INLINE void BrotliCompressFragmentFastImpl(
    BrotliOnePassArena* s, const uint8_t* input, size_t input_size,
    BROTLI_BOOL is_last, int* table, size_t table_bits,
    size_t* storage_ix, uint8_t* storage) {
  const uint8_t* next_emit = input;
  const uint8_t* const base_ip = input;

  static const size_t kFirstBlockSize = 3 << 15;
  static const size_t kMergeBlockSize = 1 << 16;

  const size_t kInputMarginBytes = BROTLI_WINDOW_GAP;
  const size_t kMinMatchLen = 5;

  size_t block_size = BROTLI_MIN(size_t, input_size, kFirstBlockSize);
  uint64_t blk_meta;
  size_t mlen_last = ((*storage_ix + 3u) << 1) | (size_t)(is_last ? 1u : 0u);

  const uint8_t* ip;
  int last_distance;

  const size_t shift = 64u - table_bits;

#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)

#define BW_LOAD_() do {                                                    \
  const size_t _sx = *storage_ix;                                          \
  bw_pos = &storage[_sx >> 3];                                             \
  bw_bit = (uint32_t)(_sx & 7u);                                           \
  bit_buf = (uint64_t)(*bw_pos) & (((uint64_t)1u << bw_bit) - 1u);         \
} while (0)

#define BW_PUT_RAW_(NB, VAL) FastPutBits((uint32_t)(NB), (VAL), &bw_pos, &bw_bit, &bit_buf)

#define BW_EMIT_LITS_(LIT_PTR, LIT_LEN) do {                               \
  const uint8_t* _lp = (LIT_PTR);                                          \
  size_t _ll = (LIT_LEN);                                                  \
  const uint16_t* const _lb = s->lit_bits;                                 \
  const uint8_t* const _ld = s->lit_depth;                                 \
  uint32_t _nbits = bw_bit;                                                \
  uint8_t* _pos = bw_pos;                                                  \
  while (_ll >= 4) {                                                       \
    const size_t _b0 = _lp[0];                                             \
    const size_t _b1 = _lp[1];                                             \
    const size_t _b2 = _lp[2];                                             \
    const size_t _b3 = _lp[3];                                             \
    _lp += 4;                                                              \
    _ll -= 4;                                                              \
    bit_buf |= (uint64_t)_lb[_b0] << _nbits;                               \
    _nbits += _ld[_b0];                                                    \
    bit_buf |= (uint64_t)_lb[_b1] << _nbits;                               \
    _nbits += _ld[_b1];                                                    \
    bit_buf |= (uint64_t)_lb[_b2] << _nbits;                               \
    _nbits += _ld[_b2];                                                    \
    bit_buf |= (uint64_t)_lb[_b3] << _nbits;                               \
    _nbits += _ld[_b3];                                                    \
    BROTLI_UNALIGNED_STORE64LE(_pos, bit_buf);                             \
    _pos += _nbits >> 3;                                                   \
    bit_buf >>= (_nbits & ~7u);                                            \
    _nbits &= 7u;                                                          \
  }                                                                        \
  if (_ll > 0) {                                                           \
    size_t _b = _lp[0];                                                    \
    bit_buf |= (uint64_t)_lb[_b] << _nbits;                                \
    _nbits += _ld[_b];                                                     \
    if (_ll >= 2) {                                                        \
      _b = _lp[1];                                                         \
      bit_buf |= (uint64_t)_lb[_b] << _nbits;                              \
      _nbits += _ld[_b];                                                   \
      if (_ll >= 3) {                                                      \
        _b = _lp[2];                                                       \
        bit_buf |= (uint64_t)_lb[_b] << _nbits;                            \
        _nbits += _ld[_b];                                                 \
      }                                                                    \
    }                                                                      \
    BROTLI_UNALIGNED_STORE64LE(_pos, bit_buf);                             \
    _pos += _nbits >> 3;                                                   \
    bit_buf >>= (_nbits & ~7u);                                            \
    _nbits &= 7u;                                                          \
  }                                                                        \
  bw_pos = _pos;                                                           \
  bw_bit = _nbits;                                                         \
} while (0)

#define BW_SYNC_() do {                                                    \
  *bw_pos = (uint8_t)bit_buf;                                              \
  *storage_ix = ((size_t)(bw_pos - storage) << 3) + bw_bit;                \
} while (0)
#endif

  BrotliStoreMetaBlockHeader(block_size, 0, storage_ix, storage);
  BrotliWriteBits(13, 0, storage_ix, storage);

  blk_meta = ((uint64_t)BuildAndStoreLiteralPrefixCode(
      s, input, block_size, s->lit_depth, s->lit_bits, storage_ix, storage) << 32) |
      (uint32_t)block_size;

#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)
  {
    uint8_t* bw_pos;
    uint32_t bw_bit;
    uint64_t bit_buf;
    size_t rem_bits = s->cmd_code_numbits;
    const uint8_t* cc = s->cmd_code;
    BW_LOAD_();
    while (rem_bits >= 64) {
      BW_PUT_RAW_(56, BROTLI_UNALIGNED_LOAD64LE(cc) & BROTLI_BW_MASK56);
      cc += 7;
      rem_bits -= 56;
    }
    while (rem_bits >= 8) {
      BW_PUT_RAW_(8, *cc++);
      rem_bits -= 8;
    }
    if (rem_bits > 0) {
      BW_PUT_RAW_(rem_bits,
                  (uint64_t)(*cc) & (((uint64_t)1u << rem_bits) - 1u));
    }
    BW_SYNC_();
  }
#else
  {
    size_t i;
    for (i = 0; i + 7 < s->cmd_code_numbits; i += 8) {
      BrotliWriteBits(8, s->cmd_code[i >> 3], storage_ix, storage);
    }
  }
  BrotliWriteBits(s->cmd_code_numbits & 7,
                  s->cmd_code[s->cmd_code_numbits >> 3], storage_ix, storage);
#endif

 emit_commands:
  InitCmdHistoSeed(s->cmd_histo);
#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)
  {
    size_t ci;
    for (ci = 0; ci < 128; ++ci) {
      const uint32_t d = s->cmd_depth[ci];
      const uint32_t v = d ? (((uint32_t)s->cmd_bits[ci] << 8) | d) : 0u;
      memcpy(&s->tmp_depth[ci << 2], &v, sizeof(v));
    }
  }
#endif

  ip = input;
  last_distance = -1;
  input += block_size;
  input_size -= block_size;

  if (BROTLI_PREDICT_TRUE(block_size >= kInputMarginBytes)) {
    const size_t len_limit = BROTLI_MIN(
        size_t, block_size - kMinMatchLen,
        block_size + input_size - kInputMarginBytes);
    const uint8_t* const ip_limit = ip + len_limit;

#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)
    uint8_t* bw_pos;
    uint32_t bw_bit;
    uint64_t bit_buf;
    uint64_t next_bytes = BROTLI_UNALIGNED_LOAD64LE(++ip);
    size_t next_hash;
    BW_LOAD_();
    for (next_hash = HashBytes(next_bytes, shift); ; ) {
      uint32_t skip = 32;
      const uint8_t* next_ip = ip;
      const uint8_t* candidate;
      uint64_t cur_bytes;
      BROTLI_DCHECK(next_emit < ip);
trawl:
      if (BROTLI_PREDICT_TRUE(skip == 32 && ip_limit - next_ip >= 32)) {
        uint32_t rem = 32;
        do {
          size_t hash = next_hash;
          cur_bytes = next_bytes;
          ip = next_ip++;
          next_bytes = BROTLI_UNALIGNED_LOAD64LE(next_ip);
          next_hash = HashBytes(next_bytes, shift);
          if (table_bits == 15) BROTLI_CF_PREFETCH_W(&table[next_hash]);
          candidate = ip - last_distance;
          if (BROTLI_PREDICT_FALSE(
                  (uint32_t)cur_bytes == BrotliUnalignedRead32(candidate))) {
            if ((uint8_t)(cur_bytes >> 32) == candidate[4] &&
                BROTLI_PREDICT_TRUE(candidate < ip)) {
              table[hash] = (int)(ip - base_ip);
              skip = 65u - rem;
              goto match_found;
            }
          }
          candidate = base_ip + table[hash];
          table[hash] = (int)(ip - base_ip);
          if (BROTLI_PREDICT_FALSE(
                  (uint32_t)cur_bytes == BrotliUnalignedRead32(candidate))) {
            if ((uint8_t)(cur_bytes >> 32) == candidate[4]) {
              skip = 65u - rem;
              goto match_found;
            }
          }
        } while (--rem != 0);
        skip = 64;
      }
      for (;;) {
        size_t hash = next_hash;
        uint32_t bytes_between_hash_lookups = skip++ >> 5;
        cur_bytes = next_bytes;
        ip = next_ip;
        next_ip = ip + bytes_between_hash_lookups;
        if (BROTLI_PREDICT_FALSE(next_ip > ip_limit)) {
          BW_SYNC_();
          goto emit_remainder;
        }
        next_bytes = BROTLI_UNALIGNED_LOAD64LE(next_ip);
        next_hash = HashBytes(next_bytes, shift);
        if (table_bits == 15) BROTLI_CF_PREFETCH_W(&table[next_hash]);
        candidate = ip - last_distance;
        if (BROTLI_PREDICT_FALSE(
            (uint32_t)cur_bytes == BrotliUnalignedRead32(candidate))) {
          if ((uint8_t)(cur_bytes >> 32) == candidate[4] &&
              BROTLI_PREDICT_TRUE(candidate < ip)) {
            table[hash] = (int)(ip - base_ip);
            break;
          }
        }
        candidate = base_ip + table[hash];
        table[hash] = (int)(ip - base_ip);
        if (BROTLI_PREDICT_FALSE(
            (uint32_t)cur_bytes == BrotliUnalignedRead32(candidate))) {
          if ((uint8_t)(cur_bytes >> 32) == candidate[4]) {
            break;
          }
        }
      }

match_found:
      if (BROTLI_PREDICT_FALSE(ip - candidate > MAX_DISTANCE)) goto trawl;

      {
        {
          const uint8_t* base = ip;
          size_t matched = 5 + FindMatchLengthFast(
              candidate + 5, ip + 5, (size_t)(input - ip) - 5);
          int distance = (int)(base - candidate);  /* > 0 */
          size_t insert = (size_t)(base - next_emit);
          ip += matched;
          BROTLI_LOG(("[CompressFragment] pos = %d insert = %lu copy = %d\n",
                      (int)(next_emit - base_ip), (unsigned long)insert, 2));
          BROTLI_DCHECK(0 == memcmp(base, candidate, matched));
          if (BROTLI_PREDICT_TRUE(insert < 6210)) {
            EmitInsertLenFast(
                insert, s->tmp_depth, s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
          } else if (ShouldUseUncompressedMode(
              input - (uint32_t)blk_meta, next_emit, insert, (size_t)(blk_meta >> 32))) {
            BW_SYNC_();
            EmitUncompressedMetaBlock(input - (uint32_t)blk_meta, base,
                                      (mlen_last >> 1) - 3u, storage_ix, storage);
            input_size += (size_t)(input - base);
            input = base;
            next_emit = input;
            goto next_block;
          } else {
            EmitLongInsertLenFast(
                insert, s->tmp_depth, s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
          }
          if (BROTLI_PREDICT_TRUE(ip < ip_limit)) {
            uint64_t input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 3);
            size_t prev_hash = HashBytes(input_bytes, shift);
            uint32_t cur_hash;
            table[prev_hash] = (int)(ip - base_ip - 3);
            prev_hash = HashBytesAtOffset1(input_bytes, shift);
            table[prev_hash] = (int)(ip - base_ip - 2);
            prev_hash = HashBytesAtOffset2(input_bytes, shift);
            table[prev_hash] = (int)(ip - base_ip - 1);
            cur_hash = HashBytesAtOffset3(input_bytes, shift);
            candidate = base_ip + table[cur_hash];
            table[cur_hash] = (int)(ip - base_ip);
            cur_bytes = input_bytes >> 24;
            BROTLI_CF_PREFETCH_R(candidate);
          }
          if (insert != 0) BW_EMIT_LITS_(next_emit, insert);
          if (BROTLI_PREDICT_TRUE(matched < 72)) {
            const BROTLI_BOOL same = TO_BROTLI_BOOL(distance == last_distance);
            last_distance = distance;
            EmitDistAndShortCopyFast(
                (size_t)distance, same, matched, s->tmp_depth,
                s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
          } else {
            if (distance == last_distance) {
              const uint32_t sym64 = BROTLI_UNALIGNED_LOAD32LE(&s->tmp_depth[64u << 2]);
              BW_PUT_RAW_(sym64 & 0xFFu, sym64 >> 8);
              ++s->cmd_histo[64];
            } else {
              EmitDistanceFast(
                  (size_t)distance, s->tmp_depth, s->cmd_histo,
                  &bw_pos, &bw_bit, &bit_buf);
              last_distance = distance;
            }
            EmitCopyLenLastDistanceFast(
                matched, s->tmp_depth, s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
          }
          BROTLI_LOG(("[CompressFragment] pos = %d distance = %d\n"
                      "[CompressFragment] pos = %d insert = %d copy = %d\n"
                      "[CompressFragment] pos = %d distance = %d\n",
                      (int)(base - base_ip), (int)distance,
                      (int)(base - base_ip) + 2, 0, (int)matched - 2,
                      (int)(base - base_ip) + 2, (int)distance));

          next_emit = ip;
          if (BROTLI_PREDICT_FALSE(ip >= ip_limit)) {
            BW_SYNC_();
            goto emit_remainder;
          }
        }

        while ((uint32_t)cur_bytes == BrotliUnalignedRead32(candidate) &&
               (uint8_t)(cur_bytes >> 32) == candidate[4]) {
          const uint8_t* base = ip;
          size_t matched;
          if (BROTLI_PREDICT_FALSE(ip - candidate > MAX_DISTANCE)) break;
          matched = 5 + FindMatchLengthFast(
              candidate + 5, ip + 5, (size_t)(input - ip) - 5);
          ip += matched;
          last_distance = (int)(base - candidate);  /* > 0 */
          BROTLI_DCHECK(0 == memcmp(base, candidate, matched));
          if (BROTLI_PREDICT_TRUE(ip < ip_limit)) {
            uint64_t input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 3);
            size_t prev_hash = HashBytes(input_bytes, shift);
            uint32_t cur_hash;
            table[prev_hash] = (int)(ip - base_ip - 3);
            prev_hash = HashBytesAtOffset1(input_bytes, shift);
            table[prev_hash] = (int)(ip - base_ip - 2);
            prev_hash = HashBytesAtOffset2(input_bytes, shift);
            table[prev_hash] = (int)(ip - base_ip - 1);
            cur_hash = HashBytesAtOffset3(input_bytes, shift);
            candidate = base_ip + table[cur_hash];
            table[cur_hash] = (int)(ip - base_ip);
            cur_bytes = input_bytes >> 24;
            BROTLI_CF_PREFETCH_R(candidate);
          }
          EmitCopyAndDistMergedFast(
              matched, (size_t)last_distance, s->tmp_depth,
              s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
          BROTLI_LOG(("[CompressFragment] pos = %d insert = %d copy = %d\n"
                      "[CompressFragment] pos = %d distance = %d\n",
                      (int)(base - base_ip), 0, (int)matched,
                      (int)(base - base_ip), (int)last_distance));

          next_emit = ip;
          if (BROTLI_PREDICT_FALSE(ip >= ip_limit)) {
            BW_SYNC_();
            goto emit_remainder;
          }
        }

      }

      next_bytes = BROTLI_UNALIGNED_LOAD64LE(++ip);
      next_hash = HashBytes(next_bytes, shift);
    }
#else
    size_t next_hash;
    for (next_hash = Hash(++ip, shift); ; ) {
      uint32_t skip = 32;
      const uint8_t* next_ip = ip;
      const uint8_t* candidate;
      BROTLI_DCHECK(next_emit < ip);
trawl:
      do {
        size_t hash = next_hash;
        uint32_t bytes_between_hash_lookups = skip++ >> 5;
        BROTLI_DCHECK(hash == Hash(next_ip, shift));
        ip = next_ip;
        next_ip = ip + bytes_between_hash_lookups;
        if (BROTLI_PREDICT_FALSE(next_ip > ip_limit)) {
          goto emit_remainder;
        }
        next_hash = Hash(next_ip, shift);
        candidate = ip - last_distance;
        if (IsMatch(ip, candidate)) {
          if (BROTLI_PREDICT_TRUE(candidate < ip)) {
            table[hash] = (int)(ip - base_ip);
            break;
          }
        }
        candidate = base_ip + table[hash];
        BROTLI_DCHECK(candidate >= base_ip);
        BROTLI_DCHECK(candidate < ip);

        table[hash] = (int)(ip - base_ip);
      } while (BROTLI_PREDICT_TRUE(!IsMatch(ip, candidate)));

      if (ip - candidate > MAX_DISTANCE) goto trawl;

      {
        const uint8_t* base = ip;
        size_t matched = 5 + FindMatchLengthWithLimit(
            candidate + 5, ip + 5, (size_t)(input - ip) - 5);
        int distance = (int)(base - candidate);  /* > 0 */
        size_t insert = (size_t)(base - next_emit);
        ip += matched;
        BROTLI_LOG(("[CompressFragment] pos = %d insert = %lu copy = %d\n",
                    (int)(next_emit - base_ip), (unsigned long)insert, 2));
        BROTLI_DCHECK(0 == memcmp(base, candidate, matched));
        if (BROTLI_PREDICT_TRUE(insert < 6210)) {
          EmitInsertLen(insert, s->cmd_depth, s->cmd_bits, s->cmd_histo,
                        storage_ix, storage);
        } else if (ShouldUseUncompressedMode(
            input - (uint32_t)blk_meta, next_emit, insert, (size_t)(blk_meta >> 32))) {
          EmitUncompressedMetaBlock(input - (uint32_t)blk_meta, base,
                                    (mlen_last >> 1) - 3u, storage_ix, storage);
          input_size += (size_t)(input - base);
          input = base;
          next_emit = input;
          goto next_block;
        } else {
          EmitLongInsertLen(insert, s->cmd_depth, s->cmd_bits, s->cmd_histo,
                            storage_ix, storage);
        }
        EmitLiterals(next_emit, insert, s->lit_depth, s->lit_bits,
                     storage_ix, storage);
        if (distance == last_distance) {
          BrotliWriteBits(s->cmd_depth[64], s->cmd_bits[64],
                          storage_ix, storage);
          ++s->cmd_histo[64];
        } else {
          EmitDistance((size_t)distance, s->cmd_depth, s->cmd_bits,
                       s->cmd_histo, storage_ix, storage);
          last_distance = distance;
        }
        EmitCopyLenLastDistance(matched, s->cmd_depth, s->cmd_bits,
                                s->cmd_histo, storage_ix, storage);
        BROTLI_LOG(("[CompressFragment] pos = %d distance = %d\n"
                    "[CompressFragment] pos = %d insert = %d copy = %d\n"
                    "[CompressFragment] pos = %d distance = %d\n",
                    (int)(base - base_ip), (int)distance,
                    (int)(base - base_ip) + 2, 0, (int)matched - 2,
                    (int)(base - base_ip) + 2, (int)distance));

        next_emit = ip;
        if (BROTLI_PREDICT_FALSE(ip >= ip_limit)) {
          goto emit_remainder;
        }
        {
          uint64_t input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 3);
          uint32_t prev_hash = HashBytesAtOffset(input_bytes, 0, shift);
          uint32_t cur_hash = HashBytesAtOffset(input_bytes, 3, shift);
          table[prev_hash] = (int)(ip - base_ip - 3);
          prev_hash = HashBytesAtOffset(input_bytes, 1, shift);
          table[prev_hash] = (int)(ip - base_ip - 2);
          prev_hash = HashBytesAtOffset(input_bytes, 2, shift);
          table[prev_hash] = (int)(ip - base_ip - 1);

          candidate = base_ip + table[cur_hash];
          table[cur_hash] = (int)(ip - base_ip);
        }
      }

      while (IsMatch(ip, candidate)) {
        const uint8_t* base = ip;
        size_t matched = 5 + FindMatchLengthWithLimit(
            candidate + 5, ip + 5, (size_t)(input - ip) - 5);
        if (ip - candidate > MAX_DISTANCE) break;
        ip += matched;
        last_distance = (int)(base - candidate);  /* > 0 */
        BROTLI_DCHECK(0 == memcmp(base, candidate, matched));
        EmitCopyLen(matched, s->cmd_depth, s->cmd_bits, s->cmd_histo,
                    storage_ix, storage);
        EmitDistance((size_t)last_distance, s->cmd_depth, s->cmd_bits,
                     s->cmd_histo, storage_ix, storage);
        BROTLI_LOG(("[CompressFragment] pos = %d insert = %d copy = %d\n"
                    "[CompressFragment] pos = %d distance = %d\n",
                    (int)(base - base_ip), 0, (int)matched,
                    (int)(base - base_ip), (int)last_distance));

        next_emit = ip;
        if (BROTLI_PREDICT_FALSE(ip >= ip_limit)) {
          goto emit_remainder;
        }
        {
          uint64_t input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 3);
          uint32_t prev_hash = HashBytesAtOffset(input_bytes, 0, shift);
          uint32_t cur_hash = HashBytesAtOffset(input_bytes, 3, shift);
          table[prev_hash] = (int)(ip - base_ip - 3);
          prev_hash = HashBytesAtOffset(input_bytes, 1, shift);
          table[prev_hash] = (int)(ip - base_ip - 2);
          prev_hash = HashBytesAtOffset(input_bytes, 2, shift);
          table[prev_hash] = (int)(ip - base_ip - 1);

          candidate = base_ip + table[cur_hash];
          table[cur_hash] = (int)(ip - base_ip);
        }
      }

      next_hash = Hash(++ip, shift);
    }
#endif
  }

 emit_remainder:
  BROTLI_DCHECK(next_emit <= input);
  block_size = BROTLI_MIN(size_t, input_size, kMergeBlockSize);

  if (input_size > 0 &&
      (uint32_t)blk_meta + block_size <= (1 << 20) &&
      ShouldMergeBlock(s, input, block_size)) {
    BROTLI_DCHECK((uint32_t)blk_meta > (1 << 16));
    blk_meta += (uint32_t)block_size;
    UpdateBits(20, (uint32_t)blk_meta - 1u, mlen_last >> 1, storage);
    goto emit_commands;
  }

  if (next_emit < input) {
    const size_t insert = (size_t)(input - next_emit);
    const uint8_t* const mb_start = input - (uint32_t)blk_meta;
    BROTLI_LOG(("[CompressFragment] pos = %d insert = %lu copy = %d\n",
                (int)(next_emit - base_ip), (unsigned long)insert, 2));
#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)
    if (BROTLI_PREDICT_TRUE(insert < 6210)) {
      uint8_t* bw_pos;
      uint32_t bw_bit;
      uint64_t bit_buf;
      BW_LOAD_();
      EmitInsertLenFast(
          insert, s->tmp_depth, s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
      BW_EMIT_LITS_(next_emit, insert);
      BW_SYNC_();
    } else if (ShouldUseUncompressedMode(mb_start, next_emit, insert,
                                         (size_t)(blk_meta >> 32))) {
      EmitUncompressedMetaBlock(mb_start, input, (mlen_last >> 1) - 3u,
                                storage_ix, storage);
    } else {
      uint8_t* bw_pos;
      uint32_t bw_bit;
      uint64_t bit_buf;
      BW_LOAD_();
      EmitLongInsertLenFast(
          insert, s->tmp_depth, s->cmd_histo, &bw_pos, &bw_bit, &bit_buf);
      BW_EMIT_LITS_(next_emit, insert);
      BW_SYNC_();
    }
#else
    if (BROTLI_PREDICT_TRUE(insert < 6210)) {
      EmitInsertLen(insert, s->cmd_depth, s->cmd_bits, s->cmd_histo,
                    storage_ix, storage);
      EmitLiterals(next_emit, insert, s->lit_depth, s->lit_bits,
                   storage_ix, storage);
    } else if (ShouldUseUncompressedMode(mb_start, next_emit, insert,
                                         (size_t)(blk_meta >> 32))) {
      EmitUncompressedMetaBlock(mb_start, input, (mlen_last >> 1) - 3u,
                                storage_ix, storage);
    } else {
      EmitLongInsertLen(insert, s->cmd_depth, s->cmd_bits, s->cmd_histo,
                        storage_ix, storage);
      EmitLiterals(next_emit, insert, s->lit_depth, s->lit_bits,
                   storage_ix, storage);
    }
#endif
  }
  next_emit = input;

next_block:
  if (input_size > 0) {
    block_size = BROTLI_MIN(size_t, input_size, kFirstBlockSize);
    mlen_last = ((*storage_ix + 3u) << 1) | (mlen_last & 1u);
    BrotliStoreMetaBlockHeader(block_size, 0, storage_ix, storage);
    BrotliWriteBits(13, 0, storage_ix, storage);
    blk_meta = ((uint64_t)BuildAndStoreLiteralPrefixCode(
        s, input, block_size, s->lit_depth, s->lit_bits, storage_ix, storage) << 32) |
        (uint32_t)block_size;
    BuildAndStoreCommandPrefixCode(s, storage_ix, storage);
    goto emit_commands;
  }

  if (!(mlen_last & 1u)) {
    s->cmd_code[0] = 0;
    s->cmd_code_numbits = 0;
    BuildAndStoreCommandPrefixCode(s, &s->cmd_code_numbits, s->cmd_code);
  }

#if (BROTLI_64_BITS) && (BROTLI_LITTLE_ENDIAN)
#undef BW_LOAD_
#undef BW_PUT_RAW_
#undef BW_EMIT_LITS_
#undef BW_SYNC_
#endif
}

#define FOR_TABLE_BITS_(X) X(9) X(11) X(13) X(15)

#define BAKE_METHOD_PARAM_(B) \
static BROTLI_NOINLINE void BrotliCompressFragmentFastImpl ## B(             \
    BrotliOnePassArena* s, const uint8_t* input, size_t input_size,          \
    BROTLI_BOOL is_last, int* table, size_t* storage_ix, uint8_t* storage) { \
  BrotliCompressFragmentFastImpl(s, input, input_size, is_last, table, B,    \
      storage_ix, storage);                                                  \
}
FOR_TABLE_BITS_(BAKE_METHOD_PARAM_)
#undef BAKE_METHOD_PARAM_

void BrotliCompressFragmentFast(
    BrotliOnePassArena* s, const uint8_t* input, size_t input_size,
    BROTLI_BOOL is_last, int* table, size_t table_size,
    size_t* storage_ix, uint8_t* storage) {
  const size_t initial_storage_ix = *storage_ix;
  const size_t table_bits = Log2FloorNonZero(table_size);

  if (input_size == 0) {
    BROTLI_DCHECK(is_last);
    BrotliWriteBits(1, 1, storage_ix, storage);  /* islast */
    BrotliWriteBits(1, 1, storage_ix, storage);  /* isempty */
    *storage_ix = (*storage_ix + 7u) & ~7u;
    return;
  }

  switch (table_bits) {
#define CASE_(B)                                                     \
    case B:                                                          \
      BrotliCompressFragmentFastImpl ## B(                           \
          s, input, input_size, is_last, table, storage_ix, storage);\
      break;
    FOR_TABLE_BITS_(CASE_)
#undef CASE_
    default: BROTLI_DCHECK(0); break;
  }

  if (*storage_ix - initial_storage_ix > 31 + (input_size << 3)) {
    EmitUncompressedMetaBlock(input, input + input_size, initial_storage_ix,
                              storage_ix, storage);
  }

  if (is_last) {
    BrotliWriteBits(1, 1, storage_ix, storage);  /* islast */
    BrotliWriteBits(1, 1, storage_ix, storage);  /* isempty */
    *storage_ix = (*storage_ix + 7u) & ~7u;
  }
}

#undef BROTLI_CF_PREFETCH_R
#undef BROTLI_CF_PREFETCH_W
#undef BROTLI_BW_MASK56
#undef FOR_TABLE_BITS_

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
