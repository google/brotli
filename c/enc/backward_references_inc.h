/* NOLINT(build/header_guard) */
/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* template parameters: EXPORT_FN, FN */

#if ENABLE_COMPOUND_DICTIONARY || defined(BROTLI_COMPOUND_FALLBACK_DICT)
#define BROTLI_COMPOUND_GAP(p) ((p)->dictionary.compound.total_size)
#else
#define BROTLI_COMPOUND_GAP(p) ((size_t)0)
#endif

#if defined(BROTLI_FAST_DRIVER_NON_H6)
static BROTLI_INLINE void EXPORT_FN(CreateBackwardReferencesFast)(
    size_t num_bytes, size_t position,
    const uint8_t* BROTLI_RESTRICT ringbuffer, size_t ringbuffer_mask,
    const BrotliEncoderParams* BROTLI_RESTRICT params,
    Hasher* BROTLI_RESTRICT hasher, int* BROTLI_RESTRICT dist_cache,
    size_t* BROTLI_RESTRICT last_insert_len,
    Command* BROTLI_RESTRICT commands, size_t* BROTLI_RESTRICT num_commands,
    size_t* BROTLI_RESTRICT num_literals) {
  HASHER()* privat = &hasher->privat.FN(_);
  const size_t max_backward_limit = BROTLI_MAX_BACKWARD_LIMIT(params->lgwin);
  const size_t stream_offset = params->stream_offset;
  const size_t max_dist_param = params->dist.max_distance;
#if BROTLI_DRIVER_HAS_DICT
  const BrotliEncoderDictionary* const dict =
      params->dictionary.contextual.dict[0];
#else
  const BrotliEncoderDictionary* const dict = NULL;
#endif
  const Command* const orig_commands = commands;
  size_t insert_length = *last_insert_len;
  size_t total_literals = 0;
  const size_t pos_end = position + num_bytes;
  const size_t pos_limit = num_bytes > FN(HashTypeLength)() ?
      pos_end - FN(HashTypeLength)() : position;
  const size_t store_end = num_bytes >= FN(StoreLookahead)() ?
      pos_end - FN(StoreLookahead)() + 1 : position;
#if BROTLI_DRIVER_EXTENSIVE
  const size_t random_heuristics_window_size =
      LiteralSpreeLengthForSparseSearch(params);
#else
  const size_t random_heuristics_window_size = 64u;
#endif
  size_t apply_random_heuristics = position + random_heuristics_window_size;
  const score_t kMinScore = BROTLI_SCORE_BASE + 100;

#if BROTLI_DRIVER_DCACHE4
  size_t dc0 = (size_t)dist_cache[0];
#elif BROTLI_DRIVER_EXTENSIVE
  const int num_dist_check = privat->num_last_distances_to_check_;
  PrepareDistanceCacheScalarNonH6(dist_cache, num_dist_check);
#else
  FN(PrepareDistanceCache)(privat, dist_cache);
#endif

  while (position < pos_limit) {
    size_t max_length = pos_end - position;
    size_t max_distance;
    size_t dictionary_start;
    HasherSearchResult sr;
    if (BROTLI_PREDICT_TRUE(position >= max_backward_limit)) {
      max_distance = max_backward_limit;
      dictionary_start = max_backward_limit;
    } else {
      max_distance = position;
      dictionary_start = BROTLI_MIN(
          size_t, position + stream_offset, max_backward_limit);
    }
    sr.len = 0;
    sr.len_code_delta = 0;
    sr.distance = 0;
    sr.score = kMinScore;
    FN(FindLongestMatch)(privat, dict, ringbuffer, ringbuffer_mask,
        dist_cache, position, max_length, max_distance, dictionary_start,
        max_dist_param, &sr);
    if (sr.score > kMinScore) {
      int delayed_backward_references_in_row = 0;
      --max_length;
      for (;; --max_length) {
        const score_t cost_diff_lazy = 175;
        HasherSearchResult sr2;
#if BROTLI_DRIVER_MIN_BETTER == 2
        const score_t lazy_target = sr.score + (cost_diff_lazy - 1u);
        const size_t min_better = MinimumBetterLength(lazy_target);
        const size_t base_len = BROTLI_MIN(size_t, sr.len - 1, max_length);
        if (BROTLI_PREDICT_FALSE(min_better >= max_length)) {
          FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 1);
          if (BROTLI_PREDICT_FALSE(position < max_backward_limit)) {
            dictionary_start = BROTLI_MIN(
                size_t, position + stream_offset, max_backward_limit);
          }
          break;
        }
        sr2.len = BROTLI_MAX(size_t, base_len, min_better);
        sr2.score = lazy_target;
#elif BROTLI_DRIVER_MIN_BETTER == 1
        const score_t lazy_target = sr.score + (cost_diff_lazy - 1u);
        const size_t min_better = MinimumBetterLength(lazy_target);
        const size_t base_len = BROTLI_MIN(size_t, sr.len - 1, max_length);
        if (BROTLI_PREDICT_FALSE(min_better >= max_length)) {
          FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 1);
          if (BROTLI_PREDICT_FALSE(position < max_backward_limit)) {
            dictionary_start = BROTLI_MIN(
                size_t, position + stream_offset, max_backward_limit);
          }
          break;
        }
        if (BROTLI_PREDICT_TRUE(max_backward_limit > (size_t)(1u << 16))) {
          sr2.len = BROTLI_MAX(size_t, base_len, min_better);
          sr2.score = lazy_target;
        } else {
          sr2.len = base_len;
          sr2.score = kMinScore;
        }
#else
#if !BROTLI_DRIVER_HAS_DICT
        if (BROTLI_PREDICT_FALSE(max_length <= sr.len + 1u) &&
            MinimumBetterLength(sr.score + (cost_diff_lazy - 1u)) >=
                max_length) {
          FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 1);
          if (BROTLI_PREDICT_FALSE(position < max_backward_limit)) {
            dictionary_start = BROTLI_MIN(
                size_t, position + stream_offset, max_backward_limit);
          }
          break;
        }
#else
        if (BROTLI_PREDICT_FALSE(max_length <= sr.len + 1u) &&
            hasher->common.dict_num_matches <
                (hasher->common.dict_num_lookups >> 7) &&
            MinimumBetterLength(sr.score + (cost_diff_lazy - 1u)) >=
                max_length) {
          FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 1);
          if (BROTLI_PREDICT_FALSE(position < max_backward_limit)) {
            dictionary_start = BROTLI_MIN(
                size_t, position + stream_offset, max_backward_limit);
          }
          break;
        }
