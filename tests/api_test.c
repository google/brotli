/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Regression tests for public API argument validation.
   Invalid arguments must be rejected without crashing, without
   consuming input, and without mutating decoder/encoder state, so
   that the same instance remains usable afterwards. */

#include <stdio.h>
#include <string.h>

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <brotli/shared_dictionary.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      failures++; \
    } \
  } while (0)

static const uint8_t kMessage[] = "hello hello hello hello hello";
static const uint8_t kDictionary[] =
    "hello hello hello hello dictionary data";
/* Intentionally invalid buffer argument for the checks below. Held in
   a variable so that -Wnonnull does not reject the test itself. */
static const uint8_t* volatile null_data = NULL;
static const uint8_t* volatile dictionary_data = kDictionary;
static volatile size_t oversized_dictionary_size =
    (size_t)SHARED_BROTLI_MAX_RAW_DICT_SIZE + 1;

static void TestDecoderNullArguments(void) {
  uint8_t out[256];
  uint8_t compressed[256];
  size_t compressed_size = sizeof(compressed);
  size_t decoded_size;
  size_t size;
  BrotliDecoderState* state;

  CHECK(BrotliEncoderCompress(5, 22, BROTLI_MODE_GENERIC,
      sizeof(kMessage) - 1, kMessage, &compressed_size, compressed));

  CHECK(!BrotliDecoderSetParameter(
      NULL, BROTLI_DECODER_PARAM_LARGE_WINDOW, 1));
  CHECK(!BrotliDecoderAttachDictionary(
      NULL, BROTLI_SHARED_DICTIONARY_RAW, 4, kDictionary));
  CHECK(!BrotliDecoderHasMoreOutput(NULL));
  CHECK(!BrotliDecoderIsUsed(NULL));
  CHECK(!BrotliDecoderIsFinished(NULL));
  CHECK(BrotliDecoderGetErrorCode(NULL) ==
      BROTLI_DECODER_ERROR_INVALID_ARGUMENTS);
  BrotliDecoderSetMetadataCallbacks(NULL, NULL, NULL, NULL);
  size = 42;
  CHECK(BrotliDecoderTakeOutput(NULL, &size) == NULL);
  CHECK(size == 0);

  /* One-shot decompression. */
  CHECK(BrotliDecoderDecompress(
      compressed_size, compressed, NULL, out) ==
      BROTLI_DECODER_RESULT_ERROR);
  decoded_size = sizeof(out);
  CHECK(BrotliDecoderDecompress(4, null_data, &decoded_size, out) ==
      BROTLI_DECODER_RESULT_ERROR);
  CHECK(decoded_size == 0);
  decoded_size = sizeof(out);
  CHECK(BrotliDecoderDecompress(
      compressed_size, compressed, &decoded_size, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  CHECK(decoded_size == 0);

  state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  CHECK(state != NULL);
  CHECK(BrotliDecoderTakeOutput(state, NULL) == NULL);

  /* Null dictionary data with a non-zero size is rejected and does
     not burn a dictionary slot. */
  CHECK(!BrotliDecoderAttachDictionary(
      state, BROTLI_SHARED_DICTIONARY_RAW, 16, null_data));
  /* Oversized raw dictionary is rejected without side effects, even
     when repeated more times than the dictionary count limit. */
  {
    int i;
    for (i = 0; i < 20; i++) {
      CHECK(!BrotliDecoderAttachDictionary(state,
          BROTLI_SHARED_DICTIONARY_RAW,
          oversized_dictionary_size, dictionary_data));
    }
  }
  /* Empty dictionaries are no-ops and do not consume slots either. */
  {
    int i;
    for (i = 0; i < 20; i++) {
      CHECK(BrotliDecoderAttachDictionary(
          state, BROTLI_SHARED_DICTIONARY_RAW, 0, null_data));
    }
  }
  CHECK(BrotliDecoderAttachDictionary(state, BROTLI_SHARED_DICTIONARY_RAW,
      sizeof(kDictionary) - 1, kDictionary));
  BrotliDecoderDestroyInstance(state);
}

static void TestDecoderStreamInvalidArgumentsAreRecoverable(void) {
  uint8_t out[256];
  uint8_t compressed[256];
  size_t compressed_size = sizeof(compressed);
  size_t available_in;
  size_t available_out;
  size_t total_out;
  const uint8_t* next_in;
  uint8_t* next_out;
  BrotliDecoderState* state;

  CHECK(BrotliEncoderCompress(5, 22, BROTLI_MODE_GENERIC,
      sizeof(kMessage) - 1, kMessage, &compressed_size, compressed));

  state = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  CHECK(state != NULL);

  available_in = compressed_size;
  available_out = sizeof(out);
  next_in = compressed;
  next_out = out;
  CHECK(BrotliDecoderDecompressStream(
      NULL, &available_in, &next_in, &available_out, &next_out,
      &total_out) == BROTLI_DECODER_RESULT_ERROR);
  CHECK(BrotliDecoderDecompressStream(
      state, NULL, &next_in, &available_out, &next_out, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  CHECK(BrotliDecoderDecompressStream(
      state, &available_in, NULL, &available_out, &next_out, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  CHECK(BrotliDecoderDecompressStream(
      state, &available_in, &next_in, NULL, &next_out, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  CHECK(BrotliDecoderDecompressStream(
      state, &available_in, &next_in, &available_out, NULL, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  next_in = NULL;
  CHECK(BrotliDecoderDecompressStream(
      state, &available_in, &next_in, &available_out, &next_out, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  CHECK(BrotliDecoderGetErrorCode(state) ==
      BROTLI_DECODER_ERROR_INVALID_ARGUMENTS);
  next_in = compressed;
  next_out = NULL;
  CHECK(BrotliDecoderDecompressStream(
      state, &available_in, &next_in, &available_out, &next_out, NULL) ==
      BROTLI_DECODER_RESULT_ERROR);
  /* Nothing was consumed by the rejected calls. */
  CHECK(available_in == compressed_size);
  CHECK(available_out == sizeof(out));

  /* The decoder is still usable with corrected arguments. */
  next_out = out;
  CHECK(BrotliDecoderDecompressStream(
      state, &available_in, &next_in, &available_out, &next_out,
      &total_out) == BROTLI_DECODER_RESULT_SUCCESS);
  CHECK(total_out == sizeof(kMessage) - 1);
  CHECK(memcmp(out, kMessage, sizeof(kMessage) - 1) == 0);
  CHECK(BrotliDecoderIsFinished(state));
  BrotliDecoderDestroyInstance(state);
}

static void TestEncoderNullArguments(void) {
  uint8_t out[256];
  size_t encoded_size;
  size_t size;
  BrotliEncoderState* state;
  BrotliEncoderPreparedDictionary* dictionary;

  CHECK(!BrotliEncoderSetParameter(NULL, BROTLI_PARAM_QUALITY, 5));
  CHECK(!BrotliEncoderIsFinished(NULL));
  CHECK(!BrotliEncoderHasMoreOutput(NULL));
  size = 42;
  CHECK(BrotliEncoderTakeOutput(NULL, &size) == NULL);
  CHECK(size == 0);

  CHECK(!BrotliEncoderCompress(5, 22, BROTLI_MODE_GENERIC,
      sizeof(kMessage) - 1, kMessage, NULL, out));
  encoded_size = sizeof(out);
  CHECK(!BrotliEncoderCompress(5, 22, BROTLI_MODE_GENERIC,
      sizeof(kMessage) - 1, kMessage, &encoded_size, NULL));
  CHECK(encoded_size == 0);
  encoded_size = sizeof(out);
  CHECK(!BrotliEncoderCompress(5, 22, BROTLI_MODE_GENERIC,
      16, null_data, &encoded_size, out));
  CHECK(encoded_size == 0);
  encoded_size = sizeof(out);
  CHECK(!BrotliEncoderCompress(
      5, 22, BROTLI_MODE_GENERIC, 0, null_data, &encoded_size, NULL));

  CHECK(BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_RAW, 64, null_data, 11, NULL, NULL, NULL) ==
      NULL);

  state = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  CHECK(state != NULL);
  CHECK(BrotliEncoderTakeOutput(state, NULL) == NULL);
  CHECK(!BrotliEncoderAttachPreparedDictionary(state, NULL));
  dictionary = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_RAW, sizeof(kDictionary) - 1, kDictionary,
      11, NULL, NULL, NULL);
  CHECK(dictionary != NULL);
  CHECK(!BrotliEncoderAttachPreparedDictionary(NULL, dictionary));
  CHECK(BrotliEncoderAttachPreparedDictionary(state, dictionary));
  BrotliEncoderDestroyPreparedDictionary(dictionary);
  BrotliEncoderDestroyInstance(state);
}

static void TestEncoderStreamInvalidArgumentsAreRecoverable(void) {
  uint8_t out[256];
  uint8_t decoded[256];
  size_t available_in;
  size_t available_out;
  size_t decoded_size;
  const uint8_t* next_in;
  uint8_t* next_out;
  BrotliEncoderState* state;

  state = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  CHECK(state != NULL);
  CHECK(BrotliEncoderSetParameter(state, BROTLI_PARAM_QUALITY, 5));

  available_in = sizeof(kMessage) - 1;
  available_out = sizeof(out);
  next_in = kMessage;
  next_out = out;
  CHECK(!BrotliEncoderCompressStream(
      NULL, BROTLI_OPERATION_FINISH, &available_in, &next_in,
      &available_out, &next_out, NULL));
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, NULL, &next_in, &available_out,
      &next_out, NULL));
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, &available_in, NULL,
      &available_out, &next_out, NULL));
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, &available_in, &next_in, NULL,
      &next_out, NULL));
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, &available_in, &next_in,
      &available_out, NULL, NULL));
  next_in = NULL;
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, &available_in, &next_in,
      &available_out, &next_out, NULL));
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_EMIT_METADATA, &available_in, &next_in,
      &available_out, &next_out, NULL));
  next_in = kMessage;
  next_out = NULL;
  CHECK(!BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, &available_in, &next_in,
      &available_out, &next_out, NULL));
  /* An unrecognized operation is rejected instead of spinning. */
  next_out = out;
  CHECK(!BrotliEncoderCompressStream(
      state, (BrotliEncoderOperation)99, &available_in, &next_in,
      &available_out, &next_out, NULL));
  /* Nothing was consumed, and parameters are still configurable
     because the rejected calls did not initialize the encoder. */
  CHECK(available_in == sizeof(kMessage) - 1);
  CHECK(available_out == sizeof(out));
  CHECK(BrotliEncoderSetParameter(state, BROTLI_PARAM_LGWIN, 22));

  CHECK(BrotliEncoderCompressStream(
      state, BROTLI_OPERATION_FINISH, &available_in, &next_in,
      &available_out, &next_out, NULL));
  CHECK(BrotliEncoderIsFinished(state));
  BrotliEncoderDestroyInstance(state);

  decoded_size = sizeof(decoded);
  CHECK(BrotliDecoderDecompress(sizeof(out) - available_out, out,
      &decoded_size, decoded) == BROTLI_DECODER_RESULT_SUCCESS);
  CHECK(decoded_size == sizeof(kMessage) - 1);
  CHECK(memcmp(decoded, kMessage, sizeof(kMessage) - 1) == 0);
}

