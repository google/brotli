/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Regression tests for BrotliEncoderAttachPreparedDictionary when attaching
   a serialized shared dictionary fails.

   Compile and link against Brotli built with -DBROTLI_EXPERIMENTAL. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <brotli/shared_dictionary.h>

#if defined(BROTLI_EXPERIMENTAL)

static size_t PutVarint(uint8_t* buf, size_t pos, uint32_t value) {
  do {
    uint8_t byte = (uint8_t)(value & 127u);
    value >>= 7;
    if (value != 0u) byte |= 128u;
    buf[pos++] = byte;
  } while (value != 0u);
  return pos;
}

/* Builds a serialized shared dictionary with an optional LZ77 prefix and an
   optional custom word list (four 4-byte words, default transforms). */
static uint8_t* MakeSerializedDict(const uint8_t* prefix, size_t prefix_len,
                                   const uint8_t* words16, size_t* out_len) {
  size_t total = 2 + 5 + prefix_len + 1 + 28 + 16 + 5;
  uint8_t* buf = (uint8_t*)malloc(total);
  size_t pos = 0;
  if (!buf) return NULL;
  buf[pos++] = 0x91;
  buf[pos++] = 0x00;
  pos = PutVarint(buf, pos, (uint32_t)prefix_len);
  if (prefix_len > 0) {
    memcpy(buf + pos, prefix, prefix_len);
    pos += prefix_len;
  }
  if (words16) {
    uint8_t bits[28];
    memset(bits, 0, sizeof(bits));
    bits[0] = 2; /* length 4: size_bits=2 -> 4 words */
    buf[pos++] = 1; /* NUM_WORD_LISTS */
    memcpy(buf + pos, bits, sizeof(bits));
    pos += sizeof(bits);
    memcpy(buf + pos, words16, 16);
    pos += 16;
    buf[pos++] = 0; /* NUM_TRANSFORM_LISTS */
    buf[pos++] = 1; /* NUM_DICTIONARIES */
    buf[pos++] = 0; /* words index 0 */
    buf[pos++] = 0; /* transforms index 0 == built-in */
    buf[pos++] = 0; /* CONTEXT_ENABLED = false */
  } else {
    buf[pos++] = 0; /* NUM_WORD_LISTS */
    buf[pos++] = 0; /* NUM_TRANSFORM_LISTS */
  }
  *out_len = pos;
  return buf;
}

static int CompressWithEncoder(BrotliEncoderState* enc,
                               const uint8_t* input, size_t input_len,
                               uint8_t* out, size_t out_cap, size_t* out_len) {
  size_t avail_in = input_len;
  size_t avail_out = out_cap;
  size_t total_out = 0;
  const uint8_t* next_in = input;
  uint8_t* next_out = out;
  BROTLI_BOOL ok = BrotliEncoderCompressStream(
      enc, BROTLI_OPERATION_FINISH, &avail_in, &next_in,
      &avail_out, &next_out, &total_out);
  *out_len = total_out;
  return ok && BrotliEncoderIsFinished(enc);
}

static int DecodeAll(BrotliDecoderState* dec,
                     const uint8_t* input, size_t input_len,
                     uint8_t* out, size_t out_cap, size_t* out_len) {
  size_t avail_in = input_len;
  size_t avail_out = out_cap;
  size_t total_out = 0;
  const uint8_t* next_in = input;
  uint8_t* next_out = out;
  BrotliDecoderResult res;
  for (;;) {
    res = BrotliDecoderDecompressStream(
        dec, &avail_in, &next_in, &avail_out, &next_out, &total_out);
    if (res == BROTLI_DECODER_RESULT_SUCCESS) break;
    if (res != BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT) break;
    if (avail_out == 0) break;
  }
  *out_len = total_out;
  return res == BROTLI_DECODER_RESULT_SUCCESS;
}

static void FillInputWithPrefix(uint8_t* input, size_t input_len,
                                const uint8_t* prefix, size_t prefix_len) {
  size_t k;
  memcpy(input, prefix, prefix_len);
  for (k = prefix_len; k < input_len; k++) {
    input[k] = (uint8_t)(0x30 + (k * 7) % 50);
  }
}

