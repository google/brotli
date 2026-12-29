/* NOLINT(build/header_guard) */
/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Fast command loop; included by decode.c for 64-bit little-endian targets.

   It decodes only complete, "boring" commands, with the whole decoder state
   held in registers. Anything rare (block switch, end of ring-buffer, end of
   metablock, end of input) is handed over to the generic state machine in
   ProcessCommandsInternal, which remains the reference implementation. */

/* Tells where ProcessCommandsInternal has to resume. */
typedef enum {
  FAST_LOOP_COMMAND_BEGIN,          /* nothing is consumed */
  FAST_LOOP_COMMAND_INNER,          /* |*insert_length| literals to go */
  FAST_LOOP_POST_DECODE_LITERALS,   /* distance is not decoded yet */
  FAST_LOOP_POST_DECODE_DISTANCE    /* distance is decoded, nothing copied */
} FastLoopExit;

/* Branchless refill: 56..63 bits are available afterwards. Reads 8 bytes, and
   advances by at most 7. Only the lowest byte of |bit_pos| is meaningful; this
   way HuffmanCode could be subtracted as a whole. */
#define FAST_REFILL() {                                          \
  val |= BROTLI_UNALIGNED_LOAD64LE(next_in) << (bit_pos & 63u);  \
  next_in += 7;                                                  \
  next_in -= (bit_pos >> 3) & 7u;                                \
  bit_pos |= 56;                                                 \
}

/* Makes |N| bits available, or 56 if |N| is greater. The refill has almost no
   latency, so a test costs more than it saves, unless the load is slow.
   FAST_REFILL_REST is for rare cases that need more than was asked for. */
#if BROTLI_UNALIGNED_SLOW
#define FAST_REFILL_FOR(N) { if ((bit_pos & 0xFF) < (N)) FAST_REFILL(); }
#define FAST_REFILL_REST() FAST_REFILL()
#else
#define FAST_REFILL_FOR(N) FAST_REFILL()
#define FAST_REFILL_REST()
#endif
/* The longest code and the index that is looked up next. */
#define FAST_LITERAL_BITS_AND_INDEX (15 + 11)

/* Unlike BitMask, supports up to 63 bits. Without BMI2 a load is faster than a
   variable shift. */
#if defined(BROTLI_TARGET_X64) && !defined(__BMI2__)
#define FAST_MASK_4(N) \
  (((uint64_t)1 << (N)) - 1), (((uint64_t)2 << (N)) - 1), \
  (((uint64_t)4 << (N)) - 1), (((uint64_t)8 << (N)) - 1)
#define FAST_MASK_16(N) \
  FAST_MASK_4(N), FAST_MASK_4(N + 4), FAST_MASK_4(N + 8), FAST_MASK_4(N + 12)
static const uint64_t kFastMask[64] = {
  FAST_MASK_16(0), FAST_MASK_16(16), FAST_MASK_16(32), FAST_MASK_16(48)
};
#undef FAST_MASK_16
#undef FAST_MASK_4
#define FAST_LOW_BITS(N) (val & \
    (bmi2 ? (((uint64_t)1 << ((N) & 63)) - 1) : kFastMask[(N) & 63]))
#else
#define FAST_LOW_BITS(N) (val & (((uint64_t)1 << ((N) & 63)) - 1))
#endif

#define FAST_DROP(N) { val >>= ((N) & 63u); bit_pos -= (N); }

/* Decodes symbol with the original tables. |E| gets a table entry: length in
   bits 0..7, value in bits 16..31. Consumes up to 15 bits. */
#if BROTLI_UNALIGNED_SLOW
#define FAST_LOAD_CODE(P) ((P)->bits | ((uint32_t)(P)->value << 16))
#else
#define FAST_LOAD_CODE(P) BrotliUnalignedRead32(P)
#endif
#define FAST_READ_SYMBOL(E, TABLE) \
  FAST_READ_SYMBOL_AT(E, (TABLE) + (val & HUFFMAN_TABLE_MASK))
#define FAST_READ_SYMBOL_AT(E, ENTRY) {                                 \
  const HuffmanCode* table_ = (ENTRY);                                  \
  E = FAST_LOAD_CODE(table_);                                           \
  if (BROTLI_PREDICT_FALSE((E & 0xFF) > HUFFMAN_TABLE_BITS)) {          \
    const brotli_reg_t nbits_ = (E & 0xFF) - HUFFMAN_TABLE_BITS;        \
    FAST_DROP(HUFFMAN_TABLE_BITS);                                      \
    table_ += (E >> 16) + (val & BitMask(nbits_));                      \
    E = FAST_LOAD_CODE(table_);                                         \
  }                                                                     \
  FAST_DROP((brotli_reg_t)E);                                           \
}

