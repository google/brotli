/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Block split point selection utilities. */

#include "block_splitter.h"

#include "common/platform.h"
#include "bit_cost.h"
#include "cluster.h"
#include "command.h"
#include "fast_log.h"
#include "histogram.h"
#include "memory.h"
#include "quality.h"

#if defined(BROTLI_TARGET_NEON) && defined(BROTLI_TARGET_ARMV8_64)
#include <arm_neon.h>
#elif defined(BROTLI_TARGET_SSE2)
#include <immintrin.h>
#endif

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

static const size_t kMaxLiteralHistograms = 100;
static const size_t kMaxCommandHistograms = 50;
static const double kLiteralBlockSwitchCost = 28.1;
static const double kCommandBlockSwitchCost = 13.5;
static const double kDistanceBlockSwitchCost = 14.6;
static const size_t kLiteralStrideLength = 70;
static const size_t kCommandStrideLength = 40;
static const size_t kDistanceStrideLength = 40;
static const size_t kSymbolsPerLiteralHistogram = 544;
static const size_t kSymbolsPerCommandHistogram = 530;
static const size_t kSymbolsPerDistanceHistogram = 544;
static const size_t kMinLengthForBlockSplitting = 128;
static const size_t kIterMulForRefining = 2;
static const size_t kMinItersForRefining = 100;

static size_t CountLiterals(const Command* cmds, const size_t num_commands) {
  /* Count how many we have. */
  size_t total_length = 0;
  size_t i;
  for (i = 0; i < num_commands; ++i) {
    total_length += cmds[i].insert_len_;
  }
  return total_length;
}

static void CopyLiteralsToByteArray(const Command* cmds,
                                    const size_t num_commands,
                                    const uint8_t* data,
                                    const size_t offset,
                                    const size_t mask,
                                    uint8_t* literals) {
  size_t pos = 0;
  size_t from_pos = offset & mask;
  size_t i;
  for (i = 0; i < num_commands; ++i) {
    size_t insert_len = cmds[i].insert_len_;
    if (from_pos + insert_len > mask) {
      size_t head_size = mask + 1 - from_pos;
      memcpy(literals + pos, data + from_pos, head_size);
      from_pos = 0;
      pos += head_size;
      insert_len -= head_size;
    }
    if (insert_len > 0) {
      memcpy(literals + pos, data + from_pos, insert_len);
      pos += insert_len;
    }
    from_pos = (from_pos + insert_len + CommandCopyLen(&cmds[i])) & mask;
  }
}

static BROTLI_INLINE uint32_t MyRand(uint32_t* seed) {
  /* Initial seed should be 7. In this case, loop length is (1 << 29). */
  *seed *= 16807U;
  return *seed;
}

/* Inner loop of FindBlocks. For the previous symbol it completes the update:
   normalizes |cost| so that the minimum is 0, caps it with |block_switch_cost|,
   sets bits in |signal| for capped items, and returns the index of the (first)
   minimal item. For the next symbol it adds |insert_cost| to |cost|, and stores
   the new minimum to |min_cost|. That way there is one pass per symbol.
   Arrays are padded with huge values to have size divisible by 8. */
static BROTLI_INLINE uint8_t UpdateCostsC(size_t num_histograms,
    const double* BROTLI_RESTRICT insert_cost, double block_switch_cost,
    double* BROTLI_RESTRICT min_cost, double* BROTLI_RESTRICT cost,
    uint8_t* BROTLI_RESTRICT signal) {
  const double previous_min = *min_cost;
  double next_min = 1e99;
  double lowest = 1e99;
  size_t best = 0;
  size_t k;
  memset(signal, 0, (num_histograms + 7) >> 3);
  for (k = 0; k < num_histograms; ++k) {
    double c = cost[k] - previous_min;
    /* Do not look for zeros here: with excess precision there may be none. */
    if (cost[k] < lowest) {
      lowest = cost[k];
      best = k;
    }
    if (c >= block_switch_cost) {
      c = block_switch_cost;
      signal[k >> 3] |= (uint8_t)(1u << (k & 7));
    }
    /* We are coding the next symbol with entropy code k. */
    c += insert_cost[k];
    cost[k] = c;
    if (c < next_min) next_min = c;
  }
  *min_cost = next_min;
  return (uint8_t)best;
}

/* x87 keeps some values with more bits than others, so that the difference of
   equal ones is not zero. */