static int TestRejectedSecondCustomDict(int quality_b, const char* label) {
  static const uint8_t words_a[] = "zzzzYYYYxxxxWWWW";
  static const uint8_t words_b[] = "qqqqJJJJmmmmNNNN";
  static const uint8_t prefix_a[] = "QwErTyUiOpAsDfGhJkLzXcVb";
  static const uint8_t prefix_b[] = "MnBvCxZlKjHgFdSaPqWeRtYu";
  size_t len_a = 0;
  size_t len_b = 0;
  uint8_t* dict_a = NULL;
  uint8_t* dict_b = NULL;
  BrotliEncoderPreparedDictionary* prep_a = NULL;
  BrotliEncoderPreparedDictionary* prep_b = NULL;
  BrotliEncoderPreparedDictionary* prep_ctrl = NULL;
  BrotliEncoderState* enc = NULL;
  BrotliEncoderState* enc_ctrl = NULL;
  BrotliDecoderState* dec = NULL;
  uint8_t input[128];
  uint8_t stream[2048];
  uint8_t ctrl[2048];
  uint8_t decoded[2048];
  size_t stream_len = 0;
  size_t ctrl_len = 0;
  size_t decoded_len = 0;
  BROTLI_BOOL att_a = BROTLI_FALSE;
  BROTLI_BOOL att_b = BROTLI_FALSE;
  int failed = 0;

  FillInputWithPrefix(input, sizeof(input), prefix_b, 24);
  dict_a = MakeSerializedDict(prefix_a, 24, words_a, &len_a);
  dict_b = MakeSerializedDict(prefix_b, 24, words_b, &len_b);
  if (!dict_a || !dict_b) {
    fprintf(stderr, "FAIL [%s]: allocation failed\n", label);
    failed = 1;
    goto cleanup;
  }

  enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  prep_a = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_a, dict_a, 11, NULL, NULL, NULL);
  prep_b = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_b, dict_b, quality_b,
      NULL, NULL, NULL);
  if (!enc || !prep_a || !prep_b) {
    fprintf(stderr, "FAIL [%s]: prepare failed\n", label);
    failed = 1;
    goto cleanup;
  }

  BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY, 11);
  BrotliEncoderSetParameter(enc, BROTLI_PARAM_LGWIN, 22);
  att_a = BrotliEncoderAttachPreparedDictionary(enc, prep_a);
  att_b = BrotliEncoderAttachPreparedDictionary(enc, prep_b);
  if (!att_a || att_b) {
    fprintf(stderr, "FAIL [%s]: attach A=%d (expect 1), B=%d (expect 0)\n",
            label, (int)att_a, (int)att_b);
    failed = 1;
    goto cleanup;
  }

  if (!CompressWithEncoder(enc, input, sizeof(input),
                           stream, sizeof(stream), &stream_len)) {
    fprintf(stderr, "FAIL [%s]: encode at quality 11 failed after rejected "
            "attach (max_quality mutated?)\n", label);
    failed = 1;
    goto cleanup;
  }

  enc_ctrl = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  prep_ctrl = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_a, dict_a, 11, NULL, NULL, NULL);
  if (!enc_ctrl || !prep_ctrl) {
    fprintf(stderr, "FAIL [%s]: control prepare failed\n", label);
    failed = 1;
    goto cleanup;
  }
  BrotliEncoderSetParameter(enc_ctrl, BROTLI_PARAM_QUALITY, 11);
  BrotliEncoderSetParameter(enc_ctrl, BROTLI_PARAM_LGWIN, 22);
  if (!BrotliEncoderAttachPreparedDictionary(enc_ctrl, prep_ctrl) ||
      !CompressWithEncoder(enc_ctrl, input, sizeof(input),
                           ctrl, sizeof(ctrl), &ctrl_len)) {
    fprintf(stderr, "FAIL [%s]: control encode failed\n", label);
    failed = 1;
    goto cleanup;
  }

  if (stream_len != ctrl_len || memcmp(stream, ctrl, ctrl_len) != 0) {
    fprintf(stderr, "FAIL [%s]: stream_len=%lu != control=%lu "
            "(rejected prefix leaked into encoder?)\n",
            label, (unsigned long)stream_len, (unsigned long)ctrl_len);
    failed = 1;
    goto cleanup;
  }

  dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  if (!dec ||
      !BrotliDecoderAttachDictionary(
          dec, BROTLI_SHARED_DICTIONARY_SERIALIZED, len_a, dict_a) ||
      !DecodeAll(dec, stream, stream_len,
                 decoded, sizeof(decoded), &decoded_len) ||
      decoded_len != sizeof(input) ||
      memcmp(decoded, input, sizeof(input)) != 0) {
    fprintf(stderr, "FAIL [%s]: A-only decode mismatch\n", label);
    failed = 1;
    goto cleanup;
  }

  printf("PASS [%s]\n", label);

