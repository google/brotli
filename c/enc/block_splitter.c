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

#if !defined(BROTLI_BUILD_PORTABLE) && \
    (defined(__SSE2__) || defined(_M_AMD64) || \
     (defined(_M_IX86) && defined(_M_IX86_FP) && (_M_IX86_FP >= 2)))
#define BROTLI_BS_SSE2 1
#include <emmintrin.h>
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

#if defined(BROTLI_BS_SSE2)
static BROTLI_INLINE size_t BrotliCtz32(uint32_t x) {
#if BROTLI_GNUC_HAS_BUILTIN(__builtin_ctz, 3, 4, 0) || \
    BROTLI_INTEL_VERSION_CHECK(16, 0, 0)
  return (size_t)__builtin_ctz(x);
#elif BROTLI_MSVC_VERSION_CHECK(18, 0, 0)
  unsigned long idx;
  _BitScanForward(&idx, x);
  return (size_t)idx;
#else
  size_t n = 0;
  while ((x & 1u) == 0u) {
    x >>= 1;
    ++n;
  }
  return n;
#endif
}
#define BrotliCtz8 BrotliCtz32

static BROTLI_INLINE double FastLog2u32(uint32_t v) {
  if (v < BROTLI_LOG2_TABLE_SIZE) {
    return kBrotliLog2Table[v];
  }
#if !(BROTLI_HAVE_LOG2)
  return log((double)(int64_t)v) * LOG_2_INV;
#else
  return log2((double)(int64_t)v);
#endif
}

/* Zero-copy SSE2 population cost of combined (a[i] + b[i]) when > 4 symbols
 * are active. Uses caller's heap scratch buffer for depth_histo (0 B stack)
 * and signed 64-bit conversions of uint32_t counts (0 B .rodata). Returns
 * -1.0 when <= 4 symbols are active so callers delegate to the canonical
 * 1..4-symbol special cases. */
static BROTLI_INLINE double FastCombinedPopCostGT4(
    const uint32_t* BROTLI_RESTRICT a,
    const uint32_t* BROTLI_RESTRICT b,
    const size_t total_count,
    const size_t data_size,
    uint32_t* BROTLI_RESTRICT depth_histo) {
  const __m128i vzero = _mm_setzero_si128();
  uint32_t active = 0;
  size_t i;
  BROTLI_DCHECK((data_size & 3u) == 0 && data_size >= BROTLI_CODE_LENGTH_CODES);
  for (i = 0; i < data_size; i += 4) {
    const __m128i va = _mm_loadu_si128((const __m128i*)(const void*)(a + i));
    const __m128i vb = _mm_loadu_si128((const __m128i*)(const void*)(b + i));
    const uint32_t nz =
        (uint32_t)_mm_movemask_epi8(
            _mm_cmpeq_epi32(_mm_or_si128(va, vb), vzero)) ^
        0xFFFFu;
    active += (((nz & 0x1111u) * 0x1111u) >> 12) & 0xFu;
    if (BROTLI_PREDICT_TRUE(active > 4u)) break;
  }
  if (BROTLI_PREDICT_FALSE(active <= 4u)) {
    return -1.0;
  }
  {
    size_t max_depth = 1;
    double bits = 0.0;
    const double log2total = FastLog2u32((uint32_t)total_count);
    memset(depth_histo, 0, BROTLI_CODE_LENGTH_CODES * sizeof(uint32_t));
    for (i = 0; i < data_size;) {
      const uint32_t c = a[i] + b[i];
      if (c > 0) {
        const double log2p = log2total - FastLog2u32(c);
        size_t depth = (size_t)(log2p + 0.5);
        bits += (double)(int64_t)c * log2p;
        if (depth > 15) depth = 15;
        if (depth > max_depth) max_depth = depth;
        ++depth_histo[depth];
        ++i;
      } else {
        size_t k = i + 1;
        uint32_t reps;
        while (k + 4 <= data_size) {
          const __m128i va =
              _mm_loadu_si128((const __m128i*)(const void*)(a + k));
          const __m128i vb =
              _mm_loadu_si128((const __m128i*)(const void*)(b + k));
          const uint32_t nz =
              (uint32_t)_mm_movemask_epi8(
                  _mm_cmpeq_epi32(_mm_or_si128(va, vb), vzero)) ^
              0xFFFFu;
          if (nz != 0u) {
            k += BrotliCtz32(nz) >> 2;
            goto zero_run_done;
          }
          k += 4;
        }
        while (k < data_size && (a[k] | b[k]) == 0u) {
          ++k;
        }
zero_run_done:
        reps = (uint32_t)(k - i);
        i = k;
        if (i == data_size) break;
        if (reps < 3u) {
          depth_histo[0] += reps;
        } else {
          reps -= 2u;
          while (reps > 0u) {
            ++depth_histo[BROTLI_REPEAT_ZERO_CODE_LENGTH];
            bits += 3.0;
            reps >>= 3;
          }
        }
      }
    }
    bits += (double)(int64_t)(uint32_t)(18u + 2u * (uint32_t)max_depth);
    bits += BrotliBitsEntropy(depth_histo, BROTLI_CODE_LENGTH_CODES);
    return bits;
  }
}