#if defined(__FLT_EVAL_METHOD__)
#if __FLT_EVAL_METHOD__ == 2 || __FLT_EVAL_METHOD__ < 0
#define BROTLI_EXCESS_PRECISION 1
#endif
#endif
#if !defined(BROTLI_EXCESS_PRECISION)
#define BROTLI_EXCESS_PRECISION 0
#endif

/* Same as above, but has no unpredictable branches, and the minimum is not one
   long chain of dependent operations. */
#if defined(BROTLI_TZCNT64) && !BROTLI_EXCESS_PRECISION
#if defined(BROTLI_TARGET_RISCV64) && \
    BROTLI_GNUC_HAS_BUILTIN(__builtin_fmin, 3, 4, 0)
/* There is an instruction for that, but no conditional move. */
#define BROTLI_MIN_COST(A, B) __builtin_fmin((A), (B))
#else
#define BROTLI_MIN_COST(A, B) ((A) < (B) ? (A) : (B))
#endif
BROTLI_UNUSED_FUNCTION uint8_t UpdateCostsUnrolled(size_t num_histograms,
    const double* BROTLI_RESTRICT insert_cost, double block_switch_cost,
    double* BROTLI_RESTRICT min_cost, double* BROTLI_RESTRICT cost,
    uint8_t* BROTLI_RESTRICT signal) {
  const double previous_min = *min_cost;
  double m0 = 1e99;
  double m1 = 1e99;
  double m2 = 1e99;
  double m3 = 1e99;
  size_t best = 0;
  uint32_t zeros = 0;
  size_t k;
#define BROTLI_UPDATE_COST(I, M) {                                    \
    double c = cost[k + (I)] - previous_min;                          \
    s |= (uint32_t)(c >= block_switch_cost) << (I);                   \
    z |= (uint32_t)(c == 0.0) << (I);                                 \
    c = BROTLI_MIN_COST(c, block_switch_cost) + insert_cost[k + (I)]; \
    cost[k + (I)] = c;                                                \
    M = BROTLI_MIN_COST(c, M);                                        \
  }
  for (k = 0; k < num_histograms; k += 8) {
    uint32_t s = 0;
    uint32_t z = 0;
    BROTLI_UPDATE_COST(0, m0)
    BROTLI_UPDATE_COST(1, m1)
    BROTLI_UPDATE_COST(2, m2)
    BROTLI_UPDATE_COST(3, m3)
    BROTLI_UPDATE_COST(4, m0)
    BROTLI_UPDATE_COST(5, m1)
    BROTLI_UPDATE_COST(6, m2)
    BROTLI_UPDATE_COST(7, m3)
    signal[k >> 3] = (uint8_t)s;
    if (zeros == 0) {
      zeros = z;
      best = k;
    }
  }
#undef BROTLI_UPDATE_COST
  m0 = BROTLI_MIN_COST(m0, m1);
  m2 = BROTLI_MIN_COST(m2, m3);
  *min_cost = BROTLI_MIN_COST(m0, m2);
  return (uint8_t)(best + (size_t)BROTLI_TZCNT64(zeros));
}
#undef BROTLI_MIN_COST
#endif

/* Bit-exact: every item goes through the same two additions. */
#if defined(BROTLI_TARGET_NEON) && defined(BROTLI_TARGET_ARMV8_64) && \
    defined(BROTLI_TZCNT64)
