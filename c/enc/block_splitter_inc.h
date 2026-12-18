/* NOLINT(build/header_guard) */
/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* template parameters: FN, DataType */

#define HistogramType FN(Histogram)

static BROTLI_INLINE void FN(InitialEntropyCodes)(
    const DataType* BROTLI_RESTRICT data, size_t length,
    size_t stride,
    size_t num_histograms,
    HistogramType* BROTLI_RESTRICT histograms) {
  uint32_t seed = 7;
  size_t block_length = length / num_histograms;
  size_t i;
  FN(ClearHistograms)(histograms, num_histograms);
  for (i = 0; i < num_histograms; ++i) {
    size_t pos = length * i / num_histograms;
    if (i != 0) {
      pos += MyRand(&seed) % block_length;
    }
    if (pos + stride >= length) {
      pos = length - stride - 1;
    }
    FN(HistogramAddVector)(&histograms[i], data + pos, stride);
  }
}

static BROTLI_INLINE void FN(RandomSample)(
    uint32_t* seed,
    const DataType* BROTLI_RESTRICT data,
    size_t length,
    size_t stride,
    HistogramType* BROTLI_RESTRICT sample) {
  size_t pos = 0;
  if (stride >= length) {
    stride = length;
  } else {
    pos = MyRand(seed) % (length - stride + 1);
  }
  FN(HistogramAddVector)(sample, data + pos, stride);
}

static BROTLI_INLINE void FN(RefineEntropyCodes)(
    const DataType* BROTLI_RESTRICT data, size_t length,
    size_t stride,
    size_t num_histograms,
    HistogramType* BROTLI_RESTRICT histograms) {
  size_t iters =
      kIterMulForRefining * length / stride + kMinItersForRefining;
  uint32_t seed = 7;
  size_t iter;
  size_t h = 0;
  iters = ((iters + num_histograms - 1) / num_histograms) * num_histograms;
  for (iter = 0; iter < iters; ++iter) {
    FN(RandomSample)(&seed, data, length, stride, &histograms[h]);
    if (++h == num_histograms) h = 0;
  }
}

/* Assigns a block id from the range [0, num_histograms) to each data element
   in data[0..length) and fills in block_id[0..length) with the assigned values.
   Returns the number of blocks, i.e. one plus the number of block switches. */
