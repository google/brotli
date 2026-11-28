/* NOLINT(build/header_guard) */
/* Copyright 2010 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* template parameters: FN */

/* A (forgetful) hash table to the data seen by the compressor, to
   help create backward references to previous data.

   This is a hash map of fixed size (bucket_size_) to a ring buffer of
   fixed size (block_size_). The ring buffer contains the last block_size_
   index positions of the given hash key in the compressed data. */

#define HashLongestMatch HASHER()

static BROTLI_INLINE size_t FN(HashTypeLength)(void) { return 8; }
static BROTLI_INLINE size_t FN(StoreLookahead)(void) { return 8; }

/* HashBytes is the function that chooses the bucket to place the address in. */
static BROTLI_INLINE size_t FN(HashBytes)(const uint8_t* BROTLI_RESTRICT data,
                                          uint64_t hash_mul) {
  const uint64_t h = BROTLI_UNALIGNED_LOAD64LE(data) * hash_mul;
  /* The higher bits contain more mixture from the multiplication,
     so we take our results from there. */
  return (size_t)(h >> (64 - 15));
}

typedef struct HashLongestMatch {
  /* Number of hash buckets. */
  size_t bucket_size_;
  /* Only block_size_ newest backward references are kept,
     and the older are forgotten. */
  size_t block_size_;
  /* Hash multiplier tuned to match length. */
  uint64_t hash_mul_;
  /* Mask for accessing entries in a block (in a ring-buffer manner). */
  uint32_t block_mask_;

  int block_bits_;
  int num_last_distances_to_check_;

  /* Shortcuts. */
  HasherCommon* common_;

  /* --- Dynamic size members --- */

  /* Number of entries in a particular bucket. */
  uint16_t* num_;  /* uint16_t[bucket_size]; */

  /* Buckets containing block_size_ of backward references. */
  uint32_t* buckets_;  /* uint32_t[bucket_size * block_size]; */
} HashLongestMatch;

static void FN(Initialize)(
    HasherCommon* common, HashLongestMatch* BROTLI_RESTRICT self,
    const BrotliEncoderParams* params) {
  self->common_ = common;

  BROTLI_UNUSED(params);
  self->hash_mul_ = kHashMul64 << (64 - 5 * 8);
  BROTLI_DCHECK(common->params.bucket_bits == 15);
  self->bucket_size_ = (size_t)1 << common->params.bucket_bits;
  self->block_bits_ = common->params.block_bits;
  self->block_size_ = (size_t)1 << common->params.block_bits;
  self->block_mask_ = (uint32_t)(self->block_size_ - 1);
  self->num_last_distances_to_check_ =
      common->params.num_last_distances_to_check;
  self->num_ = (uint16_t*)common->extra[0];
  self->buckets_ = (uint32_t*)common->extra[1];
}

static void FN(Prepare)(
    HashLongestMatch* BROTLI_RESTRICT self, BROTLI_BOOL one_shot,
    size_t input_size, const uint8_t* BROTLI_RESTRICT data) {
  uint16_t* BROTLI_RESTRICT num = self->num_;
  /* Partial preparation is 100 times slower (per socket). */
  size_t partial_prepare_threshold = self->bucket_size_ >> 6;
  if (one_shot && input_size <= partial_prepare_threshold) {
    size_t i;
    for (i = 0; i < input_size; ++i) {
      const size_t key = FN(HashBytes)(&data[i], self->hash_mul_);
      num[key] = 0;
    }
  } else {
    memset(num, 0, self->bucket_size_ * sizeof(num[0]));
  }
}

static BROTLI_INLINE void FN(HashMemAllocInBytes)(
    const BrotliEncoderParams* params, BROTLI_BOOL one_shot,
    size_t input_size, size_t* alloc_size) {
  size_t bucket_size = (size_t)1 << params->hasher.bucket_bits;
  size_t block_size = (size_t)1 << params->hasher.block_bits;
  BROTLI_UNUSED(one_shot);
  BROTLI_UNUSED(input_size);
  alloc_size[0] = sizeof(uint16_t) * bucket_size;
  alloc_size[1] = sizeof(uint32_t) * bucket_size * block_size;
}

/* Look at 4 bytes at &data[ix & mask].
   Compute a hash from these, and store the value of ix at that position. */
