import os
from pathlib import Path
import struct
import unittest


ROOT = Path(__file__).resolve().parents[1]
NANOAPPS = Path(os.environ.get("NANOAPPS", ROOT / ".nanoapps"))


class AppMemoryTests(unittest.TestCase):
    def test_app_fits_observed_one_mib_loader_class(self):
        blob = (NANOAPPS / "apps/aap_ctl/build/aap_ctl.hbapp").read_bytes()
        magic, _, _, span, _, alignment = struct.unpack_from("<6I", blob)
        self.assertEqual(magic, 0x314C5248)
        self.assertLessEqual(max(span, len(blob)) + alignment + 256 * 1024, 1024 * 1024)


if __name__ == "__main__":
    unittest.main()