static BROTLI_INLINE size_t FN(FindBlocks)(
    const DataType* BROTLI_RESTRICT data, const size_t length,
    const double block_switch_bitcost,
    const size_t num_histograms,
    const HistogramType* BROTLI_RESTRICT histograms,
    double* BROTLI_RESTRICT insert_cost,
    double* BROTLI_RESTRICT cost,
    uint8_t* BROTLI_RESTRICT switch_signal,
    uint8_t* BROTLI_RESTRICT block_id) {
  const size_t alphabet_size = FN(HistogramDataSize)();
  const size_t bitmap_len = (num_histograms + 7) >> 3;
  size_t num_blocks = 1;
  size_t byte_ix;
  size_t i;
  size_t j;
#if defined(BROTLI_BS_SSE2)
  const size_t k8 = num_histograms & ~(size_t)7;
#endif
  BROTLI_DCHECK(num_histograms <= 256);

  /* Trivial case: single histogram -> single block type. */
  if (num_histograms <= 1) {
    memset(block_id, 0, length);
    return 1;
  }

  /* Fill bitcost for each symbol of all histograms sequentially per histogram.
   * Non-existing symbol cost: 2 + log2(total_count).
   * Regular symbol cost: -log2(symbol_count / total_count). */
  for (j = 0; j < num_histograms; ++j) {
    const HistogramType* BROTLI_RESTRICT h = &histograms[j];
    const double log2_total = FastLog2((uint32_t)h->total_count_);
    const double zero_cost = log2_total + 2.0;
    double* BROTLI_RESTRICT dst = insert_cost + j;
    for (i = 0; i < alphabet_size; ++i) {
      const uint32_t cnt = h->data_[i];
      double bits;
      if (cnt == 0) {
        bits = zero_cost;
      } else if (BROTLI_PREDICT_TRUE(cnt < BROTLI_LOG2_TABLE_SIZE)) {
        bits = log2_total - kBrotliLog2Table[cnt];
      } else {
        bits = log2_total - FastLog2(cnt);
      }
      *dst = bits;
      dst += num_histograms;
    }
  }

  /* After each iteration of this loop, cost[k] will contain the difference
     between the minimum cost of arriving at the current byte position using
     entropy code k, and the minimum cost of arriving at the current byte
     position. This difference is capped at the block switch cost, and if it
     reaches block switch cost, it means that when we trace back from the last
     position, we need to switch here. */
#if defined(BROTLI_BS_SSE2)
  {
    static const size_t prologue_length = 2000;
    static const double multiplier = 0.07 / 2000;
    uint8_t* BROTLI_RESTRICT sw_ptr = switch_signal;
    double prev_min;
    {
      const double* BROTLI_RESTRICT ic0 =
          insert_cost + (size_t)data[0] * num_histograms;
      uint8_t best_id = 0;
      size_t k;
      if (BROTLI_PREDICT_TRUE(k8 > 0)) {
        const __m128i v_eight = _mm_set1_epi32(8);
        __m128i v_k = v_eight;
        __m128i v_best_k = _mm_setzero_si128();
        __m128d v_min;
        {
          const __m128d c0 = _mm_loadu_pd(ic0);
          const __m128d c1 = _mm_loadu_pd(ic0 + 2);
          const __m128d c2 = _mm_loadu_pd(ic0 + 4);
          const __m128d c3 = _mm_loadu_pd(ic0 + 6);
          _mm_storeu_pd(cost, c0);
          _mm_storeu_pd(cost + 2, c1);
          _mm_storeu_pd(cost + 4, c2);
          _mm_storeu_pd(cost + 6, c3);
          v_min = _mm_min_pd(_mm_min_pd(c0, c1), _mm_min_pd(c2, c3));
        }
        for (k = 8; k < k8; k += 8) {
          const __m128d c0 = _mm_loadu_pd(ic0 + k);
          const __m128d c1 = _mm_loadu_pd(ic0 + k + 2);
          const __m128d c2 = _mm_loadu_pd(ic0 + k + 4);
          const __m128d c3 = _mm_loadu_pd(ic0 + k + 6);
          const __m128d m0123 =
              _mm_min_pd(_mm_min_pd(c0, c1), _mm_min_pd(c2, c3));
          const __m128i cmp = _mm_castpd_si128(_mm_cmplt_pd(m0123, v_min));
          _mm_storeu_pd(cost + k, c0);
          _mm_storeu_pd(cost + k + 2, c1);
          _mm_storeu_pd(cost + k + 4, c2);
          _mm_storeu_pd(cost + k + 6, c3);
          v_min = _mm_min_pd(v_min, m0123);
          v_best_k = _mm_or_si128(
              _mm_andnot_si128(cmp, v_best_k), _mm_and_si128(cmp, v_k));
          v_k = _mm_add_epi32(v_k, v_eight);
        }
        {
          const __m128d v_min_hi = _mm_unpackhi_pd(v_min, v_min);
          const double min0 = _mm_cvtsd_f64(v_min);
          const double min1 = _mm_cvtsd_f64(v_min_hi);
          const size_t k0 = (uint32_t)_mm_cvtsi128_si32(v_best_k);
          const size_t k1 =
              (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(v_best_k, 8));
          size_t best_k = (min0 <= min1) ? k0 : k1;
          const __m128d v_cmin =
              _mm_min_pd(_mm_unpacklo_pd(v_min, v_min), v_min_hi);
          uint32_t eq;
          if (BROTLI_PREDICT_FALSE(min0 == min1) && k1 < k0) best_k = k1;
          eq = (uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(ic0 + best_k), v_cmin)) |
               ((uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(ic0 + best_k + 2), v_cmin)) << 2) |
               ((uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(ic0 + best_k + 4), v_cmin)) << 4) |
               ((uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(ic0 + best_k + 6), v_cmin)) << 6);
          prev_min = _mm_cvtsd_f64(v_cmin);
          best_id = (uint8_t)(best_k + BrotliCtz8(eq));
        }
        for (k = k8; k + 2 <= num_histograms; k += 2) {
          const __m128d c0 = _mm_loadu_pd(ic0 + k);
          const double c_lo = _mm_cvtsd_f64(c0);
          const double c_hi = _mm_cvtsd_f64(_mm_unpackhi_pd(c0, c0));
          _mm_storeu_pd(cost + k, c0);
          if (BROTLI_PREDICT_FALSE(c_lo < prev_min)) {
            prev_min = c_lo;
            best_id = (uint8_t)k;
          }
          if (BROTLI_PREDICT_FALSE(c_hi < prev_min)) {
            prev_min = c_hi;
            best_id = (uint8_t)(k + 1);
          }
        }
        if (k < num_histograms) {
          const double c = ic0[k];
          cost[k] = c;
          if (BROTLI_PREDICT_FALSE(c < prev_min)) {
            prev_min = c;
            best_id = (uint8_t)k;
          }
        }
      } else {
        prev_min = ic0[0];
        cost[0] = prev_min;
        for (k = 1; k < num_histograms; ++k) {
          const double c = ic0[k];
          cost[k] = c;
          if (c < prev_min) {
            prev_min = c;
            best_id = (uint8_t)k;
          }
        }
      }
      block_id[0] = best_id;
    }

    for (byte_ix = 1; byte_ix < length; ++byte_ix) {
      const double* BROTLI_RESTRICT ic_row =
          insert_cost + (size_t)data[byte_ix] * num_histograms;
      double prev_sw = block_switch_bitcost;
      double min_cost;
      uint8_t best_id = 0;
      size_t k;
      if (BROTLI_PREDICT_FALSE(byte_ix - 1 < prologue_length)) {
        prev_sw *= 0.77 + multiplier * (double)(int64_t)(uint32_t)(byte_ix - 1);
      }
      if (BROTLI_PREDICT_TRUE(k8 > 0)) {
        const __m128d v_pmin = _mm_set1_pd(prev_min);
        const __m128d v_psw = _mm_set1_pd(prev_sw);
        const __m128i v_eight = _mm_set1_epi32(8);
        __m128i v_k = v_eight;
        __m128i v_best_k = _mm_setzero_si128();
        __m128d v_min;
        {
          const __m128d d0 = _mm_sub_pd(_mm_loadu_pd(cost), v_pmin);
          const __m128d d1 = _mm_sub_pd(_mm_loadu_pd(cost + 2), v_pmin);
          const __m128d d2 = _mm_sub_pd(_mm_loadu_pd(cost + 4), v_pmin);
          const __m128d d3 = _mm_sub_pd(_mm_loadu_pd(cost + 6), v_pmin);
          const uint32_t m0 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d0, v_psw));
          const uint32_t m1 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d1, v_psw));
          const uint32_t m2 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d2, v_psw));
          const uint32_t m3 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d3, v_psw));
          const __m128d c0 =
              _mm_add_pd(_mm_min_pd(d0, v_psw), _mm_loadu_pd(ic_row));
          const __m128d c1 =
              _mm_add_pd(_mm_min_pd(d1, v_psw), _mm_loadu_pd(ic_row + 2));
          const __m128d c2 =
              _mm_add_pd(_mm_min_pd(d2, v_psw), _mm_loadu_pd(ic_row + 4));
          const __m128d c3 =
              _mm_add_pd(_mm_min_pd(d3, v_psw), _mm_loadu_pd(ic_row + 6));
          sw_ptr[0] = (uint8_t)(m0 | (m1 << 2) | (m2 << 4) | (m3 << 6));
          _mm_storeu_pd(cost, c0);
          _mm_storeu_pd(cost + 2, c1);
          _mm_storeu_pd(cost + 4, c2);
          _mm_storeu_pd(cost + 6, c3);
          v_min = _mm_min_pd(_mm_min_pd(c0, c1), _mm_min_pd(c2, c3));
        }
        for (k = 8; k < k8; k += 8) {
          const __m128d d0 = _mm_sub_pd(_mm_loadu_pd(cost + k), v_pmin);
          const __m128d d1 = _mm_sub_pd(_mm_loadu_pd(cost + k + 2), v_pmin);
          const __m128d d2 = _mm_sub_pd(_mm_loadu_pd(cost + k + 4), v_pmin);
          const __m128d d3 = _mm_sub_pd(_mm_loadu_pd(cost + k + 6), v_pmin);
          const uint32_t m0 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d0, v_psw));
          const uint32_t m1 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d1, v_psw));
          const uint32_t m2 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d2, v_psw));
          const uint32_t m3 = (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d3, v_psw));
          const __m128d c0 =
              _mm_add_pd(_mm_min_pd(d0, v_psw), _mm_loadu_pd(ic_row + k));
          const __m128d c1 =
              _mm_add_pd(_mm_min_pd(d1, v_psw), _mm_loadu_pd(ic_row + k + 2));
          const __m128d c2 =
              _mm_add_pd(_mm_min_pd(d2, v_psw), _mm_loadu_pd(ic_row + k + 4));
          const __m128d c3 =
              _mm_add_pd(_mm_min_pd(d3, v_psw), _mm_loadu_pd(ic_row + k + 6));
          const __m128d m0123 =
              _mm_min_pd(_mm_min_pd(c0, c1), _mm_min_pd(c2, c3));
          const __m128i cmp = _mm_castpd_si128(_mm_cmplt_pd(m0123, v_min));
          sw_ptr[k >> 3] = (uint8_t)(m0 | (m1 << 2) | (m2 << 4) | (m3 << 6));
          _mm_storeu_pd(cost + k, c0);
          _mm_storeu_pd(cost + k + 2, c1);
          _mm_storeu_pd(cost + k + 4, c2);
          _mm_storeu_pd(cost + k + 6, c3);
          v_min = _mm_min_pd(v_min, m0123);
          v_best_k = _mm_or_si128(
              _mm_andnot_si128(cmp, v_best_k), _mm_and_si128(cmp, v_k));
          v_k = _mm_add_epi32(v_k, v_eight);
        }
        {
          const __m128d v_min_hi = _mm_unpackhi_pd(v_min, v_min);
          const double min0 = _mm_cvtsd_f64(v_min);
          const double min1 = _mm_cvtsd_f64(v_min_hi);
          const size_t k0 = (uint32_t)_mm_cvtsi128_si32(v_best_k);
          const size_t k1 =
              (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(v_best_k, 8));
          size_t best_k = (min0 <= min1) ? k0 : k1;
          const __m128d v_cmin =
              _mm_min_pd(_mm_unpacklo_pd(v_min, v_min), v_min_hi);
          uint32_t eq;
          if (BROTLI_PREDICT_FALSE(min0 == min1) && k1 < k0) best_k = k1;
          eq = (uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(cost + best_k), v_cmin)) |
               ((uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(cost + best_k + 2), v_cmin)) << 2) |
               ((uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(cost + best_k + 4), v_cmin)) << 4) |
               ((uint32_t)_mm_movemask_pd(
                   _mm_cmpeq_pd(_mm_loadu_pd(cost + best_k + 6), v_cmin)) << 6);
          min_cost = _mm_cvtsd_f64(v_cmin);
          best_id = (uint8_t)(best_k + BrotliCtz8(eq));
        }
        if (k8 < num_histograms) {
          uint32_t tail_sig = 0;
          for (k = k8; k + 2 <= num_histograms; k += 2) {
            const __m128d d0 = _mm_sub_pd(_mm_loadu_pd(cost + k), v_pmin);
            const uint32_t m0 =
                (uint32_t)_mm_movemask_pd(_mm_cmpge_pd(d0, v_psw));
            const __m128d c0 =
                _mm_add_pd(_mm_min_pd(d0, v_psw), _mm_loadu_pd(ic_row + k));
            const double c_lo = _mm_cvtsd_f64(c0);
            const double c_hi = _mm_cvtsd_f64(_mm_unpackhi_pd(c0, c0));
            _mm_storeu_pd(cost + k, c0);
            tail_sig |= m0 << (k & 7);
            if (BROTLI_PREDICT_FALSE(c_lo < min_cost)) {
              min_cost = c_lo;
              best_id = (uint8_t)k;
            }
            if (BROTLI_PREDICT_FALSE(c_hi < min_cost)) {
              min_cost = c_hi;
              best_id = (uint8_t)(k + 1);
            }
          }
          if (k < num_histograms) {
            double d = cost[k] - prev_min;
            double c;
            if (d >= prev_sw) {
              d = prev_sw;
              tail_sig |= 1u << (k & 7);
            }
            c = d + ic_row[k];
            cost[k] = c;
            if (BROTLI_PREDICT_FALSE(c < min_cost)) {
              min_cost = c;
              best_id = (uint8_t)k;
            }
          }
          sw_ptr[k8 >> 3] = (uint8_t)tail_sig;
        }
      } else {
        uint32_t tail_sig = 0;
        double d0 = cost[0] - prev_min;
        if (d0 >= prev_sw) {
          d0 = prev_sw;
          tail_sig = 1u;
        }
        min_cost = d0 + ic_row[0];
        cost[0] = min_cost;
        for (k = 1; k < num_histograms; ++k) {
          double dk = cost[k] - prev_min;
          double c;
          if (dk >= prev_sw) {
            dk = prev_sw;
            tail_sig |= 1u << k;
          }
          c = dk + ic_row[k];
          cost[k] = c;
          if (c < min_cost) {
            min_cost = c;
            best_id = (uint8_t)k;
          }
        }
        sw_ptr[0] = (uint8_t)tail_sig;
      }
      block_id[byte_ix] = best_id;
      prev_min = min_cost;
      sw_ptr += bitmap_len;
    }
    memset(sw_ptr, 0, bitmap_len);
  }
