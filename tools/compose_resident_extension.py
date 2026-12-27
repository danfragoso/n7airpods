#!/usr/bin/env python3
"""Compose a relocatable extension into an existing checksummed resident image."""

import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

HEADER_SIZE = 24
HRL1_MAGIC = 0x314C5248
HBVR_MAGIC = 0x52564248
MAX_SPAN = 1024 * 1024
MARKER = b"NANOAPPS_AAP_EXTENSION_V1"


def parse_hrl(data):
    if len(data) < HEADER_SIZE:
        raise ValueError("short HRL1 slot")
    magic, entry, image_size, span, count, alignment = struct.unpack_from("<6I", data)
    if (magic != HRL1_MAGIC or image_size < 4 or image_size > span or
            span > MAX_SPAN or entry >= image_size or entry & 1 or
            not alignment or alignment > 32 or alignment & (alignment - 1) or
            len(data) != HEADER_SIZE + image_size + count * 4):
        raise ValueError("invalid HRL1 image or size")
    offsets = list(struct.unpack_from(f"<{count}I", data, HEADER_SIZE + image_size))
    prior = -4
    for offset in offsets:
        if offset & 3 or offset > image_size - 4 or offset < prior + 4:
            raise ValueError("invalid HRL1 relocation table")
        prior = offset
    return entry, image_size, span, alignment, offsets


def compose_slots(base, extension, entry_relocation, marker=MARKER):
    base_entry, base_image_size, base_span, base_alignment, base_relocs = parse_hrl(base)
    _, extra_image_size, extra_span, extra_alignment, extra_relocs = parse_hrl(extension)
    base_image = base[HEADER_SIZE:HEADER_SIZE + base_image_size]
    extra_image = extension[HEADER_SIZE:HEADER_SIZE + extra_image_size]

    marker_offset = extra_image.find(marker)
    if marker_offset < 0 or extra_image.find(marker, marker_offset + 1) >= 0:
        raise ValueError("extension marker must occur exactly once")
    if marker in base_image:
        raise ValueError("resident already contains this extension marker")

    extension_alignment = max(extra_alignment, 4)
    extension_start = (base_span + extension_alignment - 1) & ~(extension_alignment - 1)
    if extension_start > MAX_SPAN or extra_span > MAX_SPAN - extension_start:
        raise ValueError("composed resident exceeds the image-span limit")

    found_entry_relocation = False
    extra_words = []
    for offset in extra_relocs:
        value = struct.unpack_from("<I", extension, HEADER_SIZE + offset)[0]
        if offset == entry_relocation:
            if value:
                raise ValueError("original-entry relocation must be a zero placeholder")
            value = base_entry | 1
            found_entry_relocation = True
        elif value > extra_span:
            raise ValueError("extension relocation points outside its image span")
        else:
            value += extension_start
        extra_words.append((extension_start + offset, value))
    if not found_entry_relocation:
        raise ValueError("original-entry relocation is missing")

    image_size = extension_start + extra_image_size
    span = extension_start + extra_span
    relocations = base_relocs + [offset for offset, _ in extra_words]
    alignment = max(base_alignment, extension_alignment)
    header = struct.pack("<6I", HRL1_MAGIC, extension_start + struct.unpack_from("<I", extension, 4)[0],
                         image_size, span, len(relocations), alignment)
    image = bytearray(image_size)
    image[:base_image_size] = base_image
    image[extension_start:extension_start + extra_image_size] = extra_image
    for offset, value in extra_words:
        struct.pack_into("<I", image, offset, value)
    relocation_table = struct.pack(f"<{len(relocations)}I", *relocations)
    return header + image + relocation_table


def symbol_offset(elf_path, symbol):
    nm = shutil.which("arm-none-eabi-nm")
    if not nm:
        raise RuntimeError("arm-none-eabi-nm is required to locate the entry-chain relocation")
    output = subprocess.check_output([nm, "-n", str(elf_path)], text=True)
    matches = [int(parts[0], 16) for line in output.splitlines()
               if len(parts := line.split()) >= 3 and parts[-1] == symbol]
    if len(matches) != 1:
        raise ValueError(f"expected exactly one {symbol} symbol in {elf_path}")
    return matches[0]


def write_new_file(path, data):
    """Publish a complete file without replacing an existing destination."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as handle:
            temp_path = Path(handle.name)
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.link(temp_path, path)
    finally:
        if temp_path is not None:
            temp_path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nanoapps", type=Path, required=True,
                        help="NanoApps checkout containing tools/wrap_resident_slot.py")
    parser.add_argument("--base-resident", type=Path, required=True,
                        help="exact checksummed resident image to compose")
    parser.add_argument("--extension", type=Path, required=True,
                        help="raw relocatable extension .hbapp")
    parser.add_argument("--extension-elf", type=Path, required=True,
                        help="extension ELF used to locate aap_original_entry")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    if args.output.exists() or args.output.is_symlink():
        raise SystemExit(f"output already exists: {args.output}")

    sys.path.insert(0, str(args.nanoapps / "tools"))
    from runtime_compat import ABI, FIRMWARE
    from wrap_resident_slot import fnv1a32, validate_slot, wrap_slot

    base_raw, base_version = validate_slot(args.base_resident.read_bytes())
    extension_wrapped = wrap_slot(args.extension.read_bytes(), 1)
    extension_raw, _ = validate_slot(extension_wrapped)
    entry_offset = symbol_offset(args.extension_elf, "aap_original_entry")
    composed_raw = compose_slots(base_raw, extension_raw, entry_offset)

    if base_version:
        body = composed_raw + struct.pack("<4I", HBVR_MAGIC, ABI, FIRMWARE, base_version)
    else:
        body = composed_raw
    output = body + struct.pack("<I", fnv1a32(body))
    validate_slot(output)

    write_new_file(args.output, output)
    print(f"composed {args.output}: {len(output)} bytes, resident_version={base_version}")


if __name__ == "__main__":
    main()
