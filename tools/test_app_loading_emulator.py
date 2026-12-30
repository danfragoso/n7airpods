"""Opening an app that is too big for the free memory, in the built resident with the firmware's heap mocked."""

import os
import struct
import unittest

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_SP

if __package__:
    from .test_stock_volume_emulator import STOP, Machine
else:
    from test_stock_volume_emulator import STOP, Machine

LOCK, UNLOCK, IN_USE_MIN, ERASE = 0x08406D84, 0x08406D96, 0x084048AE, 0x080BCA6C
POOL_PTR, POOL, POOL_VTABLE, BUF_VTABLE = 0x08810810, 0x088E5000, 0x087A2C88, 0x087E8CF0
CHUNK, BLOCK, NODES = 0x153860, 0x153868, 0x088E9000
HEAP, ARENA = 0x0A100000, 0x0BA00000
MOCKED = ("hb_fs_size", "hb_fs_size_at", "hb_fs_read_at", "hb_fs_read_chunked", "hb_os_heap_free",
          "hb_os_heap_largest", "hb_os_alloc", "hb_silver_push_screen_id", "hb_icache_invalidate", "hb_trace_log",
          LOCK, UNLOCK, IN_USE_MIN, ERASE)
KIB, MIB = 1024, 1024 * 1024
THEMER = 0x3B51F4


