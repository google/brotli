/* Copyright 2025 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

#ifndef THIRD_PARTY_BROTLI_ENC_MATCHING_TAG_MASK_H_
#define THIRD_PARTY_BROTLI_ENC_MATCHING_TAG_MASK_H_

#include "common/platform.h"

#if !defined(BROTLI_BUILD_PORTABLE) && \
    !BROTLI_HAS_FEATURE(memory_sanitizer) && !defined(__SANITIZE_MEMORY__)
#if defined(__SSE2__) || defined(_M_AMD64) || \
    (defined(_M_IX86) && defined(_M_IX86_FP) && (_M_IX86_FP >= 2))
#define SUPPORTS_SSE_2
#if defined(__AVX2__)
#define BROTLI_SUPPORTS_AVX2
#endif
#endif
#endif

#if defined(SUPPORTS_SSE_2)
#include <immintrin.h>
#endif

#if !defined(SUPPORTS_SSE_2)
static BROTLI_INLINE uint64_t GetMatchingTagMaskScalar(
    size_t chunk_count, const uint8_t tag,
    const uint8_t* BROTLI_RESTRICT tag_bucket, const size_t head) {
  uint64_t matches = 0;
  const size_t total = chunk_count * 16u;
  size_t i;
  if (BROTLI_PREDICT_FALSE(total == 0 || total > 64u)) return 0;
  for (i = 0; i < total; ++i) {
    if (tag_bucket[(head + i) & (total - 1u)] == tag) {
      matches |= (uint64_t)1 << i;
    }
  }
  return matches;
}
#endif

static BROTLI_INLINE uint32_t GetMatchingTagMask16(
    const uint8_t tag, const uint8_t* BROTLI_RESTRICT tag_bucket,
    const size_t head) {
#if defined(SUPPORTS_SSE_2)
  const __m128i comparison_mask = _mm_set1_epi8((char)tag);
  const __m128i chunk =
      _mm_loadu_si128((const __m128i*)(const void*)tag_bucket);
  const uint16_t equal_mask =
      (uint16_t)_mm_movemask_epi8(_mm_cmpeq_epi8(chunk, comparison_mask));
  return (uint32_t)BrotliRotateRight16(equal_mask, head);
#else
  return (uint32_t)GetMatchingTagMaskScalar(1, tag, tag_bucket, head);
#endif
}

static BROTLI_INLINE uint32_t GetMatchingTagMask32(
    const uint8_t tag, const uint8_t* BROTLI_RESTRICT tag_bucket,
    const size_t head) {
#if defined(BROTLI_SUPPORTS_AVX2)
  const __m256i comparison_mask = _mm256_set1_epi8((char)tag);
  const __m256i chunk =
      _mm256_loadu_si256((const __m256i*)(const void*)tag_bucket);
  const uint32_t equal_mask =
      (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(chunk, comparison_mask));
  return BrotliRotateRight32(equal_mask, head);
#elif defined(SUPPORTS_SSE_2)
  const __m128i comparison_mask = _mm_set1_epi8((char)tag);
  const __m128i c0 =
      _mm_loadu_si128((const __m128i*)(const void*)tag_bucket);
  const __m128i c1 =
      _mm_loadu_si128((const __m128i*)(const void*)(tag_bucket + 16));
  const uint32_t equal_mask =
      (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(c0, comparison_mask)) |
      ((uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(c1, comparison_mask)) << 16);
  return BrotliRotateRight32(equal_mask, head);
#else
  return (uint32_t)GetMatchingTagMaskScalar(2, tag, tag_bucket, head);
#endif
}

static BROTLI_INLINE uint64_t GetMatchingTagMask64(
    const uint8_t tag, const uint8_t* BROTLI_RESTRICT tag_bucket,
    const size_t head) {
#if defined(BROTLI_SUPPORTS_AVX2)
  const __m256i comparison_mask = _mm256_set1_epi8((char)tag);
  const __m256i c0 =
      _mm256_loadu_si256((const __m256i*)(const void*)tag_bucket);
  const __m256i c1 =
      _mm256_loadu_si256((const __m256i*)(const void*)(tag_bucket + 32));
  const uint64_t lo = (uint64_t)(uint32_t)_mm256_movemask_epi8(
      _mm256_cmpeq_epi8(c0, comparison_mask));
  const uint64_t hi = (uint64_t)(uint32_t)_mm256_movemask_epi8(
      _mm256_cmpeq_epi8(c1, comparison_mask));
  return BrotliRotateRight64(lo | (hi << 32), head);
#elif defined(SUPPORTS_SSE_2)
  const __m128i comparison_mask = _mm_set1_epi8((char)tag);
  const __m128i c0 =
      _mm_loadu_si128((const __m128i*)(const void*)tag_bucket);
  const __m128i c1 =
      _mm_loadu_si128((const __m128i*)(const void*)(tag_bucket + 16));
  const __m128i c2 =
      _mm_loadu_si128((const __m128i*)(const void*)(tag_bucket + 32));
  const __m128i c3 =
      _mm_loadu_si128((const __m128i*)(const void*)(tag_bucket + 48));
  const uint32_t lo =
      (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(c0, comparison_mask)) |
      ((uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(c1, comparison_mask)) << 16);
  const uint32_t hi =
      (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(c2, comparison_mask)) |
      ((uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(c3, comparison_mask)) << 16);
  return BrotliRotateRight64((uint64_t)lo | ((uint64_t)hi << 32), head);
#else
  return GetMatchingTagMaskScalar(4, tag, tag_bucket, head);
#endif
}

/* Finds the positions of matching tags in a ringbuffer of (16 * chunk_count)
   elements, ordered from `head` to `head + 16 * chunk_count`.
   Only chunk_counts of 1, 2, or 4 are supported. */
static BROTLI_INLINE uint64_t GetMatchingTagMask(
    size_t chunk_count, const uint8_t tag,
    const uint8_t* BROTLI_RESTRICT tag_bucket, const size_t head) {
  if (chunk_count == 1) {
    return (uint64_t)GetMatchingTagMask16(tag, tag_bucket, head);
  } else if (chunk_count == 2) {
    return (uint64_t)GetMatchingTagMask32(tag, tag_bucket, head);
  } else if (chunk_count == 4) {
    return GetMatchingTagMask64(tag, tag_bucket, head);
  } else {
    BROTLI_DCHECK(BROTLI_FALSE);
    return 0;
  }
}

#undef BROTLI_SUPPORTS_AVX2
#undef SUPPORTS_SSE_2

#endif  /* THIRD_PARTY_BROTLI_ENC_MATCHING_TAG_MASK_H_ */
