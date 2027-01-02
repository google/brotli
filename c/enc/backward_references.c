/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Function to find backward reference copies. */

#include "backward_references.h"

#include "common/constants.h"
#include "common/context.h"
#include "common/platform.h"
#include "command.h"
#include "compound_dictionary.h"
#include "encoder_dict.h"
#include "hash.h"
#include "params.h"
#include "quality.h"  /* IWYU pragma: keep for inc */

BROTLI_INTERNAL const BROTLI_MODEL("small")
    uint8_t kIsBase64[256] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 1, /* 43 '+', 47 '/' (45 '-' is 0) */
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, /* 48-57 '0'-'9' (61 '='
                                                           is 0) */
        0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* 65-79 'A'-'O' */
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, /* 80-90 'P'-'Z' */
        0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* 97-111 'a'-'o' */
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, /* 112-122 'p'-'z' */
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static const size_t kBase64TriggerLen = 8;

static BROTLI_INLINE BROTLI_BOOL IsBase64Char(uint8_t c) {
  return TO_BROTLI_BOOL(kIsBase64[c]);
}

static const uint64_t kBase64Trigger64 =
    BROTLI_MAKE_UINT64_T(0x2C343665u, 0x7361623Bu);

static BROTLI_INLINE BROTLI_BOOL MatchTrigger(const uint8_t* ringbuffer,
                                              size_t mask, size_t pos) {
  uint64_t trigger = kBase64Trigger64;
  size_t i;
  for (i = 0; i < kBase64TriggerLen; ++i) {
    if (ringbuffer[(pos + i) & mask] != (uint8_t)trigger) return BROTLI_FALSE;
    trigger >>= 8;
  }
  return BROTLI_TRUE;
}

static size_t FindNextBase64Trigger(const uint8_t* ringbuffer, size_t mask,
                                    size_t pos, size_t end) {
  while (pos + kBase64TriggerLen <= end) {
    size_t ringbuffer_size = mask + 1;
    size_t pos_index = pos & mask;
    size_t contiguous_len = ringbuffer_size - pos_index;
    size_t max_scan_len = end - pos;
    size_t scan_len = BROTLI_MIN(size_t, contiguous_len, max_scan_len);

    const uint8_t* p =
        (const uint8_t*)memchr(&ringbuffer[pos_index], ';', scan_len);
    if (p != NULL) {
      size_t offset = (size_t)(p - &ringbuffer[pos_index]);
      if (offset + kBase64TriggerLen <= scan_len) {
        if (BROTLI_UNALIGNED_LOAD64LE(p) == kBase64Trigger64) {
          return pos + offset;
        }
      } else if (pos + offset + kBase64TriggerLen <= end) {
        if (MatchTrigger(ringbuffer, mask, pos + offset)) {
          return pos + offset;
        }
      } else {
        return end;
      }
      pos += offset + 1;
    } else {
      pos += scan_len;
    }
  }
  return end;
}

static BROTLI_INLINE BROTLI_BOOL CompareRingbuffer(
    const uint8_t* ringbuffer, size_t mask,
    size_t pos1, size_t pos2, size_t len) {
  size_t idx1 = pos1 & mask;
  size_t idx2 = pos2 & mask;
  if (idx1 + len <= mask + 1 && idx2 + len <= mask + 1) {
    return TO_BROTLI_BOOL(
        memcmp(&ringbuffer[idx1], &ringbuffer[idx2], len) == 0);
  }
  while (len > 0) {
    size_t chunk1 = mask + 1 - (pos1 & mask);
    size_t chunk2 = mask + 1 - (pos2 & mask);
    size_t chunk = BROTLI_MIN(size_t, len, BROTLI_MIN(size_t, chunk1, chunk2));
    if (memcmp(&ringbuffer[pos1 & mask], &ringbuffer[pos2 & mask], chunk) != 0) {
      return BROTLI_FALSE;
    }
    pos1 += chunk;
    pos2 += chunk;
    len -= chunk;
  }
  return BROTLI_TRUE;
}

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

