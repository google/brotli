/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Regression test for static dictionary match length bounds in HQ encoder. */

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <brotli/shared_dictionary.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void Fail(const char* msg, int line) {
  fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, msg);
  exit(1);
}

#define CHECK(cond)          \
  do {                       \
    if (!(cond)) {           \
      Fail(#cond, __LINE__); \
    }                        \
  } while (0)

static void RoundtripWithSerializedDict(const uint8_t* dict_data,
                                        size_t dict_size, const uint8_t* input,
                                        size_t input_size, int quality) {
  BrotliEncoderPreparedDictionary* prepared;
  BrotliEncoderState* enc;
  BrotliDecoderState* dec;
  uint8_t compressed[1024];
  uint8_t decompressed[1024];
  size_t avail_in = input_size;
  const uint8_t* next_in = input;
  size_t avail_out = sizeof(compressed);
  uint8_t* next_out = compressed;
  size_t compressed_size = 0;
  size_t decoded_size = 0;
  BrotliDecoderResult dec_res;

  CHECK(input_size <= sizeof(decompressed));

  prepared = BrotliEncoderPrepareDictionary(BROTLI_SHARED_DICTIONARY_SERIALIZED,
                                            dict_size, dict_data, quality, NULL,
                                            NULL, NULL);
  CHECK(prepared != NULL);

  enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  CHECK(enc != NULL);
  CHECK(
      BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY, (uint32_t)quality));
  CHECK(BrotliEncoderAttachPreparedDictionary(enc, prepared));

  CHECK(BrotliEncoderCompressStream(enc, BROTLI_OPERATION_FINISH, &avail_in,
                                    &next_in, &avail_out, &next_out,
                                    &compressed_size));
  CHECK(avail_in == 0);
  CHECK(BrotliEncoderIsFinished(enc));

  BrotliEncoderDestroyInstance(enc);
  BrotliEncoderDestroyPreparedDictionary(prepared);

  dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  CHECK(dec != NULL);
  CHECK(BrotliDecoderAttachDictionary(dec, BROTLI_SHARED_DICTIONARY_SERIALIZED,
                                      dict_size, dict_data));

  avail_in = compressed_size;
  next_in = compressed;
  avail_out = sizeof(decompressed);
  next_out = decompressed;
  dec_res = BrotliDecoderDecompressStream(dec, &avail_in, &next_in, &avail_out,
                                          &next_out, &decoded_size);
  CHECK(dec_res == BROTLI_DECODER_RESULT_SUCCESS);
  CHECK(decoded_size == input_size);
  CHECK(memcmp(decompressed, input, input_size) == 0);

  BrotliDecoderDestroyInstance(dec);
}

/* Custom 31-byte words with built-in transforms produce match lengths up to
   31 + 13 = 44 > BROTLI_MAX_STATIC_DICTIONARY_MATCH_LEN (37). */
static void TestDefaultTransformsLongWord(void) {
  uint8_t dict[128];
  uint8_t input[160];
  size_t pos = 0;
  size_t in_pos = 0;

  dict[pos++] = 0x91;
  dict[pos++] = 0x00;
  dict[pos++] = 0x00; /* LZ77 prefix length = 0 */
  dict[pos++] = 0x01; /* NUM_WORD_LISTS = 1 */
  memset(dict + pos, 0, 28);
  dict[pos + (31 - 4)] = 1; /* 2 words of length 31 */
  pos += 28;
  memset(dict + pos, 'A', 31);
  pos += 31;
  memset(dict + pos, 'B', 31);
  pos += 31;
  dict[pos++] = 0x00; /* NUM_TRANSFORM_LISTS = 0 (built-in transforms) */
  dict[pos++] = 0x01; /* NUM_DICTIONARIES = 1 */
  dict[pos++] = 0x00; /* words_index = 0 */
  dict[pos++] = 0x00; /* transforms_index = 0 (built-in) */
  dict[pos++] = 0x00; /* context_based = 0 */

  /* Transform 73 (" the " + word + " of the ", 44 bytes) */
  memcpy(input + in_pos, " the ", 5);
  in_pos += 5;
  memset(input + in_pos, 'A', 31);
  in_pos += 31;
  memcpy(input + in_pos, " of the ", 8);
  in_pos += 8;
  /* Transform 62 (" the " + word + " of ", 40 bytes) */
  memcpy(input + in_pos, " the ", 5);
  in_pos += 5;
  memset(input + in_pos, 'B', 31);
  in_pos += 31;
  memcpy(input + in_pos, " of ", 4);
  in_pos += 4;
  /* Transform 75 (word + ". This ", 38 bytes) */
  memset(input + in_pos, 'A', 31);
  in_pos += 31;
  memcpy(input + in_pos, ". This ", 7);
  in_pos += 7;
  memset(input + in_pos, 'x', 16);
  in_pos += 16;

  RoundtripWithSerializedDict(dict, pos, input, in_pos, 10);
  RoundtripWithSerializedDict(dict, pos, input, in_pos, 11);
}

/* Custom transforms (heavy trie path) producing >37-byte and exact 37-byte
   transformed words. */
