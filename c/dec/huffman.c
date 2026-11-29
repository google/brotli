/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Utilities for building Huffman decoding tables. */

#include "huffman.h"

#include "common/constants.h"
#include "common/platform.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

#define BROTLI_REVERSE_BITS_MAX 8

#if defined(BROTLI_RBIT)
#define BROTLI_REVERSE_BITS_BASE \
  ((sizeof(brotli_reg_t) << 3) - BROTLI_REVERSE_BITS_MAX)
#elif (BROTLI_64_BITS)
#define BROTLI_REVERSE_BITS_BASE 0
#else
#define BROTLI_REVERSE_BITS_BASE 0
static BROTLI_MODEL("small")
uint8_t kReverseBits[1 << BROTLI_REVERSE_BITS_MAX] = {
  0x00, 0x80, 0x40, 0xC0, 0x20, 0xA0, 0x60, 0xE0,
  0x10, 0x90, 0x50, 0xD0, 0x30, 0xB0, 0x70, 0xF0,
  0x08, 0x88, 0x48, 0xC8, 0x28, 0xA8, 0x68, 0xE8,
  0x18, 0x98, 0x58, 0xD8, 0x38, 0xB8, 0x78, 0xF8,
  0x04, 0x84, 0x44, 0xC4, 0x24, 0xA4, 0x64, 0xE4,
  0x14, 0x94, 0x54, 0xD4, 0x34, 0xB4, 0x74, 0xF4,
  0x0C, 0x8C, 0x4C, 0xCC, 0x2C, 0xAC, 0x6C, 0xEC,
  0x1C, 0x9C, 0x5C, 0xDC, 0x3C, 0xBC, 0x7C, 0xFC,
  0x02, 0x82, 0x42, 0xC2, 0x22, 0xA2, 0x62, 0xE2,
  0x12, 0x92, 0x52, 0xD2, 0x32, 0xB2, 0x72, 0xF2,
  0x0A, 0x8A, 0x4A, 0xCA, 0x2A, 0xAA, 0x6A, 0xEA,
  0x1A, 0x9A, 0x5A, 0xDA, 0x3A, 0xBA, 0x7A, 0xFA,
  0x06, 0x86, 0x46, 0xC6, 0x26, 0xA6, 0x66, 0xE6,
  0x16, 0x96, 0x56, 0xD6, 0x36, 0xB6, 0x76, 0xF6,
  0x0E, 0x8E, 0x4E, 0xCE, 0x2E, 0xAE, 0x6E, 0xEE,
  0x1E, 0x9E, 0x5E, 0xDE, 0x3E, 0xBE, 0x7E, 0xFE,
  0x01, 0x81, 0x41, 0xC1, 0x21, 0xA1, 0x61, 0xE1,
  0x11, 0x91, 0x51, 0xD1, 0x31, 0xB1, 0x71, 0xF1,
  0x09, 0x89, 0x49, 0xC9, 0x29, 0xA9, 0x69, 0xE9,
  0x19, 0x99, 0x59, 0xD9, 0x39, 0xB9, 0x79, 0xF9,
  0x05, 0x85, 0x45, 0xC5, 0x25, 0xA5, 0x65, 0xE5,
  0x15, 0x95, 0x55, 0xD5, 0x35, 0xB5, 0x75, 0xF5,
  0x0D, 0x8D, 0x4D, 0xCD, 0x2D, 0xAD, 0x6D, 0xED,
  0x1D, 0x9D, 0x5D, 0xDD, 0x3D, 0xBD, 0x7D, 0xFD,
  0x03, 0x83, 0x43, 0xC3, 0x23, 0xA3, 0x63, 0xE3,
  0x13, 0x93, 0x53, 0xD3, 0x33, 0xB3, 0x73, 0xF3,
  0x0B, 0x8B, 0x4B, 0xCB, 0x2B, 0xAB, 0x6B, 0xEB,
  0x1B, 0x9B, 0x5B, 0xDB, 0x3B, 0xBB, 0x7B, 0xFB,
  0x07, 0x87, 0x47, 0xC7, 0x27, 0xA7, 0x67, 0xE7,
  0x17, 0x97, 0x57, 0xD7, 0x37, 0xB7, 0x77, 0xF7,
  0x0F, 0x8F, 0x4F, 0xCF, 0x2F, 0xAF, 0x6F, 0xEF,
  0x1F, 0x9F, 0x5F, 0xDF, 0x3F, 0xBF, 0x7F, 0xFF
};
#endif  /* BROTLI_RBIT */