#else
  memset(cost, 0, sizeof(cost[0]) * num_histograms);
  memset(switch_signal, 0, sizeof(switch_signal[0]) * length * bitmap_len);
  for (byte_ix = 0; byte_ix < length; ++byte_ix) {
    const size_t ix = byte_ix * bitmap_len;
    const size_t symbol = data[byte_ix];
    const double* BROTLI_RESTRICT ic_row = insert_cost + symbol * num_histograms;
    double min_cost = cost[0] + ic_row[0];
    double block_switch_cost = block_switch_bitcost;
    static const size_t prologue_length = 2000;
    static const double multiplier = 0.07 / 2000;
    uint8_t best_id = 0;
    size_t k;
    for (k = 0; k < num_histograms; ++k) {
      /* We are coding the symbol with entropy code k. */
      const double c = cost[k] + ic_row[k];
      cost[k] = c;
      if (c < min_cost) {
        min_cost = c;
        best_id = (uint8_t)k;
      }
    }
    block_id[byte_ix] = best_id;
    /* More blocks for the beginning. */
    if (byte_ix < prologue_length) {
      block_switch_cost *= 0.77 + multiplier * (double)byte_ix;
    }
    for (k = 0; k < num_histograms; ++k) {
      cost[k] -= min_cost;
      if (cost[k] >= block_switch_cost) {
        const uint8_t mask = (uint8_t)(1u << (k & 7));
        cost[k] = block_switch_cost;
        BROTLI_DCHECK((k >> 3) < bitmap_len);
        switch_signal[ix + (k >> 3)] |= mask;
      }
    }
  }