static BROTLI_INLINE uint8_t UpdateCosts(size_t num_histograms,
    const double* BROTLI_RESTRICT insert_cost, double block_switch_cost,
    double* BROTLI_RESTRICT min_cost, double* BROTLI_RESTRICT cost,
    uint8_t* BROTLI_RESTRICT signal) {
  static const uint16_t kBit[8] = {1, 2, 4, 8, 16, 32, 64, 128};
  const uint16x8_t bit = vld1q_u16(kBit);
  const float64x2_t cap = vdupq_n_f64(block_switch_cost);
  const float64x2_t previous_min = vdupq_n_f64(*min_cost);
  float64x2_t m0 = vdupq_n_f64(1e99);
  float64x2_t m1 = m0;
  float64x2_t m2 = m0;
  float64x2_t m3 = m0;
  size_t best = 0;
  uint32_t zeros = 0;
  size_t k;
#define BROTLI_NARROW(A, B, C, D) vuzp1q_u16( \
    vreinterpretq_u16_u32(vuzp1q_u32( \
        vreinterpretq_u32_u64(A), vreinterpretq_u32_u64(B))), \
    vreinterpretq_u16_u32(vuzp1q_u32( \
        vreinterpretq_u32_u64(C), vreinterpretq_u32_u64(D))))
  for (k = 0; k < num_histograms; k += 8) {
    float64x2_t c0 = vsubq_f64(vld1q_f64(cost + k), previous_min);
    float64x2_t c1 = vsubq_f64(vld1q_f64(cost + k + 2), previous_min);
    float64x2_t c2 = vsubq_f64(vld1q_f64(cost + k + 4), previous_min);
    float64x2_t c3 = vsubq_f64(vld1q_f64(cost + k + 6), previous_min);
    const uint16x8_t s = BROTLI_NARROW(vcgeq_f64(c0, cap), vcgeq_f64(c1, cap),
                                       vcgeq_f64(c2, cap), vcgeq_f64(c3, cap));
    signal[k >> 3] = (uint8_t)vaddvq_u16(vandq_u16(s, bit));
    if (zeros == 0) {
      const uint16x8_t z = BROTLI_NARROW(vceqzq_f64(c0), vceqzq_f64(c1),
                                         vceqzq_f64(c2), vceqzq_f64(c3));
      zeros = vaddvq_u16(vandq_u16(z, bit));
      best = k;
    }
    c0 = vaddq_f64(vminq_f64(c0, cap), vld1q_f64(insert_cost + k));
    c1 = vaddq_f64(vminq_f64(c1, cap), vld1q_f64(insert_cost + k + 2));
    c2 = vaddq_f64(vminq_f64(c2, cap), vld1q_f64(insert_cost + k + 4));
    c3 = vaddq_f64(vminq_f64(c3, cap), vld1q_f64(insert_cost + k + 6));
    vst1q_f64(cost + k, c0);
    vst1q_f64(cost + k + 2, c1);
    vst1q_f64(cost + k + 4, c2);
    vst1q_f64(cost + k + 6, c3);
    m0 = vminq_f64(m0, c0);
    m1 = vminq_f64(m1, c1);
    m2 = vminq_f64(m2, c2);
    m3 = vminq_f64(m3, c3);
  }
#undef BROTLI_NARROW
  *min_cost = vminvq_f64(vminq_f64(vminq_f64(m0, m1), vminq_f64(m2, m3)));
  return (uint8_t)(best + (size_t)BROTLI_TZCNT64(zeros));
}
#elif defined(BROTLI_TARGET_SSE2) && defined(BROTLI_TZCNT64)
static BROTLI_INLINE uint8_t UpdateCosts(size_t num_histograms,
    const double* BROTLI_RESTRICT insert_cost, double block_switch_cost,
    double* BROTLI_RESTRICT min_cost, double* BROTLI_RESTRICT cost,
    uint8_t* BROTLI_RESTRICT signal) {
  const __m128d cap = _mm_set1_pd(block_switch_cost);
  const __m128d previous_min = _mm_set1_pd(*min_cost);
  const __m128d zero = _mm_setzero_pd();
  __m128d m[4];
  size_t best = 0;
  uint32_t zeros = 0;
  size_t k;
  size_t i;
  for (i = 0; i < 4; ++i) m[i] = _mm_set1_pd(1e99);
  for (k = 0; k < num_histograms; k += 8) {
    uint32_t s = 0;
    uint32_t z = 0;
    for (i = 0; i < 4; ++i) {
      __m128d c = _mm_sub_pd(_mm_loadu_pd(cost + k + 2 * i), previous_min);
      s |= (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(c, cap)) << (2 * i);
      z |= (uint32_t)_mm_movemask_pd(_mm_cmpeq_pd(c, zero)) << (2 * i);
      c = _mm_add_pd(
          _mm_min_pd(c, cap), _mm_loadu_pd(insert_cost + k + 2 * i));
      _mm_storeu_pd(cost + k + 2 * i, c);
      m[i] = _mm_min_pd(m[i], c);
    }
    signal[k >> 3] = (uint8_t)s;
    if (zeros == 0) {
      zeros = z;
      best = k;
    }
  }
  m[0] = _mm_min_pd(_mm_min_pd(m[0], m[1]), _mm_min_pd(m[2], m[3]));
  _mm_store_sd(min_cost, _mm_min_sd(m[0], _mm_unpackhi_pd(m[0], m[0])));
  return (uint8_t)(best + (size_t)BROTLI_TZCNT64(zeros));
}
#elif defined(BROTLI_TZCNT64) && !BROTLI_EXCESS_PRECISION
#define UpdateCosts UpdateCostsUnrolled
#else
#define UpdateCosts UpdateCostsC
#endif