#define BROTLI_REVERSE_BITS_LOWEST \
  ((brotli_reg_t)1 << (BROTLI_REVERSE_BITS_MAX - 1 + BROTLI_REVERSE_BITS_BASE))

/* Returns reverse(num >> BROTLI_REVERSE_BITS_BASE, BROTLI_REVERSE_BITS_MAX),
   where reverse(value, len) is the bit-wise reversal of the len least
   significant bits of value. */
static BROTLI_INLINE brotli_reg_t BrotliReverseBits(brotli_reg_t num) {
#if defined(BROTLI_RBIT)
  return BROTLI_RBIT(num);
#elif (BROTLI_64_BITS)
  uint64_t x = (uint64_t)(num & 0xFFu);
  const uint64_t m1 = 0x80200802u;
  const uint64_t m2 = ((uint64_t)0x00000008u << 32) | 0x84422110u;
  const uint64_t m3 = ((uint64_t)0x00000001u << 32) | 0x01010101u;
  return (brotli_reg_t)(((((x * m1) & m2) * m3) >> 32) & 0xFFu);
#else
  return kReverseBits[num & 0xFFu];
#endif
}

/* Zero-initializes all 4 bytes of HuffmanCode (including struct padding byte 1
   under !BROTLI_HUFFMAN_CODE_FAST_LOAD) so Clang emits single 32-bit dword
   stores and MSan sees 100% initialized shadow across 64-bit/vector copies. */
static BROTLI_INLINE HuffmanCode MakeCleanHuffmanCode(
    uint8_t bits, uint16_t value) {
#if !defined(BROTLI_HUFFMAN_CODE_FAST_LOAD) && (BROTLI_LITTLE_ENDIAN)
  if (sizeof(HuffmanCode) == 4 && offsetof(HuffmanCode, bits) == 0 &&
      offsetof(HuffmanCode, value) == 2) {
    uint32_t raw = (uint32_t)bits | ((uint32_t)value << 16);
    HuffmanCode res;
    memcpy(&res, &raw, 4);
    return res;
  }
#endif
  return ConstructHuffmanCode(bits, value);
}

/* 2x replicate helper for BrotliBuildCodeLengthsHuffmanTable (holds callee-saved
   register pressure at 16 B frame size under Crosstool Clang -c opt). */
static BROTLI_INLINE void ReplicateValue2(HuffmanCode* BROTLI_RESTRICT table,
                                          int step, int end,
                                          HuffmanCode code) {
  size_t s = (size_t)step;
  size_t e = (size_t)end;
  if (e == s) {
    table[0] = code;
    return;
  }
  {
    HuffmanCode* p = table;
    HuffmanCode* const limit = table + e;
    size_t s2 = s << 1;
    do {
      p[0] = code;
      p[s] = code;
      p += s2;
    } while (p < limit);
  }
}

/* Stores code in table[0], table[step], table[2*step], ..., table[end - step].
   Assumes that step and end are powers of two with step <= end. */
static BROTLI_INLINE void ReplicateValue(HuffmanCode* BROTLI_RESTRICT table,
                                         int step, int end,
                                         HuffmanCode code) {
  size_t s = (size_t)step;
  size_t e = (size_t)end;
  size_t s2;
  if (e == s) {
    table[0] = code;
    return;
  }
  s2 = s << 1;
  if (e == s2) {
    table[0] = code;
    table[s] = code;
    return;
  }
  {
    HuffmanCode* p = table;
    HuffmanCode* const limit = table + e;
    do {
      p[0] = code;
      p[s] = code;
      p += s2;
      p[0] = code;
      p[s] = code;
      p += s2;
    } while (p < limit);
  }
}