#endif

  byte_ix = length - 1;
  {  /* Trace back from the last position and switch at the marked places. */
    size_t ix = byte_ix * bitmap_len;
    uint8_t cur_id = block_id[byte_ix];
    uint8_t mask = (uint8_t)(1u << (cur_id & 7));
    size_t byte_off = (size_t)(cur_id >> 3);
    while (byte_ix > 0) {
      BROTLI_DCHECK(byte_off < bitmap_len);
      --byte_ix;
      ix -= bitmap_len;
      if (switch_signal[ix + byte_off] & mask) {
        const uint8_t prev_id = block_id[byte_ix];
        if (cur_id != prev_id) {
          cur_id = prev_id;
          mask = (uint8_t)(1u << (cur_id & 7));
          byte_off = (size_t)(cur_id >> 3);
          ++num_blocks;
        }
      }
      block_id[byte_ix] = cur_id;
    }
  }
  return num_blocks;
}

static BROTLI_INLINE size_t FN(RemapAndBuildBlockHistograms)(
    const DataType* BROTLI_RESTRICT data, const size_t length,
    const uint8_t* BROTLI_RESTRICT block_ids,
    uint16_t* BROTLI_RESTRICT new_id, const size_t num_histograms,
    HistogramType* BROTLI_RESTRICT histograms) {
  static const uint16_t kInvalidId = (uint16_t)0xFFFFu;
  uint16_t next_id = 0;
  size_t k = 0;
  memset(new_id, 0xFF, num_histograms * sizeof(uint16_t));
  while (k < length) {
    const uint8_t b = block_ids[k];
    uint16_t id = new_id[b];
    const size_t start = k;
    HistogramType* BROTLI_RESTRICT h;
    BROTLI_DCHECK(b < num_histograms);
    if (id == kInvalidId) {
      id = next_id++;
      new_id[b] = id;
      FN(HistogramClear)(&histograms[id]);
    }
    h = &histograms[id];
    do {
      ++h->data_[data[k++]];
    } while (k < length && block_ids[k] == b);
    h->total_count_ += (k - start);
  }
  BROTLI_DCHECK(next_id <= num_histograms);
  return next_id;
}