static BROTLI_INLINE size_t ComputeDistanceCode(
    size_t distance, size_t max_distance, const int* dist_cache) {
  if (BROTLI_PREDICT_TRUE(distance <= max_distance)) {
    const size_t dc0 = (size_t)dist_cache[0];
    if (distance == dc0) {
      return 0;
    } else {
      const size_t dc1 = (size_t)dist_cache[1];
      const size_t distance_plus_3 = distance + 3;
      const size_t offset0 = distance_plus_3 - dc0;
      const size_t offset1 = distance_plus_3 - dc1;
      size_t code = distance + BROTLI_NUM_DISTANCE_SHORT_CODES - 1;
      if (distance == (size_t)dist_cache[3]) code = 3;
      if (distance == (size_t)dist_cache[2]) code = 2;
      if (offset1 < 7) {
        code = (0xFDB1ACEu >> ((offset1 & 7u) * 4u)) & 0xFu;
      }
      if (offset0 < 7) {
        code = (0x9750468u >> ((offset0 & 7u) * 4u)) & 0xFu;
      }
      if (distance == dc1) code = 1;
      return code;
    }
  }
  return distance + BROTLI_NUM_DISTANCE_SHORT_CODES - 1;
}

static BROTLI_INLINE void GetLengthCodeFast(
    size_t insertlen, size_t copylen, BROTLI_BOOL use_last_distance,
    uint16_t* BROTLI_RESTRICT code) {
  if (BROTLI_PREDICT_TRUE((insertlen < 6u) & ((copylen - 2u) < 8u))) {
    *code = (uint16_t)((copylen - 2u) | (insertlen << 3u) |
                       (use_last_distance ? 0u : 128u));
  } else {
    GetLengthCode(insertlen, copylen, use_last_distance, code);
  }
}

static BROTLI_INLINE void InitCommandDefaultDist(
    Command* BROTLI_RESTRICT self,
    const BrotliDistanceParams* BROTLI_RESTRICT dist,
    size_t insertlen, size_t copylen, int copylen_code_delta,
    size_t distance_code) {
  const uint32_t delta = (uint8_t)((int8_t)copylen_code_delta);
  const size_t copylen_code = (size_t)((int)copylen + copylen_code_delta);
  self->insert_len_ = (uint32_t)insertlen;
  self->copy_len_ = (uint32_t)(copylen | (delta << 25));
  if (distance_code == 0) {
    self->dist_prefix_ = 0;
    self->dist_extra_ = 0;
    GetLengthCodeFast(insertlen, copylen_code, BROTLI_TRUE, &self->cmd_prefix_);
  } else if (BROTLI_PREDICT_TRUE(
                 (dist->num_direct_distance_codes |
                  dist->distance_postfix_bits) == 0)) {
    if (distance_code < BROTLI_NUM_DISTANCE_SHORT_CODES) {
      self->dist_prefix_ = (uint16_t)distance_code;
      self->dist_extra_ = 0;
    } else {
      const size_t d =
          distance_code - (BROTLI_NUM_DISTANCE_SHORT_CODES - 4);
      const uint32_t nbits = Log2FloorNonZero(d) - 1u;
      const uint32_t prefix = (uint32_t)((d >> nbits) & 1u);
      const size_t offset = (size_t)(2u + prefix) << nbits;
      self->dist_prefix_ =
          (uint16_t)((nbits << 10) | (14u + (nbits << 1) + prefix));
      self->dist_extra_ = (uint32_t)(d - offset);
    }
    GetLengthCodeFast(
        insertlen, copylen_code, BROTLI_FALSE, &self->cmd_prefix_);
  } else {
    PrefixEncodeCopyDistance(
        distance_code, dist->num_direct_distance_codes,
        dist->distance_postfix_bits, &self->dist_prefix_, &self->dist_extra_);
    GetLengthCodeFast(
        insertlen, copylen_code,
        TO_BROTLI_BOOL((self->dist_prefix_ & 0x3FF) == 0), &self->cmd_prefix_);
  }
}