/* Returns the table width of the next 2nd level table. |count| is the histogram
   of bit lengths for the remaining symbols, |len| is the code length of the
   next processed symbol, and |first_count| is the remaining count at |len|. */
static BROTLI_INLINE int NextTableBitSize(const uint16_t* const count,
                                          int len, int root_bits,
                                          int first_count) {
  int left = 1 << (len - root_bits);
  if (len < BROTLI_HUFFMAN_MAX_CODE_LENGTH) {
    left -= first_count;
    if (left > 0) {
      ++len;
      left <<= 1;
      while (len < BROTLI_HUFFMAN_MAX_CODE_LENGTH) {
        left -= count[len];
        if (left <= 0) break;
        ++len;
        left <<= 1;
      }
    }
  }
  return len - root_bits;
}

void BrotliBuildCodeLengthsHuffmanTable(HuffmanCode* table,
                                        const uint8_t* const code_lengths,
                                        uint16_t* count) {
  HuffmanCode* BROTLI_RESTRICT rtable = table;
  const uint8_t* BROTLI_RESTRICT cl = code_lengths;
  const uint16_t* BROTLI_RESTRICT cnt = count;
  HuffmanCode code;       /* current table entry */
  int symbol;             /* symbol index in original or sorted table */
  brotli_reg_t key;       /* prefix code */
  brotli_reg_t key_step;  /* prefix code addend */
  int step;               /* step size to replicate values in current table */
  int table_size;         /* size of current table */
  uint8_t sorted[32];     /* symbols sorted by code length (power-of-2 pad) */
  uint8_t offset[8];      /* offsets in sorted table for each length */
  uint8_t sum;
  int bits;
  int bits_count;
  BROTLI_DCHECK(BROTLI_HUFFMAN_MAX_CODE_LENGTH_CODE_LENGTH <=
                BROTLI_REVERSE_BITS_MAX);
  BROTLI_DCHECK(BROTLI_HUFFMAN_MAX_CODE_LENGTH_CODE_LENGTH == 5);

  /* Generate 0-based ascending offsets into sorted symbol table by length. */
  sum = 0;
  offset[1] = 0;
  sum = (uint8_t)(sum + cnt[1]);
  offset[2] = sum;
  sum = (uint8_t)(sum + cnt[2]);
  offset[3] = sum;
  sum = (uint8_t)(sum + cnt[3]);
  offset[4] = sum;
  sum = (uint8_t)(sum + cnt[4]);
  offset[5] = sum;
  sum = (uint8_t)(sum + cnt[5]);
  /* Symbols with code length 0 are placed after all non-zero symbols. */
  offset[0] = sum;
  offset[6] = sum;
  offset[7] = sum;

  /* Sort symbols by length, preserving ascending symbol order per length. */
  for (symbol = 0; symbol < BROTLI_CODE_LENGTH_CODES; ++symbol) {
    uint8_t len = cl[symbol] & 7u;
    sorted[offset[len]++ & 31u] = (uint8_t)symbol;
  }

  table_size = 1 << BROTLI_HUFFMAN_MAX_CODE_LENGTH_CODE_LENGTH;

  /* Special case: all symbols but one have 0 code length. */
  if (sum == 1) {
    code = ConstructHuffmanCode(0, (uint16_t)sorted[0]);
    for (key = 0; key < (brotli_reg_t)table_size; ++key) {
      rtable[key] = code;
    }
    return;
  }

  /* Fill in table. */
  key = 0;
  key_step = BROTLI_REVERSE_BITS_LOWEST;
  symbol = 0;
  bits = 1;
  step = 2;
  do {
    for (bits_count = cnt[bits]; bits_count != 0; --bits_count) {
      code = ConstructHuffmanCode(
          (uint8_t)bits, (uint16_t)sorted[symbol++ & 31]);
      ReplicateValue2(&rtable[BrotliReverseBits(key)], step, table_size, code);
      key += key_step;
    }
    step <<= 1;
    key_step >>= 1;
  } while (++bits <= BROTLI_HUFFMAN_MAX_CODE_LENGTH_CODE_LENGTH);
}

