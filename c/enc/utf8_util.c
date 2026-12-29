/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Heuristics for deciding about the UTF8-ness of strings. */

#include "utf8_util.h"

#include "common/platform.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

static size_t BrotliParseAsUTF8(
    int* symbol, const uint8_t* input, size_t size) {
  /* ASCII */
  if ((input[0] & 0x80) == 0) {
    *symbol = input[0];
    if (*symbol > 0) {
      return 1;
    }
  }
  /* 2-byte UTF8 */
  if (size > 1u &&
      (input[0] & 0xE0) == 0xC0 &&
      (input[1] & 0xC0) == 0x80) {
    *symbol = (((input[0] & 0x1F) << 6) |
               (input[1] & 0x3F));
    if (*symbol > 0x7F) {
      return 2;
    }
  }
  /* 3-byte UFT8 */
  if (size > 2u &&
      (input[0] & 0xF0) == 0xE0 &&
      (input[1] & 0xC0) == 0x80 &&
      (input[2] & 0xC0) == 0x80) {
    *symbol = (((input[0] & 0x0F) << 12) |
               ((input[1] & 0x3F) << 6) |
               (input[2] & 0x3F));
    if (*symbol > 0x7FF) {
      return 3;
    }
  }
  /* 4-byte UFT8 */
  if (size > 3u &&
      (input[0] & 0xF8) == 0xF0 &&
      (input[1] & 0xC0) == 0x80 &&
      (input[2] & 0xC0) == 0x80 &&
      (input[3] & 0xC0) == 0x80) {
    *symbol = (((input[0] & 0x07) << 18) |
               ((input[1] & 0x3F) << 12) |
               ((input[2] & 0x3F) << 6) |
               (input[3] & 0x3F));
    if (*symbol > 0xFFFF && *symbol <= 0x10FFFF) {
      return 4;
    }
  }
  /* Not UTF8, emit a special symbol above the UTF8-code space */
  *symbol = 0x110000 | input[0];
  return 1;
}

/* Returns 1 if at least min_fraction of the data is UTF8-encoded.*/
BROTLI_BOOL BrotliIsMostlyUTF8(
    const uint8_t* data, const size_t pos, const size_t mask,
    const size_t length, const double min_fraction) {
  const double threshold = min_fraction * (double)length;
  size_t size_utf8 = 0;
  size_t i = 0;
  while (i < length) {
    /* Stop when the rest of data does not matter. */
    const size_t chunk_end = BROTLI_MIN(size_t, length, i + 4096);
    if ((double)size_utf8 > threshold) return BROTLI_TRUE;
    if ((double)(size_utf8 + (length - i)) <= threshold) return BROTLI_FALSE;
    while (i < chunk_end) {
      const uint8_t* next = &data[(pos + i) & mask];
      int symbol;
      size_t bytes_read;
#if defined(BROTLI_TZCNT64)
      if (length - i >= 8) {
        /* Count valid characters, i.e. all but zeros, up to the first byte that
           is not ASCII. */
        const uint64_t ones = BROTLI_MAKE_UINT64_T(0x01010101, 0x01010101);
        const uint64_t bytes = BROTLI_UNALIGNED_LOAD64LE(next);
        const uint64_t not_ascii = bytes & (ones << 7);
        uint64_t valid = ((bytes + ones * 0x7F) >> 7) & ones;
        if (not_ascii == 0) {
          size_utf8 += (size_t)((valid * ones) >> 56);
          i += 8;
          continue;
        }
        /* Bits below the first one that is set in |not_ascii|. */
        valid &= not_ascii ^ (not_ascii - 1);
        valid &= ~(not_ascii >> 7);
        size_utf8 += (size_t)((valid * ones) >> 56);
        bytes_read = (size_t)BROTLI_TZCNT64(not_ascii) >> 3;
        i += bytes_read;
        next += bytes_read;
      }
#endif
      bytes_read = BrotliParseAsUTF8(&symbol, next, length - i);
      i += bytes_read;
      if (symbol < 0x110000) size_utf8 += bytes_read;
    }
  }
  return TO_BROTLI_BOOL((double)size_utf8 > threshold);
}

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