#if BROTLI_AVX2_DISPATCH && defined(BROTLI_TZCNT64)
#define BROTLI_UPDATE_COSTS_AVX2 1
static BROTLI_INLINE BROTLI_TARGET_AVX2 uint8_t UpdateCostsAvx2(
    size_t num_histograms,
    const double* BROTLI_RESTRICT insert_cost, double block_switch_cost,
    double* BROTLI_RESTRICT min_cost, double* BROTLI_RESTRICT cost,
    uint8_t* BROTLI_RESTRICT signal) {
  const __m256d cap = _mm256_set1_pd(block_switch_cost);
  const __m256d previous_min = _mm256_set1_pd(*min_cost);
  const __m256d zero = _mm256_setzero_pd();
  __m256d m0 = _mm256_set1_pd(1e99);
  __m256d m1 = m0;
  __m128d m;
  size_t best = 0;
  uint32_t zeros = 0;
  size_t k;
  for (k = 0; k < num_histograms; k += 8) {
    __m256d c0 = _mm256_sub_pd(_mm256_loadu_pd(cost + k), previous_min);
    __m256d c1 = _mm256_sub_pd(_mm256_loadu_pd(cost + k + 4), previous_min);
    signal[k >> 3] = (uint8_t)(
        _mm256_movemask_pd(_mm256_cmp_pd(c0, cap, _CMP_GE_OQ)) |
        (_mm256_movemask_pd(_mm256_cmp_pd(c1, cap, _CMP_GE_OQ)) << 4));
    if (zeros == 0) {
      zeros = (uint32_t)(
          _mm256_movemask_pd(_mm256_cmp_pd(c0, zero, _CMP_EQ_OQ)) |
          (_mm256_movemask_pd(_mm256_cmp_pd(c1, zero, _CMP_EQ_OQ)) << 4));
      best = k;
    }
    c0 = _mm256_add_pd(
        _mm256_min_pd(c0, cap), _mm256_loadu_pd(insert_cost + k));
    c1 = _mm256_add_pd(
        _mm256_min_pd(c1, cap), _mm256_loadu_pd(insert_cost + k + 4));
    _mm256_storeu_pd(cost + k, c0);
    _mm256_storeu_pd(cost + k + 4, c1);
    m0 = _mm256_min_pd(m0, c0);
    m1 = _mm256_min_pd(m1, c1);
  }
  m0 = _mm256_min_pd(m0, m1);
  m = _mm_min_pd(_mm256_castpd256_pd128(m0), _mm256_extractf128_pd(m0, 1));
  _mm_store_sd(min_cost, _mm_min_sd(m, _mm_unpackhi_pd(m, m)));
  return (uint8_t)(best + (size_t)BROTLI_TZCNT64(zeros));
}
#else
#define BROTLI_UPDATE_COSTS_AVX2 0
#endif

/* Reference implementation is always compiled, to stay testable. */
BROTLI_UNUSED_FUNCTION void BlockSplitterSuppressUnusedFunctions(void) {
  BROTLI_UNUSED(&BlockSplitterSuppressUnusedFunctions);
  BROTLI_UNUSED(&UpdateCostsC);
}

static BROTLI_INLINE double BitCost(size_t count) {
  return count == 0 ? -2.0 : FastLog2(count);
}

#define HISTOGRAMS_PER_BATCH 64
#define CLUSTERS_PER_BATCH 16

#define FN(X) X ## Literal
#define DataType uint8_t
/* NOLINTNEXTLINE(build/include) */
#include "block_splitter_inc.h"
#undef DataType
#undef FN

#define FN(X) X ## Command
#define DataType uint16_t
/* NOLINTNEXTLINE(build/include) */
#include "block_splitter_inc.h"
#undef FN

#define FN(X) X ## Distance
/* NOLINTNEXTLINE(build/include) */
#include "block_splitter_inc.h"
#undef DataType
#undef FN

