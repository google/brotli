/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Function to skip hopeless candidates in hash buckets. */

#ifndef BROTLI_ENC_FIND_CANDIDATE_H_
#define BROTLI_ENC_FIND_CANDIDATE_H_

#include "common/platform.h"

#if defined(BROTLI_TARGET_NEON) && defined(BROTLI_TARGET_ARMV8_64) && \
    BROTLI_LITTLE_ENDIAN && BROTLI_GNUC_HAS_BUILTIN(__builtin_clz, 3, 4, 0)
#include <arm_neon.h>
#define BROTLI_TAG_SCAN 1
#elif defined(BROTLI_TARGET_SSE2) && BROTLI_64_BITS && \
    BROTLI_GNUC_HAS_BUILTIN(__builtin_clz, 3, 4, 0)
#include <emmintrin.h>
#define BROTLI_TAG_SCAN 1
#elif BROTLI_BYTES_IN_WORD
#define BROTLI_TAG_SCAN 1
#else
#define BROTLI_TAG_SCAN 0
#endif

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

/* Longest match for which it is OK to look past the edge of the ring-buffer:
   the beginning of the data is mirrored there for at least 1 << 16 bytes. */
#define BROTLI_MAX_LEN_FOR_CANDIDATE_SCAN (1u << 15)

/* Walks |bucket| down from |it| until 4 bytes at |tail| + (item & |mask|) are
   equal to |tail4|. Items are positions; newer ones have greater index.

   Returns index + 1 of the item found, or |down| if there are no more items
   that are not older than |min_pos|.

   It is deliberately scalar: matches are frequent among the first items, and
   testing several items per branch (NEON / ccmp) turned out to be slower. */
static BROTLI_INLINE size_t FindNextCandidate(
    const uint32_t* BROTLI_RESTRICT bucket, size_t it, size_t down,
    size_t block_mask, const uint8_t* BROTLI_RESTRICT tail, uint32_t tail4,
    uint32_t mask, uint32_t min_pos) {
  /* Unrolled: age and edge are tested once per 4 items; pays off only when
     buckets are big. */
  while (block_mask >= 127 && it >= down + 4) {
    const size_t top = (it - 1) & block_mask;
    const uint32_t* BROTLI_RESTRICT item = bucket + top;
    if (BROTLI_PREDICT_FALSE(top < 3)) break;
    if (BROTLI_PREDICT_FALSE(item[-3] < min_pos)) break;
    if (BrotliUnalignedRead32(tail + (item[0] & mask)) == tail4) return it;
    if (BrotliUnalignedRead32(tail + (item[-1] & mask)) == tail4) return it - 1;
    if (BrotliUnalignedRead32(tail + (item[-2] & mask)) == tail4) return it - 2;
    if (BrotliUnalignedRead32(tail + (item[-3] & mask)) == tail4) return it - 3;
    it -= 4;
  }
  for (; it > down; --it) {
    const uint32_t pos = bucket[(it - 1) & block_mask];
    if (BROTLI_PREDICT_FALSE(pos < min_pos)) return down;
    if (BrotliUnalignedRead32(tail + (pos & mask)) == tail4) return it;
  }
  return down;
}

#if BROTLI_TAG_SCAN
#if BROTLI_BYTES_IN_WORD
static BROTLI_INLINE uint64_t TagMask64C(const uint8_t* tags, uint8_t tag) {
  const uint64_t t = BROTLI_SPLAT_BYTE(tag);
  uint64_t result = 0;
  size_t i;
  for (i = 0; i < 64; i += 8) {
    result |= (uint64_t)BrotliZeroByteMask(
        BrotliUnalignedRead64(tags + i) ^ t) << i;
  }
  return result;
}
#endif

/* Bit i of the result is set if tags[i] == tag. */
static BROTLI_INLINE uint64_t TagMask64(const uint8_t* tags, uint8_t tag) {
#if defined(BROTLI_TARGET_NEON) && defined(BROTLI_TARGET_ARMV8_64)
  static const uint8_t kBit[16] = {
      1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  const uint8x16_t bit = vld1q_u8(kBit);
  const uint8x16_t t = vdupq_n_u8(tag);
#define BROTLI_TAGS_16(I) \
  vandq_u8(bit, vceqq_u8(vld1q_u8(tags + 16 * (I)), t))
  uint8x16_t sum = vpaddq_u8(vpaddq_u8(BROTLI_TAGS_16(0), BROTLI_TAGS_16(1)),
                             vpaddq_u8(BROTLI_TAGS_16(2), BROTLI_TAGS_16(3)));
#undef BROTLI_TAGS_16
  sum = vpaddq_u8(sum, sum);
  return vgetq_lane_u64(vreinterpretq_u64_u8(sum), 0);
#elif defined(BROTLI_TARGET_SSE2)
  const __m128i t = _mm_set1_epi8((char)tag);
#define BROTLI_TAGS_16(I)                                                   \
  ((uint64_t)(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(t, _mm_loadu_si128( \
      (const __m128i*)(const void*)(tags + 16 * (I))))) << (16 * (I)))
  return BROTLI_TAGS_16(0) | BROTLI_TAGS_16(1) | BROTLI_TAGS_16(2) |
      BROTLI_TAGS_16(3);
#undef BROTLI_TAGS_16
#else
  return TagMask64C(tags, tag);
#endif
}

typedef struct TagScan {
  uint64_t matches;  /* tags of the current 64 items that are still to visit */
  size_t base;       /* the first of those items */
} TagScan;

/* Same as FindNextCandidate, but does not touch items with other tags.
   |scan| has to be {0, (|it| + 63) & ~63} initially, and |it| the same in all
   calls. REQUIRES: size of the bucket is a multiple of 64. */
static BROTLI_INLINE size_t FindNextTaggedCandidate(
    TagScan* scan, const uint8_t* BROTLI_RESTRICT tags, uint8_t tag,
    const uint32_t* BROTLI_RESTRICT bucket, size_t it, size_t down,
    size_t block_mask, const uint8_t* BROTLI_RESTRICT tail, uint32_t tail4,
    uint32_t mask, uint32_t min_pos) {
  uint64_t matches = scan->matches;
  size_t base = scan->base;
  for (;;) {
    const uint32_t* BROTLI_RESTRICT items = bucket + (base & block_mask);
    while (matches != 0) {
      const size_t bit = 63u ^ (size_t)__builtin_clzll(matches);
      const uint32_t pos = items[bit];
      matches ^= (uint64_t)1 << bit;
      if (BROTLI_PREDICT_FALSE(pos < min_pos)) return down;
      if (BrotliUnalignedRead32(tail + (pos & mask)) == tail4) {
        scan->matches = matches;
        scan->base = base;
        return base + bit + 1;
      }
    }
    if (base <= down) return down;
    base -= 64;
    matches = TagMask64(tags + (base & block_mask), tag);
    if (it - base < 64) matches &= ((uint64_t)1 << (it - base)) - 1;
    if (base < down) matches &= ~(uint64_t)0 << (down - base);
  }
}
#endif  /* BROTLI_TAG_SCAN */

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif

#endif  /* BROTLI_ENC_FIND_CANDIDATE_H_ */