#if defined(BROTLI_MAX_SIMD_QUALITY)
static BROTLI_INLINE void PrepareDistanceCacheScalarNonH6(
    int* BROTLI_RESTRICT distance_cache, const int num_distances) {
  if (num_distances > 4) {
    const int d0 = distance_cache[0];
    int k;
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
    for (k = 1; k <= 3; ++k) {
      distance_cache[2 * k + 2] = d0 - k;
      distance_cache[2 * k + 3] = d0 + k;
    }
    if (num_distances > 10) {
      const int d1 = distance_cache[1];
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
      for (k = 1; k <= 3; ++k) {
        distance_cache[2 * k + 8] = d1 - k;
        distance_cache[2 * k + 9] = d1 + k;
      }
    }
  }
}
#endif

static BROTLI_INLINE size_t ComputeDistanceCodeNonZeroLocal(
    size_t distance, size_t dc0, size_t dc1, size_t dc2, size_t dc3) {
  const size_t distance_plus_3 = distance + 3;
  const size_t offset0 = distance_plus_3 - dc0;
  const size_t offset1 = distance_plus_3 - dc1;
  size_t code = distance + BROTLI_NUM_DISTANCE_SHORT_CODES - 1;
  if (distance == dc3) code = 3;
  if (distance == dc2) code = 2;
  if (offset1 < 7) {
    code = (0xFDB1ACEu >> ((offset1 & 7u) * 4u)) & 0xFu;
  }
  if (offset0 < 7) {
    code = (0x9750468u >> ((offset0 & 7u) * 4u)) & 0xFu;
  }
  if (distance == dc1) code = 1;
  return code;
}

static BROTLI_INLINE void GetLengthCodeFastNonH6(
    size_t insertlen, size_t copylen, BROTLI_BOOL use_last_distance,
    uint16_t* BROTLI_RESTRICT code) {
  const size_t copy_m2 = copylen - 2u;
  if (BROTLI_PREDICT_TRUE(copy_m2 < 8u)) {
    if (insertlen < 6u) {
      *code = (uint16_t)(copy_m2 | (insertlen << 3u) |
                         (use_last_distance ? 0u : 128u));
      return;
    }
    if (BROTLI_PREDICT_TRUE(insertlen < 130u)) {
      const size_t x = insertlen - 2u;
      const uint32_t nb = Log2FloorNonZero(x) - 1u;
      const uint32_t inscode = (nb << 1u) + (uint32_t)(x >> nb) + 2u;
      const uint32_t bits64 = (uint32_t)copy_m2 | ((inscode & 0x7u) << 3u);
      if (use_last_distance && inscode < 8u) {
        *code = (uint16_t)bits64;
      } else {
        const uint32_t idx2 = 6u * (inscode >> 3u);
        *code = (uint16_t)(
            ((idx2 << 5u) + 0x40u + ((0x520D40u >> idx2) & 0xC0u)) | bits64);
      }
      return;
    }
  }
  GetLengthCode(insertlen, copylen, use_last_distance, code);
}

static BROTLI_INLINE void InitCommandZeroDistNonH6(
    Command* BROTLI_RESTRICT self, size_t insertlen, uint32_t copy_len_field,
    size_t copylen_code) {
  self->insert_len_ = (uint32_t)insertlen;
  self->copy_len_ = copy_len_field;
  self->dist_prefix_ = 0;
  self->dist_extra_ = 0;
  GetLengthCodeFastNonH6(
      insertlen, copylen_code, BROTLI_TRUE, &self->cmd_prefix_);
}

