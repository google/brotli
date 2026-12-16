# Copyright 2026 The Brotli Authors. All rights reserved.
#
# Distributed under MIT license.
# See file LICENSE for detail or copy at https://opensource.org/licenses/MIT

"""Test allocation failures in the in-place bundled Python build on Linux."""

import os
import resource
import subprocess
import sys
from pathlib import Path


def check():
  python_dir = Path(__file__).resolve().parents[1]
  sys.path.insert(0, str(python_dir))
  import _brotli
  import brotli

  assert Path(_brotli.__file__).resolve().parent == python_dir
  assert b'/libbrotlienc.so' not in Path('/proc/self/maps').read_bytes()

  # Limit new allocations after loading the interpreter and the input.
  # At quality 11 the encoder needs more than 16 MiB for this input.
  mib = 1024 * 1024
  data = b'x' * (8 * mib)
  pages = int(Path('/proc/self/statm').read_text().split()[0])
  limit = pages * os.sysconf('SC_PAGE_SIZE') + 16 * mib
  resource.setrlimit(resource.RLIMIT_AS, (limit, limit))

  try:
    brotli.compress(data, quality=11)
  except brotli.error as error:
    assert 'encoder failed' in str(error)
  else:
    raise AssertionError('compression unexpectedly succeeded')

  assert brotli.decompress(brotli.compress(b'ok', quality=1)) == b'ok'


if __name__ == '__main__':
  if sys.argv[1:] == ['--child']:
    check()
    print('ok')
  else:
    # Keep the address-space limit in the child and detect exit() in C.
    child = subprocess.run(
        [sys.executable, '-I', __file__, '--child'],
        stdout=subprocess.PIPE,
        check=True,
        timeout=30,
    )
    assert child.stdout.strip() == b'ok'