@unittest.skipUnless(os.environ.get("NANOAPPS"), "set NANOAPPS to the built compatible checkout")
class AppLoadingTests(unittest.TestCase):
    def start(self, runs=(4, 2, 3, 4), free=2_300_000, largest=2_000_000, count=18, in_use=0):
        m = self.m = Machine()
        m.uc.mem_map(0x0A000000, 0x02000000)
        self.free, self.largest, self.in_use = free, largest, in_use
        self.log, self.erased = [], []
        self.nodes = {}
        blocks, base = [], HEAP
        for run in runs:
            blocks += [base + i * BLOCK for i in range(run)]
            base += run * BLOCK + 0x40000
        for i, mem in enumerate(blocks):
            node = NODES + i * 0x100
            self.nodes[node] = mem + 8
            m.word(mem, BLOCK | (i & 2))
            m.word(node + 12, node + 0x20)
            m.word(node + 0x20, BUF_VTABLE)
            m.word(node + 0x24, node + 0x40)
            m.word(node + 0x44, mem + 8)
        order = list(self.nodes)
        order = order[1::2] + order[0::2]               # the firmware's list is in no particular order
        ring = [POOL + 4] + order
        for a, b in zip(ring, ring[1:] + ring[:1]):
            m.word(a + 4, b)
            m.word(b + 8, a)
        m.word(POOL_PTR, POOL)
        m.word(POOL, POOL_VTABLE)
        m.word(POOL + 20, len(order))
        m.word(POOL + 68, CHUNK)
        m.word(POOL + 72, count)
        m.word(m.addr("hb_shared"), m.addr("s_shared"))
        m.uc.mem_write(0x08001100, b"\x70\x47")
        m.word(m.addr("s_sled"), 0x08001101)
        m.word(m.addr("g_launch_count"), 1)
        m.uc.hook_del(m.hook)                           # hooking every instruction is too slow for this
        for name in MOCKED:
            at = name if isinstance(name, int) else m.addr(name)
            m.uc.hook_add(UC_HOOK_CODE, self.service, None, at, at)

    def service(self, uc, address, _size, _data):
        m = self.m
        r0, r1, r2 = (uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
        if address in (m.addr("hb_fs_size"), m.addr("hb_fs_size_at")):
            r0 = len(self.app)
        elif address in (m.addr("hb_fs_read_at"), m.addr("hb_fs_read_chunked")):
            uc.mem_write(r1, self.app[:r2])
            r0 = min(r2, len(self.app))
        elif address == m.addr("hb_os_heap_free"):
            r0 = self.free
        elif address == m.addr("hb_os_heap_largest"):
            r0 = 1 << (self.largest.bit_length() - 1)   # what the firmware reports
        elif address == m.addr("hb_os_alloc"):
            self.assertFalse(self.locked)
            fits = r0 + 8 <= self.largest
            self.log.append(("alloc", fits))
            r0 = ARENA if fits else 0
        elif address == LOCK:
            self.assertEqual(r1, POOL)
            self.locked += 1
        elif address == UNLOCK:
            self.locked -= 1
        elif address == IN_USE_MIN:
            r0 = self.in_use
        elif address == ERASE:
            self.assertEqual((self.locked, r1), (1, POOL + 4))
            node = m.word(r2)
            m.word(m.word(node + 8) + 4, m.word(node + 4))
            m.word(m.word(node + 4) + 8, m.word(node + 8))
            m.word(POOL + 20, m.word(POOL + 20) - 1)
            self.erased.append(self.nodes.pop(node))
            self.free += BLOCK
            self.largest = max(self.largest, len(self.erased) * BLOCK)
        uc.reg_write(UC_ARM_REG_R0, r0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def launch(self, span):
        """Tap an app needing `span` bytes. Returns whether it loaded."""
        m = self.m
        self.locked = 0
        self.app = struct.pack("<6I", 0x314C5248, 0, 64, span, 0, 32) + bytes(64)
        m.uc.mem_write(m.addr("g_launch"), struct.pack("<IHHiiII24s24sII", 7, 1, 0, 1, 1, 0, 0, b"x", b"App", 0, 0))
        m.uc.mem_write(m.addr("s_files"), struct.pack("<4I64s", len(self.app), 0, 0, 0, b""))
        m.word(m.addr("s_app_entry"), 0)
        m.word(m.addr("s_app_arena"), 0)
        for reg, value in ((UC_ARM_REG_R0, 0), (UC_ARM_REG_R1, m.addr("g_launch")), (UC_ARM_REG_SP, 0x09F80000),
                           (UC_ARM_REG_LR, STOP | 1)):
            m.uc.reg_write(reg, value)
        m.uc.emu_start(m.addr("hb_app_launch") | 1, STOP, count=60_000_000)     # clears megabytes of memory
        self.assertEqual(m.uc.reg_read(UC_ARM_REG_PC), STOP)
        self.assertEqual(self.locked, 0)
        return m.word(m.addr("s_app_entry")) != 0

    def test_app_that_fits_leaves_the_buffers_alone(self):
        self.start()
        self.assertTrue(self.launch(720 * KIB))
        self.assertEqual(self.erased, [])

    def test_themer_gets_the_shortest_run_that_holds_it(self):
        self.start()
        self.assertTrue(self.launch(THEMER))
        first = HEAP + 6 * BLOCK + 2 * 0x40000 + 8
        self.assertEqual(self.erased, [first + i * BLOCK for i in range(3)])
        self.assertEqual(self.m.word(POOL + 72), 15)
        self.assertTrue(self.launch(THEMER))            # the room stays: nothing more is taken
        self.assertEqual(len(self.erased), 3)

    def test_a_block_the_firmware_rounds_down_is_still_used(self):
        self.start(free=6 * MIB, largest=0x3FFFF0)      # reported as 2 MB
        self.assertTrue(self.launch(THEMER))
        self.assertEqual(self.erased, [])

    def test_free_memory_in_pieces(self):
        self.start(free=6 * MIB, largest=MIB)           # enough in total, so only the allocator can tell
        self.assertTrue(self.launch(THEMER))
        self.assertEqual((len(self.erased), self.log), (3, [("alloc", False), ("alloc", True)]))

    def test_refused_when_the_buffers_are_needed(self):
        for name, args in {
            "no run long enough": dict(runs=(2, 2, 2, 2, 2)),
            "too few unused": dict(runs=(3, 3)),
            "streams need them": dict(in_use=15),
            "pool already reduced": dict(count=15),
        }.items():
            with self.subTest(name):
                self.start(**args)
                self.assertFalse(self.launch(THEMER))
                self.assertEqual(self.erased, [])
        self.start()
        self.assertFalse(self.launch(9 * MIB))
        self.assertEqual(self.erased, [])

    def test_unfamiliar_pool_is_not_touched(self):
        node = NODES + 0x300
        for name, address, value in (("vtable", POOL, 0), ("no pool", POOL_PTR, 0), ("size", POOL + 68, 0x100000),
                                     ("count", POOL + 20, 12), ("buffer", node + 0x20, 0),
                                     ("block", HEAP + 3 * BLOCK, 0x1000), ("broken list", node + 4, 0)):
            with self.subTest(name):
                self.start()
                self.m.word(address, value)
                self.assertFalse(self.launch(THEMER))
                self.assertEqual(self.erased, [])


if __name__ == "__main__":
    unittest.main()
