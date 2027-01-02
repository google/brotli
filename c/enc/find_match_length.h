/* Copyright 2010 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Function to find maximal matching prefixes of strings. */

#ifndef BROTLI_ENC_FIND_MATCH_LENGTH_H_
#define BROTLI_ENC_FIND_MATCH_LENGTH_H_

#include "common/platform.h"

#if defined(__AVX2__) && defined(__x86_64__) && \
    (defined(__GNUC__) || defined(__clang__)) && \
    !defined(BROTLI_BUILD_PORTABLE) && \
    defined(BROTLI_TZCNT64) && BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
#include <immintrin.h>
#define BROTLI_FIND_MATCH_AVX2 1
#else
#define BROTLI_FIND_MATCH_AVX2 0
#endif

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

/* Separate implementation for little-endian 64-bit targets, for speed. */
#if defined(BROTLI_TZCNT64) && BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
#if BROTLI_FIND_MATCH_AVX2
static BROTLI_INLINE size_t FindMatchLengthWithLimit(const uint8_t* s1,
                                                     const uint8_t* s2,
                                                     size_t limit) {
  size_t matched = 0u;
  if (BROTLI_PREDICT_TRUE(limit >= 8u)) {
    uint64_t x = BROTLI_UNALIGNED_LOAD64LE(s2) ^
                 BROTLI_UNALIGNED_LOAD64LE(s1);
    if (BROTLI_PREDICT_TRUE(x != 0)) {
      return (size_t)BROTLI_TZCNT64(x) >> 3;
    }
    matched = 8u;
    while (limit - matched >= 32u) {
      __m256i v1 = _mm256_loadu_si256(
          (const __m256i*)(const void*)(s1 + matched));
      __m256i v2 = _mm256_loadu_si256(
          (const __m256i*)(const void*)(s2 + matched));
      uint32_t eq = (uint32_t)_mm256_movemask_epi8(
          _mm256_cmpeq_epi8(v1, v2));
      uint32_t neq = ~eq;
      if (neq != 0u) {
        return matched + (size_t)__builtin_ctz(neq);
      }
      matched += 32u;
    }
    while (limit - matched >= 8u) {
      x = BROTLI_UNALIGNED_LOAD64LE(s2 + matched) ^
          BROTLI_UNALIGNED_LOAD64LE(s1 + matched);
      if (x != 0) {
        return matched + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      matched += 8u;
    }
    if (matched < limit) {
      size_t tail_off = limit - 8u;
      x = BROTLI_UNALIGNED_LOAD64LE(s2 + tail_off) ^
          BROTLI_UNALIGNED_LOAD64LE(s1 + tail_off);
      if (x != 0) {
        return tail_off + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
    }
    return limit;
  }
  while (matched < limit && s1[matched] == s2[matched]) {
    ++matched;
  }
  return matched;
}
#else
static BROTLI_INLINE size_t FindMatchLengthWithLimit(const uint8_t* s1,
                                                     const uint8_t* s2,
                                                     size_t limit) {
  const uint8_t *s1_orig = s1;
  for (; limit >= 8; limit -= 8) {
    uint64_t x = BROTLI_UNALIGNED_LOAD64LE(s2) ^
                 BROTLI_UNALIGNED_LOAD64LE(s1);
    s2 += 8;
    if (x != 0) {
      size_t matching_bits = (size_t)BROTLI_TZCNT64(x);
      return (size_t)(s1 - s1_orig) + (matching_bits >> 3);
    }
    s1 += 8;
  }
  while (limit && *s1 == *s2) {
    limit--;
    ++s2;
    ++s1;
  }
  return (size_t)(s1 - s1_orig);
}
#endif
#else
static BROTLI_INLINE size_t FindMatchLengthWithLimit(const uint8_t* s1,
                                                     const uint8_t* s2,
                                                     size_t limit) {
  size_t matched = 0;
  const uint8_t* s2_limit = s2 + limit;
  const uint8_t* s2_ptr = s2;
  /* Find out how long the match is. We loop over the data 32 bits at a
     time until we find a 32-bit block that doesn't match; then we find
     the first non-matching bit and use that to calculate the total
     length of the match. */
  while (s2_ptr <= s2_limit - 4 &&
         BrotliUnalignedRead32(s2_ptr) ==
         BrotliUnalignedRead32(s1 + matched)) {
    s2_ptr += 4;
    matched += 4;
  }
  while ((s2_ptr < s2_limit) && (s1[matched] == *s2_ptr)) {
    ++s2_ptr;
    ++matched;
  }
  return matched;
}
#endif

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif

#endif  /* BROTLI_ENC_FIND_MATCH_LENGTH_H_ */
