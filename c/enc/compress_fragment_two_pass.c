/* Copyright 2015 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Function for fast encoding of an input fragment, independently from the input
   history. This function uses two-pass processing: in the first pass we save
   the found backward matches and literal bytes into a buffer, and in the
   second pass we emit them into the bit stream using prefix codes built based
   on the actual command and literal byte histograms. */

#include "compress_fragment_two_pass.h"

#include "common/constants.h"
#include "common/platform.h"
#include "bit_cost.h"
#include "brotli_bit_stream.h"
#include "entropy_encode.h"
#include "fast_log.h"
#include "find_match_length.h"
#include "hash_base.h"
#include "write_bits.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

#define MAX_DISTANCE (long)BROTLI_MAX_BACKWARD_LIMIT(18)

#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
static BROTLI_INLINE uint32_t HashBytes(uint64_t v,
    size_t shift, size_t length) {
  const uint64_t h = (v << ((8 - length) * 8)) * kHashMul32;
  return (uint32_t)(h >> shift);
}
#else
static BROTLI_INLINE uint32_t Hash(const uint8_t* p,
    size_t shift, size_t length) {
  const uint64_t h =
      (BROTLI_UNALIGNED_LOAD64LE(p) << ((8 - length) * 8)) * kHashMul32;
  return (uint32_t)(h >> shift);
}
#endif

static BROTLI_INLINE uint32_t HashBytesAtOffset(uint64_t v, size_t offset,
    size_t shift, size_t length) {
  BROTLI_DCHECK(offset <= 8 - length);
  {
    const uint64_t h = ((v >> (8 * offset)) << ((8 - length) * 8)) * kHashMul32;
    return (uint32_t)(h >> shift);
  }
}

#if !(BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN)
static BROTLI_INLINE BROTLI_BOOL IsMatch(const uint8_t* p1, const uint8_t* p2,
    size_t length) {
  if (BrotliUnalignedRead32(p1) == BrotliUnalignedRead32(p2)) {
    if (length == 4) return BROTLI_TRUE;
#if BROTLI_LITTLE_ENDIAN
    return TO_BROTLI_BOOL(BrotliUnalignedRead16(p1 + 4) ==
                          BrotliUnalignedRead16(p2 + 4));
#else
    return TO_BROTLI_BOOL(p1[4] == p2[4] && p1[5] == p2[5]);
#endif
  }
  return BROTLI_FALSE;
}
#endif