/* Derived tables. The chain "bits -> symbol -> number of extra bits -> next
   symbol" limits the speed, so the tables of the fast loop tell the total
   number of bits to consume with a single load. Their index is wider, too,
   where that pays off: the second level of the original tables costs a branch,
   that is hard to predict.

   Command, 64 bits:
      0..7   number of bits to consume, including extra bits
      8..15  length of the code
     16..23  length of the code and the extra bits of insert length
     24..31  distance context, or FAST_IMPLICIT_DISTANCE, or FAST_RARE
     32..47  base of insert length
     48..63  base of copy length
   Distance, 64 bits:
      0..7   number of bits to consume, including extra bits
      8..15  length of the code
     16..23  0 for regular codes, FAST_RARE, or FAST_SHORT_CODE + code
     32..63  base of distance
   Literal: same as HuffmanCode; if length is greater than the number of index
   bits, then the original table has to be used. */
#define FAST_IMPLICIT_DISTANCE 4
#define FAST_RARE 0x80
#define FAST_SHORT_CODE 0x40
/* Regular commands leave at least 11 of 56 bits. */
#define FAST_MAX_COMMAND_BITS 45

static uint64_t FastCommandEntry(uint32_t code_bits, uint32_t symbol) {
  const CmdLutElement cmd = kCmdLut[symbol];
  const uint32_t insert_end = code_bits + cmd.insert_len_extra_bits;
  const uint32_t total = insert_end + cmd.copy_len_extra_bits;
  const uint32_t kind =
      cmd.distance_code >= 0 ? FAST_IMPLICIT_DISTANCE : cmd.context;
  if (total > FAST_MAX_COMMAND_BITS) return (uint64_t)FAST_RARE << 24;
  return total | (code_bits << 8) | (insert_end << 16) | (kind << 24) |
      ((uint64_t)cmd.insert_len_offset << 32) |
      ((uint64_t)cmd.copy_len_offset << 48);
}

/* Looks up code of up to |index_bits| bits; fails if code is longer. */
static BROTLI_INLINE BROTLI_BOOL FastResolve(const HuffmanCode* tree,
    uint32_t index, uint32_t index_bits, uint32_t* code_bits,
    uint32_t* symbol) {
  HuffmanCode e = tree[index & HUFFMAN_TABLE_MASK];
  uint32_t length = e.bits;
  if (length > HUFFMAN_TABLE_BITS) {
    const uint32_t rest = index >> HUFFMAN_TABLE_BITS;
    e = tree[(index & HUFFMAN_TABLE_MASK) + e.value +
        (rest & (uint32_t)BitMask(length - HUFFMAN_TABLE_BITS))];
    length = HUFFMAN_TABLE_BITS + e.bits;
    if (length > index_bits) return BROTLI_FALSE;
  }
  *code_bits = length;
  *symbol = e.value;
  return BROTLI_TRUE;
}

/* Table repeats itself after that many entries. In canonical code the longest
   codes are the last ones, i.e. they start with ones only. */
static BROTLI_INLINE uint32_t FastTablePeriod(const HuffmanCode* tree) {
  return 1u << BROTLI_MIN(
      uint32_t, tree[HUFFMAN_TABLE_MASK].bits, HUFFMAN_TABLE_BITS);
}

static BROTLI_INLINE void FastTableReplicate(
    uint64_t* table, uint32_t period, uint32_t size) {
  for (; period < size; period *= 2) {
    memcpy(table + period, table, period * sizeof(uint64_t));
  }
}

static void BuildFastCommandTable(
    uint64_t* table, const HuffmanCode* tree, uint32_t index_bits) {
  const uint32_t size = 1u << index_bits;
  const uint32_t period = FastTablePeriod(tree);
  uint32_t i;
  for (i = 0; i < period; ++i) {
    if (tree[i].bits <= HUFFMAN_TABLE_BITS) {
      table[i] = FastCommandEntry(tree[i].bits, tree[i].value);
    }
  }
  FastTableReplicate(table, period, size);
  if (tree[HUFFMAN_TABLE_MASK].bits <= HUFFMAN_TABLE_BITS) return;
  for (i = 0; i <= HUFFMAN_TABLE_MASK; ++i) {
    uint32_t j;
    if (tree[i].bits <= HUFFMAN_TABLE_BITS) continue;
    for (j = i; j < size; j += HUFFMAN_TABLE_MASK + 1) {
      uint32_t code_bits;
      uint32_t symbol;
      table[j] = FastResolve(tree, j, index_bits, &code_bits, &symbol) ?
          FastCommandEntry(code_bits, symbol) : (uint64_t)FAST_RARE << 24;
    }
  }
}

