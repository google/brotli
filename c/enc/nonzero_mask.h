/* Copyright 2025 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Function to locate non-zero items of a histogram. */

#ifndef BROTLI_ENC_NONZERO_MASK_H_
#define BROTLI_ENC_NONZERO_MASK_H_

#include "common/platform.h"

#if defined(BROTLI_TARGET_NEON) && defined(BROTLI_TARGET_ARMV8_64) && \
    BROTLI_LITTLE_ENDIAN
#include <arm_neon.h>
#define BROTLI_NONZERO_MASK_NEON 1
#else
#define BROTLI_NONZERO_MASK_NEON 0
#endif

#if defined(BROTLI_TARGET_SSE2)
#include <emmintrin.h>
#endif

/* Without vectors it is faster to look at the items one by one. */
#if BROTLI_NONZERO_MASK_NEON || defined(BROTLI_TARGET_SSE2)
#define BROTLI_NONZERO_MASK_FAST 1
#else
#define BROTLI_NONZERO_MASK_FAST 0
#endif

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

/* Bit I of result is set, if data[I] is not zero. REQUIRES: size <= 64 */
static BROTLI_INLINE uint64_t NonZeroMaskC(const uint32_t* data, size_t size) {
  uint64_t result = 0;
  size_t i;
  for (i = 0; i < size; ++i) {
    result |= (uint64_t)(data[i] != 0) << i;
  }
  return result;
}

#if BROTLI_NONZERO_MASK_NEON
static BROTLI_INLINE uint8x16_t NonZeroMask16Neon(
    const uint32_t* data, uint8x16_t bit) {
  const uint8x16_t is_zero = vuzp1q_u8(
      vreinterpretq_u8_u16(vuzp1q_u16(
          vreinterpretq_u16_u32(vceqzq_u32(vld1q_u32(data))),
          vreinterpretq_u16_u32(vceqzq_u32(vld1q_u32(data + 4))))),
      vreinterpretq_u8_u16(vuzp1q_u16(
          vreinterpretq_u16_u32(vceqzq_u32(vld1q_u32(data + 8))),
          vreinterpretq_u16_u32(vceqzq_u32(vld1q_u32(data + 12))))));
  return vbicq_u8(bit, is_zero);
}

static BROTLI_INLINE uint64_t NonZeroMask(const uint32_t* data, size_t size) {
  static const uint8_t kBit[16] = {
      1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  if (size == 64) {
    const uint8x16_t bit = vld1q_u8(kBit);
    uint8x16_t m = vpaddq_u8(
        vpaddq_u8(NonZeroMask16Neon(data, bit),
                  NonZeroMask16Neon(data + 16, bit)),
        vpaddq_u8(NonZeroMask16Neon(data + 32, bit),
                  NonZeroMask16Neon(data + 48, bit)));
    m = vpaddq_u8(m, m);
    return vgetq_lane_u64(vreinterpretq_u64_u8(m), 0);
  }
  return NonZeroMaskC(data, size);
}
#elif defined(BROTLI_TARGET_SSE2)
static BROTLI_INLINE uint64_t NonZeroMask(const uint32_t* data, size_t size) {
  if (size == 64) {
    const __m128i zero = _mm_setzero_si128();
    uint64_t is_zero = 0;
    size_t i;
    for (i = 0; i < 64; i += 16) {
      const __m128i* p = (const __m128i*)(const void*)&data[i];
      const __m128i x0 = _mm_packs_epi32(
          _mm_cmpeq_epi32(_mm_loadu_si128(p), zero),
          _mm_cmpeq_epi32(_mm_loadu_si128(p + 1), zero));
      const __m128i x1 = _mm_packs_epi32(
          _mm_cmpeq_epi32(_mm_loadu_si128(p + 2), zero),
          _mm_cmpeq_epi32(_mm_loadu_si128(p + 3), zero));
      is_zero |=
          (uint64_t)(uint32_t)_mm_movemask_epi8(_mm_packs_epi16(x0, x1)) << i;
    }
    return ~is_zero;
  }
  return NonZeroMaskC(data, size);
}
#else
#define NonZeroMask NonZeroMaskC
#endif

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif

#endif  /* BROTLI_ENC_NONZERO_MASK_H_ */