#endif
#if BROTLI_DRIVER_EXTENSIVE
        sr2.len = 0;
#else
        sr2.len = BROTLI_MIN(size_t, sr.len - 1, max_length);
#endif
        sr2.score = kMinScore;
#endif
        sr2.len_code_delta = 0;
        sr2.distance = 0;
        if (BROTLI_PREDICT_FALSE(max_distance < max_backward_limit)) {
          ++max_distance;
          if (dictionary_start < max_backward_limit) {
            ++dictionary_start;
          }
        }
        FN(FindLongestMatch)(privat, dict, ringbuffer, ringbuffer_mask,
            dist_cache, position + 1, max_length, max_distance,
            dictionary_start, max_dist_param, &sr2);
        if (sr2.score >= sr.score + cost_diff_lazy) {
          ++position;
          ++insert_length;
          sr = sr2;
          if (++delayed_backward_references_in_row < 4 &&
              position < pos_limit) {
            continue;
          }
        } else if (BROTLI_PREDICT_FALSE(position < max_backward_limit)) {
          dictionary_start = BROTLI_MIN(
              size_t, position + stream_offset, max_backward_limit);
        }
        break;
      }
      {
        const size_t match_len = sr.len;
        const size_t match_dist = sr.distance;
        apply_random_heuristics =
            position + 2 * match_len + random_heuristics_window_size;
#if BROTLI_DRIVER_HAS_DICT
        {
          const uint32_t delta = (uint8_t)((int8_t)sr.len_code_delta);
          const uint32_t copy_len_field = (uint32_t)(match_len | (delta << 25));
          const size_t copylen_code =
              (size_t)((int)match_len + sr.len_code_delta);
#if BROTLI_DRIVER_DCACHE4
          if (BROTLI_PREDICT_TRUE(match_dist <= dictionary_start)) {
            if (match_dist == dc0) {
              InitCommandZeroDistNonH6(commands++, insert_length,
                  copy_len_field, copylen_code);
            } else {
              const size_t dc1 = (size_t)dist_cache[1];
              const size_t dc2 = (size_t)dist_cache[2];
              const size_t dc3 = (size_t)dist_cache[3];
              const size_t distance_code = ComputeDistanceCodeNonZeroLocal(
                  match_dist, dc0, dc1, dc2, dc3);
              dist_cache[3] = (int)dc2;
              dist_cache[2] = (int)dc1;
              dist_cache[1] = (int)dc0;
              dist_cache[0] = (int)match_dist;
              dc0 = match_dist;
              InitCommandNonZeroDistNonH6(commands++, insert_length,
                  copy_len_field, copylen_code, distance_code);
            }
          } else {
            InitCommandNonZeroDistNonH6(commands++, insert_length,
                copy_len_field, copylen_code,
                match_dist + BROTLI_NUM_DISTANCE_SHORT_CODES - 1);
          }
#else
          const size_t distance_code =
              ComputeDistanceCode(match_dist, dictionary_start, dist_cache);
          if (distance_code == 0) {
            InitCommandZeroDistNonH6(commands++, insert_length,
                copy_len_field, copylen_code);
          } else {
            if (match_dist <= dictionary_start) {
              dist_cache[3] = dist_cache[2];
              dist_cache[2] = dist_cache[1];
              dist_cache[1] = dist_cache[0];
              dist_cache[0] = (int)match_dist;
#if BROTLI_DRIVER_EXTENSIVE
              PrepareDistanceCacheScalarNonH6(dist_cache, num_dist_check);
#else
              FN(PrepareDistanceCache)(privat, dist_cache);
#endif
            }
            InitCommandNonZeroDistNonH6(commands++, insert_length,
                copy_len_field, copylen_code, distance_code);
          }
#endif
        }
#elif BROTLI_DRIVER_DCACHE4
        if (match_dist == dc0) {
          InitCommandZeroDistNonH6(
              commands++, insert_length, (uint32_t)match_len, match_len);
        } else {
          const size_t dc1 = (size_t)dist_cache[1];
          const size_t dc2 = (size_t)dist_cache[2];
          const size_t dc3 = (size_t)dist_cache[3];
          const size_t distance_code = ComputeDistanceCodeNonZeroLocal(
              match_dist, dc0, dc1, dc2, dc3);
          dist_cache[3] = (int)dc2;
          dist_cache[2] = (int)dc1;
          dist_cache[1] = (int)dc0;
          dist_cache[0] = (int)match_dist;
          dc0 = match_dist;
          InitCommandNonZeroDistNonH6(commands++, insert_length,
              (uint32_t)match_len, match_len, distance_code);
        }
#else
        {
          const size_t dc0_cur = (size_t)dist_cache[0];
          if (match_dist == dc0_cur) {
            InitCommandZeroDistNonH6(
                commands++, insert_length, (uint32_t)match_len, match_len);
          } else {
            const size_t dc1 = (size_t)dist_cache[1];
            const size_t dc2 = (size_t)dist_cache[2];
            const size_t dc3 = (size_t)dist_cache[3];
            const size_t distance_code = ComputeDistanceCodeNonZeroLocal(
                match_dist, dc0_cur, dc1, dc2, dc3);
            dist_cache[3] = (int)dc2;
            dist_cache[2] = (int)dc1;
            dist_cache[1] = (int)dc0_cur;
            dist_cache[0] = (int)match_dist;
            InitCommandNonZeroDistNonH6(commands++, insert_length,
                (uint32_t)match_len, match_len, distance_code);
          }
        }
#endif
        total_literals += insert_length;
        insert_length = 0;
#if BROTLI_DRIVER_HAS_DICT
        if (match_len > 2) {
          if (match_len == 3) {
            if (BROTLI_PREDICT_TRUE(position + 2 < store_end)) {
              FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 2);
            }
          } else {
            size_t range_start = position + 2;
            const size_t range_end =
                BROTLI_MIN(size_t, position + match_len, store_end);
            if (BROTLI_PREDICT_FALSE(match_dist < (match_len >> 2))) {
              range_start = BROTLI_MAX(
                  size_t, range_start, position + match_len - (match_dist << 2));
            }
            if (BROTLI_PREDICT_TRUE(range_start < range_end)) {
              FN(StoreRange)(privat, ringbuffer, ringbuffer_mask, range_start,
                             range_end);
            }
          }
        }
