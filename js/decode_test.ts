/* Copyright 2023 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

import 'jasmine';

import {brotliDecode} from './decode';

function bytesToString(bytes: Int8Array): string {
  const chars: number[] = new Uint16Array(bytes) as unknown as number[];
  return String.fromCharCode.apply(null, chars);
}

function stringToBytes(str: string): Int8Array {
  const out = new Int8Array(str.length);
  for (let i = 0; i < str.length; ++i) out[i] = str.charCodeAt(i);
  return out;
}

describe('DecodeTest', () => {
  it('testMetadata', () => {
    expect('').toEqual(
        bytesToString(brotliDecode(Int8Array.from([1, 11, 0, 42, 3]))));
  });

  it('testCompoundDictionary', () => {
    const txt = 'kot lomom kolol slona\n';
    const dictionary = stringToBytes(txt);
    const compressed =
        [0xa1, 0xa8, 0x00, 0xc0, 0x2f, 0x01, 0x10, 0xc4, 0x44, 0x09, 0x00];
    expect(txt.length).toEqual(compressed.length * 2);
    const options = {'customDictionary': dictionary};
    expect(txt).toEqual(
        bytesToString(brotliDecode(Int8Array.from(compressed), options)));
  });

  it('testLargeWindow', () => {
    const cases: Array<{text: string; compressed: number[]}> = [
      {
        text: 'large window 10',
        compressed: [
          17, 10, 28, 0, 2, 108, 97, 114, 103, 101, 32, 119, 105, 110, 100, 111,
          119, 32, 49, 48, 3,
        ],
      },
      {
        text: 'large window 25',
        compressed: [
          17, 25, 28, 0, 2, 108, 97, 114, 103, 101, 32, 119, 105, 110, 100, 111,
          119, 32, 50, 53, 3,
        ],
      },
      {
        text: 'large window 30',
        compressed: [
          17, 30, 28, 0, 2, 108, 97, 114, 103, 101, 32, 119, 105, 110, 100, 111,
          119, 32, 51, 48, 3,
        ],
      },
    ];
    for (const testCase of cases) {
      const actual = brotliDecode(
          Int8Array.from(testCase.compressed), {largeWindow: true});
      expect(bytesToString(actual)).toEqual(testCase.text);
    }

    // Stream with backreferences and WBITS=30 (68544 decoded bytes).
    const backreferenceCompressed = Int8Array.from([
      17, 94, 253, 46, 4, 0, 25, 156, 215, 215, 210, 193, 8, 184, 1, 142, 23, 3,
      163, 119, 6, 2, 32, 24, 65, 49, 156, 32, 41, 58, 203, 139, 178, 170, 155,
      182, 235, 135, 113, 154, 151, 117, 219, 143, 243, 186, 159, 247, 251, 25,
      150, 227, 5, 81, 146, 21, 85, 211, 13, 211, 178, 29, 215, 243, 131, 48,
      138, 147, 20, 8,
    ]);
    const pattern = stringToBytes(
        '0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ\n');
    const decoded =
        brotliDecode(backreferenceCompressed, {largeWindow: true});
    expect(decoded.length).toEqual(pattern.length * 1088);
    for (let i = 0; i < decoded.length; ++i) {
      if (decoded[i] !== pattern[i % pattern.length]) {
        fail(`mismatch at byte ${i}`);
        break;
      }
    }

    // Ordinary non-large-window stream still decodes with largeWindow enabled.
    expect(bytesToString(brotliDecode(
               Int8Array.from([1, 11, 0, 42, 3]), {largeWindow: true})))
        .toEqual('');
  });

  it('testLargeWindowDisabledByDefault', () => {
    const compressed = Int8Array.from([
      17, 30, 28, 0, 2, 108, 97, 114, 103, 101, 32, 119, 105, 110, 100, 111,
      119, 32, 51, 48, 3,
    ]);
    expect(() => brotliDecode(compressed))
        .toThrowError('Brotli error code: -11');
    expect(() => brotliDecode(compressed, {largeWindow: false}))
        .toThrowError('Brotli error code: -11');

    // Enabling largeWindow on one call must not affect subsequent calls.
    expect(bytesToString(brotliDecode(compressed, {largeWindow: true})))
        .toEqual('large window 30');
    expect(() => brotliDecode(compressed))
        .toThrowError('Brotli error code: -11');
  });

  it('testLargeWindowInvalidStreams', () => {
    const invalidHeaders: number[][] = [
      // WBITS = 9 (< 10)
      [17, 9, 28, 0, 2, 108, 97, 114, 103, 101, 3],
      // WBITS = 31 (> 30)
      [17, 31, 28, 0, 2, 108, 97, 114, 103, 101, 3],
      // Reserved bit set in large-window header (0x91 instead of 0x11)
      [0x91, 30, 28, 0, 2, 108, 97, 114, 103, 101, 3],
    ];
    for (const stream of invalidHeaders) {
      expect(() => brotliDecode(Int8Array.from(stream), {largeWindow: true}))
          .toThrowError('Brotli error code: -11');
    }

    // Truncated large-window stream.
    expect(() => brotliDecode(Int8Array.from([17, 30]), {largeWindow: true}))
        .toThrow();
  });
});
