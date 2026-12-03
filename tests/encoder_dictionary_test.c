/* Copyright 2026 The Brotli Authors. All rights reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

#include <stdio.h>
#include <string.h>

#include <brotli/decode.h>
#include <brotli/encode.h>

#define CHECK(condition) do {                        \
  if (!(condition)) {                                \
    fprintf(stderr, "Failed at line %d: %s\n",       \
            __LINE__, #condition);                   \
    goto cleanup;                                    \
  }                                                  \
} while (0)

int main(void) {
  static const uint8_t prefix[] = "the dictionary selected before encoding";
  static const uint8_t late[] = "a different dictionary for another stream";
  static const uint8_t input[] = "the dictionary selected before encoding; "
                                 "a different dictionary for another stream";
  uint8_t compressed[256];
  uint8_t decoded[sizeof(input)];
  const uint8_t* next_in = input;
  uint8_t* next_out = compressed;
  size_t available_in = sizeof(prefix) - 1;
  size_t available_out = sizeof(compressed);
  BrotliEncoderState* enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  BrotliDecoderState* dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  BrotliEncoderPreparedDictionary* first = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_RAW, sizeof(prefix) - 1, prefix, 5,
      NULL, NULL, NULL);
  BrotliEncoderPreparedDictionary* second = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_RAW, sizeof(late) - 1, late, 5,
      NULL, NULL, NULL);
  int result = 1;

  CHECK(enc && dec && first && second);
  CHECK(BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY, 5));
  CHECK(BrotliEncoderAttachPreparedDictionary(enc, first));
  CHECK(BrotliEncoderCompressStream(enc, BROTLI_OPERATION_PROCESS,
      &available_in, &next_in, &available_out, &next_out, NULL));
  CHECK(available_in == 0);
  CHECK(!BrotliEncoderAttachPreparedDictionary(enc, second));
  available_in = sizeof(input) - sizeof(prefix);
  do {
    CHECK(available_out != 0);
    CHECK(BrotliEncoderCompressStream(enc, BROTLI_OPERATION_FINISH,
        &available_in, &next_in, &available_out, &next_out, NULL));
  } while (!BrotliEncoderIsFinished(enc));
  CHECK(!BrotliEncoderAttachPreparedDictionary(enc, second));

  CHECK(BrotliDecoderAttachDictionary(
      dec, BROTLI_SHARED_DICTIONARY_RAW, sizeof(prefix) - 1, prefix));
  next_in = compressed;
  available_in = sizeof(compressed) - available_out;
  next_out = decoded;
  available_out = sizeof(decoded);
  CHECK(BrotliDecoderDecompressStream(dec, &available_in, &next_in,
      &available_out, &next_out, NULL) == BROTLI_DECODER_RESULT_SUCCESS);
  CHECK(available_in == 0 && available_out == 1);
  CHECK(memcmp(decoded, input, sizeof(input) - 1) == 0);
  result = 0;

cleanup:
  BrotliDecoderDestroyInstance(dec);
  BrotliEncoderDestroyInstance(enc);
  BrotliEncoderDestroyPreparedDictionary(second);
  BrotliEncoderDestroyPreparedDictionary(first);
  return result;
}
