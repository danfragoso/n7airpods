"""The AirPods add-on, added to a stand-in resident by the app's own installer and then booted in an emulator.
Every firmware call is answered with 0 (or as set in `special`); only the add-on and the resident run.

    NANOAPPS=<tree built by install.sh --build-only> python3 tools/test_addon_emulator.py"""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INTR, UC_MODE_THUMB, Uc
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R12, UC_ARM_REG_SP)

if __package__:
    from . import test_aap_install as inst
else:
    import test_aap_install as inst

ROOT, NANO = inst.ROOT, inst.NANO
BASE, HEAP, STACK, STOP, SCRATCH = 0x0B600000, 0x0B800000, 0x0BFE0000, 0x0BFF0000, 0x0BFD0000
DISPATCH, MESSAGE = 0x087CBB6C, 0x087CBA1C
VOL_SET, VOL_STOCK = 0x081E47A8, bytes.fromhex("2de9f047044600200229")
LOG_SLOT, LOG_STOCK = 0x087EAA5C, 0x082BFF0D
OS_ALLOC, UPTIME = 0x0842B440, 0x3C700484
AAP, VERSION_QUERY = 0x41504141, 0x56504141
AAP_MAGIC, QUERY_MAGIC = 0x32504141, 0x51584248


def symbols(elf):
    out = subprocess.check_output(["arm-none-eabi-nm", str(elf)], text=True)
    return {p[2]: int(p[0], 16) & ~1 for line in out.splitlines() if len(p := line.split()) == 3}