static BROTLI_INLINE size_t FindMatchLengthFast(const uint8_t* s1,
                                                const uint8_t* s2,
                                                size_t limit) {
#if defined(BROTLI_TZCNT64) && BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
  const uint8_t* s1_orig = s1;
  if (BROTLI_PREDICT_TRUE(limit >= 8)) {
    uint64_t x = BROTLI_UNALIGNED_LOAD64LE(s2) ^
                 BROTLI_UNALIGNED_LOAD64LE(s1);
    if (BROTLI_PREDICT_TRUE(x != 0)) {
      return (size_t)BROTLI_TZCNT64(x) >> 3;
    }
    s1 += 8;
    s2 += 8;
    limit -= 8;
    while (limit >= 16) {
      x = BROTLI_UNALIGNED_LOAD64LE(s2) ^ BROTLI_UNALIGNED_LOAD64LE(s1);
      if (x != 0) {
        return (size_t)(s1 - s1_orig) + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      x = BROTLI_UNALIGNED_LOAD64LE(s2 + 8) ^
          BROTLI_UNALIGNED_LOAD64LE(s1 + 8);
      if (x != 0) {
        return (size_t)(s1 - s1_orig) + 8u + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      s1 += 16;
      s2 += 16;
      limit -= 16;
    }
    if (limit >= 8) {
      x = BROTLI_UNALIGNED_LOAD64LE(s2) ^ BROTLI_UNALIGNED_LOAD64LE(s1);
      if (x != 0) {
        return (size_t)(s1 - s1_orig) + ((size_t)BROTLI_TZCNT64(x) >> 3);
      }
      s1 += 8;
      s2 += 8;
      limit -= 8;
    }
  }
  while (limit && *s1 == *s2) {
    --limit;
    ++s2;
    ++s1;
  }
  return (size_t)(s1 - s1_orig);
#else
  return FindMatchLengthWithLimit(s1, s2, limit);
#endif
}

/* Builds a command and distance prefix code (each 64 symbols) into "depth" and
   "bits" based on "histogram" and stores it into the bit stream. */
static BROTLI_INLINE void BuildAndStoreCommandPrefixCode(
    BrotliTwoPassArena* BROTLI_RESTRICT s,
    size_t* BROTLI_RESTRICT storage_ix,
    uint8_t* BROTLI_RESTRICT storage) {
  /* Tree size for building a tree over 64 symbols is 2 * 64 + 1. */
  /* TODO(eustas): initialize once. */
  memset(s->tmp_depth, 0, sizeof(s->tmp_depth));
  BrotliCreateHuffmanTree(s->cmd_histo, 64, 15, s->tmp_tree, s->cmd_depth);
  BrotliCreateHuffmanTree(&s->cmd_histo[64], 64, 14, s->tmp_tree,
                          &s->cmd_depth[64]);
  /* We have to jump through a few hoops here in order to compute
     the command bits because the symbols are in a different order than in
     the full alphabet. This looks complicated, but having the symbols
     in this order in the command bits saves a few branches in the Emit*
     functions. */
  memcpy(s->tmp_depth, s->cmd_depth + 24, 24);
  memcpy(s->tmp_depth + 24, s->cmd_depth, 8);
  memcpy(s->tmp_depth + 32, s->cmd_depth + 48, 8);
  memcpy(s->tmp_depth + 40, s->cmd_depth + 8, 8);
  memcpy(s->tmp_depth + 48, s->cmd_depth + 56, 8);
  memcpy(s->tmp_depth + 56, s->cmd_depth + 16, 8);
  BrotliConvertBitDepthsToSymbols(s->tmp_depth, 64, s->tmp_bits);
  memcpy(s->cmd_bits, s->tmp_bits + 24, 16);
  memcpy(s->cmd_bits + 8, s->tmp_bits + 40, 16);
  memcpy(s->cmd_bits + 16, s->tmp_bits + 56, 16);
  memcpy(s->cmd_bits + 24, s->tmp_bits, 48);
  memcpy(s->cmd_bits + 48, s->tmp_bits + 32, 16);
  memcpy(s->cmd_bits + 56, s->tmp_bits + 48, 16);
  BrotliConvertBitDepthsToSymbols(&s->cmd_depth[64], 64, &s->cmd_bits[64]);
  {
    /* Create the bit length array for the full command alphabet. */
    size_t i;
    memset(s->tmp_depth, 0, 64); /* only 64 first values were used */
    memcpy(s->tmp_depth, s->cmd_depth + 24, 8);
    memcpy(s->tmp_depth + 64, s->cmd_depth + 32, 8);
    memcpy(s->tmp_depth + 128, s->cmd_depth + 40, 8);
    memcpy(s->tmp_depth + 192, s->cmd_depth + 48, 8);
    memcpy(s->tmp_depth + 384, s->cmd_depth + 56, 8);
    for (i = 0; i < 8; ++i) {
      s->tmp_depth[128 + 8 * i] = s->cmd_depth[i];
      s->tmp_depth[256 + 8 * i] = s->cmd_depth[8 + i];
      s->tmp_depth[448 + 8 * i] = s->cmd_depth[16 + i];
    }
    BrotliStoreHuffmanTree(s->tmp_depth, BROTLI_NUM_COMMAND_SYMBOLS,
                           s->tmp_tree, storage_ix, storage);
  }
  BrotliStoreHuffmanTree(&s->cmd_depth[64], 64, s->tmp_tree, storage_ix,
                         storage);
}

static BROTLI_INLINE uint32_t* EmitInsertLen(
    uint32_t insertlen, uint32_t* commands) {
  if (insertlen < 6) {
    *commands++ = insertlen;
  } else if (insertlen < 130) {
    const uint32_t tail = insertlen - 2;
    const uint32_t nbits = Log2FloorNonZero(tail) - 1u;
    const uint32_t prefix = tail >> nbits;
    const uint32_t inscode = (nbits << 1) + prefix + 2;
    const uint32_t extra = tail - (prefix << nbits);
    *commands++ = inscode | (extra << 8);
  } else if (insertlen < 2114) {
    const uint32_t tail = insertlen - 66;
    const uint32_t nbits = Log2FloorNonZero(tail);
    const uint32_t code = nbits + 10;
    const uint32_t extra = tail - (1u << nbits);
    *commands++ = code | (extra << 8);
  } else if (insertlen < 6210) {
    const uint32_t extra = insertlen - 2114;
    *commands++ = 21 | (extra << 8);
  } else if (insertlen < 22594) {
    const uint32_t extra = insertlen - 6210;
    *commands++ = 22 | (extra << 8);
  } else {
    const uint32_t extra = insertlen - 22594;
    *commands++ = 23 | (extra << 8);
  }
  return commands;
}

static BROTLI_INLINE uint32_t* EmitCopyLen(
    size_t copylen, uint32_t* commands) {
  if (copylen < 10) {
    *commands++ = (uint32_t)(copylen + 38);
  } else if (copylen < 134) {
    const size_t tail = copylen - 6;
    const size_t nbits = Log2FloorNonZero(tail) - 1;
    const size_t prefix = tail >> nbits;
    const size_t code = (nbits << 1) + prefix + 44;
    const size_t extra = tail - (prefix << nbits);
    *commands++ = (uint32_t)(code | (extra << 8));
  } else if (copylen < 2118) {
    const size_t tail = copylen - 70;
    const size_t nbits = Log2FloorNonZero(tail);
    const size_t code = nbits + 52;
    const size_t extra = tail - ((size_t)1 << nbits);
    *commands++ = (uint32_t)(code | (extra << 8));
  } else {
    const size_t extra = copylen - 2118;
    *commands++ = (uint32_t)(63 | (extra << 8));
  }
  return commands;
}

static BROTLI_INLINE uint32_t* EmitCopyLenLastDistance(
    size_t copylen, uint32_t* commands) {
  if (copylen < 12) {
    *commands++ = (uint32_t)(copylen + 20);
  } else if (copylen < 72) {
    const size_t tail = copylen - 8;
    const size_t nbits = Log2FloorNonZero(tail) - 1;
    const size_t prefix = tail >> nbits;
    const size_t code = (nbits << 1) + prefix + 28;
    const size_t extra = tail - (prefix << nbits);
    *commands++ = (uint32_t)(code | (extra << 8));
  } else if (copylen < 136) {
    const size_t tail = copylen - 8;
    const size_t code = (tail >> 5) + 54;
    const size_t extra = tail & 31;
    *commands++ = (uint32_t)(code | (extra << 8));
    *commands++ = 64;
  } else if (copylen < 2120) {
    const size_t tail = copylen - 72;
    const size_t nbits = Log2FloorNonZero(tail);
    const size_t code = nbits + 52;
    const size_t extra = tail - ((size_t)1 << nbits);
    *commands++ = (uint32_t)(code | (extra << 8));
    *commands++ = 64;
  } else {
    const size_t extra = copylen - 2120;
    *commands++ = (uint32_t)(63 | (extra << 8));
    *commands++ = 64;
  }
  return commands;
}

static BROTLI_INLINE uint32_t* EmitDistance(
    uint32_t distance, uint32_t* commands) {
  uint32_t d = distance + 3;
  uint32_t nbits = Log2FloorNonZero(d) - 1;
  const uint32_t prefix = (d >> nbits) & 1;
  const uint32_t offset = (2 + prefix) << nbits;
  const uint32_t distcode = 2 * (nbits - 1) + prefix + 80;
  uint32_t extra = d - offset;
  *commands++ = distcode | (extra << 8);
  return commands;
}

/* REQUIRES: len <= 1 << 24. */
static BROTLI_INLINE void BrotliStoreMetaBlockHeader(
    size_t len, BROTLI_BOOL is_uncompressed,
    size_t* BROTLI_RESTRICT storage_ix,
    uint8_t* BROTLI_RESTRICT storage) {
  size_t nibbles = 6;
  /* ISLAST */
  BrotliWriteBits(1, 0, storage_ix, storage);
  if (len <= (1U << 16)) {
    nibbles = 4;
  } else if (len <= (1U << 20)) {
    nibbles = 5;
  }
  BrotliWriteBits(2, nibbles - 4, storage_ix, storage);
  BrotliWriteBits(nibbles * 4, len - 1, storage_ix, storage);
  /* ISUNCOMPRESSED */
  BrotliWriteBits(1, (uint64_t)is_uncompressed, storage_ix, storage);
}

static BROTLI_INLINE void CreateCommands(
    const uint8_t* BROTLI_RESTRICT input,
    size_t block_size, size_t input_size, const uint8_t* base_ip,
    int* BROTLI_RESTRICT table, size_t table_bits, size_t min_match,
    uint8_t** BROTLI_RESTRICT literals,
    uint32_t** BROTLI_RESTRICT commands) {
  /* "ip" is the input pointer. */
  const uint8_t* ip = input;
  const size_t shift = 64u - table_bits;
  const uint8_t* ip_end = input + block_size;
  /* "next_emit" is a pointer to the first byte that is not covered by a
     previous copy. Bytes between "next_emit" and the start of the next copy or
     the end of the input will be emitted as literal bytes. */
  const uint8_t* next_emit = input;
  uint8_t* BROTLI_RESTRICT lit_dst = *literals;
  uint32_t* BROTLI_RESTRICT cmd_dst = *commands;

  int last_distance = -1;
  const size_t kInputMarginBytes = BROTLI_WINDOW_GAP;

  if (BROTLI_PREDICT_TRUE(block_size >= kInputMarginBytes)) {
    /* For the last block, we need to keep a 16 bytes margin so that we can be
       sure that all distances are at most window size - 16.
       For all other blocks, we only need to keep a margin of 5 bytes so that
       we don't go over the block size with a copy. */
    const size_t len_limit = BROTLI_MIN(size_t, block_size - min_match,
                                        input_size - kInputMarginBytes);
    const uint8_t* ip_limit = input + len_limit;

    uint32_t next_hash;
#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
    uint64_t next_bytes = BrotliUnalignedRead64(++ip);
    uint64_t cur_bytes;
    for (next_hash = HashBytes(next_bytes, shift, min_match); ; ) {
#else
    for (next_hash = Hash(++ip, shift, min_match); ; ) {
#endif
      /* Step 1: Scan forward in the input looking for a 6-byte-long match.
         If we get close to exhausting the input then goto emit_remainder.

         Heuristic match skipping: If 32 bytes are scanned with no matches
         found, start looking only at every other byte. If 32 more bytes are
         scanned, look at every third byte, etc.. When a match is found,
         immediately go back to looking at every byte. This is a small loss
         (~5% performance, ~0.1% density) for compressible data due to more
         bookkeeping, but for non-compressible data (such as JPEG) it's a huge
         win since the compressor quickly "realizes" the data is incompressible
         and doesn't bother looking for matches everywhere.

         The "skip" variable keeps track of how many bytes there are since the
         last match; dividing it by 32 (ie. right-shifting by five) gives the
         number of bytes to move ahead for each iteration. */
      uint32_t skip = 32;

      const uint8_t* next_ip = ip;
      const uint8_t* candidate;

      BROTLI_DCHECK(next_emit < ip);
trawl:
#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
      if (table_bits >= 15 &&
          BROTLI_PREDICT_TRUE(skip == 32 && ip_limit - next_ip >= 32)) {
        uint32_t rem = 32;
        do {
          uint32_t hash = next_hash;
          cur_bytes = next_bytes;
          ip = next_ip++;
          next_bytes = BrotliUnalignedRead64(next_ip);
          next_hash = HashBytes(next_bytes, shift, min_match);
          candidate = ip - last_distance;
          if (BROTLI_PREDICT_FALSE((uint32_t)cur_bytes ==
                                   BrotliUnalignedRead32(candidate))) {
            if (min_match == 4 ||
                (uint16_t)(cur_bytes >> 32) ==
                    BrotliUnalignedRead16(candidate + 4)) {
              if (BROTLI_PREDICT_TRUE(candidate < ip)) {
                table[hash] = (int)(ip - base_ip);
                skip = 65u - rem;
                goto match_found_b;
              }
            }
          }
          candidate = base_ip + table[hash];
          table[hash] = (int)(ip - base_ip);
          if (BROTLI_PREDICT_FALSE((uint32_t)cur_bytes ==
                                   BrotliUnalignedRead32(candidate))) {
            if (min_match == 4 ||
                (uint16_t)(cur_bytes >> 32) ==
                    BrotliUnalignedRead16(candidate + 4)) {
              skip = 65u - rem;
              goto match_found_b;
            }
          }
        } while (--rem != 0);
        skip = 64;
      }
      for (;;) {
        uint32_t hash = next_hash;
        uint32_t bytes_between_hash_lookups = skip++ >> 5;
        cur_bytes = next_bytes;
        ip = next_ip;
        BROTLI_DCHECK(hash == HashBytes(cur_bytes, shift, min_match));
        next_ip = ip + bytes_between_hash_lookups;
        if (BROTLI_PREDICT_FALSE(next_ip > ip_limit)) {
          goto emit_remainder;
        }
        next_bytes = BrotliUnalignedRead64(next_ip);
        next_hash = HashBytes(next_bytes, shift, min_match);
        candidate = ip - last_distance;
        if (BROTLI_PREDICT_FALSE((uint32_t)cur_bytes ==
                                 BrotliUnalignedRead32(candidate))) {
          if (min_match == 4 ||
              (uint16_t)(cur_bytes >> 32) ==
                  BrotliUnalignedRead16(candidate + 4)) {
            if (BROTLI_PREDICT_TRUE(candidate < ip)) {
              table[hash] = (int)(ip - base_ip);
              break;
            }
          }
        }
        candidate = base_ip + table[hash];
        BROTLI_DCHECK(candidate >= base_ip);
        BROTLI_DCHECK(candidate < ip);
        table[hash] = (int)(ip - base_ip);
        if (BROTLI_PREDICT_FALSE((uint32_t)cur_bytes ==
                                 BrotliUnalignedRead32(candidate))) {
          if (min_match == 4 ||
              (uint16_t)(cur_bytes >> 32) ==
                  BrotliUnalignedRead16(candidate + 4)) {
            break;
          }
        }
      }
match_found_b: ;
#else
      do {
        uint32_t hash = next_hash;
        uint32_t bytes_between_hash_lookups = skip++ >> 5;
        ip = next_ip;
        BROTLI_DCHECK(hash == Hash(ip, shift, min_match));
        next_ip = ip + bytes_between_hash_lookups;
        if (BROTLI_PREDICT_FALSE(next_ip > ip_limit)) {
          goto emit_remainder;
        }
        next_hash = Hash(next_ip, shift, min_match);
        candidate = ip - last_distance;
        if (IsMatch(ip, candidate, min_match)) {
          if (BROTLI_PREDICT_TRUE(candidate < ip)) {
            table[hash] = (int)(ip - base_ip);
            break;
          }
        }
        candidate = base_ip + table[hash];
        BROTLI_DCHECK(candidate >= base_ip);
        BROTLI_DCHECK(candidate < ip);

        table[hash] = (int)(ip - base_ip);
      } while (BROTLI_PREDICT_TRUE(!IsMatch(ip, candidate, min_match)));
#endif

      /* Check copy distance. If candidate is not feasible, continue search.
         Checking is done outside of hot loop to reduce overhead. */
      if (BROTLI_PREDICT_FALSE(ip - candidate > MAX_DISTANCE)) goto trawl;

      /* Step 2: Emit the found match together with the literal bytes from
         "next_emit", and then see if we can find a next match immediately
         afterwards. Repeat until we find no match for the input
         without emitting some literal bytes. */

      {
        /* We have a 6-byte match at ip, and we need to emit bytes in
           [next_emit, ip). */
        const uint8_t* base = ip;
        size_t matched = min_match + FindMatchLengthFast(
            candidate + min_match, ip + min_match,
            (size_t)(ip_end - ip) - min_match);
        int distance = (int)(base - candidate);  /* > 0 */
        int insert = (int)(base - next_emit);
        ip += matched;
        BROTLI_DCHECK(0 == memcmp(base, candidate, matched));
        cmd_dst = EmitInsertLen((uint32_t)insert, cmd_dst);
        BROTLI_LOG(("[CompressFragment] pos = %d insert = %d copy = %d\n",
                    (int)(next_emit - base_ip), insert, 2));
        if (BROTLI_PREDICT_TRUE(insert <= 16) &&
            BROTLI_PREDICT_TRUE((size_t)(ip_end - base) >= 16)) {
          BrotliUnalignedWrite64(lit_dst, BrotliUnalignedRead64(next_emit));
          BrotliUnalignedWrite64(lit_dst + 8,
                                 BrotliUnalignedRead64(next_emit + 8));
        } else {
          memcpy(lit_dst, next_emit, (size_t)insert);
        }
        lit_dst += insert;
        if (distance == last_distance) {
          *cmd_dst++ = 64;
        } else {
          cmd_dst = EmitDistance((uint32_t)distance, cmd_dst);
          last_distance = distance;
        }
        cmd_dst = EmitCopyLenLastDistance(matched, cmd_dst);
        BROTLI_LOG(("[CompressFragment] pos = %d distance = %d\n"
                    "[CompressFragment] pos = %d insert = %d copy = %d\n"
                    "[CompressFragment] pos = %d distance = %d\n",
                    (int)(base - base_ip), (int)distance,
                    (int)(base - base_ip) + 2, 0, (int)matched - 2,
                    (int)(base - base_ip) + 2, (int)distance));

        next_emit = ip;
        if (BROTLI_PREDICT_FALSE(ip >= ip_limit)) {
          goto emit_remainder;
        }
        {
          /* We could immediately start working at ip now, but to improve
             compression we first update "table" with the hashes of some
             positions within the last copy. */
          uint64_t input_bytes;
          uint32_t cur_hash;
          uint32_t prev_hash;
          if (min_match == 4) {
            input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 3);
            cur_hash = HashBytesAtOffset(input_bytes, 3, shift, min_match);
            prev_hash = HashBytesAtOffset(input_bytes, 0, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 3);
            prev_hash = HashBytesAtOffset(input_bytes, 1, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 2);
            prev_hash = HashBytesAtOffset(input_bytes, 2, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 1);
          } else {
            input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 5);
            prev_hash = HashBytesAtOffset(input_bytes, 0, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 5);
            prev_hash = HashBytesAtOffset(input_bytes, 1, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 4);
            prev_hash = HashBytesAtOffset(input_bytes, 2, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 3);
            input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 2);
            cur_hash = HashBytesAtOffset(input_bytes, 2, shift, min_match);
            prev_hash = HashBytesAtOffset(input_bytes, 0, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 2);
            prev_hash = HashBytesAtOffset(input_bytes, 1, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 1);
          }

          candidate = base_ip + table[cur_hash];
          table[cur_hash] = (int)(ip - base_ip);
#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
          cur_bytes = (min_match == 4) ? (input_bytes >> 24) : (input_bytes >> 16);
#endif
        }
      }

#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
      while (ip - candidate <= MAX_DISTANCE &&
             (uint32_t)cur_bytes == BrotliUnalignedRead32(candidate) &&
             (min_match == 4 ||
              (uint16_t)(cur_bytes >> 32) == BrotliUnalignedRead16(candidate + 4))) {
#else
      while (ip - candidate <= MAX_DISTANCE &&
          IsMatch(ip, candidate, min_match)) {
#endif
        /* We have a 6-byte match at ip, and no need to emit any
           literal bytes prior to ip. */
        const uint8_t* base = ip;
        size_t matched = min_match + FindMatchLengthFast(
            candidate + min_match, ip + min_match,
            (size_t)(ip_end - ip) - min_match);
        ip += matched;
        last_distance = (int)(base - candidate);  /* > 0 */
        BROTLI_DCHECK(0 == memcmp(base, candidate, matched));
        cmd_dst = EmitCopyLen(matched, cmd_dst);
        cmd_dst = EmitDistance((uint32_t)last_distance, cmd_dst);
        BROTLI_LOG(("[CompressFragment] pos = %d insert = %d copy = %d\n"
                    "[CompressFragment] pos = %d distance = %d\n",
                    (int)(base - base_ip), 0, (int)matched,
                    (int)(base - base_ip), (int)last_distance));

        next_emit = ip;
        if (BROTLI_PREDICT_FALSE(ip >= ip_limit)) {
          goto emit_remainder;
        }
        {
          /* We could immediately start working at ip now, but to improve
             compression we first update "table" with the hashes of some
             positions within the last copy. */
          uint64_t input_bytes;
          uint32_t cur_hash;
          uint32_t prev_hash;
          if (min_match == 4) {
            input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 3);
            cur_hash = HashBytesAtOffset(input_bytes, 3, shift, min_match);
            prev_hash = HashBytesAtOffset(input_bytes, 0, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 3);
            prev_hash = HashBytesAtOffset(input_bytes, 1, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 2);
            prev_hash = HashBytesAtOffset(input_bytes, 2, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 1);
          } else {
            input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 5);
            prev_hash = HashBytesAtOffset(input_bytes, 0, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 5);
            prev_hash = HashBytesAtOffset(input_bytes, 1, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 4);
            prev_hash = HashBytesAtOffset(input_bytes, 2, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 3);
            input_bytes = BROTLI_UNALIGNED_LOAD64LE(ip - 2);
            cur_hash = HashBytesAtOffset(input_bytes, 2, shift, min_match);
            prev_hash = HashBytesAtOffset(input_bytes, 0, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 2);
            prev_hash = HashBytesAtOffset(input_bytes, 1, shift, min_match);
            table[prev_hash] = (int)(ip - base_ip - 1);
          }

          candidate = base_ip + table[cur_hash];
          table[cur_hash] = (int)(ip - base_ip);
#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
          cur_bytes = (min_match == 4) ? (input_bytes >> 24) : (input_bytes >> 16);
#endif
        }
      }

#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
      next_bytes = BrotliUnalignedRead64(++ip);
      next_hash = HashBytes(next_bytes, shift, min_match);
#else
      next_hash = Hash(++ip, shift, min_match);
#endif
    }
  }