static void BuildFastDistanceTable(uint64_t* table, const HuffmanCode* tree,
    const BrotliMetablockBodyArena* body) {
  const uint32_t period = FastTablePeriod(tree);
  uint32_t i;
  for (i = 0; i < period; ++i) {
    const uint32_t code_bits = tree[i].bits;
    const uint32_t code = tree[i].value;
    if (code_bits > HUFFMAN_TABLE_BITS) {
      table[i] = (uint64_t)FAST_RARE << 16;
    } else if (code < BROTLI_NUM_DISTANCE_SHORT_CODES) {
      table[i] = code_bits | (code_bits << 8) |
          ((FAST_SHORT_CODE + code) << 16);
    } else {
      table[i] = (code_bits + body->dist_extra_bits[code]) |
          (code_bits << 8) |
          ((uint64_t)(uint32_t)body->dist_offset[code] << 32);
    }
  }
  FastTableReplicate(table, period, HUFFMAN_TABLE_MASK + 1);
}

static void BuildFastLiteralTable(
    HuffmanCode* table, const HuffmanCode* tree, uint32_t index_bits) {
  const uint32_t size = 1u << index_bits;
  uint32_t i;
  for (i = 0; i < size; i += HUFFMAN_TABLE_MASK + 1) {
    memcpy(table + i, tree, (HUFFMAN_TABLE_MASK + 1) * sizeof(HuffmanCode));
  }
  for (i = 0; i <= HUFFMAN_TABLE_MASK; ++i) {
    uint32_t j;
    if (tree[i].bits <= HUFFMAN_TABLE_BITS) continue;
    for (j = i; j < size; j += HUFFMAN_TABLE_MASK + 1) {
      uint32_t code_bits;
      uint32_t symbol;
      if (FastResolve(tree, j, index_bits, &code_bits, &symbol)) {
        table[j] = ConstructHuffmanCode((uint8_t)code_bits, (uint16_t)symbol);
      } else {
        table[j].bits = BROTLI_HUFFMAN_MAX_CODE_LENGTH;
      }
    }
  }
}

#define FAST_MIN_LENGTH_PER_TREE 256

/* Builds tables for the current metablock. Leaves |fast_tables| empty if the
   fast loop should not be used. */
static BROTLI_BOOL PrepareFastCommandLoop(BrotliDecoderState* s) {
  const size_t num_literal = s->literal_hgroup.num_htrees;
  const size_t num_command = s->insert_copy_hgroup.num_htrees;
  const size_t num_distance = s->distance_hgroup.num_htrees;
  const size_t length = (size_t)s->meta_block_remaining_len;
  size_t size;
  size_t i;
  uint64_t* p;
  BROTLI_BOOL trivial = BROTLI_FALSE;
  BROTLI_DECODER_FREE(s, s->fast_tables);
  /* In short metablocks tables cost more than they save. */
  if (length < FAST_MIN_LENGTH_PER_TREE * (num_command + num_distance)) {
    return BROTLI_TRUE;
  }
  for (i = 0; i < 8; ++i) {
    if (s->trivial_literal_contexts[i]) trivial = BROTLI_TRUE;
  }
  /* Wide tables have to pay off, and to fit L1 cache. */
  s->fast_command_bits = (length >> 13) >= num_command ? 9 : 8;
  s->fast_literal_bits = 8;
  if (trivial && (length >> 13) >= num_literal) {
    s->fast_literal_bits = num_literal <= 2 ? 11 : 10;
  }
  size = (num_command << s->fast_command_bits) + (num_distance << 8);
  if (s->fast_literal_bits > 8) {
    size += num_literal << (s->fast_literal_bits - 1);
  }
  p = (uint64_t*)BROTLI_DECODER_ALLOC(s, size * sizeof(uint64_t));
  if (!p) return BROTLI_FALSE;
  s->fast_tables = p;
  s->fast_commands = p;
  for (i = 0; i < num_command; ++i) {
    BuildFastCommandTable(
        p, s->insert_copy_hgroup.htrees[i], s->fast_command_bits);
    p += (size_t)1 << s->fast_command_bits;
  }
  s->fast_distances = p;
  for (i = 0; i < num_distance; ++i) {
    BuildFastDistanceTable(p, s->distance_hgroup.htrees[i], &s->arena.body);
    p += 256;
  }
  s->fast_literals = (HuffmanCode*)p;
  if (s->fast_literal_bits > 8) {
    for (i = 0; i < num_literal; ++i) {
      BuildFastLiteralTable((HuffmanCode*)p, s->literal_hgroup.htrees[i],
          s->fast_literal_bits);
      p += (size_t)1 << (s->fast_literal_bits - 1);
    }
  }
  return BROTLI_TRUE;
}