static void TestSharedDictionaryValidation(void) {
  BrotliSharedDictionary* dict =
      BrotliSharedDictionaryCreateInstance(NULL, NULL, NULL);
  int i;
  CHECK(dict != NULL);
  CHECK(!BrotliSharedDictionaryAttach(
      dict, BROTLI_SHARED_DICTIONARY_RAW, 16, null_data));
  CHECK(!BrotliSharedDictionaryAttach(dict, BROTLI_SHARED_DICTIONARY_RAW,
      oversized_dictionary_size, dictionary_data));
  for (i = 0; i < 20; i++) {
    CHECK(BrotliSharedDictionaryAttach(
        dict, BROTLI_SHARED_DICTIONARY_RAW, 0, null_data));
  }
  CHECK(BrotliSharedDictionaryAttach(
      dict, BROTLI_SHARED_DICTIONARY_RAW, sizeof(kDictionary) - 1,
      kDictionary));
  BrotliSharedDictionaryDestroyInstance(dict);
  BrotliSharedDictionaryDestroyInstance(NULL);
}

static void TestDictionaryRoundtrip(void) {
  /* A stream encoded with a raw dictionary still decodes with the
     same dictionary attached (and attaching NULL data, which used
     to be accepted and then crash during decoding, is rejected). */
  uint8_t compressed[256];
  uint8_t out[256];
  size_t available_in;
  size_t available_out;
  const uint8_t* next_in;
  uint8_t* next_out;
  BrotliEncoderState* encoder;
  BrotliDecoderState* decoder;
  BrotliEncoderPreparedDictionary* dictionary;

  encoder = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  dictionary = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_RAW, sizeof(kDictionary) - 1, kDictionary,
      11, NULL, NULL, NULL);
  CHECK(encoder != NULL && dictionary != NULL);
  CHECK(BrotliEncoderAttachPreparedDictionary(encoder, dictionary));
  available_in = sizeof(kMessage) - 1;
  available_out = sizeof(compressed);
  next_in = kMessage;
  next_out = compressed;
  CHECK(BrotliEncoderCompressStream(
      encoder, BROTLI_OPERATION_FINISH, &available_in, &next_in,
      &available_out, &next_out, NULL));
  CHECK(BrotliEncoderIsFinished(encoder));
  BrotliEncoderDestroyInstance(encoder);
  BrotliEncoderDestroyPreparedDictionary(dictionary);

  decoder = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  CHECK(decoder != NULL);
  CHECK(!BrotliDecoderAttachDictionary(decoder,
      BROTLI_SHARED_DICTIONARY_RAW, sizeof(kDictionary) - 1, null_data));
  CHECK(BrotliDecoderAttachDictionary(decoder,
      BROTLI_SHARED_DICTIONARY_RAW, sizeof(kDictionary) - 1, kDictionary));
  available_in = sizeof(compressed) - available_out;
  available_out = sizeof(out);
  next_in = compressed;
  next_out = out;
  CHECK(BrotliDecoderDecompressStream(
      decoder, &available_in, &next_in, &available_out, &next_out, NULL) ==
      BROTLI_DECODER_RESULT_SUCCESS);
  CHECK(sizeof(out) - available_out == sizeof(kMessage) - 1);
  CHECK(memcmp(out, kMessage, sizeof(kMessage) - 1) == 0);
  BrotliDecoderDestroyInstance(decoder);
}

int main(void) {
  TestDecoderNullArguments();
  TestDecoderStreamInvalidArgumentsAreRecoverable();
  TestEncoderNullArguments();
  TestEncoderStreamInvalidArgumentsAreRecoverable();
  TestSharedDictionaryValidation();
  TestDictionaryRoundtrip();
  if (failures != 0) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  printf("api_test: all checks passed\n");
  return 0;
}
