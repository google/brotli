/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Checks that the encoder accepts more data after a metadata block that is
   followed by a flush, for any split of the metadata between output buffers. */

#include <stdio.h>
#include <string.h>

#include <brotli/decode.h>
#include <brotli/encode.h>

#define TEXT_SIZE 1260
#define MAX_METADATA_SIZE 40
#define BUFFER_SIZE 8192

static uint8_t text[TEXT_SIZE];
static uint8_t metadata[MAX_METADATA_SIZE];
static uint8_t encoded[BUFFER_SIZE];
static uint8_t decoded[BUFFER_SIZE];

/* Runs one operation to completion, with at most |room| bytes of output space
   per call. */
static BROTLI_BOOL Run(BrotliEncoderState* s, BrotliEncoderOperation op,
    const uint8_t* input, size_t input_size, size_t room, size_t* pos) {
  do {
    size_t available_out = room;
    uint8_t* next_out = encoded + *pos;
    if (BUFFER_SIZE - *pos < room) return BROTLI_FALSE;
    if (!BrotliEncoderCompressStream(s, op, &input_size, &input,
        &available_out, &next_out, NULL)) {
      return BROTLI_FALSE;
    }
    *pos += room - available_out;
  } while (input_size != 0 || BrotliEncoderHasMoreOutput(s));
  return BROTLI_TRUE;
}

static BROTLI_BOOL Check(int quality, size_t metadata_size, size_t room) {
  const size_t kTextRoom = 4096;
  size_t pos = 0;
  size_t decoded_size = BUFFER_SIZE;
  BROTLI_BOOL ok;
  BrotliEncoderState* s = BrotliEncoderCreateInstance(NULL, NULL, NULL);
  if (!s) return BROTLI_FALSE;
  ok = BrotliEncoderSetParameter(s, BROTLI_PARAM_QUALITY, (uint32_t)quality) &&
      Run(s, BROTLI_OPERATION_EMIT_METADATA, metadata, metadata_size, room,
          &pos) &&
      Run(s, BROTLI_OPERATION_FLUSH, text, TEXT_SIZE, kTextRoom, &pos) &&
      Run(s, BROTLI_OPERATION_FINISH, text, TEXT_SIZE, kTextRoom, &pos);
  BrotliEncoderDestroyInstance(s);
  return ok &&
      BrotliDecoderDecompress(pos, encoded, &decoded_size, decoded) ==
          BROTLI_DECODER_RESULT_SUCCESS &&
      decoded_size == 2 * TEXT_SIZE &&
      memcmp(decoded, text, TEXT_SIZE) == 0 &&
      memcmp(decoded + TEXT_SIZE, text, TEXT_SIZE) == 0;
}

int main(void) {
  static const char kSample[] = "The quick brown fox jumps over the lazy dog. ";
  int failures = 0;
  int quality;
  size_t i;
  /* Compressible, so that flushed blocks do not end on a byte boundary. */
  for (i = 0; i < TEXT_SIZE; ++i) {
    text[i] = (uint8_t)kSample[(i * i / 97 + i) % (sizeof(kSample) - 1)];
  }
  memset(metadata, 'm', sizeof(metadata));
  for (quality = BROTLI_MIN_QUALITY; quality <= BROTLI_MAX_QUALITY; ++quality) {
    for (i = 0; i <= MAX_METADATA_SIZE; ++i) {
      if (!Check(quality, i, 1) || !Check(quality, i, 64)) {
        fprintf(stderr, "failed: quality %d, metadata size %d\n", quality,
                (int)i);
        failures++;
      }
    }
  }
  return failures ? 1 : 0;
}