static BROTLI_INLINE void FastCopy16(uint8_t* dst, const uint8_t* src) {
#if defined(BROTLI_TARGET_NEON)
  vst1q_u8(dst, vld1q_u8(src));
#elif BROTLI_UNALIGNED_SLOW
  /* Byte by byte, without assembling words. Regions do not overlap. */
  memcpy(dst, src, 16);
#else
  uint64_t a = BrotliUnalignedRead64(src);
  uint64_t b = BrotliUnalignedRead64(src + 8);
  BrotliUnalignedWrite64(dst, a);
  BrotliUnalignedWrite64(dst + 8, b);
#endif
}

#if BROTLI_UNALIGNED_SLOW
/* See below. */
static BROTLI_INLINE void FastCopyMatch(
    uint8_t* dst, const uint8_t* src, size_t distance, size_t len) {
  uint8_t* const end = dst + len;
  if (distance >= 16) {
    do {
      FastCopy16(dst, src);
      dst += 16;
      src += 16;
    } while (dst < end);
  } else {
    do {
      *dst++ = *src++;
    } while (dst < end);
  }
}
#else
/* Copies |len| > 0 bytes from |dst - distance|, regions may overlap. Writes up
   to 15 bytes past the end: distance never exceeds window size - 16, so those
   bytes are never referenced. */
static BROTLI_INLINE void FastCopyMatch(
    uint8_t* dst, const uint8_t* src, size_t distance, size_t len) {
  uint8_t* const end = dst + len;
  if (BROTLI_PREDICT_TRUE(distance >= 16)) {
    /* Whether 16 bytes suffice is hard to predict. If so, then the second copy
       repeats the first one. */
    const size_t second = (len > 16) ? 16 : 0;
    FastCopy16(dst, src);
    FastCopy16(dst + second, src + second);
    if (BROTLI_PREDICT_FALSE(len > 32)) {
      dst += 16;
      src += 16;
      do {
        dst += 16;
        src += 16;
        FastCopy16(dst, src);
      } while (dst + 16 < end);
    }
    return;
  }
#if defined(BROTLI_TARGET_NEON) && defined(BROTLI_TARGET_ARMV8_64)
  {
    /* Replicate pattern to the whole vector; step is the largest multiple of
       distance, that does not exceed 16. */
    const uint8x16_t pattern =
        vqtbl1q_u8(vld1q_u8(src), vld1q_u8(kOverlapShuffle[distance]));
    const size_t step = kOverlapStep[distance];
    do {
      vst1q_u8(dst, pattern);
      dst += step;
    } while (dst < end);
  }
#else
  if (distance >= 8) {
    do {
      BrotliUnalignedWrite64(dst, BrotliUnalignedRead64(src));
      dst += 8;
      src += 8;
    } while (dst < end);
  } else {
    /* Replicate pattern to the whole word; the same as above. */
    const uint64_t pattern =
        (BROTLI_UNALIGNED_LOAD64LE(src) << (64 - 8 * distance) >>
        (64 - 8 * distance)) * kOverlapFactor[distance];
    const size_t step = kOverlapStep8[distance];
    do {
      BROTLI_UNALIGNED_STORE64LE(dst, pattern);
      dst += step;
    } while (dst < end);
  }
#endif
}
#endif  /* BROTLI_UNALIGNED_SLOW */

/* Only the plain RFC 7932 dictionary is served by the fast loop. */
static BROTLI_INLINE BROTLI_BOOL HasOnlyBuiltInDictionary(
    const BrotliDecoderState* s) {
  const BrotliSharedDictionary* d = s->dictionary;
  return TO_BROTLI_BOOL(!s->compound_dictionary && !d->context_based &&
      d->num_dictionaries == 1 && d->words[0] == BrotliGetDictionary() &&
      d->transforms[0] == BrotliGetTransforms() && d->words[0]->data);
}

