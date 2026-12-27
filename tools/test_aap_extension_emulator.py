#!/usr/bin/env python3
"""Emulate an AirPods extension built with EXTRA_CFLAGS=-fno-inline."""

import os
from pathlib import Path
import struct
import subprocess
import unittest

if "AAP_EXTENSION_BUILD" in os.environ:
    from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_MODE_THUMB
    from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0,
                                   UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                                   UC_ARM_REG_SP)

BUILD = Path(os.environ["AAP_EXTENSION_BUILD"]) if "AAP_EXTENSION_BUILD" in os.environ else None
BASE = 0x09000000
STACK = 0x09F00000
STOP = 0x09E00000
DISPATCH = 0x087CB9DC + 0x190
LEGACY_SLOTS = (200, 216)
STATE_SIZE = 436
STATE_POLL_OFFSET = 64
SHARED_MAGIC = 0x48534248
AAP_MAGIC = 0x32504141
AAP_SERVICE = 0x41504141


class ExtensionMachine:
    def __init__(self):
        image = (BUILD / "aap_extension.hbapp").read_bytes()
        _, _, image_size, span, count, _ = struct.unpack_from("<6I", image)
        loaded = bytearray(span)
        loaded[:image_size] = image[24:24 + image_size]
        for (offset,) in struct.iter_unpack("<I", image[24 + image_size:]):
            value = struct.unpack_from("<I", loaded, offset)[0]
            struct.pack_into("<I", loaded, offset, value + BASE)
        assert count * 4 == len(image) - 24 - image_size
        output = subprocess.check_output(
            ["arm-none-eabi-nm", "-n", str(BUILD / "aap_extension.reloc.elf")],
            text=True,
        )
        self.symbols = {
            parts[2]: int(parts[0], 16)
            for line in output.splitlines()
            if len(parts := line.split()) == 3
        }
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.mem_map(BASE, 0x10000)
        self.uc.mem_write(BASE, bytes(loaded))
        self.uc.mem_map(STACK, 0x10000)
        self.uc.mem_map(DISPATCH & ~0xFFF, 0x1000)
        self.handlers = {}
        self.uc.hook_add(UC_HOOK_CODE, self.on_code)

    def addr(self, symbol):
        return BASE + (self.symbols[symbol] & ~1)

    def word(self, address, value=None):
        if value is not None:
            self.uc.mem_write(address, struct.pack("<I", value))
        return struct.unpack("<I", self.uc.mem_read(address, 4))[0]

    def intercept(self, symbol, callback):
        self.handlers[self.addr(symbol)] = callback

    def on_code(self, uc, address, _size, _data):
        if address in self.handlers:
            value = self.handlers[address]()
            uc.reg_write(UC_ARM_REG_R0, value)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def call(self, symbol, *args):
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3), args):
            self.uc.reg_write(reg, value)
        self.uc.reg_write(UC_ARM_REG_SP, STACK + 0x8000)
        self.uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.uc.emu_start(self.addr(symbol) | 1, STOP, count=100000)
        return self.uc.reg_read(UC_ARM_REG_R0)


