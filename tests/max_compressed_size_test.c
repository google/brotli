/* Copyright 2026 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* Checks that BrotliEncoderMaxCompressedSize is an upper bound for streaming
   compression of incompressible input, with and without stream offset. */

#include <stdio.h>
#include <stdlib.h>

#include <brotli/encode.h>

static uint32_t rng_state = 12345;

static uint8_t NextByte(void) {
  rng_state = rng_state * 1103515245u + 12345u;
  return (uint8_t)(rng_state >> 24);
}

/* Compresses |input| with an output buffer of exactly
   BrotliEncoderMaxCompressedSize(|input_size|) bytes.
   Returns 1 if the whole stream fits. */
static int FitsInBound(const uint8_t* input, size_t input_size, int quality,
                       int lgwin, uint32_t stream_offset, uint8_t* output) {
  BrotliEncoderState* s = BrotliEncoderCreateInstance(0, 0, 0);
  size_t bound = BrotliEncoderMaxCompressedSize(input_size);
  size_t available_in = input_size;
  const uint8_t* next_in = input;
  size_t available_out = bound;
  uint8_t* next_out = output;
  size_t total_out = 0;
  int ok;
  if (!s) return 0;
  BrotliEncoderSetParameter(s, BROTLI_PARAM_QUALITY, (uint32_t)quality);
  BrotliEncoderSetParameter(s, BROTLI_PARAM_LGWIN, (uint32_t)lgwin);
  BrotliEncoderSetParameter(s, BROTLI_PARAM_STREAM_OFFSET, stream_offset);
  ok = BrotliEncoderCompressStream(s, BROTLI_OPERATION_FINISH, &available_in,
      &next_in, &available_out, &next_out, &total_out);
  ok = ok && BrotliEncoderIsFinished(s) && (total_out <= bound);
  BrotliEncoderDestroyInstance(s);
  if (!ok) {
    fprintf(stderr, "FAIL: input_size=%lu quality=%d lgwin=%d "
        "stream_offset=%lu bound=%lu\n", (unsigned long)input_size, quality,
        lgwin, (unsigned long)stream_offset, (unsigned long)bound);
  }
  return ok;
}

int main(void) {
  static const size_t kSizes[] = {1, 2, 3, 4, 5, 17, 100, 16383, 16384, 16387,
                                  70000};
  static const int kQualities[] = {2, 5, 9, 11};
  static const int kWindows[] = {10, 16, 22, 24};
  static const uint32_t kOffsets[] = {0, 1, 2, 1000};
  const size_t max_size = 70000;
  uint8_t* input = (uint8_t*)malloc(max_size);
  uint8_t* output =
      (uint8_t*)malloc(BrotliEncoderMaxCompressedSize(max_size));
  size_t si, qi, wi, oi, i;
  int failures = 0;
  if (!input || !output) return 1;

  for (si = 0; si < sizeof(kSizes) / sizeof(kSizes[0]); ++si) {
    size_t size = kSizes[si];
    for (qi = 0; qi < sizeof(kQualities) / sizeof(kQualities[0]); ++qi) {
      for (wi = 0; wi < sizeof(kWindows) / sizeof(kWindows[0]); ++wi) {
        for (oi = 0; oi < sizeof(kOffsets) / sizeof(kOffsets[0]); ++oi) {
          for (i = 0; i < size; ++i) input[i] = NextByte();
          if (!FitsInBound(input, size, kQualities[qi], kWindows[wi],
                           kOffsets[oi], output)) {
            failures++;
          }
        }
      }
    }
  }

  free(input);
  free(output);
  if (failures) {
    fprintf(stderr, "%d case(s) exceeded BrotliEncoderMaxCompressedSize\n",
            failures);
    return 1;
  }
  return 0;
}
