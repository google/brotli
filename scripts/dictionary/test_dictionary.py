"""Regression tests for the dictionary extraction and validation scripts."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class DictionaryTest(unittest.TestCase):

  def run_script(self, name, directory):
    return subprocess.run(
        [sys.executable, str(Path(__file__).resolve().with_name(name))],
        cwd=directory, capture_output=True, text=True, check=False)

  def test_incomplete_appendix_preserves_output(self):
    with tempfile.TemporaryDirectory() as directory:
      path = Path(directory)
      (path / "rfc7932.txt").write_text("Appendix A.\n      " + "00" * 32 + "\n")
      output = path / "dictionary.bin"
      output.write_bytes(b"previous dictionary")
      result = self.run_script("step-02-rfc-to-bin.py", directory)
      self.assertNotEqual(result.returncode, 0)
      self.assertIn("parsed 32", result.stderr)
      self.assertEqual(output.read_bytes(), b"previous dictionary")

  def test_invalid_dictionary_reports_all_mismatches(self):
    with tempfile.TemporaryDirectory() as directory:
      (Path(directory) / "dictionary.bin").write_bytes(b"truncated")
      result = self.run_script("step-03-validate-bin.py", directory)
      self.assertNotEqual(result.returncode, 0)
      for name in ("CRC32", "MD5", "SHA1", "SHA256"):
        self.assertIn("[ERROR] " + name, result.stdout)


if __name__ == "__main__":
  unittest.main()