/* Given the initial partitioning build partitioning with limited number
 * of histograms (and block types). */
static BROTLI_INLINE void FN(ClusterBlocks)(
    MemoryManager* m,
    const DataType* BROTLI_RESTRICT data, const size_t length,
    const size_t num_blocks,
    uint8_t* BROTLI_RESTRICT block_ids,
    BlockSplit* split) {
  uint32_t* histogram_symbols = BROTLI_ALLOC(m, uint32_t, num_blocks);
  uint32_t* u32 =
      BROTLI_ALLOC(m, uint32_t, num_blocks + 4 * HISTOGRAMS_PER_BATCH);
  const size_t expected_num_clusters = CLUSTERS_PER_BATCH *
      (num_blocks + HISTOGRAMS_PER_BATCH - 1) / HISTOGRAMS_PER_BATCH;
  size_t all_histograms_capacity = expected_num_clusters;
  HistogramType* all_histograms =
      BROTLI_ALLOC(m, HistogramType, all_histograms_capacity);
  size_t cluster_size_capacity = expected_num_clusters;
  uint32_t* cluster_size = BROTLI_ALLOC(m, uint32_t, cluster_size_capacity);
  size_t num_clusters = 0;
  HistogramType* histograms = BROTLI_ALLOC(m, HistogramType,
      BROTLI_MIN(size_t, num_blocks, HISTOGRAMS_PER_BATCH));
  size_t max_num_pairs =
      HISTOGRAMS_PER_BATCH * HISTOGRAMS_PER_BATCH / 2;
  size_t pairs_capacity = max_num_pairs + 1;
  HistogramPair* pairs = BROTLI_ALLOC(m, HistogramPair, pairs_capacity);
  size_t pos = 0;
  uint32_t* clusters;
  size_t num_final_clusters;
  static const uint32_t kInvalidIndex = BROTLI_UINT32_MAX;
  uint32_t* new_index;
  size_t i;
  uint32_t* BROTLI_RESTRICT const sizes =
      u32 ? (u32 + 0 * HISTOGRAMS_PER_BATCH) : NULL;
  uint32_t* BROTLI_RESTRICT const new_clusters =
      u32 ? (u32 + 1 * HISTOGRAMS_PER_BATCH) : NULL;
  uint32_t* BROTLI_RESTRICT const symbols =
      u32 ? (u32 + 2 * HISTOGRAMS_PER_BATCH) : NULL;
  uint32_t* BROTLI_RESTRICT const remap =
      u32 ? (u32 + 3 * HISTOGRAMS_PER_BATCH) : NULL;
  uint32_t* BROTLI_RESTRICT const block_lengths =
      u32 ? (u32 + 4 * HISTOGRAMS_PER_BATCH) : NULL;
  /* TODO(eustas): move to arena? */
  HistogramType* tmp = BROTLI_ALLOC(m, HistogramType, 2);

  if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(histogram_symbols) ||
      BROTLI_IS_NULL(u32) || BROTLI_IS_NULL(all_histograms) ||
      BROTLI_IS_NULL(cluster_size) || BROTLI_IS_NULL(histograms) ||
      BROTLI_IS_NULL(pairs) || BROTLI_IS_NULL(tmp)) {
    return;
  }

  memset(u32, 0, (num_blocks + 4 * HISTOGRAMS_PER_BATCH) * sizeof(uint32_t));

  /* Calculate block lengths (convert repeating values -> series length). */
  if (num_blocks == 1) {
    block_lengths[0] = (uint32_t)length;
  } else {
    size_t block_idx = 0;
    uint32_t run_len = 1;
    uint8_t cur = block_ids[0];
    for (i = 1; i < length; ++i) {
      const uint8_t next = block_ids[i];
      if (next == cur) {
        ++run_len;
      } else {
        BROTLI_DCHECK(block_idx < num_blocks);
        block_lengths[block_idx++] = run_len;
        cur = next;
        run_len = 1;
      }
    }
    BROTLI_DCHECK(block_idx + 1 == num_blocks);
    block_lengths[block_idx] = run_len;
  }

  /* Pre-cluster blocks (cluster batches). */
  for (i = 0; i < num_blocks; i += HISTOGRAMS_PER_BATCH) {
    const size_t num_to_combine =
        BROTLI_MIN(size_t, num_blocks - i, HISTOGRAMS_PER_BATCH);
    size_t num_new_clusters;
    size_t j;
    for (j = 0; j < num_to_combine; ++j) {
      const size_t block_length = block_lengths[i + j];
      FN(HistogramClear)(&histograms[j]);
      FN(HistogramAddVector)(&histograms[j], data + pos, block_length);
      pos += block_length;
      histograms[j].bit_cost_ = FN(BrotliPopulationCost)(&histograms[j]);
      new_clusters[j] = (uint32_t)j;
      symbols[j] = (uint32_t)j;
      sizes[j] = 1;
    }
    num_new_clusters = FN(BrotliHistogramCombine)(
        histograms, tmp, sizes, symbols, new_clusters, pairs, num_to_combine,
        num_to_combine, HISTOGRAMS_PER_BATCH, max_num_pairs);
    BROTLI_ENSURE_CAPACITY(m, HistogramType, all_histograms,
        all_histograms_capacity, num_clusters + num_new_clusters);
    BROTLI_ENSURE_CAPACITY(m, uint32_t, cluster_size,
        cluster_size_capacity, num_clusters + num_new_clusters);
    if (BROTLI_IS_OOM(m)) return;
    for (j = 0; j < num_new_clusters; ++j) {
      all_histograms[num_clusters + j] = histograms[new_clusters[j]];
      cluster_size[num_clusters + j] = sizes[new_clusters[j]];
      remap[new_clusters[j]] = (uint32_t)j;
    }
    for (j = 0; j < num_to_combine; ++j) {
      histogram_symbols[i + j] = (uint32_t)num_clusters + remap[symbols[j]];
    }
    num_clusters += num_new_clusters;
  }
  BROTLI_FREE(m, histograms);

  /* Final clustering. */
  max_num_pairs =
      BROTLI_MIN(size_t, 64 * num_clusters, (num_clusters / 2) * num_clusters);
  if (pairs_capacity < max_num_pairs + 1) {
    BROTLI_FREE(m, pairs);
    pairs = BROTLI_ALLOC(m, HistogramPair, max_num_pairs + 1);
    if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(pairs)) return;
  }
  clusters = BROTLI_ALLOC(m, uint32_t, num_clusters);
  if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(clusters)) return;