/* Writes transformed built-in dictionary word. Returns its length, or 0 if
   request should be processed (or rejected) by the generic code. Writes at most
   15 bytes past the end of the result, see FastCopyMatch.
   |address| is zero-based, |len| is the length of the original word. */
static BROTLI_NOINLINE size_t FastDictionaryWord(
    const BrotliDecoderState* s, uint8_t* dst, size_t address, size_t len) {
  const BrotliDictionary* words = s->dictionary->words[0];
  const BrotliTransforms* transforms = s->dictionary->transforms[0];
  uint8_t* out = dst;
  const uint8_t* triplet;
  const uint8_t* prefix;
  const uint8_t* suffix;
  const uint8_t* word;
  size_t type;
  size_t shift;
  size_t transform_idx;
  size_t offset;
  if (!s->use_builtin_dictionary ||
      len < BROTLI_MIN_DICTIONARY_WORD_LENGTH ||
      len > BROTLI_MAX_DICTIONARY_WORD_LENGTH) {
    return 0;
  }
  shift = words->size_bits_by_length[len];
  transform_idx = address >> shift;
  offset = words->offsets_by_length[len] + (address & BitMask(shift)) * len;
  /* Up to 9 bytes are skipped by transform and up to 24 bytes are loaded. */
  if (transform_idx >= transforms->num_transforms ||
      offset + 33 > words->data_size) {
    return 0;
  }
  word = words->data + offset;
  triplet = transforms->transforms + 3 * transform_idx;
  type = triplet[1];
  prefix = transforms->prefix_suffix +
      transforms->prefix_suffix_map[triplet[0]];
  suffix = transforms->prefix_suffix +
      transforms->prefix_suffix_map[triplet[2]];
  if (type != BROTLI_TRANSFORM_IDENTITY) {
    size_t cut;
    if (type <= BROTLI_TRANSFORM_OMIT_LAST_9) {
      cut = type;
    } else if (type >= BROTLI_TRANSFORM_OMIT_FIRST_1 &&
               type <= BROTLI_TRANSFORM_OMIT_FIRST_9) {
      cut = type - (BROTLI_TRANSFORM_OMIT_FIRST_1 - 1);
      word += cut;
    } else if (type == BROTLI_TRANSFORM_UPPERCASE_FIRST && word[0] < 0xC0) {
      cut = 0;
    } else {
      return (size_t)BrotliTransformDictionaryWord(
          dst, word, (int)len, transforms, (int)transform_idx);
    }
    if (cut >= len) return 0;
    len -= cut;
  }
  BrotliUnalignedWrite64(out, BrotliUnalignedRead64(prefix + 1));
  out += prefix[0];
  FastCopy16(out, word);
  if (len > 16) {
    BrotliUnalignedWrite64(out + 16, BrotliUnalignedRead64(word + 16));
  }
  if (type == BROTLI_TRANSFORM_UPPERCASE_FIRST) {
    if (out[0] >= 'a' && out[0] <= 'z') out[0] ^= 32;
  }
  out += len;
  BrotliUnalignedWrite64(out, BrotliUnalignedRead64(suffix + 1));
  out += suffix[0];
  return (size_t)(out - dst);
}