static BROTLI_INLINE double FastBitCostDistanceLiteral(
    const HistogramLiteral* BROTLI_RESTRICT histogram,
    const HistogramLiteral* BROTLI_RESTRICT candidate,
    HistogramLiteral* BROTLI_RESTRICT scratch) {
  double pop;
  if (histogram->total_count_ == 0) return 0.0;
  pop = FastCombinedPopCostGT4(
      histogram->data_, candidate->data_,
      histogram->total_count_ + candidate->total_count_,
      BROTLI_NUM_LITERAL_SYMBOLS, scratch->data_);
  if (BROTLI_PREDICT_FALSE(pop < 0.0)) {
    return BrotliHistogramBitCostDistanceLiteral(histogram, candidate, scratch);
  }
  return pop - candidate->bit_cost_;
}

static BROTLI_INLINE double FastBitCostDistanceCommand(
    const HistogramCommand* BROTLI_RESTRICT histogram,
    const HistogramCommand* BROTLI_RESTRICT candidate,
    HistogramCommand* BROTLI_RESTRICT scratch) {
  double pop;
  if (histogram->total_count_ == 0) return 0.0;
  pop = FastCombinedPopCostGT4(
      histogram->data_, candidate->data_,
      histogram->total_count_ + candidate->total_count_,
      BROTLI_NUM_COMMAND_SYMBOLS, scratch->data_);
  if (BROTLI_PREDICT_FALSE(pop < 0.0)) {
    return BrotliHistogramBitCostDistanceCommand(histogram, candidate, scratch);
  }
  return pop - candidate->bit_cost_;
}

static BROTLI_INLINE double FastBitCostDistanceDistance(
    const HistogramDistance* BROTLI_RESTRICT histogram,
    const HistogramDistance* BROTLI_RESTRICT candidate,
    HistogramDistance* BROTLI_RESTRICT scratch) {
  double pop;
  if (histogram->total_count_ == 0) return 0.0;
  pop = FastCombinedPopCostGT4(
      histogram->data_, candidate->data_,
      histogram->total_count_ + candidate->total_count_,
      BROTLI_NUM_HISTOGRAM_DISTANCE_SYMBOLS, scratch->data_);
  if (BROTLI_PREDICT_FALSE(pop < 0.0)) {
    return BrotliHistogramBitCostDistanceDistance(
        histogram, candidate, scratch);
  }
  return pop - candidate->bit_cost_;
}
#endif

static BROTLI_INLINE size_t CountLiterals(
    const Command* BROTLI_RESTRICT cmds, const size_t num_commands) {
  /* Count how many we have. */
  size_t total_length = 0;
  size_t i = 0;
  for (; i + 4 <= num_commands; i += 4) {
    total_length += (size_t)cmds[i].insert_len_ +
                    (size_t)cmds[i + 1].insert_len_ +
                    (size_t)cmds[i + 2].insert_len_ +
                    (size_t)cmds[i + 3].insert_len_;
  }
  for (; i < num_commands; ++i) {
    total_length += cmds[i].insert_len_;
  }
  return total_length;
}

/* Exact-bounds [0..len) copy avoiding PLT memcpy calls on short runs. */
static BROTLI_INLINE void CopyShortLiterals(
    uint8_t* BROTLI_RESTRICT dst,
    const uint8_t* BROTLI_RESTRICT src,
    const size_t len) {
  if (len <= 1) {
    if (len == 1) dst[0] = src[0];
  } else if (len <= 4) {
    memcpy(dst, src, 2);
    memcpy(dst + len - 2, src + len - 2, 2);
  } else if (len <= 8) {
    memcpy(dst, src, 4);
    memcpy(dst + len - 4, src + len - 4, 4);
  } else if (len <= 16) {
    memcpy(dst, src, 8);
    memcpy(dst + len - 8, src + len - 8, 8);
  } else {
    memcpy(dst, src, len);
  }
}