cleanup:
  BrotliDecoderDestroyInstance(dec);
  BrotliEncoderDestroyPreparedDictionary(prep_ctrl);
  BrotliEncoderDestroyInstance(enc_ctrl);
  BrotliEncoderDestroyPreparedDictionary(prep_b);
  BrotliEncoderDestroyPreparedDictionary(prep_a);
  BrotliEncoderDestroyInstance(enc);
  free(dict_b);
  free(dict_a);
  return failed;
}

static int TestPrefixOnlySecondDictStillAttaches(void) {
  static const uint8_t words_a[] = "zzzzYYYYxxxxWWWW";
  static const uint8_t prefix_a[] = "QwErTyUiOpAsDfGhJkLzXcVb";
  static const uint8_t prefix_p[] = "MnBvCxZlKjHgFdSaPqWeRtYu";
  size_t len_a = 0;
  size_t len_p = 0;
  uint8_t* dict_a = NULL;
  uint8_t* dict_p = NULL;
  BrotliEncoderPreparedDictionary* prep_a = NULL;
  BrotliEncoderPreparedDictionary* prep_p = NULL;
  BrotliEncoderState* enc = NULL;
  BrotliDecoderState* dec = NULL;
  uint8_t input[128];
  uint8_t stream[2048];
  uint8_t decoded[2048];
  size_t stream_len = 0;
  size_t decoded_len = 0;
  int failed = 0;

  FillInputWithPrefix(input, sizeof(input), prefix_p, 24);
  dict_a = MakeSerializedDict(prefix_a, 24, words_a, &len_a);
  dict_p = MakeSerializedDict(prefix_p, 24, NULL, &len_p);
  enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  prep_a = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_a, dict_a, 11, NULL, NULL, NULL);
  prep_p = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_p, dict_p, 11, NULL, NULL, NULL);
  if (!dict_a || !dict_p || !enc || !prep_a || !prep_p) {
    fprintf(stderr, "FAIL [prefix_only_second]: setup failed\n");
    failed = 1;
    goto cleanup;
  }

  BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY, 11);
  BrotliEncoderSetParameter(enc, BROTLI_PARAM_LGWIN, 22);
  if (!BrotliEncoderAttachPreparedDictionary(enc, prep_a) ||
      !BrotliEncoderAttachPreparedDictionary(enc, prep_p) ||
      !CompressWithEncoder(enc, input, sizeof(input),
                           stream, sizeof(stream), &stream_len)) {
    fprintf(stderr, "FAIL [prefix_only_second]: attach/encode failed\n");
    failed = 1;
    goto cleanup;
  }

  dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  if (!dec ||
      !BrotliDecoderAttachDictionary(
          dec, BROTLI_SHARED_DICTIONARY_SERIALIZED, len_a, dict_a) ||
      !BrotliDecoderAttachDictionary(
          dec, BROTLI_SHARED_DICTIONARY_RAW, 24, prefix_p) ||
      !DecodeAll(dec, stream, stream_len,
                 decoded, sizeof(decoded), &decoded_len) ||
      decoded_len != sizeof(input) ||
      memcmp(decoded, input, sizeof(input)) != 0) {
    fprintf(stderr, "FAIL [prefix_only_second]: decode mismatch\n");
    failed = 1;
    goto cleanup;
  }

  printf("PASS [prefix_only_second]\n");