static BROTLI_INLINE FastLoopExit ProcessCommandsFastInternal(
    BrotliDecoderState* s, int* insert_length, const int bmi2) {
  /* Bit reader. */
  brotli_reg_t val = s->br.val_;
  brotli_reg_t bit_pos = s->br.bit_pos_;
  const uint8_t* next_in = s->br.next_in;
  const uint8_t* const guard_in = s->br.guard_in;
  const uint8_t* const start_in = next_in;
  /* Output. */
  uint8_t* const ringbuffer = s->ringbuffer;
  const size_t ringbuffer_size = (size_t)s->ringbuffer_size;
  const size_t ringbuffer_mask = (size_t)s->ringbuffer_mask;
  uint8_t* out = ringbuffer + s->pos;
  const size_t metablock_end =
      (size_t)s->pos + (size_t)s->meta_block_remaining_len;
  /* Position that is not reached here: neither end of ring-buffer nor end of
     metablock have to be handled. */
  uint8_t* const end =
      ringbuffer + BROTLI_MIN(size_t, ringbuffer_size, metablock_end);
  /* Block-switch bound state; all block switches happen outside. */
  const uint64_t* const commands = s->fast_commands +
      ((size_t)s->block_type_rb[3] << s->fast_command_bits);
  const brotli_reg_t command_mask = BitMask(s->fast_command_bits);
  const uint64_t* distances[4];
  const HuffmanCode* const* const context_htrees =
      (const HuffmanCode* const*)s->context_htrees;
  const uint8_t* const context_lookup = s->context_lookup;
  const int trivial_literal_context = s->trivial_literal_context;
  const HuffmanCode* literals = s->literal_htree;
  const uint32_t literal_bits = s->fast_literal_bits;
  const brotli_reg_t literal_mask = BitMask(literal_bits);
  brotli_reg_t literals_left = s->block_length[0];
  brotli_reg_t commands_left = s->block_length[1];
  brotli_reg_t distances_left = s->block_length[2];
  /* Distances. */
  const brotli_reg_t distance_postfix_bits = s->distance_postfix_bits;
  const size_t max_backward_distance = (size_t)s->max_backward_distance;
  size_t max_distance = (size_t)s->max_distance;
  int* const dist_rb = s->dist_rb;
  uint32_t dist_rb_idx = (uint32_t)s->dist_rb_idx;

  FastLoopExit result;
  uint32_t kind = 0;
  size_t insert = 0;
  size_t copy = 0;
  size_t i;

  for (i = 0; i < 4; ++i) {
    distances[i] = s->fast_distances +
        ((size_t)s->dist_context_map_slice[i] << HUFFMAN_TABLE_BITS);
  }
  if (literal_bits > HUFFMAN_TABLE_BITS) {
    literals = s->fast_literals +
        ((size_t)s->context_map_slice[0] << literal_bits);
  }
  s->use_builtin_dictionary = HasOnlyBuiltInDictionary(s);
  BROTLI_UNUSED(bmi2);

  /* Two last bytes are used without a look at the ring-buffer bounds. */
  if (BROTLI_PREDICT_FALSE(next_in >= guard_in) || s->pos < 2 || out >= end) {
    result = FAST_LOOP_COMMAND_BEGIN;
    goto save_state;
  }
  FAST_REFILL();

  /* Invariant: at least 11 bits are available here, enough for the index. */
  for (;;) {
    uint64_t entry;
    brotli_reg_t code;
    size_t distance;

    if (BROTLI_PREDICT_FALSE(next_in >= guard_in) ||
        BROTLI_PREDICT_FALSE(commands_left == 0)) {
      result = FAST_LOOP_COMMAND_BEGIN;
      goto save_state;
    }
    /* From here up to the distance (excluding literals) at most 63 bits are
       consumed before the last refill, i.e. less than 24 bytes are accessed. */
    entry = commands[val & command_mask];
    FAST_REFILL_FOR((uint8_t)entry + 11u);
    --commands_left;
    kind = (uint32_t)entry >> 24;
    if (BROTLI_PREDICT_TRUE(kind != FAST_RARE)) {
      insert = (size_t)((entry >> 32) & 0xFFFF) + (size_t)(
          FAST_LOW_BITS((uint8_t)(entry >> 16)) >> ((entry >> 8) & 63));
      copy = (size_t)(entry >> 48) + (size_t)(
          FAST_LOW_BITS((uint8_t)entry) >> ((entry >> 16) & 63));
      FAST_DROP(entry);
    } else {
      CmdLutElement cmd;
      uint32_t symbol;
      FAST_REFILL_REST();
      FAST_READ_SYMBOL(symbol, s->htree_command);
      cmd = kCmdLut[symbol >> 16];
      insert = cmd.insert_len_offset +
          (size_t)(val & BitMask(cmd.insert_len_extra_bits));
      FAST_DROP((brotli_reg_t)cmd.insert_len_extra_bits);
      FAST_REFILL();
      copy = cmd.copy_len_offset +
          (size_t)(val & BitMask(cmd.copy_len_extra_bits));
      FAST_DROP((brotli_reg_t)cmd.copy_len_extra_bits);
      kind = cmd.distance_code >= 0 ? FAST_IMPLICIT_DISTANCE : cmd.context;
    }

    if (insert != 0) {
      const uint8_t* out_end;
      uint32_t literal;
      /* Literal takes at most 15 bits; test covers the whole run. */
      if (BROTLI_PREDICT_FALSE(insert > literals_left) ||
          BROTLI_PREDICT_FALSE(insert >= (size_t)(end - out)) ||
          BROTLI_PREDICT_FALSE(
              guard_in - next_in <= (ptrdiff_t)(2 * insert))) {
        result = FAST_LOOP_COMMAND_INNER;
        goto save_command;
      }
      out_end = out + insert;
      if ((bit_pos & 0xFF) < 15) FAST_REFILL();
      if (trivial_literal_context) {
        /* Refill on every step looks wasteful, but it costs almost no latency
           and leaves just one hard-to-predict branch per run. */
        do {
          literal = FAST_LOAD_CODE(literals + (val & literal_mask));
          FAST_REFILL_FOR(FAST_LITERAL_BITS_AND_INDEX);
          if (BROTLI_PREDICT_FALSE((literal & 0xFF) > literal_bits)) {
            FAST_READ_SYMBOL(literal, s->literal_htree);
          } else {
            FAST_DROP((brotli_reg_t)literal);
          }
          *out++ = (uint8_t)(literal >> 16);
        } while (out != out_end);
      } else {
        size_t p1 = out[-1];
        size_t c2 = context_lookup[256 + out[-2]];
        do {
          const HuffmanCode* htree = context_htrees[context_lookup[p1] | c2] +
              (val & HUFFMAN_TABLE_MASK);
          FAST_REFILL_FOR(FAST_LITERAL_BITS_AND_INDEX);
          c2 = context_lookup[256 + p1];
          FAST_READ_SYMBOL_AT(literal, htree);
          p1 = (literal >> 16) & 0xFF;
          *out++ = (uint8_t)p1;
        } while (out != out_end);
      }
      literals_left -= insert;
    }

    if (kind == FAST_IMPLICIT_DISTANCE) {
      code = 0;
      distance = (size_t)dist_rb[(dist_rb_idx - 1) & 3];
    } else {
      if (BROTLI_PREDICT_FALSE(distances_left-- == 0)) {
        distances_left = 0;
        insert = 0;
        result = FAST_LOOP_POST_DECODE_LITERALS;
        goto save_command;
      }
      entry = distances[kind][val & HUFFMAN_TABLE_MASK];
      FAST_REFILL_FOR((uint8_t)entry + 11u);
      code = (entry >> 16) & 0xFF;
      if (BROTLI_PREDICT_TRUE(code == 0)) {
        code = BROTLI_NUM_DISTANCE_SHORT_CODES;
        distance = (size_t)(int)(uint32_t)((entry >> 32) +
            ((FAST_LOW_BITS((uint8_t)entry) >> ((entry >> 8) & 63)) <<
            distance_postfix_bits));
        FAST_DROP(entry);
      } else {
        if (code == FAST_RARE) {
          uint32_t symbol;
          FAST_REFILL_REST();
          FAST_READ_SYMBOL(symbol, s->distance_hgroup.htrees[
              s->dist_context_map_slice[kind]]);
          code = symbol >> 16;
        } else {
          FAST_DROP(entry);
          code -= FAST_SHORT_CODE;
        }
        if (code >= BROTLI_NUM_DISTANCE_SHORT_CODES) {
          const BrotliMetablockBodyArena* const body = &s->arena.body;
          const brotli_reg_t nbits = body->dist_extra_bits[code];
          distance = (size_t)(int)(body->dist_offset[code] +
              ((val & BitMask(nbits)) << distance_postfix_bits));
          FAST_DROP(nbits);
        } else if (code < 4) {
          distance = (size_t)dist_rb[(dist_rb_idx - 1 - code) & 3];
        } else {
          /* 4..9 adjust last distance, 10..15 - the second last. */
          const uint32_t is_second = (code >= 10);
          const uint32_t base = (uint32_t)code - (is_second ? 10 : 4);
          const int delta = (int)((0x605142u >> (4 * base)) & 0xF) - 3;
          const int d = dist_rb[(dist_rb_idx - 1 - is_second) & 3] + delta;
          distance = (size_t)((d <= 0) ? 0x7FFFFFFF : d);
        }
      }
    }

    {
      const size_t src_start =
          ((size_t)(out - ringbuffer) - distance) & ringbuffer_mask;
      /* |max_distance| grows only, thus it is enough to update it on demand. */
      if (BROTLI_PREDICT_FALSE(distance > max_distance) &&
          max_distance != max_backward_distance) {
        max_distance = BROTLI_MIN(
            size_t, (size_t)(out - ringbuffer), max_backward_distance);
      }
      if (BROTLI_PREDICT_FALSE(distance > max_distance)) {
        const size_t len = FastDictionaryWord(s, out,
            distance - max_distance - 1, copy);
        if (len != 0 && len < (size_t)(end - out)) {
          /* Dictionary references do not update last distances. */
          out += len;
          continue;
        }
      }
      if (BROTLI_PREDICT_FALSE(distance > max_distance) ||
          BROTLI_PREDICT_FALSE(copy >= (size_t)(end - out)) ||
          BROTLI_PREDICT_FALSE(src_start + copy >= ringbuffer_size)) {
        insert = 0;
        s->distance_code = (int)distance;
        s->distance_context = (code == 0) ? 1 : 0;
        dist_rb_idx -= (code == 0) ? 1 : 0;
        result = FAST_LOOP_POST_DECODE_DISTANCE;
        s->copy_length = (int)copy;
        goto save_state;
      }
      if (code != 0) {
        dist_rb[dist_rb_idx & 3] = (int)distance;
        ++dist_rb_idx;
      }
      FastCopyMatch(out, ringbuffer + src_start, distance, copy);
      out += copy;
    }
  }

save_command:
  {
    const size_t context = (kind == FAST_IMPLICIT_DISTANCE) ? 0 : kind;
    s->distance_code = (kind == FAST_IMPLICIT_DISTANCE) ? 0 : -1;
    s->distance_context = (int)context;
    s->dist_htree_index = s->dist_context_map_slice[context];
    s->copy_length = (int)copy;
  }
  s->meta_block_remaining_len = (int)(
      metablock_end - (size_t)(out - ringbuffer) - insert);
  goto save_common;

save_state:
  s->meta_block_remaining_len = (int)(
      metablock_end - (size_t)(out - ringbuffer));

save_common:
  if (max_distance != max_backward_distance) {
    max_distance = BROTLI_MIN(
        size_t, (size_t)(out - ringbuffer), max_backward_distance);
  }
  s->br.val_ = val;
  s->br.bit_pos_ = bit_pos & 0xFF;
  s->br.next_in = next_in;
  if (!BROTLI_UNALIGNED_READ_FAST) {
    /* On such targets the generic code relies on |next_in| being aligned;
       otherwise accumulator overflows. Return the unused bytes and align it.
       Bytes that were there before might belong to another input buffer. */
    const size_t unused_bytes = BROTLI_MIN(
        size_t, s->br.bit_pos_ >> 3, (size_t)(next_in - start_in));
    s->br.next_in -= unused_bytes;
    s->br.bit_pos_ -= unused_bytes << 3;
    BrotliBitReaderNormalize(&s->br);
    BROTLI_UNUSED(BrotliWarmupBitReader(&s->br));
  }
  s->pos = (int)(out - ringbuffer);
  s->block_length[0] = literals_left;
  s->block_length[1] = commands_left;
  s->block_length[2] = distances_left;
  s->max_distance = (int)max_distance;
  s->dist_rb_idx = (int)dist_rb_idx;
  *insert_length = (int)insert;
  return result;
}