static BROTLI_INLINE void InitCommandNonZeroDistNonH6(
    Command* BROTLI_RESTRICT self, size_t insertlen, uint32_t copy_len_field,
    size_t copylen_code, size_t distance_code) {
  self->insert_len_ = (uint32_t)insertlen;
  self->copy_len_ = copy_len_field;
  if (distance_code < BROTLI_NUM_DISTANCE_SHORT_CODES) {
    self->dist_prefix_ = (uint16_t)distance_code;
    self->dist_extra_ = 0;
  } else {
    const size_t d = distance_code - (BROTLI_NUM_DISTANCE_SHORT_CODES - 4);
    const uint32_t nbits = Log2FloorNonZero(d) - 1u;
    const uint32_t prefix = (uint32_t)((d >> nbits) & 1u);
    const size_t offset = (size_t)(2u + prefix) << nbits;
    self->dist_prefix_ =
        (uint16_t)((nbits << 10) | (14u + (nbits << 1) + prefix));
    self->dist_extra_ = (uint32_t)(d - offset);
  }
  GetLengthCodeFastNonH6(
      insertlen, copylen_code, BROTLI_FALSE, &self->cmd_prefix_);
}

#define EXPAND_CAT(a, b) CAT(a, b)
#define CAT(a, b) a ## b
#define FN(X) EXPAND_CAT(X, HASHER())
#define EXPORT_FN(X) EXPAND_CAT(X, EXPAND_CAT(PREFIX(), HASHER()))

#define PREFIX() N
#define ENABLE_COMPOUND_DICTIONARY 0

#define BROTLI_FAST_DRIVER_NON_H6 1
#define BROTLI_DRIVER_EXTENSIVE 0

#define HASHER() H2
#define BROTLI_DRIVER_DCACHE4 1
#define BROTLI_DRIVER_HAS_DICT 1
#define BROTLI_DRIVER_MIN_BETTER 0
#define BROTLI_COMPOUND_FALLBACK_DICT 1
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef BROTLI_COMPOUND_FALLBACK_DICT
#undef BROTLI_DRIVER_MIN_BETTER
#undef BROTLI_DRIVER_HAS_DICT
#undef BROTLI_DRIVER_DCACHE4
#undef HASHER

#define HASHER() H3
#define BROTLI_DRIVER_DCACHE4 0
#define BROTLI_DRIVER_HAS_DICT 0
#define BROTLI_DRIVER_MIN_BETTER 1
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef BROTLI_DRIVER_MIN_BETTER
#undef BROTLI_DRIVER_HAS_DICT
#undef BROTLI_DRIVER_DCACHE4
#undef HASHER

#define HASHER() H4
#define BROTLI_DRIVER_DCACHE4 1
#define BROTLI_DRIVER_HAS_DICT 1
#define BROTLI_DRIVER_MIN_BETTER 0
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef BROTLI_DRIVER_MIN_BETTER
#undef BROTLI_DRIVER_HAS_DICT
#undef BROTLI_DRIVER_DCACHE4
#undef HASHER

#undef BROTLI_DRIVER_EXTENSIVE
#undef BROTLI_FAST_DRIVER_NON_H6

#define HASHER() H5
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define HASHER() H6
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define HASHER() H40
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define HASHER() H41
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define HASHER() H42
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define BROTLI_FAST_DRIVER_NON_H6 1
#define BROTLI_DRIVER_EXTENSIVE 0
#define BROTLI_DRIVER_DCACHE4 1
#define BROTLI_DRIVER_HAS_DICT 0
#define BROTLI_DRIVER_MIN_BETTER 2
#define HASHER() H54
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#undef BROTLI_DRIVER_MIN_BETTER
#undef BROTLI_DRIVER_HAS_DICT
#undef BROTLI_DRIVER_DCACHE4
#undef BROTLI_DRIVER_EXTENSIVE
#undef BROTLI_FAST_DRIVER_NON_H6