static BROTLI_INLINE void FN(Store)(
    HashLongestMatch* BROTLI_RESTRICT self, const uint8_t* BROTLI_RESTRICT data,
    const size_t mask, const size_t ix) {
  uint16_t* BROTLI_RESTRICT num = self->num_;
  uint32_t* BROTLI_RESTRICT buckets = self->buckets_;
  const size_t key = FN(HashBytes)(&data[ix & mask], self->hash_mul_);
  const uint16_t cur_num = num[key];
  const size_t minor_ix = (size_t)cur_num & self->block_mask_;
  const size_t offset = minor_ix + (key << self->block_bits_);
  num[key] = (uint16_t)(cur_num + 1u);
  buckets[offset] = (uint32_t)ix;
}

static BROTLI_INLINE void FN(StoreRange)(HashLongestMatch* BROTLI_RESTRICT self,
    const uint8_t* BROTLI_RESTRICT data, const size_t mask,
    const size_t ix_start, const size_t ix_end) {
  uint16_t* BROTLI_RESTRICT num;
  uint32_t* BROTLI_RESTRICT buckets;
  uint64_t hash_mul;
  size_t block_mask;
  size_t block_bits;
  size_t i = ix_start;
  size_t start_masked;
  if (i >= ix_end) {
    return;
  }
  num = self->num_;
  buckets = self->buckets_;
  hash_mul = self->hash_mul_;
  block_mask = (size_t)self->block_mask_;
  block_bits = (size_t)self->block_bits_;
  start_masked = i & mask;
  if (BROTLI_PREDICT_TRUE((ix_end - i) - 1u <= mask - start_masked)) {
    const uint8_t* BROTLI_RESTRICT p = data + start_masked;
    for (; i + 4u <= ix_end; i += 4u, p += 4) {
      const uint64_t w = BROTLI_UNALIGNED_LOAD64LE(p);
      size_t k;
      uint16_t n;
      k = (size_t)((w * hash_mul) >> (64 - 15));
      n = num[k];
      num[k] = (uint16_t)(n + 1u);
      buckets[(k << block_bits) + ((size_t)n & block_mask)] = (uint32_t)i;
      k = (size_t)(((w >> 8) * hash_mul) >> (64 - 15));
      n = num[k];
      num[k] = (uint16_t)(n + 1u);
      buckets[(k << block_bits) + ((size_t)n & block_mask)] =
          (uint32_t)(i + 1u);
      k = (size_t)(((w >> 16) * hash_mul) >> (64 - 15));
      n = num[k];
      num[k] = (uint16_t)(n + 1u);
      buckets[(k << block_bits) + ((size_t)n & block_mask)] =
          (uint32_t)(i + 2u);
      k = (size_t)(((w >> 24) * hash_mul) >> (64 - 15));
      n = num[k];
      num[k] = (uint16_t)(n + 1u);
      buckets[(k << block_bits) + ((size_t)n & block_mask)] =
          (uint32_t)(i + 3u);
    }
    if (i < ix_end) {
      const uint64_t w = BROTLI_UNALIGNED_LOAD64LE(p);
      size_t k = (size_t)((w * hash_mul) >> (64 - 15));
      uint16_t n = num[k];
      num[k] = (uint16_t)(n + 1u);
      buckets[(k << block_bits) + ((size_t)n & block_mask)] = (uint32_t)i;
      if (i + 1u < ix_end) {
        k = (size_t)(((w >> 8) * hash_mul) >> (64 - 15));
        n = num[k];
        num[k] = (uint16_t)(n + 1u);
        buckets[(k << block_bits) + ((size_t)n & block_mask)] =
            (uint32_t)(i + 1u);
        if (i + 2u < ix_end) {
          k = (size_t)(((w >> 16) * hash_mul) >> (64 - 15));
          n = num[k];
          num[k] = (uint16_t)(n + 1u);
          buckets[(k << block_bits) + ((size_t)n & block_mask)] =
              (uint32_t)(i + 2u);
        }
      }
    }
  } else {
    for (; i < ix_end; ++i) {
      const size_t key = FN(HashBytes)(&data[i & mask], hash_mul);
      const uint16_t cur_num = num[key];
      num[key] = (uint16_t)(cur_num + 1u);
      buckets[(key << block_bits) + ((size_t)cur_num & block_mask)] =
          (uint32_t)i;
    }
  }
}

static BROTLI_INLINE void FN(StitchToPreviousBlock)(
    HashLongestMatch* BROTLI_RESTRICT self,
    size_t num_bytes, size_t position, const uint8_t* ringbuffer,
    size_t ringbuffer_mask) {
  if (num_bytes >= FN(HashTypeLength)() - 1 && position >= 3) {
    /* Prepare the hashes for three last bytes of the last write.
       These could not be calculated before, since they require knowledge
       of both the previous and the current block. */
    FN(Store)(self, ringbuffer, ringbuffer_mask, position - 3);
    FN(Store)(self, ringbuffer, ringbuffer_mask, position - 2);
    FN(Store)(self, ringbuffer, ringbuffer_mask, position - 1);
  }
}