static BROTLI_NOINLINE FastLoopExit ProcessCommandsFastDefault(
    BrotliDecoderState* s, int* insert_length) {
  return ProcessCommandsFastInternal(s, insert_length, 0);
}

#if BROTLI_BMI2_DISPATCH
static BROTLI_NOINLINE BROTLI_TARGET_BMI2
FastLoopExit ProcessCommandsFastBmi2(
    BrotliDecoderState* s, int* insert_length) {
  return ProcessCommandsFastInternal(s, insert_length, 1);
}
#endif

static BROTLI_INLINE FastLoopExit ProcessCommandsFast(
    BrotliDecoderState* s, int* insert_length) {
  /* The accumulator is seldom full; the fast loop does not support that. */
  if (!s->fast_tables || s->br.bit_pos_ > 63) return FAST_LOOP_COMMAND_BEGIN;
  if (!s->trivial_literal_context && !s->context_htrees_ready) {
    size_t i;
    /* The generic code is faster when block type changes all the time. */
    if (s->block_length[0] < 64) return FAST_LOOP_COMMAND_BEGIN;
    for (i = 0; i < 64; ++i) {
      s->context_htrees[i] = s->literal_hgroup.htrees[s->context_map_slice[i]];
    }
    s->context_htrees_ready = BROTLI_TRUE;
  }
#if BROTLI_BMI2_DISPATCH
  if (BROTLI_HAS_BMI2()) {
    return ProcessCommandsFastBmi2(s, insert_length);
  }
#endif
  return ProcessCommandsFastDefault(s, insert_length);
}

#undef FAST_LOW_BITS
#undef FAST_LOAD_CODE
#undef FAST_READ_SYMBOL
#undef FAST_READ_SYMBOL_AT
#undef FAST_DROP
#undef FAST_LITERAL_BITS_AND_INDEX
#undef FAST_REFILL_REST
#undef FAST_REFILL_FOR
#undef FAST_REFILL