@unittest.skipUnless(BUILD, "set AAP_EXTENSION_BUILD to a -fno-inline extension build")
class ExtensionSafetyTests(unittest.TestCase):
    def setUp(self):
        self.m = ExtensionMachine()

    def test_shared_scan_stays_inside_image_and_accepts_last_complete_prefix(self):
        m = self.m
        page = 0x09800000
        m.uc.mem_map(page, 0x1000)
        base = page + 0xFC0
        m.word(base + 48, 0x48534248)
        m.word(base + 52, 2)
        self.assertEqual(m.call("find_shared", base, 64), 0)
        m.word(base + 48, 0)
        m.word(base + 28, 0x48534248)
        m.word(base + 32, 2)
        m.word(base + 60, 0x08001001)
        self.assertEqual(m.call("find_shared", base, 64), base + 28)
        self.assertEqual(m.call("find_shared", base, 35), 0)

    def legacy_fixture(self, slot, abi=11):
        m = self.m
        image, shared, state = 0x09800000, 0x09800100, 0x09800400
        original_entry, prior_trace = 0x08001001, 0x08002001
        m.uc.mem_map(image, 0x1000)
        m.uc.mem_map(original_entry & ~0xFFF, 0x2000)
        m.word(m.addr("aap_original_entry"), original_entry)
        m.handlers[original_entry & ~1] = lambda: 0
        m.handlers[prior_trace & ~1] = lambda: 0
        m.word(shared, SHARED_MAGIC)
        m.word(shared + 4, 2)
        m.word(shared + 32, prior_trace)
        m.word(shared + slot, AAP_MAGIC)
        m.word(shared + slot + 4, state)
        m.word(state, AAP_MAGIC)
        m.word(state + 4, abi)
        m.word(state + 8, STATE_SIZE)
        m.word(state + STATE_POLL_OFFSET, image + 0x801)
        m.word(DISPATCH, 0x08003001)
        return image, shared, state, prior_trace

    def test_existing_legacy_transport_is_bridged_without_new_hooks(self):
        for slot in LEGACY_SLOTS:
            with self.subTest(slot=slot):
                self.setUp()
                m = self.m
                image, shared, state, prior_trace = self.legacy_fixture(slot)
                self.assertNotIn("hb_aap_init", m.symbols)
                m.call("payload_entry", image, 0x1000, 123)
                self.assertEqual(m.word(DISPATCH), 0x08003001)
                self.assertNotEqual(m.word(shared + 32), prior_trace)
                tag, result = image + 0xA00, image + 0xB00
                m.uc.mem_write(tag, b"HBXQRY  \0")
                m.call("aap_trace_proxy", tag, AAP_SERVICE, result)
                self.assertEqual(tuple(m.word(result + offset) for offset in (0, 4, 8, 12)),
                                 (0x51584248, 1, 16, state))

    def test_incompatible_legacy_transport_is_not_replaced(self):
        m = self.m
        image, shared, _, prior_trace = self.legacy_fixture(LEGACY_SLOTS[1], abi=12)
        m.call("payload_entry", image, 0x1000, 123)
        self.assertEqual(m.word(shared + 32), prior_trace)
        self.assertEqual(m.word(DISPATCH), 0x08003001)

    def test_legacy_bridge_forwards_other_queries_and_traces(self):
        m = self.m
        image, shared, _, prior_trace = self.legacy_fixture(LEGACY_SLOTS[1])
        snapshot_service = 0x50414E53
        snapshot_pointer = image + 0xD00
        m.word(shared + 224, 0x11112222)
        received = []

        def previous_trace():
            service = m.uc.reg_read(UC_ARM_REG_R1)
            received.append(service)
            if service == snapshot_service:
                address = m.uc.reg_read(UC_ARM_REG_R2)
                m.uc.mem_write(address, struct.pack("<4I", 0x51584248, 1, 16, snapshot_pointer))
            return 0

        m.handlers[prior_trace & ~1] = previous_trace
        m.call("payload_entry", image, 0x1000, 123)
        tag, result = image + 0xA00, image + 0xB00
        m.uc.mem_write(tag, b"HBXQRY  \0")
        m.call("aap_trace_proxy", tag, snapshot_service, result)
        self.assertIn(snapshot_service, received)
        self.assertEqual(m.word(result + 12), snapshot_pointer)
        m.uc.mem_write(tag, b"TRACE   \0")
        m.call("aap_trace_proxy", tag, 42, 0)
        self.assertIn(42, received)
        self.assertEqual(m.word(shared + 224), 0x11112222)

    def test_unrecognized_resident_does_not_start_a_transport(self):
        m = self.m
        image, shared, _, prior_trace = self.legacy_fixture(LEGACY_SLOTS[1])
        m.word(shared + LEGACY_SLOTS[1], 0)
        self.assertNotIn("hb_aap_init", m.symbols)
        m.call("payload_entry", image, 0x1000, 123)
        self.assertEqual(m.word(DISPATCH), 0x08003001)
        self.assertEqual(m.word(shared + 32), prior_trace)

    def test_invalid_or_conflicting_legacy_state_is_not_published(self):
        for invalid in ("outside", "unaligned", "poll", "conflict"):
            with self.subTest(invalid=invalid):
                self.setUp()
                m = self.m
                image, shared, state, prior_trace = self.legacy_fixture(LEGACY_SLOTS[1])
                if invalid == "outside":
                    m.word(shared + LEGACY_SLOTS[1] + 4, image + 0x1000)
                elif invalid == "unaligned":
                    m.word(shared + LEGACY_SLOTS[1] + 4, state + 1)
                elif invalid == "poll":
                    m.word(state + STATE_POLL_OFFSET, 0x08003001)
                else:
                    other = image + 0x600
                    m.uc.mem_write(other, bytes(m.uc.mem_read(state, STATE_SIZE)))
                    m.word(shared + LEGACY_SLOTS[0], AAP_MAGIC)
                    m.word(shared + LEGACY_SLOTS[0] + 4, other)
                m.call("payload_entry", image, 0x1000, 123)
                self.assertEqual(m.word(shared + 32), prior_trace)
                self.assertEqual(m.word(DISPATCH), 0x08003001)

    def test_legacy_scan_does_not_read_beyond_short_image(self):
        m = self.m
        image, shared, _, prior_trace = self.legacy_fixture(LEGACY_SLOTS[1])
        out_of_bounds = []

        def on_read(_uc, _access, address, _size, _value, _data):
            if image + 0x180 <= address < image + 0x1000:
                out_of_bounds.append(address)

        m.uc.hook_add(UC_HOOK_MEM_READ, on_read)
        m.call("payload_entry", image, 0x180, 123)
        self.assertEqual(out_of_bounds, [])
        self.assertEqual(m.word(shared + 32), prior_trace)

    def test_existing_query_service_is_left_unchanged(self):
        m = self.m
        image, shared, state, prior_trace = self.legacy_fixture(LEGACY_SLOTS[1])
        def existing_query():
            if m.uc.reg_read(UC_ARM_REG_R1) == AAP_SERVICE:
                address = m.uc.reg_read(UC_ARM_REG_R2)
                m.uc.mem_write(address, struct.pack("<4I", 0x51584248, 1, 16, state))
            return 0

        m.handlers[prior_trace & ~1] = existing_query
        m.call("payload_entry", image, 0x1000, 123)
        self.assertEqual(m.word(shared + 32), prior_trace)
        self.assertEqual(m.word(DISPATCH), 0x08003001)


if __name__ == "__main__":
    unittest.main()