emit_remainder:
  BROTLI_DCHECK(next_emit <= ip_end);
  /* Emit the remaining bytes as literals. */
  if (next_emit < ip_end) {
    const uint32_t insert = (uint32_t)(ip_end - next_emit);
    cmd_dst = EmitInsertLen(insert, cmd_dst);
    BROTLI_LOG(("[CompressFragment] pos = %d insert = %d copy = %d\n",
                (int)(next_emit - base_ip), insert, 2));
    memcpy(lit_dst, next_emit, insert);
    lit_dst += insert;
  }
  *literals = lit_dst;
  *commands = cmd_dst;
}

static BROTLI_NOINLINE void StoreCommands(
    BrotliTwoPassArena* BROTLI_RESTRICT s,
    const uint8_t* BROTLI_RESTRICT literals, const size_t num_literals,
    const uint32_t* BROTLI_RESTRICT commands, const size_t num_commands,
    size_t* BROTLI_RESTRICT storage_ix, uint8_t* BROTLI_RESTRICT storage) {
  static const BROTLI_MODEL("small") uint32_t kNumExtraBits[128] = {
      0,  0,  0,  0,  0,  0,  1,  1,  2,  2,  3,  3,  4,  4,  5,  5,
      6,  7,  8,  9,  10, 12, 14, 24, 0,  0,  0,  0,  0,  0,  0,  0,
      1,  1,  2,  2,  3,  3,  4,  4,  0,  0,  0,  0,  0,  0,  0,  0,
      1,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,  7,  8,  9,  10, 24,
      0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
      1,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,  6,  7,  7,  8,  8,
      9,  9,  10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16,
      17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22, 23, 23, 24, 24,
  };
  static const BROTLI_MODEL("small") uint32_t kInsertOffset[24] = {
      0,  1,  2,  3,  4,   5,   6,   8,   10,   14,   18,   26,
      34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210, 22594,
  };

  size_t i;
  memset(s->lit_histo, 0, sizeof(s->lit_histo));
  /* TODO(eustas): is that necessary? */
  memset(s->cmd_depth, 0, sizeof(s->cmd_depth));
  memset(s->cmd_histo, 0, sizeof(s->cmd_histo));
  if (num_literals >= 64) {
    memset(s->tmp_tree, 0, 512 * sizeof(HuffmanTree));
    {
      HuffmanTree* BROTLI_RESTRICT bank1 = &s->tmp_tree[0];
      HuffmanTree* BROTLI_RESTRICT bank2 = &s->tmp_tree[256];
      for (i = 0; i + 6 <= num_literals; i += 6) {
        ++s->lit_histo[literals[i]];
        ++bank1[literals[i + 1]].total_count_;
        ++bank2[literals[i + 2]].total_count_;
        ++s->lit_histo[literals[i + 3]];
        ++bank1[literals[i + 4]].total_count_;
        ++bank2[literals[i + 5]].total_count_;
      }
      for (; i < num_literals; ++i) {
        ++s->lit_histo[literals[i]];
      }
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
      for (i = 0; i < 256; ++i) {
        s->lit_histo[i] += bank1[i].total_count_ + bank2[i].total_count_;
      }
    }
  } else {
    for (i = 0; i < num_literals; ++i) {
      ++s->lit_histo[literals[i]];
    }
  }
  BrotliBuildAndStoreHuffmanTreeFast(s->tmp_tree, s->lit_histo, num_literals,
                                     /* max_bits = */ 8, s->lit_depth,
                                     s->lit_bits, storage_ix, storage);

  if (num_commands >= 32) {
    memset(s->tmp_tree, 0, 384 * sizeof(HuffmanTree));
    {
      HuffmanTree* BROTLI_RESTRICT cbank1 = &s->tmp_tree[0];
      HuffmanTree* BROTLI_RESTRICT cbank2 = &s->tmp_tree[128];
      HuffmanTree* BROTLI_RESTRICT cbank3 = &s->tmp_tree[256];
      for (i = 0; i + 4 <= num_commands; i += 4) {
        const uint32_t c0 = (uint8_t)commands[i];
        const uint32_t c1 = (uint8_t)commands[i + 1];
        const uint32_t c2 = (uint8_t)commands[i + 2];
        const uint32_t c3 = (uint8_t)commands[i + 3];
        BROTLI_DCHECK(c0 < 128 && c1 < 128 && c2 < 128 && c3 < 128);
        ++s->cmd_histo[c0];
        ++cbank1[c1].total_count_;
        ++cbank2[c2].total_count_;
        ++cbank3[c3].total_count_;
      }
      for (; i < num_commands; ++i) {
        const uint32_t code = (uint8_t)commands[i];
        BROTLI_DCHECK(code < 128);
        ++s->cmd_histo[code];
      }
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
      for (i = 0; i < 128; ++i) {
        s->cmd_histo[i] += cbank1[i].total_count_ + cbank2[i].total_count_ +
                           cbank3[i].total_count_;
      }
    }
  } else {
    for (i = 0; i < num_commands; ++i) {
      const uint32_t code = commands[i] & 0xFFu;
      BROTLI_DCHECK(code < 128);
      ++s->cmd_histo[code];
    }
  }
  s->cmd_histo[1] += 1;
  s->cmd_histo[2] += 1;
  s->cmd_histo[64] += 1;
  s->cmd_histo[84] += 1;
#if !(BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN)
  memset(s->cmd_bits, 0, sizeof(s->cmd_bits));
#endif
  BuildAndStoreCommandPrefixCode(s, storage_ix, storage);

#if BROTLI_64_BITS && BROTLI_LITTLE_ENDIAN
  {
    const uint32_t* const cmd_end = commands + num_commands;
    const uint32_t* const lit_pk = s->lit_histo;
    const uint32_t* const cmd_pk = s->cmd_histo;
    uint8_t* BROTLI_RESTRICT dst = &storage[*storage_ix >> 3];
    uint32_t bit_count = (uint32_t)(*storage_ix & 7u);
    uint64_t bit_buf = (uint64_t)(*dst) & (((uint64_t)1u << bit_count) - 1u);

#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
    for (i = 0; i < 256; ++i) {
      s->lit_histo[i] = s->lit_histo[i]
          ? (((uint32_t)s->lit_bits[i] << 8) | (uint32_t)s->lit_depth[i])
          : 0u;
    }
#if defined(__clang__)
#pragma clang loop vectorize(disable) unroll(disable)
#endif
    for (i = 0; i < 128; ++i) {
      const uint32_t d = s->cmd_depth[i];
      s->cmd_histo[i] = (d ? (uint32_t)s->cmd_bits[i] : 0u) |
                        (d << 16) |
                        ((d + kNumExtraBits[i]) << 24);
    }

    while (commands != cmd_end) {
      const uint32_t cmd = *commands++;
      const uint32_t code = cmd & 0xFFu;
      const uint32_t extra = cmd >> 8;
      const uint32_t cc = cmd_pk[code];
      const uint32_t c_depth = (cc >> 16) & 0xFFu;
      const uint64_t c_val =
          (uint64_t)(uint16_t)cc | ((uint64_t)extra << c_depth);
      bit_buf |= c_val << bit_count;
      bit_count += cc >> 24;

      if (code >= 24) {
        if (BROTLI_PREDICT_TRUE(commands != cmd_end)) {
          const uint32_t cmd2 = *commands;
          const uint32_t code2 = cmd2 & 0xFFu;
          if (BROTLI_PREDICT_TRUE(code2 >= 24)) {
            const uint32_t cc2 = cmd_pk[code2];
            if (BROTLI_PREDICT_TRUE(bit_count + (cc2 >> 24) < 64u)) {
            const uint32_t c_depth2 = (cc2 >> 16) & 0xFFu;
            const uint64_t c_val2 =
                (uint64_t)(uint16_t)cc2 | ((uint64_t)(cmd2 >> 8) << c_depth2);
            ++commands;
              bit_buf |= c_val2 << bit_count;
              bit_count += cc2 >> 24;
            }
          }
        }
        BROTLI_UNALIGNED_STORE64LE(dst, bit_buf);
        dst += bit_count >> 3;
        bit_buf >>= (bit_count & 56u);
        bit_count &= 7u;
      } else if (code <= 2) {
        if (code >= 1) {
          const uint32_t e0 = lit_pk[literals[0]];
          bit_buf |= (uint64_t)(e0 >> 8) << bit_count;
          bit_count += e0 & 0xFFu;
          if (code == 2) {
            const uint32_t e1 = lit_pk[literals[1]];
            bit_buf |= (uint64_t)(e1 >> 8) << bit_count;
            bit_count += e1 & 0xFFu;
          }
          literals += code;
        }
        BROTLI_UNALIGNED_STORE64LE(dst, bit_buf);
        dst += bit_count >> 3;
        bit_buf >>= (bit_count & 56u);
        bit_count &= 7u;
      } else {
        uint32_t insert = (uint32_t)kInsertOffset[code] + extra;
        BROTLI_UNALIGNED_STORE64LE(dst, bit_buf);
        dst += bit_count >> 3;
        bit_buf >>= (bit_count & 56u);
        bit_count &= 7u;
        while (insert >= 4) {
          const uint32_t in4 = BROTLI_UNALIGNED_LOAD32LE(literals);
          const uint32_t e0 = lit_pk[in4 & 0xFFu];
          const uint32_t e1 = lit_pk[(in4 >> 8) & 0xFFu];
          const uint32_t e2 = lit_pk[(in4 >> 16) & 0xFFu];
          const uint32_t e3 = lit_pk[in4 >> 24];
          literals += 4;
          insert -= 4;
          bit_buf |= (uint64_t)(e0 >> 8) << bit_count;
          bit_count += e0 & 0xFFu;
          bit_buf |= (uint64_t)(e1 >> 8) << bit_count;
          bit_count += e1 & 0xFFu;
          bit_buf |= (uint64_t)(e2 >> 8) << bit_count;
          bit_count += e2 & 0xFFu;
          bit_buf |= (uint64_t)(e3 >> 8) << bit_count;
          bit_count += e3 & 0xFFu;
          BROTLI_UNALIGNED_STORE64LE(dst, bit_buf);
          dst += bit_count >> 3;
          bit_buf >>= (bit_count & 56u);
          bit_count &= 7u;
        }
        if (insert != 0) {
          uint32_t e = lit_pk[literals[0]];
          bit_buf |= (uint64_t)(e >> 8) << bit_count;
          bit_count += e & 0xFFu;
          if (insert >= 2) {
            e = lit_pk[literals[1]];
            bit_buf |= (uint64_t)(e >> 8) << bit_count;
            bit_count += e & 0xFFu;
            if (insert >= 3) {
              e = lit_pk[literals[2]];
              bit_buf |= (uint64_t)(e >> 8) << bit_count;
              bit_count += e & 0xFFu;
            }
          }
          literals += insert;
          BROTLI_UNALIGNED_STORE64LE(dst, bit_buf);
          dst += bit_count >> 3;
          bit_buf >>= (bit_count & 56u);
          bit_count &= 7u;
        }
      }
    }
    BROTLI_UNALIGNED_STORE64LE(dst, bit_buf);
    *storage_ix = ((size_t)(dst - storage) << 3) + (size_t)bit_count;
  }
#else
  for (i = 0; i < num_commands; ++i) {
    const uint32_t cmd = commands[i];
    const uint32_t code = cmd & 0xFF;
    const uint32_t extra = cmd >> 8;
    BROTLI_DCHECK(code < 128);
    BrotliWriteBits(s->cmd_depth[code], s->cmd_bits[code], storage_ix, storage);
    BrotliWriteBits(kNumExtraBits[code], extra, storage_ix, storage);
    if (code < 24) {
      const uint32_t insert = (uint32_t)kInsertOffset[code] + extra;
      uint32_t j;
      for (j = 0; j < insert; ++j) {
        const uint8_t lit = *literals;
        BrotliWriteBits(s->lit_depth[lit], s->lit_bits[lit], storage_ix,
                        storage);
        ++literals;
      }
    }
  }
#endif
}