#define HASHER() H35
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define HASHER() H55
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#define HASHER() H65
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#if defined(BROTLI_MAX_SIMD_QUALITY)
#define BROTLI_FAST_DRIVER_NON_H6 1
#define BROTLI_DRIVER_EXTENSIVE 1
#define BROTLI_DRIVER_DCACHE4 0
#define BROTLI_DRIVER_HAS_DICT 1
#define BROTLI_DRIVER_MIN_BETTER 0

#define HASHER() H58
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#undef BROTLI_DRIVER_MIN_BETTER
#undef BROTLI_DRIVER_HAS_DICT
#undef BROTLI_DRIVER_DCACHE4
#undef BROTLI_DRIVER_EXTENSIVE
#undef BROTLI_FAST_DRIVER_NON_H6

#define HASHER() H59
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_opt_inc.h"
#undef HASHER

#define BROTLI_FAST_DRIVER_NON_H6 1
#define BROTLI_DRIVER_EXTENSIVE 1
#define BROTLI_DRIVER_DCACHE4 0
#define BROTLI_DRIVER_HAS_DICT 1
#define BROTLI_DRIVER_MIN_BETTER 0

#define HASHER() H68
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER

#undef BROTLI_DRIVER_MIN_BETTER
#undef BROTLI_DRIVER_HAS_DICT
#undef BROTLI_DRIVER_DCACHE4
#undef BROTLI_DRIVER_EXTENSIVE
#undef BROTLI_FAST_DRIVER_NON_H6
#endif

#undef ENABLE_COMPOUND_DICTIONARY
#undef PREFIX
#define PREFIX() D
#define ENABLE_COMPOUND_DICTIONARY 1

#define HASHER() H3
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H4
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H5
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H6
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H40
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H41
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H42
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H55
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H65
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#if defined(BROTLI_MAX_SIMD_QUALITY)
#define HASHER() H58
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#define HASHER() H59
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_opt_inc.h"
#undef HASHER
#define HASHER() H68
/* NOLINTNEXTLINE(build/include) */
#include "backward_references_inc.h"
#undef HASHER
#endif

#undef ENABLE_COMPOUND_DICTIONARY
#undef PREFIX

#undef EXPORT_FN
#undef FN
#undef CAT
#undef EXPAND_CAT

void BrotliCreateBackwardReferences(size_t num_bytes,
    size_t position, const uint8_t* ringbuffer, size_t ringbuffer_mask,
    ContextLut literal_context_lut, const BrotliEncoderParams* params,
    Hasher* hasher, int* dist_cache, size_t* last_insert_len,
    Command* commands, size_t* num_commands, size_t* num_literals) {
  if (params->dictionary.compound.num_chunks != 0) {
    switch (params->hasher.type) {
#define CASE_(N)                                                    \
      case N:                                                       \
        CreateBackwardReferencesDH ## N(num_bytes,                  \
            position, ringbuffer, ringbuffer_mask,                  \
            literal_context_lut, params, hasher, dist_cache,        \
            last_insert_len, commands, num_commands, num_literals); \
        return;
      CASE_(3)
      CASE_(4)
      CASE_(5)
      CASE_(6)
#if defined(BROTLI_MAX_SIMD_QUALITY)
      CASE_(58)
      CASE_(59)
      CASE_(68)
#endif
      CASE_(40)
      CASE_(41)
      CASE_(42)
      CASE_(55)
      CASE_(65)
#undef CASE_
      default:
        BROTLI_DCHECK(BROTLI_FALSE);
        break;
    }
  }

  switch (params->hasher.type) {
#define CASE_(N)                                                  \
    case N:                                                       \
      CreateBackwardReferencesNH ## N(num_bytes,                  \
          position, ringbuffer, ringbuffer_mask,                  \
          literal_context_lut, params, hasher, dist_cache,        \
          last_insert_len, commands, num_commands, num_literals); \
      return;
    FOR_GENERIC_HASHERS(CASE_)
#undef CASE_
    default:
      BROTLI_DCHECK(BROTLI_FALSE);
      break;
  }
}

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