static BROTLI_INLINE void CopyLiteralsToByteArray(
    const Command* BROTLI_RESTRICT cmds,
    const size_t num_commands,
    const uint8_t* BROTLI_RESTRICT data,
    const size_t offset,
    const size_t mask,
    uint8_t* BROTLI_RESTRICT literals) {
  size_t pos = 0;
  size_t from_pos = offset & mask;
  size_t i;
  for (i = 0; i < num_commands; ++i) {
    size_t insert_len = cmds[i].insert_len_;
    if (BROTLI_PREDICT_FALSE(from_pos + insert_len > mask)) {
      size_t head_size = mask + 1 - from_pos;
      CopyShortLiterals(literals + pos, data + from_pos, head_size);
      from_pos = 0;
      pos += head_size;
      insert_len -= head_size;
    }
    if (insert_len > 0) {
      CopyShortLiterals(literals + pos, data + from_pos, insert_len);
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

#define HISTOGRAMS_PER_BATCH 64
#define CLUSTERS_PER_BATCH 16

#if defined(BROTLI_BS_SSE2)
#define BrotliHistogramBitCostDistanceLiteral FastBitCostDistanceLiteral
#define BrotliHistogramBitCostDistanceCommand FastBitCostDistanceCommand
#define BrotliHistogramBitCostDistanceDistance FastBitCostDistanceDistance
#endif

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

#if defined(BROTLI_BS_SSE2)
#undef BrotliHistogramBitCostDistanceDistance
#undef BrotliHistogramBitCostDistanceCommand
#undef BrotliHistogramBitCostDistanceLiteral
#undef BrotliCtz8
#endif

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
    if (literals_count == 0) {
      literal_split->num_types = 1;
    } else {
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
       *     increasing encoder complexity; however, output partition would be
       *     less optimal than one produced with forced splitting inside
       *     SplitByteVector (FindBlocks / ClusterBlocks). */
    }
  }

  {
    /* Compute prefix codes for commands. */
    uint16_t* insert_and_copy_codes = BROTLI_ALLOC(m, uint16_t, num_commands);
    size_t i;
    if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(insert_and_copy_codes)) return;
    for (i = 0; i + 4 <= num_commands; i += 4) {
      insert_and_copy_codes[i] = cmds[i].cmd_prefix_;
      insert_and_copy_codes[i + 1] = cmds[i + 1].cmd_prefix_;
      insert_and_copy_codes[i + 2] = cmds[i + 2].cmd_prefix_;
      insert_and_copy_codes[i + 3] = cmds[i + 3].cmd_prefix_;
    }
    for (; i < num_commands; ++i) {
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
      const size_t has_dist =
          (size_t)((CommandCopyLen(cmd) != 0) & (cmd->cmd_prefix_ >= 128));
      distance_prefixes[j] = (uint16_t)(cmd->dist_prefix_ & 0x3FFu);
      j += has_dist;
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
BROTLI_BOOL BrotliBlockSplitterUsesSse2ForTest(void);
BROTLI_BOOL BrotliBlockSplitterUsesSse2ForTest(void) {
#if defined(BROTLI_BS_SSE2)
  return BROTLI_TRUE;
#else
  return BROTLI_FALSE;
#endif
}
double BrotliFastCombinedPopCostGT4ForTest(
    const uint32_t*, const uint32_t*, size_t, size_t, uint32_t*);
double BrotliFastCombinedPopCostGT4ForTest(
    const uint32_t* a, const uint32_t* b, size_t total_count, size_t data_size,
    uint32_t* depth_histo) {
#if defined(BROTLI_BS_SSE2)
  return FastCombinedPopCostGT4(a, b, total_count, data_size, depth_histo);
#else
  BROTLI_UNUSED(a);
  BROTLI_UNUSED(b);
  BROTLI_UNUSED(total_count);
  BROTLI_UNUSED(data_size);
  BROTLI_UNUSED(depth_histo);
  return -2.0;
#endif
}
double BrotliBlockSplitterBitCostDistanceLiteralForTest(
    const HistogramLiteral*, const HistogramLiteral*, HistogramLiteral*);
double BrotliBlockSplitterBitCostDistanceLiteralForTest(
    const HistogramLiteral* histogram, const HistogramLiteral* candidate,
    HistogramLiteral* scratch) {
#if defined(BROTLI_BS_SSE2)
  return FastBitCostDistanceLiteral(histogram, candidate, scratch);
#else
  return BrotliHistogramBitCostDistanceLiteral(histogram, candidate, scratch);
#endif
}
double BrotliBlockSplitterBitCostDistanceCommandForTest(
    const HistogramCommand*, const HistogramCommand*, HistogramCommand*);
double BrotliBlockSplitterBitCostDistanceCommandForTest(
    const HistogramCommand* histogram, const HistogramCommand* candidate,
    HistogramCommand* scratch) {
#if defined(BROTLI_BS_SSE2)
  return FastBitCostDistanceCommand(histogram, candidate, scratch);
#else
  return BrotliHistogramBitCostDistanceCommand(histogram, candidate, scratch);
#endif
}
double BrotliBlockSplitterBitCostDistanceDistanceForTest(
    const HistogramDistance*, const HistogramDistance*, HistogramDistance*);
double BrotliBlockSplitterBitCostDistanceDistanceForTest(
    const HistogramDistance* histogram, const HistogramDistance* candidate,
    HistogramDistance* scratch) {
#if defined(BROTLI_BS_SSE2)
  return FastBitCostDistanceDistance(histogram, candidate, scratch);
#else
  return BrotliHistogramBitCostDistanceDistance(histogram, candidate, scratch);
#endif
}
#endif

#undef BROTLI_BS_SSE2

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