uint32_t BrotliBuildHuffmanTable(HuffmanCode* root_table,
                                 int root_bits,
                                 const uint16_t* const symbol_lists,
                                 uint16_t* count) {
  HuffmanCode* BROTLI_RESTRICT rtable = root_table;
  const uint16_t* BROTLI_RESTRICT syms = symbol_lists;
  const uint16_t* BROTLI_RESTRICT cnt = count;
  HuffmanCode code;       /* current table entry */
  HuffmanCode* BROTLI_RESTRICT table;  /* next available space in table */
  int len;                /* current code length */
  int symbol;             /* symbol index in original or sorted table */
  brotli_reg_t key;       /* prefix code */
  brotli_reg_t key_step;  /* prefix code addend */
  brotli_reg_t sub_key;   /* 2nd level table prefix code */
  brotli_reg_t sub_key_step;  /* 2nd level table prefix code addend */
  int step;               /* step size to replicate values in current table */
  int table_bits;         /* key length of current table */
  int table_size;         /* size of current table */
  int total_size;         /* sum of root table size and 2nd level table sizes */
  int max_length = -1;
  int bits;
  int bits_count;

  BROTLI_DCHECK(root_bits <= BROTLI_REVERSE_BITS_MAX);
  BROTLI_DCHECK(BROTLI_HUFFMAN_MAX_CODE_LENGTH - root_bits <=
                BROTLI_REVERSE_BITS_MAX);

  while (syms[max_length] == 0xFFFF) max_length--;
  max_length += BROTLI_HUFFMAN_MAX_CODE_LENGTH + 1;

  table = rtable;
  table_bits = root_bits;
  table_size = 1 << table_bits;
  total_size = table_size;

  /* Fill in the root table. Reduce the table size if possible,
     and replicate the filled prefix to cover the remaining slots. */
  if (table_bits > max_length) {
    table_bits = max_length;
    table_size = 1 << table_bits;
  }
  key = 0;
  key_step = BROTLI_REVERSE_BITS_LOWEST;
  bits = 1;
  step = 2;
  do {
    symbol = bits - (BROTLI_HUFFMAN_MAX_CODE_LENGTH + 1);
    for (bits_count = cnt[bits]; bits_count != 0; --bits_count) {
      symbol = syms[symbol];
      code = MakeCleanHuffmanCode((uint8_t)bits, (uint16_t)symbol);
      ReplicateValue(&table[BrotliReverseBits(key)], step, table_size, code);
      key += key_step;
    }
    step <<= 1;
    key_step >>= 1;
  } while (++bits <= table_bits);

  /* If root_bits != table_bits then replicate to fill the remaining slots. */
  while (total_size != table_size) {
    HuffmanCode* src = table;
    HuffmanCode* dst = table + table_size;
    HuffmanCode* const end = dst;
    while (end - src >= 4) {
      dst[0] = src[0];
      dst[1] = src[1];
      dst[2] = src[2];
      dst[3] = src[3];
      src += 4;
      dst += 4;
    }
    while (src < end) {
      *dst++ = *src++;
    }
    table_size <<= 1;
  }

  /* Fill in 2nd level tables and add pointers to root table. */
  key_step = BROTLI_REVERSE_BITS_LOWEST >> (root_bits - 1);
  sub_key = (BROTLI_REVERSE_BITS_LOWEST << 1);
  sub_key_step = BROTLI_REVERSE_BITS_LOWEST;
  for (len = root_bits + 1, step = 2; len <= max_length; ++len) {
    symbol = len - (BROTLI_HUFFMAN_MAX_CODE_LENGTH + 1);
    for (bits_count = cnt[len]; bits_count != 0; --bits_count) {
      if (sub_key == (BROTLI_REVERSE_BITS_LOWEST << 1U)) {
        table += table_size;
        table_bits = NextTableBitSize(cnt, len, root_bits, bits_count);
        table_size = 1 << table_bits;
        total_size += table_size;
        sub_key = BrotliReverseBits(key);
        key += key_step;
        rtable[sub_key] = MakeCleanHuffmanCode(
            (uint8_t)(table_bits + root_bits),
            (uint16_t)(((size_t)(table - rtable)) - sub_key));
        sub_key = 0;
      }
      symbol = syms[symbol];
      code = MakeCleanHuffmanCode((uint8_t)(len - root_bits), (uint16_t)symbol);
      ReplicateValue(
          &table[BrotliReverseBits(sub_key)], step, table_size, code);
      sub_key += sub_key_step;
    }
    step <<= 1;
    sub_key_step >>= 1;
  }
  return (uint32_t)total_size;
}