cleanup:
  BrotliDecoderDestroyInstance(dec);
  BrotliEncoderDestroyPreparedDictionary(prep_p);
  BrotliEncoderDestroyPreparedDictionary(prep_a);
  BrotliEncoderDestroyInstance(enc);
  free(dict_p);
  free(dict_a);
  return failed;
}

static int TestCompoundOverflowPreservesMaxQuality(void) {
  static const uint8_t raw_prefix[] = "0123456789abcdefghijKLMN";
  static const uint8_t extra_prefix[] = "MnBvCxZlKjHgFdSaPqWeRtYu";
  size_t len_p = 0;
  uint8_t* dict_p = NULL;
  BrotliEncoderPreparedDictionary* prep_raw = NULL;
  BrotliEncoderPreparedDictionary* prep_p = NULL;
  BrotliEncoderState* enc = NULL;
  BrotliDecoderState* dec = NULL;
  uint8_t input[128];
  uint8_t stream[2048];
  uint8_t decoded[2048];
  size_t stream_len = 0;
  size_t decoded_len = 0;
  size_t i;
  int failed = 0;

  FillInputWithPrefix(input, sizeof(input), extra_prefix, 24);
  dict_p = MakeSerializedDict(extra_prefix, 24, NULL, &len_p);
  enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  prep_raw = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_RAW, 24, raw_prefix, 11,
      NULL, NULL, NULL);
  prep_p = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_p, dict_p, 5,
      NULL, NULL, NULL);
  if (!dict_p || !enc || !prep_raw || !prep_p) {
    fprintf(stderr, "FAIL [compound_overflow]: setup failed\n");
    failed = 1;
    goto cleanup;
  }

  BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY, 11);
  BrotliEncoderSetParameter(enc, BROTLI_PARAM_LGWIN, 22);
  for (i = 0; i < SHARED_BROTLI_MAX_COMPOUND_DICTS; i++) {
    if (!BrotliEncoderAttachPreparedDictionary(enc, prep_raw)) {
      fprintf(stderr, "FAIL [compound_overflow]: raw attach %lu failed\n",
              (unsigned long)i);
      failed = 1;
      goto cleanup;
    }
  }
  if (BrotliEncoderAttachPreparedDictionary(enc, prep_p)) {
    fprintf(stderr, "FAIL [compound_overflow]: overflow attach succeeded\n");
    failed = 1;
    goto cleanup;
  }
  if (!CompressWithEncoder(enc, input, sizeof(input),
                           stream, sizeof(stream), &stream_len)) {
    fprintf(stderr, "FAIL [compound_overflow]: encode at quality 11 failed "
            "(max_quality mutated?)\n");
    failed = 1;
    goto cleanup;
  }

  dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  if (!dec) {
    fprintf(stderr, "FAIL [compound_overflow]: decoder create failed\n");
    failed = 1;
    goto cleanup;
  }
  for (i = 0; i < SHARED_BROTLI_MAX_COMPOUND_DICTS; i++) {
    if (!BrotliDecoderAttachDictionary(
            dec, BROTLI_SHARED_DICTIONARY_RAW,
            24, raw_prefix)) {
      fprintf(stderr, "FAIL [compound_overflow]: decoder attach %lu failed\n",
              (unsigned long)i);
      failed = 1;
      goto cleanup;
    }
  }
  if (!DecodeAll(dec, stream, stream_len,
                 decoded, sizeof(decoded), &decoded_len) ||
      decoded_len != sizeof(input) ||
      memcmp(decoded, input, sizeof(input)) != 0) {
    fprintf(stderr, "FAIL [compound_overflow]: decode mismatch\n");
    failed = 1;
    goto cleanup;
  }

  printf("PASS [compound_overflow]\n");

cleanup:
  BrotliDecoderDestroyInstance(dec);
  BrotliEncoderDestroyPreparedDictionary(prep_p);
  BrotliEncoderDestroyPreparedDictionary(prep_raw);
  BrotliEncoderDestroyInstance(enc);
  free(dict_p);
  return failed;
}