#if defined(__clang__)
#pragma clang loop vectorize(disable)
#endif
  for (i = 0; i < num_clusters; ++i) {
    clusters[i] = (uint32_t)i;
  }
  num_final_clusters = FN(BrotliHistogramCombine)(
      all_histograms, tmp, cluster_size, histogram_symbols, clusters, pairs,
      num_clusters, num_blocks, BROTLI_MAX_NUMBER_OF_BLOCK_TYPES,
      max_num_pairs);
  BROTLI_FREE(m, pairs);
  BROTLI_FREE(m, cluster_size);

  /* Assign blocks to final histograms. */
  new_index = BROTLI_ALLOC(m, uint32_t, num_clusters);
  if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(new_index)) return;
  if (num_final_clusters == 1) {
    BROTLI_FREE(m, tmp);
    BROTLI_FREE(m, clusters);
    BROTLI_FREE(m, all_histograms);
    BROTLI_ENSURE_CAPACITY(
        m, uint8_t, split->types, split->types_alloc_size, num_blocks);
    BROTLI_ENSURE_CAPACITY(
        m, uint32_t, split->lengths, split->lengths_alloc_size, num_blocks);
    if (BROTLI_IS_OOM(m)) return;
    split->types[0] = 0;
    split->lengths[0] = (uint32_t)length;
    split->num_blocks = 1;
    split->num_types = 1;
  } else {
    uint32_t next_index = 0;
    for (i = 0; i < num_clusters; ++i) new_index[i] = kInvalidIndex;
    pos = 0;
    for (i = 0; i < num_blocks; ++i) {
      const size_t block_length = block_lengths[i];
      size_t j;
      uint32_t best_out;
      double best_bits;
      FN(HistogramClear)(tmp);
      FN(HistogramAddVector)(tmp, data + pos, block_length);
      pos += block_length;
      /* Among equally good histograms prefer last used. */
      /* TODO(eustas): should we give a block-switch discount here? */
      best_out = (i == 0) ? histogram_symbols[0] : histogram_symbols[i - 1];
      best_bits = FN(BrotliHistogramBitCostDistance)(
          tmp, &all_histograms[best_out], tmp + 1);
      for (j = 0; j < num_final_clusters; ++j) {
        const uint32_t cand = clusters[j];
        double cur_bits;
        if (cand == best_out) continue;
        cur_bits = FN(BrotliHistogramBitCostDistance)(
            tmp, &all_histograms[cand], tmp + 1);
        if (cur_bits < best_bits) {
          best_bits = cur_bits;
          best_out = cand;
        }
      }
      histogram_symbols[i] = best_out;
      if (new_index[best_out] == kInvalidIndex) {
        new_index[best_out] = next_index++;
      }
    }
    BROTLI_FREE(m, tmp);
    BROTLI_FREE(m, clusters);
    BROTLI_FREE(m, all_histograms);
    BROTLI_ENSURE_CAPACITY(
        m, uint8_t, split->types, split->types_alloc_size, num_blocks);
    BROTLI_ENSURE_CAPACITY(
        m, uint32_t, split->lengths, split->lengths_alloc_size, num_blocks);
    if (BROTLI_IS_OOM(m)) return;

    /* Rewrite final assignment to block-split. There might be less blocks
     * than |num_blocks| due to clustering. */
    {
      uint32_t cur_length = 0;
      size_t block_idx = 0;
      uint8_t max_type = 0;
      for (i = 0; i < num_blocks; ++i) {
        cur_length += block_lengths[i];
        if (i + 1 == num_blocks ||
            histogram_symbols[i] != histogram_symbols[i + 1]) {
          const uint8_t id = (uint8_t)new_index[histogram_symbols[i]];
          split->types[block_idx] = id;
          split->lengths[block_idx] = cur_length;
          max_type = BROTLI_MAX(uint8_t, max_type, id);
          cur_length = 0;
          ++block_idx;
        }
      }
      split->num_blocks = block_idx;
      split->num_types = (size_t)max_type + 1;
    }
  }
  BROTLI_FREE(m, new_index);
  BROTLI_FREE(m, u32);
  BROTLI_FREE(m, histogram_symbols);
}