/* Acceptable loss for uncompressible speedup is 2% */
#define MIN_RATIO 0.98
#define SAMPLE_RATE 43

static BROTLI_INLINE BROTLI_BOOL ShouldCompress(
    BrotliTwoPassArena* BROTLI_RESTRICT s,
    const uint8_t* BROTLI_RESTRICT input, size_t input_size,
    size_t num_literals) {
  double corpus_size = (double)input_size;
  if ((double)num_literals < MIN_RATIO * corpus_size) {
    return BROTLI_TRUE;
  } else {
    const double max_total_bit_cost = corpus_size * 8 * MIN_RATIO / SAMPLE_RATE;
    size_t i = 0;
    memset(s->lit_histo, 0, sizeof(s->lit_histo));
    for (; i + 3 * SAMPLE_RATE < input_size; i += 4 * SAMPLE_RATE) {
      ++s->lit_histo[input[i]];
      ++s->lit_histo[input[i + SAMPLE_RATE]];
      ++s->lit_histo[input[i + 2 * SAMPLE_RATE]];
      ++s->lit_histo[input[i + 3 * SAMPLE_RATE]];
    }
    for (; i < input_size; i += SAMPLE_RATE) {
      ++s->lit_histo[input[i]];
    }
    return TO_BROTLI_BOOL(
        BrotliBitsEntropy(s->lit_histo, 256) < max_total_bit_cost);
  }
}