uint32_t BrotliBuildSimpleHuffmanTable(HuffmanCode* table,
                                       int root_bits,
                                       uint16_t* val,
                                       uint32_t num_symbols) {
  HuffmanCode* BROTLI_RESTRICT rtable = table;
  uint32_t table_size = 1;
  const uint32_t goal_size = 1U << root_bits;
  switch (num_symbols) {
    case 0:
      rtable[0] = MakeCleanHuffmanCode(0, val[0]);
      break;
    case 1: {
      uint16_t v0 = val[0];
      uint16_t v1 = val[1];
      if (v1 > v0) {
        rtable[0] = MakeCleanHuffmanCode(1, v0);
        rtable[1] = MakeCleanHuffmanCode(1, v1);
      } else {
        rtable[0] = MakeCleanHuffmanCode(1, v1);
        rtable[1] = MakeCleanHuffmanCode(1, v0);
      }
      table_size = 2;
      break;
    }
    case 2: {
      uint16_t v0 = val[0];
      uint16_t v1 = val[1];
      uint16_t v2 = val[2];
      HuffmanCode c0 = MakeCleanHuffmanCode(1, v0);
      rtable[0] = c0;
      rtable[2] = c0;
      if (v2 > v1) {
        rtable[1] = MakeCleanHuffmanCode(2, v1);
        rtable[3] = MakeCleanHuffmanCode(2, v2);
      } else {
        rtable[1] = MakeCleanHuffmanCode(2, v2);
        rtable[3] = MakeCleanHuffmanCode(2, v1);
      }
      table_size = 4;
      break;
    }
    case 3: {
      uint16_t v0 = val[0];
      uint16_t v1 = val[1];
      uint16_t v2 = val[2];
      uint16_t v3 = val[3];
      uint16_t t;
      if (v1 < v0) { t = v0; v0 = v1; v1 = t; }
      if (v3 < v2) { t = v2; v2 = v3; v3 = t; }
      if (v2 < v0) { t = v0; v0 = v2; v2 = t; }
      if (v3 < v1) { t = v1; v1 = v3; v3 = t; }
      if (v2 < v1) { t = v1; v1 = v2; v2 = t; }
      val[0] = v0;
      val[1] = v1;
      val[2] = v2;
      val[3] = v3;
      rtable[0] = MakeCleanHuffmanCode(2, v0);
      rtable[2] = MakeCleanHuffmanCode(2, v1);
      rtable[1] = MakeCleanHuffmanCode(2, v2);
      rtable[3] = MakeCleanHuffmanCode(2, v3);
      table_size = 4;
      break;
    }
    case 4: {
      uint16_t v0 = val[0];
      uint16_t v1 = val[1];
      uint16_t v2 = val[2];
      uint16_t v3 = val[3];
      HuffmanCode c0;
      HuffmanCode c1;
      if (v3 < v2) {
        uint16_t t = v3;
        v3 = v2;
        v2 = t;
        val[2] = v2;
        val[3] = v3;
      }
      c0 = MakeCleanHuffmanCode(1, v0);
      c1 = MakeCleanHuffmanCode(2, v1);
      rtable[0] = c0;
      rtable[1] = c1;
      rtable[2] = c0;
      rtable[3] = MakeCleanHuffmanCode(3, v2);
      rtable[4] = c0;
      rtable[5] = c1;
      rtable[6] = c0;
      rtable[7] = MakeCleanHuffmanCode(3, v3);
      table_size = 8;
      break;
    }
  }
  while (table_size != goal_size) {
    uint32_t j;
    for (j = 0; j < table_size; ++j) {
      rtable[table_size + j] = rtable[j];
    }
    table_size <<= 1;
  }
  return goal_size;
}

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