void BrotliInitBlockSplit(BlockSplit* self) {
  self->num_types = 0;
  self->num_blocks = 0;
  self->types = 0;
  self->lengths = 0;
  self->types_alloc_size = 0;
  self->lengths_alloc_size = 0;
}

void BrotliDestroyBlockSplit(MemoryManager* m, BlockSplit* self) {
  BROTLI_FREE(m, self->types);
  BROTLI_FREE(m, self->lengths);
}

/* Extracts literals, command distance and prefix codes, then applies
 * SplitByteVector to create partitioning. */
void BrotliSplitBlock(MemoryManager* m,
                      const Command* cmds,
                      const size_t num_commands,
                      const uint8_t* data,
                      const size_t pos,
                      const size_t mask,
                      const BrotliEncoderParams* params,
                      BlockSplit* literal_split,
                      BlockSplit* insert_and_copy_split,
                      BlockSplit* dist_split) {
  {
    size_t literals_count = CountLiterals(cmds, num_commands);
    uint8_t* literals = BROTLI_ALLOC(m, uint8_t, literals_count);
    if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(literals)) return;
    /* Create a continuous array of literals. */
    CopyLiteralsToByteArray(cmds, num_commands, data, pos, mask, literals);
    /* Create the block split on the array of literals.
     * Literal histograms can have alphabet size up to 256.
     * Though, to accommodate context modeling, less than half of maximum size
     * is allowed. */
    SplitByteVectorLiteral(
        m, literals, literals_count,
        kSymbolsPerLiteralHistogram, kMaxLiteralHistograms,
        kLiteralStrideLength, kLiteralBlockSwitchCost, params,
        literal_split);
    if (BROTLI_IS_OOM(m)) return;
    BROTLI_FREE(m, literals);
    /* NB: this might be a good place for injecting extra splitting without
     *     increasing encoder complexity; however, output partition would be less
     *     optimal than one produced with forced splitting inside
     *     SplitByteVector (FindBlocks / ClusterBlocks). */
  }

  {
    /* Compute prefix codes for commands. */
    uint16_t* insert_and_copy_codes = BROTLI_ALLOC(m, uint16_t, num_commands);
    size_t i;
    if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(insert_and_copy_codes)) return;
    for (i = 0; i < num_commands; ++i) {
      insert_and_copy_codes[i] = cmds[i].cmd_prefix_;
    }
    /* Create the block split on the array of command prefixes. */
    SplitByteVectorCommand(
        m, insert_and_copy_codes, num_commands,
        kSymbolsPerCommandHistogram, kMaxCommandHistograms,
        kCommandStrideLength, kCommandBlockSwitchCost, params,
        insert_and_copy_split);
    if (BROTLI_IS_OOM(m)) return;
    /* TODO(eustas): reuse for distances? */
    BROTLI_FREE(m, insert_and_copy_codes);
  }

  {
    /* Create a continuous array of distance prefixes. */
    uint16_t* distance_prefixes = BROTLI_ALLOC(m, uint16_t, num_commands);
    size_t j = 0;
    size_t i;
    if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(distance_prefixes)) return;
    for (i = 0; i < num_commands; ++i) {
      const Command* cmd = &cmds[i];
      if (CommandCopyLen(cmd) && cmd->cmd_prefix_ >= 128) {
        distance_prefixes[j++] = cmd->dist_prefix_ & 0x3FF;
      }
    }
    /* Create the block split on the array of distance prefixes. */
    SplitByteVectorDistance(
        m, distance_prefixes, j,
        kSymbolsPerDistanceHistogram, kMaxCommandHistograms,
        kDistanceStrideLength, kDistanceBlockSwitchCost, params,
        dist_split);
    if (BROTLI_IS_OOM(m)) return;
    BROTLI_FREE(m, distance_prefixes);
  }
}

#if defined(BROTLI_TEST)
size_t BrotliCountLiteralsForTest(const Command*, size_t);
size_t BrotliCountLiteralsForTest(const Command* cmds, size_t num_commands) {
  return CountLiterals(cmds, num_commands);
}
void BrotliCopyLiteralsToByteArrayForTest(
    const Command*, size_t, const uint8_t*, size_t, size_t, uint8_t*);
void BrotliCopyLiteralsToByteArrayForTest(const Command* cmds,
    size_t num_commands, const uint8_t* data, size_t offset, size_t mask,
    uint8_t* literals) {
  CopyLiteralsToByteArray(cmds, num_commands, data, offset, mask, literals);
}
#endif

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
