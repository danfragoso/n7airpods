"""Exercise the built stock-volume bridge and peer checks without device I/O."""

import os
from pathlib import Path
import struct
import subprocess
import unittest

from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0,
                               UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_SP)

NANOAPPS = os.environ.get("NANOAPPS")
PREFIX = Path(NANOAPPS) / "system/silver_resident/build/silver_resident" if NANOAPPS else None
BASE = 0x09A00000
STOP = 0x09F00000
PEER = bytes.fromhex("01234567abcd")
AUDIO = [(2, 0x44, 0x17, PEER), (2, 0x55, 0x19, PEER)]
AAP = (2, 0x62, 0x1001, PEER)


class Machine:
    MANAGER = 0x088E1000
    FRAME = 0x09E00200
    DEVICE = 0x09E00400
    TASK = 0x088E2000
    VTABLE = 0x087A04B0
    MAXIMUM = 0x08001000
    SETTER = 0x08001010
    STATE = 0x088E3000
    CCBS = 0x088E4000

    def __init__(self):
        image = PREFIX.with_suffix(".hbapp").read_bytes()
        _, _, image_size, span, count, _ = struct.unpack_from("<6I", image)
        loaded = bytearray(span)
        loaded[:image_size] = image[24:24 + image_size]
        relocations = image[24 + image_size:]
        assert len(relocations) == count * 4
        for (offset,) in struct.iter_unpack("<I", relocations):
            struct.pack_into("<I", loaded, offset,
                             struct.unpack_from("<I", loaded, offset)[0] + BASE)
        output = subprocess.check_output(
            ["arm-none-eabi-nm", "-n", str(PREFIX.with_suffix(".reloc.elf"))],
            text=True,
        )
        self.syms = {
            parts[2]: int(parts[0], 16)
            for line in output.splitlines()
            if len(parts := line.split()) == 3
        }
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.uc.mem_map(0x08000000, 0x02000000)
        self.uc.mem_write(BASE, bytes(loaded))
        self.files = set()
        self.limit = 0                          # Settings > Volume Limit, 0 = never set
        self.now = 100
        self.calls = []
        self.mock_peer = True
        self.peer = PEER
        self.cid = 0x44
        self.word(self.addr("s_hdr"), 0x09D00000)
        self.word(0x09D00000 + 8, 1)
        self.uc.mem_write(0x0877CC88, b"Received %s notification for absolute volume\0")
        self.uc.mem_write(0x082BC20C, b"change\0")
        self.uc.mem_write(0x082BC06A, bytes.fromhex("87684846b8478fa8"))
        self.uc.mem_write(self.DEVICE, b'01:23:45:67:AB:CD "AirPods"\0')
        self.word(0x08812CE0, self.MANAGER)
        self.word(self.MANAGER, self.VTABLE)
        self.word(self.VTABLE + 0x84, self.MAXIMUM | 1)
        self.word(self.VTABLE + 0x88, self.MAXIMUM | 1)
        self.word(self.VTABLE + 0x74, self.SETTER | 1)
        self.word(0x0890B950, self.TASK)
        self.hook = self.uc.hook_add(UC_HOOK_CODE, self.service)

    def addr(self, symbol):
        return BASE + (self.syms[symbol] & ~1)

    def word(self, address, value=None):
        if value is not None:
            self.uc.mem_write(address, struct.pack("<I", value))
        return struct.unpack("<I", self.uc.mem_read(address, 4))[0]

    def service(self, uc, addr, _size, _data):
        r0, r1, r2 = [uc.reg_read(reg) for reg in
                      (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2)]
        if addr == self.addr("hb_fs_exists"):
            path = bytes(uc.mem_read(r0, 64)).split(b"\0", 1)[0].decode()
            r0 = int(path in self.files)
        elif addr == self.addr("hb_time_uptime_ms"):
            r0 = self.now
        elif addr == self.addr("hb_aap_avrcp_find_peer") and self.mock_peer:
            if self.peer is None:
                r0 = 0
            else:
                self.word(r0, self.cid)
                uc.mem_write(r1, self.peer)
                r0 = 1
        elif addr == self.addr("hb_settings_get_int"):
            assert bytes(uc.mem_read(r0, 21)) == b"Playback.VolumeLimit\0"
            r0 = self.limit or r1
        elif addr == self.addr("hb_trace_log"):
            r0 = 0
        elif addr == self.MAXIMUM:
            r0 = 256
        elif addr == self.SETTER:
            self.calls.append(("volume_set", r1, r2))
            self.word(self.MANAGER + 0x6C, r1)
            r0 = 0
        else:
            return
        uc.reg_write(UC_ARM_REG_R0, r0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def call(self, symbol, arg=0, arg2=0):
        self.uc.reg_write(UC_ARM_REG_R0, arg)
        self.uc.reg_write(UC_ARM_REG_R1, arg2)
        self.uc.reg_write(UC_ARM_REG_SP, 0x09F80000)
        self.uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.uc.emu_start(self.addr(symbol) | 1, STOP, count=100000)
        self.assert_stopped()
        return self.uc.reg_read(UC_ARM_REG_R0)

    def assert_stopped(self):
        if self.uc.reg_read(UC_ARM_REG_PC) != STOP:
            raise AssertionError("emulation did not return")

    def event(self, volume=64, response=0x082BC20C, through_logger=False):
        frame = [0] * 13
        frame[5], frame[8], frame[9] = 0x082BC071, 0x0877CC88, response
        frame[10], frame[12] = volume, self.DEVICE
        self.uc.mem_write(self.FRAME, struct.pack("<13I", *frame))
        self.call("btl_record" if through_logger else "stock_volume_sync_record", self.FRAME)

    def connect_airpods(self):
        self.mock_peer = False
        self.channels(AUDIO + [AAP])
        self.word(self.CCBS + 2 * 0x88 + 0x80, self.addr("aap_sink") | 1)
        self.call("aap_volume_sync_peer_connected", 0x44, self.CCBS + 0x2E)

    def channels(self, entries):
        self.word(0x080F2058, self.STATE)
        self.uc.mem_write(self.STATE + 2, struct.pack("<H", len(entries)))
        self.word(self.STATE + 4, self.CCBS)
        self.uc.mem_write(self.CCBS, bytes(24 * 0x88))
        for i, (state, cid, psm, peer) in enumerate(entries):
            addr = self.CCBS + i * 0x88
            self.uc.mem_write(addr, bytes([state]))
            self.uc.mem_write(addr + 2, struct.pack("<HH", cid, psm))
            self.uc.mem_write(addr + 0x2E, peer)


@unittest.skipUnless(NANOAPPS, "set NANOAPPS to the built compatible checkout")
class StockVolumeTests(unittest.TestCase):
    def test_default_opt_out_and_firmware_guards(self):
        m = Machine()
        m.files.add("/Apps/Data/airpods-stock-volume-sync.off")
        self.assertEqual(m.call("stock_volume_sync_init", 1), 0)
        m.files.clear()
        m.files.add("/Apps/Data/avrcp-probe.on")
        self.assertEqual(m.call("stock_volume_sync_init", 1), 0)
        m.files.clear()
        m.files.add("/Apps/Data/avrcp-volume-sync.on")
        self.assertEqual(m.call("stock_volume_sync_init", 1), 0)
        m.files.clear()
        m.word(m.addr("s_hdr"), 0)
        self.assertEqual(m.call("stock_volume_sync_init", 1), 0)
        m.word(m.addr("s_hdr"), 0x09D00000)
        self.assertEqual(m.call("stock_volume_sync_init", 0), 0)
        m.uc.mem_write(0x082BC06A, b"\0")
        self.assertEqual(m.call("stock_volume_sync_init", 1), 0)
        m.uc.mem_write(0x082BC06A, bytes.fromhex("87684846b8478fa8"))
        self.assertEqual(m.call("stock_volume_sync_init", 1), 1)

    def test_logger_applies_only_fresh_matching_changed_events(self):
        m = Machine()
        self.assertEqual(m.call("stock_volume_sync_init", 1), 1)
        m.event(response=0x082BC214, through_logger=True)
        m.now = 200
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])
        m.event(64, through_logger=True)
        m.now = 249
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])
        m.now = 250
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [("volume_set", 129, 1)])
        m.calls.clear()
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])
        m.event(32)
        m.peer = b"\x10\x23\x45\x67\xab\xcd"
        m.now = 350
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])
        m.peer = PEER
        m.event(32)
        m.cid = 0x45
        m.now = 450
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])
        m.cid = 0x44
        m.event(32)
        m.call("stock_volume_sync_allow_route", 5)
        m.now = 550
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])
        m.event(32)
        m.now = 2551
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])

    def test_remote_route_guard_is_confined_to_applying_task(self):
        m = Machine()
        m.word(m.addr("s_stock_apply_task"), m.TASK)
        self.assertEqual(m.call("stock_volume_sync_allow_route", 5), 1)
        self.assertEqual(m.call("stock_volume_sync_allow_route", 2), 0)
        m.word(0x0890B950, m.TASK + 4)
        self.assertEqual(m.call("stock_volume_sync_allow_route", 2), 1)

    def test_logger_to_volume_with_real_peer_lookup(self):
        m = Machine()
        m.connect_airpods()
        self.assertEqual(m.call("stock_volume_sync_init", 1), 1)
        m.event(20, through_logger=True)
        m.event(64, through_logger=True)
        m.now = 200
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [("volume_set", 129, 1)])

    def test_both_receipt_and_application_require_owned_aap(self):
        for channels in (AUDIO, AUDIO + [AAP], AUDIO + [AAP, AAP]):
            for receipt in (True, False):
                with self.subTest(channels=channels, receipt=receipt):
                    m = Machine()
                    m.connect_airpods()
                    self.assertEqual(m.call("stock_volume_sync_init", 1), 1)
                    if receipt:
                        m.channels(channels)
                    m.event(127, through_logger=True)
                    if receipt:
                        m.connect_airpods()
                    else:
                        m.channels(channels)
                    m.now += 100
                    m.call("stock_volume_sync_poll")
                    self.assertEqual(m.calls, [])

    def test_disconnect_discards_queued_event_even_when_cid_is_reused(self):
        for observe_gap in (False, True):
            m = Machine()
            m.connect_airpods()
            self.assertEqual(m.call("stock_volume_sync_init", 1), 1)
            m.event(127, through_logger=True)
            m.now += 25
            m.channels([])
            if observe_gap:
                # The EarPods poll sees the gap before transport dispatch.
                m.call("stock_volume_sync_poll")
            else:
                m.call("aap_volume_sync_peer_disconnected")
            m.connect_airpods()
            m.now += 100
            m.call("stock_volume_sync_poll")
            self.assertEqual(m.calls, [])
            m.event(32, through_logger=True)
            m.now += 100
            m.call("stock_volume_sync_poll")
            self.assertEqual(m.calls, [("volume_set", 65, 1)])

    def test_off_marker_prevents_legacy_receiver_and_sync(self):
        m = Machine()
        m.files.update({"/Apps/Data/airpods-stock-volume-sync.off",
                        "/Apps/Data/avrcp-volume-sync.on"})
        m.call("btlog_install")
        result = BASE + m.syms["s_avrcp_receive_result"]
        self.assertEqual(m.uc.mem_read(result, 1)[0], 0)
        # Even a receiver already installed by the diagnostic probe cannot opt in.
        m.uc.mem_write(result, b"\1")
        self.assertEqual(m.call("aap_volume_sync_init", 1), 0)
        self.assertEqual(m.call("stock_volume_sync_init", 1), 0)
        m.files.remove("/Apps/Data/airpods-stock-volume-sync.off")
        self.assertEqual(m.call("aap_volume_sync_init", 1), 1)

    def test_invalid_volume_and_device_are_ignored(self):
        m = Machine()
        self.assertEqual(m.call("stock_volume_sync_init", 1), 1)
        m.event(128, through_logger=True)
        m.uc.mem_write(m.DEVICE, b"wrong device\0" + bytes(18))
        m.event(64, through_logger=True)
        m.now = 200
        m.call("stock_volume_sync_poll")
        self.assertEqual(m.calls, [])

    def test_requires_unique_control_and_matching_audio_peer(self):
        m = Machine()
        m.mock_peer = False
        control = (2, 0x44, 0x17, PEER)
        audio = (2, 0x55, 0x19, PEER)
        m.connect_airpods()
        self.assertEqual(m.call("hb_aap_avrcp_find_peer", m.FRAME, m.DEVICE), 1)
        self.assertEqual(m.word(m.FRAME), 0x44)
        self.assertEqual(bytes(m.uc.mem_read(m.DEVICE, 6)), PEER)
        for entries in ([control], [control, control, audio],
                        [control, (2, 0x55, 0x19, bytes(6))],
                        [(2, 0x44, 0x17, bytes(6)), audio]):
            m.channels(entries + [AAP])
            m.word(m.CCBS + len(entries) * 0x88 + 0x80, m.addr("aap_sink") | 1)
            self.assertEqual(m.call("hb_aap_avrcp_find_peer", m.FRAME, m.DEVICE), 0)
        m.word(0x080F2058, 0x0BFFFFFD)
        self.assertEqual(m.call("hb_aap_avrcp_find_peer", m.FRAME, m.DEVICE), 0)


if __name__ == "__main__":
    unittest.main()