static void TestCustomTransformLongWord(void) {
  uint8_t dict[256];
  uint8_t input[256];
  size_t pos = 0;
  size_t in_pos = 0;
  uint16_t ps_len;

  dict[pos++] = 0x91;
  dict[pos++] = 0x00;
  dict[pos++] = 0x00; /* LZ77 prefix length = 0 */
  dict[pos++] = 0x01; /* NUM_WORD_LISTS = 1 */
  memset(dict + pos, 0, 28);
  dict[pos + 0] = 1; /* 2 words of length 4 */
  pos += 28;
  memcpy(dict + pos, "AAAA", 4);
  pos += 4;
  memcpy(dict + pos, "BBBB", 4);
  pos += 4;
  dict[pos++] = 0x01; /* NUM_TRANSFORM_LISTS = 1 */
  /* 3 stringlets: [0]='P'*60, [1]='Q'*16, [2]='R'*17, [3]="" */
  ps_len = (uint16_t)((1 + 60) + (1 + 16) + (1 + 17) + 1);
  dict[pos++] = (uint8_t)(ps_len & 0xFF);
  dict[pos++] = (uint8_t)(ps_len >> 8);
  dict[pos++] = 60;
  memset(dict + pos, 'P', 60);
  pos += 60;
  dict[pos++] = 16;
  memset(dict + pos, 'Q', 16);
  pos += 16;
  dict[pos++] = 17;
  memset(dict + pos, 'R', 17);
  pos += 17;
  dict[pos++] = 0; /* terminator */
  dict[pos++] = 2; /* NUM_TRANSFORMS = 2 */
  /* Transform 0: 'P'*60 + word + 'P'*60 (124 bytes) */
  dict[pos++] = 0;
  dict[pos++] = 0;
  dict[pos++] = 0;
  /* Transform 1: 'Q'*16 + word + 'R'*17 (exact 37 bytes) */
  dict[pos++] = 1;
  dict[pos++] = 0;
  dict[pos++] = 2;
  dict[pos++] = 0x01; /* NUM_DICTIONARIES = 1 */
  dict[pos++] = 0x00; /* words_index = 0 */
  dict[pos++] = 0x00; /* transforms_index = 0 */
  dict[pos++] = 0x00; /* context_based = 0 */

  /* 124-byte transformed word followed by exact 37-byte transformed word at EOF
   */
  memset(input + in_pos, 'P', 60);
  in_pos += 60;
  memcpy(input + in_pos, "AAAA", 4);
  in_pos += 4;
  memset(input + in_pos, 'P', 60);
  in_pos += 60;
  memset(input + in_pos, 'Q', 16);
  in_pos += 16;
  memcpy(input + in_pos, "BBBB", 4);
  in_pos += 4;
  memset(input + in_pos, 'R', 17);
  in_pos += 17;

  RoundtripWithSerializedDict(dict, pos, input, in_pos, 10);
  RoundtripWithSerializedDict(dict, pos, input, in_pos, 11);
}

/* Multi-dictionary contextual shared dictionary exercising secondary matches2.
 */
static void TestMultiDictionaryLongWord(void) {
  uint8_t dict[256];
  uint8_t input[128];
  size_t pos = 0;
  size_t in_pos = 0;
  uint16_t ps_len;

  dict[pos++] = 0x91;
  dict[pos++] = 0x00;
  dict[pos++] = 0x00; /* LZ77 prefix length = 0 */
  dict[pos++] = 0x01; /* NUM_WORD_LISTS = 1 */
  memset(dict + pos, 0, 28);
  dict[pos + 0] = 1; /* 2 words of length 4 */
  pos += 28;
  memcpy(dict + pos, "CCCC", 4);
  pos += 4;
  memcpy(dict + pos, "DDDD", 4);
  pos += 4;
  dict[pos++] = 0x01; /* NUM_TRANSFORM_LISTS = 1 */
  ps_len = (uint16_t)((1 + 40) + 1);
  dict[pos++] = (uint8_t)(ps_len & 0xFF);
  dict[pos++] = (uint8_t)(ps_len >> 8);
  dict[pos++] = 40;
  memset(dict + pos, 'M', 40);
  pos += 40;
  dict[pos++] = 0; /* terminator */
  dict[pos++] = 1; /* NUM_TRANSFORMS = 1: 40 + 4 + 40 = 84 bytes */
  dict[pos++] = 0;
  dict[pos++] = 0;
  dict[pos++] = 0;
  dict[pos++] = 0x02; /* NUM_DICTIONARIES = 2 */
  /* dict 0: built-in words + built-in transforms */
  dict[pos++] = 0x01;
  dict[pos++] = 0x01;
  /* dict 1: custom words + custom transforms */
  dict[pos++] = 0x00;
  dict[pos++] = 0x00;
  dict[pos++] = 0x01; /* context_based = 1 */
  memset(dict + pos, 0,
         64); /* map all contexts to dict 0 so dict 1 is secondary */
  pos += 64;

  memset(input + in_pos, 'M', 40);
  in_pos += 40;
  memcpy(input + in_pos, "CCCC", 4);
  in_pos += 4;
  memset(input + in_pos, 'M', 40);
  in_pos += 40;
  memset(input + in_pos, 'z', 16);
  in_pos += 16;

  RoundtripWithSerializedDict(dict, pos, input, in_pos, 11);
}

int main(void) {
  TestDefaultTransformsLongWord();
  TestCustomTransformLongWord();
  TestMultiDictionaryLongWord();
  return 0;
}
