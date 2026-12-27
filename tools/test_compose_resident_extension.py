import struct
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from compose_resident_extension import compose_slots, parse_hrl, write_new_file

MAGIC = 0x314C5248
MARKER = b"NANOAPPS_AAP_EXTENSION_V1"


def slot(entry, image, span, relocs, alignment=4):
    header = struct.pack("<6I", MAGIC, entry, len(image), span, len(relocs), alignment)
    return header + image + struct.pack(f"<{len(relocs)}I", *relocs)


class ComposeExtensionTests(unittest.TestCase):
    def setUp(self):
        self.base = slot(4, bytes.fromhex("00bf00bf") + bytes(8), 32, [8])
        extra_image = bytearray(40)
        extra_image[8:8 + len(MARKER)] = MARKER
        self.extension = slot(0, extra_image, 64, [0, 4])

    def test_composes_and_chains_to_previous_entry(self):
        result = compose_slots(self.base, self.extension, 0)
        entry, image_size, span, _, relocs = parse_hrl(result)
        self.assertEqual(relocs, [8, 32, 36])
        self.assertEqual(struct.unpack_from("<I", result, 24 + 32)[0], 5)
        self.assertEqual(entry, 32)
        self.assertEqual(span, 96)
        self.assertEqual(image_size, 72)
        self.assertEqual(result[24:36], self.base[24:36])

    def test_composes_independent_extensions_in_entry_chain(self):
        first = compose_slots(self.base, self.extension, 0)
        other_marker = b"NANOAPPS_LAYOUTS_TEST_V1"
        image = bytearray(40)
        image[8:8 + len(other_marker)] = other_marker
        second_extension = slot(0, image, 64, [0, 4])
        second = compose_slots(first, second_extension, 0, other_marker)
        entry, _, span, _, _ = parse_hrl(second)
        second_start = (parse_hrl(first)[2] + 15) & ~15
        self.assertEqual(entry, second_start)
        self.assertEqual(struct.unpack_from("<I", second, 24 + second_start)[0],
                         parse_hrl(first)[0] | 1)
        self.assertEqual(span, second_start + 64)

    def test_refuses_duplicate_extension_marker(self):
        base_image = bytearray(self.base[24:36])
        base_image[:len(MARKER)] = MARKER
        base = slot(4, base_image, 32, [8])
        with self.assertRaisesRegex(ValueError, "already contains"):
            compose_slots(base, self.extension, 0)

    def test_requires_zero_original_entry_placeholder(self):
        image = bytearray(self.extension[24:64])
        struct.pack_into("<I", image, 0, 4)
        extension = slot(0, image, 64, [0, 4])
        with self.assertRaisesRegex(ValueError, "zero placeholder"):
            compose_slots(self.base, extension, 0)

    def test_output_is_not_replaced_if_created_during_publication(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "candidate"

            def other_writer(temp_path, destination):
                destination.write_bytes(b"other writer")
                raise FileExistsError(str(destination))

            with patch("compose_resident_extension.os.link", side_effect=other_writer):
                with self.assertRaises(FileExistsError):
                    write_new_file(output, b"candidate")
            self.assertEqual(output.read_bytes(), b"other writer")
            self.assertEqual(list(Path(directory).iterdir()), [output])

    def test_output_is_created_without_replacing_existing_file(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "candidate"
            write_new_file(output, b"candidate")
            with self.assertRaises(FileExistsError):
                write_new_file(output, b"replacement")
            self.assertEqual(output.read_bytes(), b"candidate")
            self.assertEqual(list(Path(directory).iterdir()), [output])


if __name__ == "__main__":
    unittest.main()
