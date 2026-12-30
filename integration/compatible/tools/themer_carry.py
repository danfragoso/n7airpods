"""Carry an installed Themer extension over to a replacement resident.

Themer (github.com/ZanuZoss/Themer) extends /Library/resident.hbapp in place: it appends its
relocatable extension after the resident's image span and redirects one app-registration call to
it. Replacing the resident drops that, so the theme is gone until Themer is opened again. This
moves the extension already present in the user's own backup onto the new resident and produces
the bytes Themer's patcher would write. No Themer code is bundled here.
"""

import struct

from wrap_resident_slot import fnv1a32, validate_slot

MARKER = b"THEMER_V10_ICONS_10"
WRAPPER_OFFSET = 0x8EC       # THEMER_EXTENSION_WRAPPER_OFFSET
TARGET_SLOT_OFFSET = 0x2700  # THEMER_EXTENSION_TARGET_SLOT_OFFSET
MAX_BASE_SPAN = 256 * 1024   # Themer's own limit


def _bl_target(image, off):
    a, b = struct.unpack_from("<2H", image, off)
    if a & 0xF800 != 0xF000 or b & 0xD000 != 0xD000:
        return None
    s = a >> 10 & 1
    i1, i2 = 1 ^ (b >> 13 & 1) ^ s, 1 ^ (b >> 11 & 1) ^ s
    imm = s << 24 | i1 << 23 | i2 << 22 | (a & 0x3FF) << 12 | (b & 0x7FF) << 1
    return off + 4 + (imm - (s << 25))


def _encode_bl(off, target):
    delta = target - (off + 4)
    if delta & 1 or not -0x1000000 <= delta <= 0xFFFFFE:
        raise ValueError("registration call is out of range")
    imm = delta & 0x1FFFFFF
    s = imm >> 24 & 1
    j1, j2 = 1 ^ (imm >> 23 & 1) ^ s, 1 ^ (imm >> 22 & 1) ^ s
    return struct.pack("<2H", 0xF000 | s << 10 | imm >> 12 & 0x3FF,
                       0xD000 | j1 << 13 | j2 << 11 | imm >> 1 & 0x7FF)


def _registration_call(image):
    """The unique `ldr r3; bl; ldr r3; str r0,[r3]` Themer hooks: (offset, target)."""
    found = []
    for off in range(2, len(image) - 7, 2):
        before, = struct.unpack_from("<H", image, off - 2)
        after0, after1 = struct.unpack_from("<2H", image, off + 4)
        if before & 0xFF00 == 0x4B00 and after0 & 0xFF00 == 0x4B00 and after1 == 0x6018:
            target = _bl_target(image, off)
            if target is not None and 0 <= target < len(image):
                found.append((off, target))
    if len(found) != 1:
        raise ValueError("app-registration call not found")
    return found[0]


def _parse(raw):
    _, _, image_size, span, count, _ = struct.unpack_from("<6I", raw)
    end = 24 + image_size
    return raw[24:end], span, list(struct.unpack_from(f"<{count}I", raw, end))


def carry_themer(previous, slot):
    """Return `slot`, extended with the Themer V10 extension in `previous` if it has one."""
    old, old_span, old_relocs = _parse(validate_slot(previous)[0])
    if MARKER not in old:
        return slot
    raw, version = validate_slot(slot)
    image, base, relocs = _parse(raw)
    if MARKER in image:
        return slot
    if not version or base > MAX_BASE_SPAN:
        raise ValueError("new resident cannot be extended")

    _, wrapper = _registration_call(old)
    start = wrapper - WRAPPER_OFFSET
    if start <= 0 or start + TARGET_SLOT_OFFSET + 4 > len(old) or old.find(MARKER) < start:
        raise ValueError("unrecognized Themer extension layout")
    ext = bytearray(old[start:])
    ext_relocs = [offset - start for offset in old_relocs if offset >= start]
    if ext_relocs[-1:] != [TARGET_SLOT_OFFSET]:
        raise ValueError("unrecognized Themer extension relocations")

    call, original = _registration_call(image)
    for offset in ext_relocs[:-1]:
        value = struct.unpack_from("<I", ext, offset)[0] - start
        if not 0 <= value <= old_span - start:
            raise ValueError("Themer extension points outside itself")
        struct.pack_into("<I", ext, offset, base + value)
    struct.pack_into("<I", ext, TARGET_SLOT_OFFSET, original | 1)

    out = bytearray(image) + bytes(base - len(image)) + ext
    out[call:call + 4] = _encode_bl(call, base + WRAPPER_OFFSET)
    table = relocs + [base + offset for offset in ext_relocs]
    header = bytearray(raw[:24])
    struct.pack_into("<3I", header, 8, len(out), base + old_span - start, len(table))
    metadata = slot[len(raw):-4]
    body = bytes(header + out) + struct.pack(f"<{len(table)}I", *table) + metadata
    result = body + struct.pack("<I", fnv1a32(body))
    validate_slot(result)
    return result