class Machine:
    def __init__(self, data):
        p = inst.parse(data)
        image = bytearray(p["image"].ljust(p["span"], b"\0"))
        for r in p["relocs"]:
            struct.pack_into("<I", image, r, struct.unpack_from("<I", image, r)[0] + BASE)
        self.span, self.entry, self.top = p["span"], p["entry"], HEAP
        self.irq, self.calls, self.special, self.native = [], [], {}, ()
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.mem_map(0x08000000, 0x04000000)
        self.uc.mem_map(UPTIME & ~0xFFF, 0x1000)
        self.uc.mem_write(BASE, bytes(image))
        self.uc.mem_write(VOL_SET, VOL_STOCK)
        self.word(LOG_SLOT, LOG_STOCK)
        self.uc.hook_add(UC_HOOK_CODE, self.firmware, None, 0x08000000, BASE - 1)
        self.uc.hook_add(UC_HOOK_INTR, lambda uc, n, _: self.irq.append(uc.reg_read(UC_ARM_REG_R12)))

    def word(self, at, value=None):
        if value is not None:
            self.uc.mem_write(at, struct.pack("<I", value))
        return struct.unpack("<I", self.uc.mem_read(at, 4))[0]

    def firmware(self, uc, at, _size, _data):
        if at in self.native:
            return
        args = [uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
        value = 0
        if at == OS_ALLOC:
            value, self.top = self.top, self.top + args[0] + 63 & ~63
        elif at in self.special:
            value = self.special[at](args)
        self.calls.append((at, args))
        uc.reg_write(UC_ARM_REG_R0, value)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def call(self, at, *args):
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.uc.reg_write(reg, value)
        self.uc.reg_write(UC_ARM_REG_SP, STACK)
        self.uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.uc.emu_start(at | 1, STOP, count=20_000_000)
        assert self.uc.reg_read(UC_ARM_REG_PC) == STOP
        return self.uc.reg_read(UC_ARM_REG_R0)

    def boot(self):
        self.call(BASE + self.entry, BASE, self.span, 0x1234)

    def query(self, shared, service):
        self.uc.mem_write(SCRATCH, bytes(16) + b"HBXQRY  \0")
        self.call(self.word(shared + self.trace_at), SCRATCH + 16, service, SCRATCH)
        magic, abi, size, answer = struct.unpack("<4I", self.uc.mem_read(SCRATCH, 16))
        return answer if (magic, abi, size) == (QUERY_MAGIC, 1, 16) else None

    trace_at = 32


class AddonTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        inst.InstallTests.setUpClass()
        cls.composer = inst.InstallTests("test_loader_limit")
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        subprocess.run(["arm-none-eabi-gcc", "-mcpu=cortex-a5", "-mthumb", "-O1", "-ffreestanding", "-nostdlib",
                        "-mword-relocations", "-I", NANO / "sdk", "-Wl,-q", "-Wl,-e,payload_entry", "-Wl,-Ttext,0",
                        "-Wl,--build-id=none", "-o", d / "plain.elf", ROOT / "tools/fixtures/plain_resident.c"],
                       check=True, stderr=subprocess.DEVNULL)
        subprocess.run(["python3", NANO / "tools/mkrelocapp.py", d / "plain.elf", d / "plain.hbapp", "payload_entry"],
                       check=True, stdout=subprocess.DEVNULL)
        cls.plain = inst.seal((d / "plain.hbapp").read_bytes())
        cls.base = symbols(d / "plain.elf")
        cls.own = symbols(NANO / "system/airpods_extension/build/airpods_extension.reloc.elf")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()
        inst.InstallTests.tearDownClass()

    def machine(self, data=None):
        data = data or self.composer.compose(self.plain)[1]
        m = Machine(data)
        m.start = BASE + inst.record(inst.parse(data)["image"])[1][2]
        m.shared = BASE + self.base["s_plain"]
        return m

    def count(self, m, name):
        return m.word(BASE + self.base[name])

    def home(self, m):
        return m.call(m.word(DISPATCH), SCRATCH + 0x1000, SCRATCH + 0x100, 0)

    def test_boot_answers_queries_and_forwards_the_rest(self):
        m = self.machine()
        m.boot()
        self.assertEqual(self.count(m, "g_entries"), 1)
        state = m.query(m.shared, AAP)
        self.assertEqual(m.word(state), AAP_MAGIC)
        self.assertEqual(m.word(m.query(m.shared, VERSION_QUERY) + 24), inst.VERSION)
        before = self.count(m, "g_traces")
        self.assertIsNone(m.query(m.shared, 0x50414E53))
        self.assertEqual(self.count(m, "g_traces"), before + 1)

    def test_home_hooks_run_the_resident_too(self):
        m = self.machine()
        m.boot()
        self.assertEqual(self.home(m), 41)
        self.assertEqual([n for n in m.irq if n < 2], [0, 1])           # one masked patch: the volume setter
        self.assertEqual(self.home(m), 42)
        self.assertEqual([n for n in m.irq if n < 2], [0, 1])
        message = SCRATCH + 0x200
        m.word(message + 4, 16)
        m.word(message + 8, m.start + self.own["s_timer"])
        self.assertEqual(m.call(m.word(MESSAGE), SCRATCH + 0x1000, message), 1)
        self.assertEqual(self.count(m, "g_messages"), 0)
        m.word(message + 8, 0x1234)
        self.assertEqual(m.call(m.word(MESSAGE), SCRATCH + 0x1000, message), 71)

    def volume(self, m):
        seen = []

        def body(args):                     # the firmware function after its first five instructions
            sp = m.uc.reg_read(UC_ARM_REG_SP)
            seen.append(args[1:3])
            m.uc.reg_write(UC_ARM_REG_R4, m.word(sp))
            m.uc.reg_write(UC_ARM_REG_SP, sp + 32)
            return 7
        m.special[VOL_SET + 10] = body
        m.native = range(VOL_SET, VOL_SET + 10)
        return seen

    def test_volume_setter_from_stock(self):
        m = self.machine()
        seen = self.volume(m)
        m.boot()
        self.home(m)
        self.assertNotEqual(bytes(m.uc.mem_read(VOL_SET, 10)), VOL_STOCK)
        self.assertEqual(m.call(VOL_SET, SCRATCH, 2, 0x55), 7)
        self.assertEqual(seen, [[2, 0x55]])

    def test_volume_setter_behind_another_hook(self):
        for jump in (bytes.fromhex("40f2010c" "c0f6000c" "6047"), bytes.fromhex("dff800f0" "01300008")):
            m = self.machine()              # movw/movt/bx to 0x08000801... or ldr pc to 0x08003001
            target = 0x08000000 if jump[0] == 0x40 else 0x08003000
            seen = []
            m.special[target] = lambda args: seen.append(args[1:3]) or 9
            m.uc.mem_write(VOL_SET, jump.ljust(10, b"\0"))
            m.native = range(VOL_SET, VOL_SET + 10)
            m.boot()
            self.home(m)
            self.assertEqual(m.call(VOL_SET, SCRATCH, 2, 0x55), 9)
            self.assertEqual(seen, [[2, 0x55]])

    def test_volume_setter_with_unknown_code_is_left_alone(self):
        m = self.machine()
        m.uc.mem_write(VOL_SET, b"\x00\xbf" * 5)
        m.boot()
        self.home(m)
        self.assertEqual(bytes(m.uc.mem_read(VOL_SET, 10)), b"\x00\xbf" * 5)

    def assert_dormant(self, m):
        trace = m.word(m.shared + m.trace_at)
        m.boot()
        self.assertEqual(self.count(m, "g_entries"), 1)
        self.assertEqual(m.word(m.shared + m.trace_at), trace)
        self.assertEqual(m.word(DISPATCH) & ~1, BASE + self.base["dispatch"])
        self.assertEqual(m.word(MESSAGE) & ~1, BASE + self.base["message"])

    def test_stays_out_of_the_way(self):
        m = self.machine()                  # switched off by the installer
        m.word(m.start + self.own["airpods_ext_record"] + 28, 1)
        self.assert_dormant(m)
        m = self.machine()                  # not the resident it knows
        m.word(m.shared + 4, 99)
        self.assert_dormant(m)

    def test_upgrade_under_another_add_on_runs_only_the_new_one(self):
        old = inst.add_on(self.composer.compose(self.plain)[1], entry=False)
        status, new = self.composer.compose(old, inst.with_version(inst.BLOB, inst.VERSION + 1))
        self.assertEqual(status, inst.UPDATE)
        m = self.machine(new)
        m.boot()
        self.assertEqual(self.count(m, "g_entries"), 1)
        record = m.query(m.shared, VERSION_QUERY)
        self.assertEqual(m.word(record + 24), inst.VERSION + 1)
        self.assertGreater(m.word(DISPATCH), BASE + len(inst.parse(old)["image"]))
        self.assertEqual(self.home(m), 41)


if __name__ == "__main__":
    unittest.main()