static int TestPrefixOnlyThenCustomDictAttaches(void) {
  static const uint8_t words_b[] = "qqqqJJJJmmmmNNNN";
  static const uint8_t prefix_p[] = "QwErTyUiOpAsDfGhJkLzXcVb";
  static const uint8_t prefix_b[] = "MnBvCxZlKjHgFdSaPqWeRtYu";
  size_t len_p = 0;
  size_t len_b = 0;
  uint8_t* dict_p = NULL;
  uint8_t* dict_b = NULL;
  BrotliEncoderPreparedDictionary* prep_p = NULL;
  BrotliEncoderPreparedDictionary* prep_b = NULL;
  BrotliEncoderState* enc = NULL;
  BrotliDecoderState* dec = NULL;
  uint8_t input[128];
  uint8_t stream[2048];
  uint8_t decoded[2048];
  size_t stream_len = 0;
  size_t decoded_len = 0;
  int failed = 0;

  memcpy(input, prefix_p, 24);
  FillInputWithPrefix(input + 24, sizeof(input) - 24, prefix_b, 24);
  dict_p = MakeSerializedDict(prefix_p, 24, NULL, &len_p);
  dict_b = MakeSerializedDict(prefix_b, 24, words_b, &len_b);
  enc = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  prep_p = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_p, dict_p, 11, NULL, NULL, NULL);
  prep_b = BrotliEncoderPrepareDictionary(
      BROTLI_SHARED_DICTIONARY_SERIALIZED, len_b, dict_b, 11, NULL, NULL, NULL);
  if (!dict_p || !dict_b || !enc || !prep_p || !prep_b) {
    fprintf(stderr, "FAIL [prefix_then_custom]: setup failed\n");
    failed = 1;
    goto cleanup;
  }

  BrotliEncoderSetParameter(enc, BROTLI_PARAM_QUALITY, 11);
  BrotliEncoderSetParameter(enc, BROTLI_PARAM_LGWIN, 22);
  if (!BrotliEncoderAttachPreparedDictionary(enc, prep_p) ||
      !BrotliEncoderAttachPreparedDictionary(enc, prep_b) ||
      !CompressWithEncoder(enc, input, sizeof(input),
                           stream, sizeof(stream), &stream_len)) {
    fprintf(stderr, "FAIL [prefix_then_custom]: attach/encode failed\n");
    failed = 1;
    goto cleanup;
  }

  dec = BrotliDecoderCreateInstance(NULL, NULL, NULL);
  if (!dec ||
      !BrotliDecoderAttachDictionary(
          dec, BROTLI_SHARED_DICTIONARY_RAW, 24, prefix_p) ||
      !BrotliDecoderAttachDictionary(
          dec, BROTLI_SHARED_DICTIONARY_SERIALIZED, len_b, dict_b) ||
      !DecodeAll(dec, stream, stream_len,
                 decoded, sizeof(decoded), &decoded_len) ||
      decoded_len != sizeof(input) ||
      memcmp(decoded, input, sizeof(input)) != 0) {
    fprintf(stderr, "FAIL [prefix_then_custom]: decode mismatch\n");
    failed = 1;
    goto cleanup;
  }

  printf("PASS [prefix_then_custom]\n");

cleanup:
  BrotliDecoderDestroyInstance(dec);
  BrotliEncoderDestroyPreparedDictionary(prep_b);
  BrotliEncoderDestroyPreparedDictionary(prep_p);
  BrotliEncoderDestroyInstance(enc);
  free(dict_b);
  free(dict_p);
  return failed;
}

int main(void) {
  int failures = 0;
  failures += TestRejectedSecondCustomDict(11, "second_custom_q11");
  failures += TestRejectedSecondCustomDict(5, "second_custom_q5_max_quality");
  failures += TestPrefixOnlySecondDictStillAttaches();
  failures += TestCompoundOverflowPreservesMaxQuality();
  failures += TestPrefixOnlyThenCustomDictAttaches();
  if (failures != 0) {
    fprintf(stderr, "%d test(s) failed\n", failures);
    return 1;
  }
  return 0;
}

#else  /* BROTLI_EXPERIMENTAL */

int main(void) {
  fprintf(stderr, "BROTLI_EXPERIMENTAL is not defined; skipping tests.\n");
  return 0;
}

#endif  /* BROTLI_EXPERIMENTAL */
