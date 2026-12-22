import random
import unittest

import brotli


class DictionaryTest(unittest.TestCase):
  def setUp(self):
    rng = random.Random(1052)
    self.dictionary = bytes(rng.randrange(256) for _ in range(4096))
    self.data = b"prefix example\n" + self.dictionary[211:1649] + b"\nend\n"

  def test_one_shot_raw_dictionary(self):
    baseline = brotli.compress(self.data, quality=8)
    encoded = brotli.compress(self.data, quality=8, dictionary=self.dictionary)
    self.assertLess(len(encoded), len(baseline))
    self.assertEqual(
        brotli.decompress(encoded, dictionary=self.dictionary), self.data
    )

  def test_empty_dictionary_keeps_default_behavior(self):
    baseline = brotli.compress(self.data, quality=8)
    self.assertEqual(brotli.compress(self.data, quality=8, dictionary=None),
                     baseline)
    self.assertEqual(brotli.compress(self.data, quality=8, dictionary=b""),
                     baseline)
    self.assertEqual(brotli.decompress(baseline, dictionary=b""), self.data)
    enc = brotli.Compressor(quality=8, dictionary=b"")
    self.assertEqual(enc.process(self.data) + enc.finish(), baseline)
    dec = brotli.Decompressor(dictionary=b"")
    self.assertEqual(dec.process(baseline), self.data)
    self.assertTrue(dec.is_finished())

  def test_invalid_dictionary_type(self):
    baseline = brotli.compress(self.data)
    for fn, args in [
        (brotli.Compressor, ()),
        (brotli.Decompressor, ()),
        (brotli.compress, (self.data,)),
        (brotli.decompress, (baseline,)),
    ]:
      with self.subTest(fn=fn):
        with self.assertRaises(TypeError):
          fn(*args, dictionary="not bytes")

  def test_reinitialization_preserves_attached_dictionary(self):
    enc = brotli.Compressor(quality=8, dictionary=self.dictionary)
    with self.assertRaises(brotli.error):
      enc.__init__()
    encoded = enc.process(self.data) + enc.finish()
    dec = brotli.Decompressor(dictionary=self.dictionary)
    with self.assertRaises(brotli.error):
      dec.__init__(dictionary=b"other dictionary")
    self.assertEqual(dec.process(encoded), self.data)
    self.assertTrue(dec.is_finished())

    plain = brotli.Compressor(quality=8)
    with self.assertRaises(brotli.error):
      plain.__init__(dictionary=self.dictionary)
    self.assertEqual(brotli.decompress(plain.process(self.data) + plain.finish()),
                     self.data)

  def test_streaming_retains_dictionary_bytes(self):
    mutable = bytearray(self.dictionary)
    enc = brotli.Compressor(quality=8, dictionary=mutable)
    mutable[:] = bytes(len(mutable))
    del mutable

    encoded = enc.process(self.data[:131])
    encoded += enc.process(self.data[131:]) + enc.finish()
    mutable = bytearray(self.dictionary)
    dec = brotli.Decompressor(dictionary=mutable)
    mutable[:] = bytes(len(mutable))
    del mutable

    actual = b"".join(
        dec.process(encoded[i:i + 7]) for i in range(0, len(encoded), 7)
    )
    self.assertEqual(actual, self.data)
    self.assertTrue(dec.is_finished())


if __name__ == "__main__":
  unittest.main()