static BROTLI_INLINE void FN(PrepareDistanceCache)(
    HashLongestMatch* BROTLI_RESTRICT self,
    int* BROTLI_RESTRICT distance_cache) {
  PrepareDistanceCache(distance_cache, self->num_last_distances_to_check_);
}

/* Find a longest backward match of &data[cur_ix] up to the length of
   max_length and stores the position cur_ix in the hash table.

   REQUIRES: FN(PrepareDistanceCache) must be invoked for current distance cache
             values; if this method is invoked repeatedly with the same distance
             cache values, it is enough to invoke FN(PrepareDistanceCache) once.

   Does not look for matches longer than max_length.
   Does not look for matches further away than max_backward.
   Writes the best match into |out|.
   |out|->score is updated only if a better match is found. */
static BROTLI_INLINE void FN(FindLongestMatch)(
    HashLongestMatch* BROTLI_RESTRICT self,
    const BrotliEncoderDictionary* dictionary,
    const uint8_t* BROTLI_RESTRICT data, const size_t ring_buffer_mask,
    const int* BROTLI_RESTRICT distance_cache, const size_t cur_ix,
    const size_t max_length, const size_t max_backward,
    const size_t dictionary_distance, const size_t max_distance,
    HasherSearchResult* BROTLI_RESTRICT out) {
  const size_t cur_ix_masked = cur_ix & ring_buffer_mask;
  /* Don't accept a short copy from far away. */
  const score_t min_score = out->score;
  score_t best_score = out->score;
  size_t best_len = out->len;
  uint32_t* BROTLI_RESTRICT bucket;
  size_t write_slot;
  uint16_t cur_num;
  {
    uint16_t* BROTLI_RESTRICT num = self->num_;
    const uint64_t hash_mul = kHashMul64 << (64 - 5 * 8);
    const uint64_t cur_bytes = BROTLI_UNALIGNED_LOAD64LE(&data[cur_ix_masked]);
    const size_t key = (size_t)((cur_bytes * hash_mul) >> (64 - 15));
    const size_t next_key =
        (size_t)(((cur_bytes >> 8) * hash_mul) >> (64 - 15));
    const int block_bits = self->block_bits_;
    const size_t block_mask = (size_t)self->block_mask_;
    bucket = &self->buckets_[key << block_bits];
    PREFETCH_L1(&num[next_key]);
    if (block_bits <= 6) {
      PREFETCH_L1(bucket);
      if (block_bits > 4) {
        PREFETCH_L1(bucket + 16);
        if (block_bits == 6) {
          PREFETCH_L1(bucket + 32);
          PREFETCH_L1(bucket + 48);
        }
      }
      cur_num = num[key];
      num[key] = (uint16_t)(cur_num + 1u);
      write_slot = (size_t)cur_num & block_mask;
    } else {
      size_t start_slot;
      cur_num = num[key];
      num[key] = (uint16_t)(cur_num + 1u);
      write_slot = (size_t)cur_num & block_mask;
      start_slot = (write_slot - 1u) & block_mask;
      PREFETCH_L1(&bucket[start_slot]);
      PREFETCH_L1(&bucket[(start_slot - 16u) & block_mask]);
      PREFETCH_L1(&bucket[(start_slot - 32u) & block_mask]);
      PREFETCH_L1(&bucket[(start_slot - 48u) & block_mask]);
      PREFETCH_L1(&bucket[(start_slot - 64u) & block_mask]);
      PREFETCH_L1(&bucket[(start_slot - 80u) & block_mask]);
      PREFETCH_L1(&bucket[(start_slot - 96u) & block_mask]);
      PREFETCH_L1(&bucket[(start_slot - 112u) & block_mask]);
    }
  }
  out->len = 0;
  out->len_code_delta = 0;

  /* Try last distance first. */
  if (BROTLI_PREDICT_TRUE(max_length >= 2u &&
                          cur_ix_masked + best_len <= ring_buffer_mask)) {
    const size_t num_distances = (size_t)self->num_last_distances_to_check_;
    const size_t safe_max_backward = BROTLI_MIN(size_t, cur_ix, max_backward);
    size_t max_prev_ix = ring_buffer_mask - best_len;
    uint16_t best_word;
    size_t i;
    if (best_len == 0u) {
      best_len = 1u;
    }
    best_word = BrotliUnalignedRead16(&data[cur_ix_masked + best_len - 1u]);
    for (i = 0; i < num_distances; ++i) {
      const size_t backward = (size_t)distance_cache[i];
      size_t prev_ix;
      if ((size_t)(backward - 1u) >= safe_max_backward) {
        continue;
      }
      prev_ix = (cur_ix - backward) & ring_buffer_mask;
      if (BROTLI_PREDICT_FALSE(prev_ix > max_prev_ix) ||
          BrotliUnalignedRead16(&data[prev_ix + best_len - 1u]) != best_word) {
        continue;
      }
      {
        const size_t len = FindMatchLengthWithLimit(&data[prev_ix],
                                                    &data[cur_ix_masked],
                                                    max_length);
        if (len >= 3 || (len == 2 && i < 2)) {
          /* Comparing for >= 2 does not change the semantics, but just saves
             for a few unnecessary binary logarithms in backward reference
             score, since we are not interested in such short matches. */
          score_t score = BackwardReferenceScoreUsingLastDistance(len);
          if (best_score < score) {
            if (i != 0) score -= BackwardReferencePenaltyUsingLastDistance(i);
            if (best_score < score) {
              best_score = score;
              best_len = len;
              out->len = len;
              out->distance = backward;
              out->score = score;
              if (BROTLI_PREDICT_FALSE(
                      cur_ix_masked + len > ring_buffer_mask)) {
                break;
              }
              max_prev_ix = ring_buffer_mask - len;
              best_word =
                  BrotliUnalignedRead16(&data[cur_ix_masked + len - 1u]);
            }
          }
        }
      }
    }
  }
  /* we require matches of len >4, so increase best_len to 3, so we can compare
   * 4 bytes all the time. */
  if (best_len < 3) {
    best_len = 3;
  }
  if (best_score >= BROTLI_SCORE_BASE + 4u * BROTLI_LITERAL_BYTE_SCORE) {
    const size_t min_b =
        (size_t)(best_score - BROTLI_SCORE_BASE) / BROTLI_LITERAL_BYTE_SCORE;
    if (min_b > best_len &&
        BROTLI_PREDICT_TRUE(cur_ix_masked + min_b <= ring_buffer_mask)) {
      best_len = min_b;
    }
  }
  if (cur_num != 0 &&
      BROTLI_PREDICT_TRUE(cur_ix_masked + best_len <= ring_buffer_mask)) {
    const size_t block_size = self->block_size_;

    size_t idx = (write_slot == 0) ? block_size : write_slot;
    size_t seg_stop = 0;
    BROTLI_BOOL has_seg2 =
        TO_BROTLI_BOOL((size_t)cur_num > block_size && write_slot != 0);
    size_t max_prev_ix = ring_buffer_mask - best_len;
    const uint8_t* data_end = data + best_len;
    uint32_t tail4 = BrotliUnalignedRead32(data_end + cur_ix_masked - 3);
    for (;;) {
      while (idx > seg_stop) {
        size_t prev_ix = bucket[--idx];
        const size_t backward = cur_ix - prev_ix;
        if (BROTLI_PREDICT_FALSE(backward > max_backward)) {
          goto store_and_finish;
        }
        prev_ix &= ring_buffer_mask;
        if (BROTLI_PREDICT_TRUE(
                prev_ix > max_prev_ix ||
                BrotliUnalignedRead32(data_end + prev_ix - 3) != tail4)) {
          continue;
        }
        {
          const size_t len = FindMatchLengthWithLimit(
              &data[prev_ix], &data[cur_ix_masked], max_length);
          if (len >= 4u) {
            const score_t score = BackwardReferenceScore(len, backward);
            if (best_score < score) {
              best_score = score;
              out->len = len;
              out->distance = backward;
              out->score = score;
            }
            if (data + len > data_end) {
              if (BROTLI_PREDICT_FALSE(
                      len == max_length ||
                      cur_ix_masked + len > ring_buffer_mask)) {
                goto store_and_finish;
              }
              max_prev_ix = ring_buffer_mask - len;
              data_end = data + len;
              tail4 = BrotliUnalignedRead32(data_end + cur_ix_masked - 3);
            }
          }
        }
      }
      if (!has_seg2) {
        break;
      }
      idx = block_size;
      seg_stop = write_slot;
      has_seg2 = BROTLI_FALSE;
    }
  }
store_and_finish:
  bucket[write_slot] = (uint32_t)cur_ix;
  if (min_score == out->score &&
      BROTLI_PREDICT_FALSE(self->common_->dict_num_matches >=
                           (self->common_->dict_num_lookups >> 7))) {
    SearchInStaticDictionary(dictionary,
        self->common_, &data[cur_ix_masked], max_length, dictionary_distance,
        max_distance, out, BROTLI_FALSE);
  }
}

#undef HashLongestMatch
