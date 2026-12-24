/* Copyright 2026 The Brotli Authors. All rights reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Checks that the slow encoder finds words of a custom word list when the
   list has more than 65535 entries in the dictionary lookup table. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <brotli/shared_dictionary.h>

#if !defined(BROTLI_EXPERIMENTAL)

int main(void) {
  fprintf(stderr, "skipped: needs BROTLI_EXPERIMENTAL\n");
  return 77;
}

#else  /* BROTLI_EXPERIMENTAL */

#define CHECK(condition) do {                        \
  if (!(condition)) {                                \
    fprintf(stderr, "Failed at line %d: %s\n",       \
            __LINE__, #condition);                   \
    goto cleanup;                                    \
  }                                                  \
} while (0)

/* 2^15 words of each length: 65536 words before transforms, and about three
   times as many lookup table entries with the uppercase variants. */
#define WORD_LEN_A 20
#define WORD_LEN_B 24
#define WORDS_PER_LEN 32768
#define NUM_INPUT_WORDS 2000

static uint32_t NextRandom(uint32_t* state) {
  uint32_t x = *state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *state = x;
  return x;
}

int main(void) {
  const size_t data_size = (size_t)(WORD_LEN_A + WORD_LEN_B) * WORDS_PER_LEN;
  /* magic, prefix size, list count, 28 size bits, words, transform list
     count, dictionary count, words index, transforms index, context flag */
  const size_t dict_size = 2 + 1 + 1 + 28 + data_size + 1 + 1 + 1 + 1 + 1;
  const size_t input_size = (size_t)NUM_INPUT_WORDS * WORD_LEN_A;
  const size_t max_output = BrotliEncoderMaxCompressedSize(input_size);
  uint8_t* dict = (uint8_t*)malloc(dict_size);
  uint8_t* input = (uint8_t*)malloc(input_size);
  uint8_t* compressed = (uint8_t*)malloc(max_output);
  uint8_t* decoded = (uint8_t*)malloc(input_size);
  BrotliEncoderPreparedDictionary* prepared = NULL;
  BrotliEncoderState* enc = NULL;
  BrotliDecoderState* dec = NULL;
  uint32_t random_state = 12345;
  const uint8_t* words;
  uint8_t* p;
  size_t compressed_size;
  size_t i;
  int result = 1;

  CHECK(dict != NULL && input != NULL && compressed != NULL &&
        decoded != NULL);

  p = dict;
  *p++ = 0x91;  /* magic */
  *p++ = 0;
  *p++ = 0;     /* no LZ77 prefix */
  *p++ = 1;     /* one word list */
  memset(p, 0, 28);
  p[WORD_LEN_A - 4] = 15;
  p[WORD_LEN_B - 4] = 15;
  p += 28;
  words = p;
  for (i = 0; i < data_size; ++i) {
    *p++ = (uint8_t)('a' + NextRandom(&random_state) % 26);
  }
  *p++ = 0;  /* no transform lists: use the built-in transforms */
  *p++ = 1;  /* one dictionary */
  *p++ = 0;  /* words: list 0 */
  *p++ = 0;  /* transforms: the built-in ones */
  *p++ = 0;  /* not context based */
  CHECK((size_t)(p - dict) == dict_size);

  /* Distinct words of the first length, spread over the whole list. */
  for (i = 0; i < NUM_INPUT_WORDS; ++i) {
    size_t index = (i * 16411) % WORDS_PER_LEN;
    memcpy(input + i * WORD_LEN_A, words + index * WORD_LEN_A, WORD_LEN_A);
  }

  prepared = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, dict_size, dict,
      BROTLI_MAX_QUALITY, NULL, NULL, NULL);
  CHECK(prepared != NULL);
  enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  CHECK(enc != NULL);
  CHECK(BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY,
                                  BROTLI_MAX_QUALITY));
  CHECK(BrotliEncoderAttachPreparedDictionary(enc, prepared));
  {
    const uint8_t* next_in = input;
    size_t available_in = input_size;
    uint8_t* next_out = compressed;
    size_t available_out = max_output;
    CHECK(BrotliEncoderCompressStream(enc, BROTLI_OPERATION_FINISH,
        &available_in, &next_in, &available_out, &next_out, NULL));
    CHECK(BrotliEncoderIsFinished(enc));
    compressed_size = max_output - available_out;
  }

  dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  CHECK(dec != NULL);
  CHECK(BrotliDecoderAttachDictionary(dec,
      BROTLI_SHARED_DICTIONARY_SERIALIZED, dict_size, dict));
  {
    const uint8_t* next_in = compressed;
    size_t available_in = compressed_size;
    uint8_t* next_out = decoded;
    size_t available_out = input_size;
    CHECK(BrotliDecoderDecompressStream(dec, &available_in, &next_in,
        &available_out, &next_out, NULL) == BROTLI_DECODER_RESULT_SUCCESS);
    CHECK(available_out == 0);
    CHECK(memcmp(decoded, input, input_size) == 0);
  }

  /* Each input word is in the dictionary, so it costs a few bytes as a
     dictionary reference. Random letters alone need over half the input. */
  fprintf(stderr, "%d bytes compressed to %d bytes\n", (int)input_size,
          (int)compressed_size);
  CHECK(compressed_size < input_size / 4);

  result = 0;

cleanup:
  BrotliDecoderDestroyInstance(dec);
  BrotliEncoderDestroyInstance(enc);
  BrotliEncoderDestroyPreparedDictionary(prepared);
  free(decoded);
  free(compressed);
  free(input);
  free(dict);
  return result;
}

#endif  /* BROTLI_EXPERIMENTAL */