#else
        {
          size_t range_start = position + 2;
          const size_t range_end =
              BROTLI_MIN(size_t, position + match_len, store_end);
          if (BROTLI_PREDICT_FALSE(match_dist < (match_len >> 2))) {
            range_start = BROTLI_MAX(
                size_t, range_start, position + match_len - (match_dist << 2));
          }
          if (BROTLI_PREDICT_TRUE(range_start < range_end)) {
            FN(StoreRange)(privat, ringbuffer, ringbuffer_mask, range_start,
                           range_end);
          }
        }
#endif
        position += match_len;
      }
    } else {
      ++insert_length;
      ++position;
      if (BROTLI_PREDICT_FALSE(position > apply_random_heuristics)) {
        if (position >
            apply_random_heuristics + 4 * random_heuristics_window_size) {
          const size_t kMargin =
              BROTLI_MAX(size_t, FN(StoreLookahead)() - 1, 4);
          const size_t max_pos = pos_end - kMargin;
          if (BROTLI_PREDICT_TRUE(position + 16 <= max_pos)) {
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position);
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 4);
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 8);
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 12);
            position += 16;
            insert_length += 16;
          } else {
            const size_t jump_start = position;
            for (; position < max_pos; position += 4) {
              FN(Store)(privat, ringbuffer, ringbuffer_mask, position);
            }
            insert_length += position - jump_start;
          }
        } else {
          const size_t kMargin =
              BROTLI_MAX(size_t, FN(StoreLookahead)() - 1, 2);
          const size_t max_pos = pos_end - kMargin;
          if (BROTLI_PREDICT_TRUE(position + 8 <= max_pos)) {
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position);
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 2);
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 4);
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position + 6);
            position += 8;
            insert_length += 8;
          } else {
            const size_t jump_start = position;
            for (; position < max_pos; position += 2) {
              FN(Store)(privat, ringbuffer, ringbuffer_mask, position);
            }
            insert_length += position - jump_start;
          }
        }
      }
    }
  }
  insert_length += pos_end - position;
  *last_insert_len = insert_length;
  *num_literals += total_literals;
  *num_commands += (size_t)(commands - orig_commands);
}
#endif  /* BROTLI_FAST_DRIVER_NON_H6 */