/* Create BlockSplit (partitioning) given the limits, estimates and "effort"
 * parameters.
 *
 * NB: max_histograms is often less than number of histograms allowed by format;
 *     this is done intentionally, to save some "space" for context-aware
 *     clustering (here entropy is estimated for context-free symbols). */
static BROTLI_INLINE void FN(SplitByteVector)(
    MemoryManager* m,
    const DataType* BROTLI_RESTRICT data, const size_t length,
    const size_t symbols_per_histogram,
    const size_t max_histograms,
    const size_t sampling_stride_length,
    const double block_switch_cost,
    const BrotliEncoderParams* params,
    BlockSplit* split) {
  const size_t data_size = FN(HistogramDataSize)();
  HistogramType* histograms;
  /* Calculate number of histograms; initial estimate is one histogram per
   * specified amount of symbols; however, this value is capped. */
  size_t num_histograms = length / symbols_per_histogram + 1;
  if (num_histograms > max_histograms) {
    num_histograms = max_histograms;
  }

  /* Corner case: no input. */
  if (length == 0) {
    split->num_types = 1;
    return;
  }

  if (length < kMinLengthForBlockSplitting) {
    BROTLI_ENSURE_CAPACITY(m, uint8_t,
        split->types, split->types_alloc_size, split->num_blocks + 1);
    BROTLI_ENSURE_CAPACITY(m, uint32_t,
        split->lengths, split->lengths_alloc_size, split->num_blocks + 1);
    if (BROTLI_IS_OOM(m)) return;
    split->num_types = 1;
    split->types[split->num_blocks] = 0;
    split->lengths[split->num_blocks] = (uint32_t)length;
    split->num_blocks++;
    return;
  }
  histograms = BROTLI_ALLOC(m, HistogramType, num_histograms + 1);
  if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(histograms)) return;
  /* Find good entropy codes. */
  FN(InitialEntropyCodes)(data, length,
                          sampling_stride_length,
                          num_histograms, histograms);
  FN(RefineEntropyCodes)(data, length,
                         sampling_stride_length,
                         num_histograms, histograms);
  {
    /* Find a good path through literals with the good entropy codes. */
    uint8_t* block_ids = BROTLI_ALLOC(m, uint8_t, length);
    size_t num_blocks = 0;
    const size_t bitmaplen = (num_histograms + 7) >> 3;
    double* insert_cost = BROTLI_ALLOC(m, double, data_size * num_histograms);
    double* cost = BROTLI_ALLOC(m, double, num_histograms);
    uint8_t* switch_signal = BROTLI_ALLOC(m, uint8_t, length * bitmaplen);
    uint16_t* new_id = BROTLI_ALLOC(m, uint16_t, num_histograms);
    const size_t iters = params->quality < HQ_ZOPFLIFICATION_QUALITY ? 3 : 10;
    size_t i;
    if (BROTLI_IS_OOM(m) || BROTLI_IS_NULL(block_ids) ||
        BROTLI_IS_NULL(insert_cost) || BROTLI_IS_NULL(cost) ||
        BROTLI_IS_NULL(switch_signal) || BROTLI_IS_NULL(new_id)) {
      return;
    }
    for (i = 0; i < iters; ++i) {
      num_blocks = FN(FindBlocks)(data, length,
                                  block_switch_cost,
                                  num_histograms, histograms,
                                  insert_cost, cost, switch_signal,
                                  block_ids);
      if (num_blocks <= 1 || i + 1 == iters) break;
      num_histograms = FN(RemapAndBuildBlockHistograms)(
          data, length, block_ids, new_id, num_histograms, histograms);
    }
    BROTLI_FREE(m, insert_cost);
    BROTLI_FREE(m, cost);
    BROTLI_FREE(m, switch_signal);
    BROTLI_FREE(m, new_id);
    BROTLI_FREE(m, histograms);
    FN(ClusterBlocks)(m, data, length, num_blocks, block_ids, split);
    if (BROTLI_IS_OOM(m)) return;
    BROTLI_FREE(m, block_ids);
  }
}

#undef HistogramType