static BROTLI_INLINE void RewindBitPosition(const size_t new_storage_ix,
                                            size_t* storage_ix,
                                            uint8_t* storage) {
  const size_t bitpos = new_storage_ix & 7;
  const size_t mask = (1u << bitpos) - 1;
  storage[new_storage_ix >> 3] &= (uint8_t)mask;
  *storage_ix = new_storage_ix;
}

static BROTLI_INLINE void EmitUncompressedMetaBlock(
    const uint8_t* input, size_t input_size,
    size_t* storage_ix, uint8_t* storage) {
  BrotliStoreMetaBlockHeader(input_size, 1, storage_ix, storage);
  *storage_ix = (*storage_ix + 7u) & ~7u;
  memcpy(&storage[*storage_ix >> 3], input, input_size);
  *storage_ix += input_size << 3;
  storage[*storage_ix >> 3] = 0;
}

static BROTLI_INLINE void BrotliCompressFragmentTwoPassImpl(
    BrotliTwoPassArena* s, const uint8_t* input, size_t input_size,
    uint32_t* command_buf, uint8_t* literal_buf,
    int* table, size_t table_bits, size_t min_match,
    size_t* storage_ix, uint8_t* storage) {
  /* Save the start of the first block for position and distance computations.
  */
  const uint8_t* base_ip = input;

  while (input_size > 0) {
    size_t block_size =
        BROTLI_MIN(size_t, input_size, kCompressFragmentTwoPassBlockSize);
    uint32_t* commands = command_buf;
    uint8_t* literals = literal_buf;
    size_t num_literals;
    CreateCommands(input, block_size, input_size, base_ip, table,
                   table_bits, min_match, &literals, &commands);
    num_literals = (size_t)(literals - literal_buf);
    if (ShouldCompress(s, input, block_size, num_literals)) {
      const size_t num_commands = (size_t)(commands - command_buf);
      BrotliStoreMetaBlockHeader(block_size, 0, storage_ix, storage);
      /* No block splits, no contexts. */
      BrotliWriteBits(13, 0, storage_ix, storage);
      StoreCommands(s, literal_buf, num_literals, command_buf, num_commands,
                    storage_ix, storage);
    } else {
      /* Since we did not find many backward references and the entropy of
         the data is close to 8 bits, we can simply emit an uncompressed block.
         This makes compression speed of uncompressible data about 3x faster. */
      EmitUncompressedMetaBlock(input, block_size, storage_ix, storage);
    }
    input += block_size;
    input_size -= block_size;
  }
}