/* Keep params/hasher/dist_cache un-restricted and next_base64_pos un-hinted so
   compiler LICM does not spill extra hoisted registers across the cold
   FindNextBase64Trigger call or duplicate constant-pool vectors. */
static BROTLI_NOINLINE void EXPORT_FN(CreateBackwardReferences)(
    size_t num_bytes, size_t position,
    const uint8_t* BROTLI_RESTRICT ringbuffer, size_t ringbuffer_mask,
    ContextLut literal_context_lut, const BrotliEncoderParams* params,
    Hasher* hasher, int* dist_cache, size_t* BROTLI_RESTRICT last_insert_len,
    Command* BROTLI_RESTRICT commands, size_t* BROTLI_RESTRICT num_commands,
    size_t* BROTLI_RESTRICT num_literals) {
#if defined(BROTLI_FAST_DRIVER_NON_H6)
  if (BROTLI_PREDICT_TRUE(
          params->base64_mode == 0 &&
          BROTLI_COMPOUND_GAP(params) == 0 &&
          !params->dictionary.contextual.context_based &&
          (params->dist.num_direct_distance_codes |
           params->dist.distance_postfix_bits) == 0)) {
    EXPORT_FN(CreateBackwardReferencesFast)(
        num_bytes, position, ringbuffer, ringbuffer_mask, params, hasher,
        dist_cache, last_insert_len, commands, num_commands, num_literals);
    return;
  }
#endif
  HASHER()* privat = &hasher->privat.FN(_);
  /* Set maximum distance, see section 9.1. of the spec. */
  const size_t max_backward_limit = BROTLI_MAX_BACKWARD_LIMIT(params->lgwin);

  const Command* const orig_commands = commands;
  size_t insert_length = *last_insert_len;
  const size_t pos_end = position + num_bytes;
  const size_t pos_limit = num_bytes > FN(HashTypeLength)() ?
      pos_end - FN(HashTypeLength)() : position;
  const size_t store_end = num_bytes >= FN(StoreLookahead)() ?
       pos_end - FN(StoreLookahead)() + 1 : position;

  /* For speed up heuristics for random data. */
#if defined(BROTLI_FAST_DRIVER_NON_H6) && !BROTLI_DRIVER_EXTENSIVE
  const size_t random_heuristics_window_size = 64u;
#else
  const size_t random_heuristics_window_size =
      LiteralSpreeLengthForSparseSearch(params);
#endif
  size_t apply_random_heuristics = position + random_heuristics_window_size;

  /* Minimum score to accept a backward reference. */
  const score_t kMinScore = BROTLI_SCORE_BASE + 100;

  FN(PrepareDistanceCache)(privat, dist_cache);

  size_t next_base64_pos = pos_end;
  /* End of a payload whose trigger was covered by a backward reference. */
  size_t base64_end = 0;
  if (BROTLI_PREDICT_FALSE(params->base64_mode != 0) &&
      hasher->common.num_base64_regions < params->max_base64_regions) {
    next_base64_pos =
        FindNextBase64Trigger(ringbuffer, ringbuffer_mask, position, pos_end);
  }
  while (position < pos_limit) {
    if (position >= next_base64_pos) {
      if (position > next_base64_pos) {
        /* A previous backward match jumped over the trigger position. Note
           where that payload ends, then find the next trigger. */
        size_t payload_end = next_base64_pos + kBase64TriggerLen;
        while (payload_end < pos_end &&
               IsBase64Char(ringbuffer[payload_end & ringbuffer_mask])) {
          payload_end++;
        }
        if (payload_end - (next_base64_pos + kBase64TriggerLen) >=
            params->min_base64_region_len) {
          base64_end = payload_end;
        }
        next_base64_pos = FindNextBase64Trigger(ringbuffer, ringbuffer_mask,
            BROTLI_MAX(size_t, position, payload_end), pos_end);
        if (position < next_base64_pos) {
          goto skip_base64_trigger;
        }
      }
      /* Find where it ends */
      size_t scan_pos = position + kBase64TriggerLen;
      size_t first_equal_pos = 0;
      while (scan_pos < pos_end) {
        uint8_t c = ringbuffer[scan_pos & ringbuffer_mask];
        if (IsBase64Char(c)) {
          if (first_equal_pos != 0) {
            scan_pos = first_equal_pos;
            break;
          }
          scan_pos++;
        } else if (c == '=') {
          if (first_equal_pos == 0) {
            first_equal_pos = scan_pos;
          }
          scan_pos++;
        } else {
          break;
        }
      }
      /* Jump directly to the end of base64 block */
      size_t start_pos = position + kBase64TriggerLen;
      size_t length = scan_pos - start_pos;
      /* Exclude '=' characters from the flat 6-bit entropy block */
      while (length > 0 &&
             ringbuffer[(start_pos + length - 1) & ringbuffer_mask] == '=') {
        length--;
      }
      BROTLI_BOOL is_dupe = BROTLI_FALSE;
      size_t copy_len = scan_pos - position;
      size_t dupe_dist = 0;
      if (length > 0 && hasher->common.num_base64_regions > 0) {
        size_t r = hasher->common.num_base64_regions;
        while (r > 0) {
          --r;
          size_t prev_start =
              hasher->common.base64_regions[r].start_literal_pos;
          size_t prev_length = hasher->common.base64_regions[r].length;
          if (prev_length != length) {
            continue;
          }
          size_t prev_pos = prev_start - kBase64TriggerLen;
          size_t distance = position - prev_pos;
          if (distance == 0 || distance > max_backward_limit) {
            continue;
          }
          if (CompareRingbuffer(ringbuffer, ringbuffer_mask, prev_pos, position,
                                copy_len)) {
            is_dupe = BROTLI_TRUE;
            dupe_dist = distance;
            break;
          }
        }
      }
      if (is_dupe) {
        size_t max_comp_dist = BROTLI_MIN(size_t,
            position + params->stream_offset, max_backward_limit) +
            BROTLI_COMPOUND_GAP(params);
        size_t distance_code =
            ComputeDistanceCode(dupe_dist, max_comp_dist, dist_cache);
        if ((dupe_dist <= max_comp_dist) && distance_code > 0) {
          dist_cache[3] = dist_cache[2];
          dist_cache[2] = dist_cache[1];
          dist_cache[1] = dist_cache[0];
          dist_cache[0] = (int)dupe_dist;
          FN(PrepareDistanceCache)(privat, dist_cache);
        }
        InitCommandDefaultDist(commands++, &params->dist, insert_length,
                               copy_len, 0, distance_code);
        *num_literals += insert_length;
        insert_length = 0;
        position = scan_pos;
        apply_random_heuristics =
            position + 2 * copy_len + random_heuristics_window_size;
        if (hasher->common.num_base64_regions < params->max_base64_regions) {
          next_base64_pos = FindNextBase64Trigger(ringbuffer, ringbuffer_mask,
                                                  position, pos_end);
        } else {
          next_base64_pos = pos_end;
        }
        continue;
      }
      if (length >= params->min_base64_region_len && length > 0) {
        hasher->common.base64_regions[hasher->common.num_base64_regions]
            .start_literal_pos = start_pos;
        hasher->common.base64_regions[hasher->common.num_base64_regions]
            .length = length;
        hasher->common.num_base64_regions++;
        insert_length += (scan_pos - position);
        position = scan_pos;
        if (hasher->common.num_base64_regions < params->max_base64_regions) {
          next_base64_pos = FindNextBase64Trigger(ringbuffer, ringbuffer_mask,
                                                  position, pos_end);
        } else {
          next_base64_pos = pos_end;
        }
        continue;
      } else {
        next_base64_pos = FindNextBase64Trigger(ringbuffer, ringbuffer_mask,
                                                position + 1, pos_end);
        goto skip_base64_trigger;
      }
    }
  skip_base64_trigger:;
    if (BROTLI_PREDICT_FALSE(position < base64_end) &&
        position > apply_random_heuristics) {
      /* No backward reference for a while inside the payload: the rest of it
         is high-entropy (e.g. image data). Emit it as literals without
         searching. */
      insert_length += base64_end - position;
      position = base64_end;
      continue;
    }
    size_t max_length = pos_end - position;
    size_t max_distance;
    size_t dictionary_start;
    if (BROTLI_PREDICT_TRUE(position >= max_backward_limit)) {
      max_distance = max_backward_limit;
      dictionary_start = max_backward_limit;
    } else {
      max_distance = position;
      dictionary_start = BROTLI_MIN(size_t,
          position + params->stream_offset, max_backward_limit);
    }
    HasherSearchResult sr;
    const BrotliEncoderDictionary* dict =
        params->dictionary.contextual.dict[0];
#if !defined(BROTLI_FAST_DRIVER_NON_H6)
    uint8_t p1 = 0;
    uint8_t p2 = 0;
#endif
    if (BROTLI_PREDICT_FALSE(params->dictionary.contextual.context_based)) {
#if defined(BROTLI_FAST_DRIVER_NON_H6)
      const uint8_t p1 = position >= 1 ?
          ringbuffer[(size_t)(position - 1) & ringbuffer_mask] : 0;
      const uint8_t p2 = position >= 2 ?
          ringbuffer[(size_t)(position - 2) & ringbuffer_mask] : 0;
      const int dict_id = params->dictionary.contextual.context_map[
          BROTLI_CONTEXT(p1, p2, literal_context_lut)];
#else
      int dict_id;
      p1 = position >= 1 ?
          ringbuffer[(size_t)(position - 1) & ringbuffer_mask] : 0;
      p2 = position >= 2 ?
          ringbuffer[(size_t)(position - 2) & ringbuffer_mask] : 0;
      dict_id = params->dictionary.contextual.context_map[
          BROTLI_CONTEXT(p1, p2, literal_context_lut)];
#endif
      dict = params->dictionary.contextual.dict[dict_id];
    }
    sr.len = 0;
    sr.len_code_delta = 0;
    sr.distance = 0;
    sr.score = kMinScore;
    FN(FindLongestMatch)(privat, dict,
        ringbuffer, ringbuffer_mask, dist_cache, position, max_length,
        max_distance, dictionary_start + BROTLI_COMPOUND_GAP(params),
        params->dist.max_distance, &sr);
    if (ENABLE_COMPOUND_DICTIONARY && position >= base64_end) {
      LookupCompoundDictionaryMatch(&params->dictionary.compound, ringbuffer,
          ringbuffer_mask, dist_cache, position, max_length,
          dictionary_start, params->dist.max_distance, &sr);
    }
    if (sr.score > kMinScore) {
      /* Found a match. Let's look for something even better ahead. */
      int delayed_backward_references_in_row = 0;
      --max_length;
      for (;; --max_length) {
        const score_t cost_diff_lazy = 175;
        HasherSearchResult sr2;
        sr2.len = params->quality < MIN_QUALITY_FOR_EXTENSIVE_REFERENCE_SEARCH ?
            BROTLI_MIN(size_t, sr.len - 1, max_length) : 0;
        sr2.len_code_delta = 0;
        sr2.distance = 0;
        sr2.score = kMinScore;
        if (BROTLI_PREDICT_FALSE(max_distance < max_backward_limit)) {
          ++max_distance;
          if (dictionary_start < max_backward_limit) {
            ++dictionary_start;
          }
        }
        if (BROTLI_PREDICT_FALSE(
                params->dictionary.contextual.context_based)) {
#if defined(BROTLI_FAST_DRIVER_NON_H6)
          const uint8_t p1 = ringbuffer[position & ringbuffer_mask];
          const uint8_t p2 = position >= 1 ?
              ringbuffer[(size_t)(position - 1) & ringbuffer_mask] : 0;
          const int dict_id = params->dictionary.contextual.context_map[
              BROTLI_CONTEXT(p1, p2, literal_context_lut)];
#else
          int dict_id;
          p2 = p1;
          p1 = ringbuffer[position & ringbuffer_mask];
          dict_id = params->dictionary.contextual.context_map[
              BROTLI_CONTEXT(p1, p2, literal_context_lut)];
#endif
          dict = params->dictionary.contextual.dict[dict_id];
        }
        FN(FindLongestMatch)(privat, dict,
            ringbuffer, ringbuffer_mask, dist_cache, position + 1, max_length,
            max_distance, dictionary_start + BROTLI_COMPOUND_GAP(params),
            params->dist.max_distance, &sr2);
        if (ENABLE_COMPOUND_DICTIONARY && position + 1 >= base64_end) {
          LookupCompoundDictionaryMatch(
              &params->dictionary.compound, ringbuffer,
              ringbuffer_mask, dist_cache, position + 1, max_length,
              dictionary_start, params->dist.max_distance, &sr2);
        }
        if (sr2.score >= sr.score + cost_diff_lazy) {
          /* Ok, let's just write one byte for now and start a match from the
             next byte. */
          ++position;
          ++insert_length;
          sr = sr2;
          if (++delayed_backward_references_in_row < 4 &&
              position < pos_limit) {
            continue;
          }
        } else if (BROTLI_PREDICT_FALSE(position < max_backward_limit)) {
          dictionary_start = BROTLI_MIN(size_t,
              position + params->stream_offset, max_backward_limit);
        }
        break;
      }
      apply_random_heuristics =
          position + 2 * sr.len + random_heuristics_window_size;
      {
        /* The first 16 codes are special short-codes,
           and the minimum offset is 1. */
        const size_t max_comp_dist =
            dictionary_start + BROTLI_COMPOUND_GAP(params);
        const size_t distance_code = ComputeDistanceCode(
            sr.distance, max_comp_dist, dist_cache);
        if ((sr.distance <= max_comp_dist) && distance_code > 0) {
          dist_cache[3] = dist_cache[2];
          dist_cache[2] = dist_cache[1];
          dist_cache[1] = dist_cache[0];
          dist_cache[0] = (int)sr.distance;
          FN(PrepareDistanceCache)(privat, dist_cache);
        }
        InitCommandDefaultDist(commands++, &params->dist, insert_length,
            sr.len, sr.len_code_delta, distance_code);
      }
      *num_literals += insert_length;
      insert_length = 0;
      /* Put the hash keys into the table, if there are enough bytes left.
         Depending on the hasher implementation, it can push all positions
         in the given range or only a subset of them.
         Avoid hash poisoning with RLE data. */
      {
        size_t range_start = position + 2;
        size_t range_end = BROTLI_MIN(size_t, position + sr.len, store_end);
        if (BROTLI_PREDICT_FALSE(sr.distance < (sr.len >> 2))) {
          range_start = BROTLI_MIN(size_t, range_end, BROTLI_MAX(size_t,
              range_start, position + sr.len - (sr.distance << 2)));
        }
        if (range_start < range_end) {
          FN(StoreRange)(privat, ringbuffer, ringbuffer_mask, range_start,
                         range_end);
        }
      }
      position += sr.len;
    } else {
      ++insert_length;
      ++position;
      /* If we have not seen matches for a long time, we can skip some
         match lookups. Unsuccessful match lookups are very very expensive
         and this kind of a heuristic speeds up compression quite
         a lot. */
      if (BROTLI_PREDICT_FALSE(position > apply_random_heuristics)) {
        /* Going through uncompressible data, jump. */
        if (position >
            apply_random_heuristics + 4 * random_heuristics_window_size) {
          /* It is quite a long time since we saw a copy, so we assume
             that this data is not compressible, and store hashes less
             often. Hashes of non compressible data are less likely to
             turn out to be useful in the future, too, so we store less of
             them to not to flood out the hash table of good compressible
             data. */
          const size_t kMargin =
              BROTLI_MAX(size_t, FN(StoreLookahead)() - 1, 4);
          const size_t pos_jump =
              BROTLI_MIN(size_t, position + 16, pos_end - kMargin);
          const size_t jump_start = position;
          for (; position < pos_jump; position += 4) {
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position);
          }
          insert_length += position - jump_start;
        } else {
          const size_t kMargin =
              BROTLI_MAX(size_t, FN(StoreLookahead)() - 1, 2);
          const size_t pos_jump =
              BROTLI_MIN(size_t, position + 8, pos_end - kMargin);
          const size_t jump_start = position;
          for (; position < pos_jump; position += 2) {
            FN(Store)(privat, ringbuffer, ringbuffer_mask, position);
          }
          insert_length += position - jump_start;
        }
      }
    }
  }
  insert_length += pos_end - position;
  *last_insert_len = insert_length;
  *num_commands += (size_t)(commands - orig_commands);
}

#undef BROTLI_COMPOUND_GAP
