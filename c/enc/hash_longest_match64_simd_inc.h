/* NOLINT(build/header_guard) */
/* Copyright 2010 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* template parameters: FN */

#define HashLongestMatch HASHER()

#define TAG_HASH_BITS 8
#define TAG_HASH_MASK ((1 << TAG_HASH_BITS) - 1)

static BROTLI_INLINE size_t FN(HashTypeLength)(void) { return 8; }
static BROTLI_INLINE size_t FN(StoreLookahead)(void) { return 8; }

static BROTLI_INLINE size_t FN(HashBytes)(const uint8_t* BROTLI_RESTRICT data,
                                          uint64_t hash_mul) {
  const uint64_t h = BROTLI_UNALIGNED_LOAD64LE(data) * hash_mul;
  return (size_t)(h >> (64 - 15 - TAG_HASH_BITS));
}

typedef struct HashLongestMatch {
  size_t bucket_size_;
  size_t block_size_;
  uint64_t hash_mul_;
  uint32_t block_mask_;
  int block_bits_;
  int num_last_distances_to_check_;
  HasherCommon* common_;
  uint16_t* num_;
  uint8_t* tags_;
  uint32_t* buckets_;
} HashLongestMatch;

static void FN(Initialize)(
    HasherCommon* common, HashLongestMatch* BROTLI_RESTRICT self,
    const BrotliEncoderParams* params) {
  self->common_ = common;
  BROTLI_UNUSED(params);
  self->hash_mul_ = kHashMul64 << (64 - 5 * 8);
  BROTLI_DCHECK(common->params.bucket_bits == 15);
  self->bucket_size_ = (size_t)1 << common->params.bucket_bits;
  self->block_size_ = (size_t)1 << common->params.block_bits;
  self->block_mask_ = (uint32_t)(self->block_size_ - 1);
  self->block_bits_ = common->params.block_bits;
  self->num_last_distances_to_check_ =
      common->params.num_last_distances_to_check;
  self->num_ = (uint16_t*)common->extra[0];
  self->tags_ = (uint8_t*)common->extra[1];
  self->buckets_ = (uint32_t*)common->extra[2];
}