#define FOR_TABLE_BITS_(X) \
  X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17)

#define BAKE_METHOD_PARAM_(B)                                                  \
static BROTLI_NOINLINE void BrotliCompressFragmentTwoPassImpl ## B(            \
    BrotliTwoPassArena* s, const uint8_t* input, size_t input_size,            \
    uint32_t* command_buf, uint8_t* literal_buf,                                \
    int* table, size_t* storage_ix, uint8_t* storage) {                        \
  size_t min_match = (B <= 15) ? 4 : 6;                                        \
  BrotliCompressFragmentTwoPassImpl(s, input, input_size, command_buf,         \
      literal_buf, table, B, min_match, storage_ix, storage);                  \
}
FOR_TABLE_BITS_(BAKE_METHOD_PARAM_)
#undef BAKE_METHOD_PARAM_

void BrotliCompressFragmentTwoPass(
    BrotliTwoPassArena* s, const uint8_t* input, size_t input_size,
    BROTLI_BOOL is_last, uint32_t* command_buf, uint8_t* literal_buf,
    int* table, size_t table_size, size_t* storage_ix, uint8_t* storage) {
  const size_t initial_storage_ix = *storage_ix;
  const size_t table_bits = Log2FloorNonZero(table_size);
  switch (table_bits) {
#define CASE_(B)                                      \
    case B:                                           \
      BrotliCompressFragmentTwoPassImpl ## B(         \
          s, input, input_size, command_buf,          \
          literal_buf, table, storage_ix, storage);   \
      break;
    FOR_TABLE_BITS_(CASE_)
#undef CASE_
    default: BROTLI_DCHECK(0); break;
  }

  /* If output is larger than single uncompressed block, rewrite it. */
  if (*storage_ix - initial_storage_ix > 31 + (input_size << 3)) {
    RewindBitPosition(initial_storage_ix, storage_ix, storage);
    EmitUncompressedMetaBlock(input, input_size, storage_ix, storage);
  }

  if (is_last) {
    BrotliWriteBits(1, 1, storage_ix, storage);  /* islast */
    BrotliWriteBits(1, 1, storage_ix, storage);  /* isempty */
    *storage_ix = (*storage_ix + 7u) & ~7u;
  }
}

#undef FOR_TABLE_BITS_

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