static void FN(Prepare)(
    HashLongestMatch* BROTLI_RESTRICT self, BROTLI_BOOL one_shot,
    size_t input_size, const uint8_t* BROTLI_RESTRICT data) {
  uint16_t* BROTLI_RESTRICT num = self->num_;
  size_t partial_prepare_threshold = self->bucket_size_ >> 6;
  if (one_shot && input_size <= partial_prepare_threshold) {
    size_t i;
    for (i = 0; i < input_size; ++i) {
      const size_t hash = FN(HashBytes)(&data[i], self->hash_mul_);
      const size_t key = hash >> TAG_HASH_BITS;
      num[key] = 65535;
    }
  } else {
    memset(num, 255, self->bucket_size_ * sizeof(num[0]));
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
  alloc_size[1] = sizeof(uint8_t) * bucket_size * block_size;
  alloc_size[2] = sizeof(uint32_t) * bucket_size * block_size;
}

static BROTLI_INLINE void FN(Store)(
    HashLongestMatch* BROTLI_RESTRICT self, const uint8_t* BROTLI_RESTRICT data,
    const size_t mask, const size_t ix) {
  uint16_t* BROTLI_RESTRICT num = self->num_;
  uint8_t* BROTLI_RESTRICT tags = self->tags_;
  uint32_t* BROTLI_RESTRICT buckets = self->buckets_;
  const size_t hash =
      FN(HashBytes)(&data[ix & mask], kHashMul64 << (64 - 5 * 8));
  const size_t key = hash >> TAG_HASH_BITS;
  const uint8_t tag = (uint8_t)(hash & TAG_HASH_MASK);
  const uint16_t cur_num = num[key];
  const size_t offset =
      ((size_t)cur_num & self->block_mask_) + (key << self->block_bits_);
  num[key] = (uint16_t)(cur_num - 1u);
  buckets[offset] = (uint32_t)ix;
  tags[offset] = tag;
}

static BROTLI_INLINE void FN(StoreRange)(HashLongestMatch* BROTLI_RESTRICT self,
    const uint8_t* BROTLI_RESTRICT data, const size_t mask,
    const size_t ix_start, const size_t ix_end) {
  uint16_t* BROTLI_RESTRICT num;
  uint8_t* BROTLI_RESTRICT tags;
  uint32_t* BROTLI_RESTRICT buckets;
  size_t block_mask;
  size_t block_bits;
  size_t i = ix_start;
  size_t start_masked;
  const uint64_t kMul = kHashMul64 << (64 - 5 * 8);
  if (i >= ix_end) {
    return;
  }
  num = self->num_;
  tags = self->tags_;
  buckets = self->buckets_;
  block_mask = (size_t)self->block_mask_;
  block_bits = (size_t)self->block_bits_;
  start_masked = i & mask;
  if (BROTLI_PREDICT_TRUE((ix_end - i) + 3u <= mask - start_masked)) {
    const uint8_t* BROTLI_RESTRICT p = data + start_masked;
    if (block_bits == 4) {
      for (; i + 4u <= ix_end; i += 4u, p += 4) {
        const uint64_t w = BROTLI_UNALIGNED_LOAD64LE(p);
        const size_t h0 = (size_t)((w * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t h1 = (size_t)(((w >> 8) * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t h2 = (size_t)(((w >> 16) * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t h3 = (size_t)(((w >> 24) * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t k0 = h0 >> TAG_HASH_BITS;
        const size_t k1 = h1 >> TAG_HASH_BITS;
        const size_t k2 = h2 >> TAG_HASH_BITS;
        const size_t k3 = h3 >> TAG_HASH_BITS;
        uint16_t n0, n1, n2, n3;
        size_t o0, o1, o2, o3;
        n0 = num[k0];
        num[k0] = (uint16_t)(n0 - 1u);
        o0 = (k0 << 4) + ((size_t)n0 & 15u);
        n1 = num[k1];
        num[k1] = (uint16_t)(n1 - 1u);
        o1 = (k1 << 4) + ((size_t)n1 & 15u);
        n2 = num[k2];
        num[k2] = (uint16_t)(n2 - 1u);
        o2 = (k2 << 4) + ((size_t)n2 & 15u);
        n3 = num[k3];
        num[k3] = (uint16_t)(n3 - 1u);
        o3 = (k3 << 4) + ((size_t)n3 & 15u);
        buckets[o0] = (uint32_t)i;
        buckets[o1] = (uint32_t)(i + 1u);
        buckets[o2] = (uint32_t)(i + 2u);
        buckets[o3] = (uint32_t)(i + 3u);
        tags[o0] = (uint8_t)h0;
        tags[o1] = (uint8_t)h1;
        tags[o2] = (uint8_t)h2;
        tags[o3] = (uint8_t)h3;
      }
    } else if (BROTLI_PREDICT_TRUE(block_bits == 5)) {
      for (; i + 4u <= ix_end; i += 4u, p += 4) {
        const uint64_t w = BROTLI_UNALIGNED_LOAD64LE(p);
        const size_t h0 = (size_t)((w * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t h1 = (size_t)(((w >> 8) * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t h2 = (size_t)(((w >> 16) * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t h3 = (size_t)(((w >> 24) * kMul) >> (64 - 15 - TAG_HASH_BITS));
        const size_t k0 = h0 >> TAG_HASH_BITS;
        const size_t k1 = h1 >> TAG_HASH_BITS;
        const size_t k2 = h2 >> TAG_HASH_BITS;
        const size_t k3 = h3 >> TAG_HASH_BITS;
        uint16_t n0, n1, n2, n3;
        size_t o0, o1, o2, o3;
        n0 = num[k0];
        num[k0] = (uint16_t)(n0 - 1u);
        o0 = (k0 << 5) + ((size_t)n0 & 31u);
        n1 = num[k1];
        num[k1] = (uint16_t)(n1 - 1u);
        o1 = (k1 << 5) + ((size_t)n1 & 31u);
        n2 = num[k2];
        num[k2] = (uint16_t)(n2 - 1u);
        o2 = (k2 << 5) + ((size_t)n2 & 31u);
        n3 = num[k3];
        num[k3] = (uint16_t)(n3 - 1u);
        o3 = (k3 << 5) + ((size_t)n3 & 31u);
        buckets[o0] = (uint32_t)i;
        buckets[o1] = (uint32_t)(i + 1u);
        buckets[o2] = (uint32_t)(i + 2u);
        buckets[o3] = (uint32_t)(i + 3u);
        tags[o0] = (uint8_t)h0;
        tags[o1] = (uint8_t)h1;
        tags[o2] = (uint8_t)h2;
        tags[o3] = (uint8_t)h3;
      }
    }
  }
  for (; i < ix_end; ++i) {
    const size_t hash = FN(HashBytes)(&data[i & mask], kMul);
    const size_t key = hash >> TAG_HASH_BITS;
    const uint16_t cur_num = num[key];
    const size_t offset =
        (key << block_bits) + ((size_t)cur_num & block_mask);
    num[key] = (uint16_t)(cur_num - 1u);
    buckets[offset] = (uint32_t)i;
    tags[offset] = (uint8_t)hash;
  }
}

static BROTLI_INLINE void FN(StitchToPreviousBlock)(
    HashLongestMatch* BROTLI_RESTRICT self,
    size_t num_bytes, size_t position, const uint8_t* ringbuffer,
    size_t ringbuffer_mask) {
  if (num_bytes >= FN(HashTypeLength)() - 1 && position >= 3) {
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

static BROTLI_INLINE void FN(FindLongestMatch)(
    HashLongestMatch* BROTLI_RESTRICT self,
    const BrotliEncoderDictionary* dictionary,
    const uint8_t* BROTLI_RESTRICT data, const size_t ring_buffer_mask,
    const int* BROTLI_RESTRICT distance_cache, const size_t cur_ix,
    const size_t max_length, const size_t max_backward,
    const size_t dictionary_distance, const size_t max_distance,
    HasherSearchResult* BROTLI_RESTRICT out) {
  const size_t cur_ix_masked = cur_ix & ring_buffer_mask;
  const score_t min_score = out->score;
  score_t best_score = out->score;
  size_t best_len = out->len;
  uint32_t* BROTLI_RESTRICT bucket;
  uint8_t* BROTLI_RESTRICT tag_bucket;
  size_t write_slot;
  uint16_t cur_num;
  uint8_t tag;
  {
    uint16_t* BROTLI_RESTRICT num = self->num_;
    const uint64_t kMul = kHashMul64 << (64 - 5 * 8);
    const uint64_t cur_bytes = BROTLI_UNALIGNED_LOAD64LE(&data[cur_ix_masked]);
    const size_t hash =
        (size_t)((cur_bytes * kMul) >> (64 - 15 - TAG_HASH_BITS));
    const size_t key = hash >> TAG_HASH_BITS;
    const size_t next_key =
        (size_t)(((cur_bytes >> 8) * kMul) >> (64 - 15));
    const int block_bits = self->block_bits_;
    const size_t block_mask = (size_t)self->block_mask_;
    const size_t next_sh = next_key << block_bits;
    tag = (uint8_t)(hash & TAG_HASH_MASK);
    bucket = &self->buckets_[key << block_bits];
    tag_bucket = &self->tags_[key << block_bits];
    PREFETCH_L1(&num[next_key]);
    PREFETCH_L1(&self->tags_[next_sh]);
    PREFETCH_L1(&self->buckets_[next_sh]);
    if (block_bits > 4) PREFETCH_L1(&self->buckets_[next_sh + 16u]);
    PREFETCH_L1(bucket);
    PREFETCH_L1(tag_bucket);
    if (block_bits > 4) PREFETCH_L1(bucket + 16u);
    cur_num = num[key];
    num[key] = (uint16_t)(cur_num - 1u);
    write_slot = (size_t)cur_num & block_mask;
  }
  out->len = 0;
  out->len_code_delta = 0;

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
  if (best_len < 3u) {
    best_len = 3u;
  }
  if (cur_num != 65535u &&
      BROTLI_PREDICT_TRUE(max_length >= 4u &&
                          cur_ix_masked + best_len <= ring_buffer_mask)) {
    const int block_bits = self->block_bits_;
    const size_t block_mask = (size_t)self->block_mask_;
    const size_t head = (write_slot + 1u) & block_mask;
    const uint16_t n = (uint16_t)(65535u - cur_num);
    uint64_t matches;
    if (block_bits == 4) {
      matches = (uint64_t)GetMatchingTagMask16(tag, tag_bucket, head);
      matches &= (((uint64_t)(16u > n)) << (n & 63u)) - 1u;
    } else if (BROTLI_PREDICT_TRUE(block_bits == 5)) {
      matches = (uint64_t)GetMatchingTagMask32(tag, tag_bucket, head);
      matches &= (((uint64_t)(32u > n)) << (n & 63u)) - 1u;
    } else {
      const size_t block_size = (size_t)1 << block_bits;
      matches = GetMatchingTagMask64(tag, tag_bucket, head);
      matches &= (((uint64_t)(block_size > n)) << (n & 63u)) - 1u;
    }
    if (matches != 0) {
      size_t max_prev_ix = ring_buffer_mask - best_len;
      const uint8_t* data_end = data + best_len;
      uint32_t tail4 = BrotliUnalignedRead32(data_end + cur_ix_masked - 3);
      for (;;) {
        size_t prev_ix;
        size_t backward;
        for (;;) {
          const size_t rb_index =
              (head + (size_t)BROTLI_TZCNT64(matches)) & block_mask;
          prev_ix = bucket[rb_index];
          backward = cur_ix - prev_ix;
          if (BROTLI_PREDICT_FALSE(backward > max_backward)) {
            goto stop_tag_scan;
          }
          matches &= (matches - 1u);
          prev_ix &= ring_buffer_mask;
          if (BROTLI_PREDICT_TRUE(prev_ix <= max_prev_ix) &&
              BROTLI_PREDICT_FALSE(
                  BrotliUnalignedRead32(data_end + prev_ix - 3) == tail4) &&
              BrotliUnalignedRead32(data + prev_ix) ==
                  BrotliUnalignedRead32(data + cur_ix_masked)) {
            break;
          }
          if (matches == 0) {
            goto stop_tag_scan;
          }
        }
        {
          const size_t len = FindMatchLengthWithLimit(&data[prev_ix + 4],
                                                      &data[cur_ix_masked + 4],
                                                      max_length - 4u) + 4u;
          const score_t score = BackwardReferenceScore(len, backward);
          if (best_score < score) {
            best_score = score;
            out->len = len;
            out->distance = backward;
            out->score = score;
            if (data + len > data_end) {
              if (BROTLI_PREDICT_FALSE(
                      len == max_length ||
                      cur_ix_masked + len > ring_buffer_mask)) {
                break;
              }
              max_prev_ix = ring_buffer_mask - len;
              data_end = data + len;
              tail4 = BrotliUnalignedRead32(data_end + cur_ix_masked - 3);
            }
          }
        }
        if (matches == 0) {
          break;
        }
      }
    stop_tag_scan:;
    }
  }
  bucket[write_slot] = (uint32_t)cur_ix;
  tag_bucket[write_slot] = tag;
  if (min_score == out->score &&
      BROTLI_PREDICT_FALSE(
          self->common_->dict_num_matches >=
          (self->common_->dict_num_lookups >> 7))) {
    SearchInStaticDictionary(dictionary,
        self->common_, &data[cur_ix_masked], max_length, dictionary_distance,
        max_distance, out, BROTLI_FALSE);
  }
}

#undef HashLongestMatch
