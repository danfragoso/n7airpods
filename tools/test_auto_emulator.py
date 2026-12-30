"""Ear detection, reconnecting on play, and the volume limit, in the built resident without device I/O."""

import os
import struct
import unittest

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP)

if __package__:
    from .test_stock_volume_emulator import AAP, AUDIO, PEER, STOP, Machine
else:
    from test_stock_volume_emulator import AAP, AUDIO, PEER, STOP, Machine

ME, PHONE, MAC = (bytes.fromhex("02000000000%d" % n) for n in (1, 2, 3))
MP_GLOBAL, MP, MP_VTABLE, PAUSE, RESUME = 0x088132F8, 0x088E6000, 0x087A1AF0, 0x08001020, 0x08001030
HEADSET_PTR, HEADSET, HEADSET_VTABLE = 0x08909204, 0x088E6200, 0x087EFF50
SERVICES, DEVICES, GET_DEVICE, CONNECT = 0x084127E4, 0x0841D3C0, 0x0840CDC4, 0x082C8B38
DISPATCH, L2C_OPEN, L2C_WRITE, BS_INIT, BS_PUT = 0x084173DC, 0x083D8A60, 0x08415AC0, 0x08410556, 0x0841057E
AVRCP_COMMAND, SELF, RX = 0x080F0948, 0x08A8D790, 0x088E7000
STOCK_SET_LIMIT, LIMIT_SLOT = 0x081E440C, 0x087A04B0 + 0xA8
MAGIC, EAR, AUTO, AVAILABLE = 0x31415041, 1, 2, 1 << 31
LINKED = AUDIO + [AAP]


@unittest.skipUnless(os.environ.get("NANOAPPS"), "set NANOAPPS to the built compatible checkout")
class AutoTests(unittest.TestCase):
    def start(self, prefs=EAR | AUTO, last_here=1, known=1, linked=False, limit=0):
        m = self.m = Machine()
        m.mock_peer = False
        m.limit = limit
        self.settings = struct.pack("<I3B6s3x", MAGIC, prefs, last_here, known, PEER)
        self.log, self.sent, self.connects = [], [], []
        m.uc.hook_add(UC_HOOK_CODE, self.service)
        m.now = 10_000
        m.uc.mem_write(SELF, ME)
        m.word(MP_GLOBAL, MP)
        m.word(MP, MP_VTABLE)
        m.word(MP_VTABLE + 0x110, PAUSE | 1)
        m.word(MP_VTABLE + 0x118, RESUME | 1)
        m.word(HEADSET_PTR, HEADSET)
        m.word(HEADSET, HEADSET_VTABLE)
        m.word(LIMIT_SLOT, STOCK_SET_LIMIT | 1)
        m.files.add("/Apps/Data/airpods-handoff.on")
        m.call("stock_volume_sync_init", 0)
        m.call("hb_aap_init")
        m.word(m.addr("s_active"), 1)
        m.word(m.addr("s_outbound_only"), 1)
        m.word(m.addr("s_stock_active"), 1)
        self.route(0)
        self.play(2)
        m.channels([])
        if linked:
            self.link()

    def service(self, uc, address, _size, _data):
        m = self.m
        r0, r1, r2 = (uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
        if address == m.addr("hb_fs_read"):
            path = bytes(uc.mem_read(r0, 64)).split(b"\0", 1)[0]
            self.assertEqual(path, b"/Apps/Data/airpods-settings.bin")
            uc.mem_write(r1, self.settings)
            r0 = len(self.settings)
        elif address == m.addr("hb_fs_write"):
            self.settings = bytes(uc.mem_read(r1, r2))
            self.log.append("save")
            r0 = 1
        elif address == PAUSE:
            self.log.append("pause")
            self.play(2)
        elif address == RESUME:
            self.log.append("resume")
            self.play(1)
        elif address in (SERVICES, DEVICES):
            r0 = address
        elif address == GET_DEVICE:
            self.assertEqual((r0, r2), (DEVICES, 0))        # never creates a device
            r0 = 0x088E8000 if bytes(uc.mem_read(r1, 6)) == PEER else 0
        elif address == CONNECT:
            self.assertEqual((r0, r1, r2), (SERVICES, 0x088E8000, 0xFFFFFFFF))
            self.connects.append(m.now)
            r0 = 0
        elif address == m.addr("hb_settings_set_int"):
            self.assertEqual(bytes(uc.mem_read(r0, 21)), b"Playback.VolumeLimit\0")
            m.limit = r1
        elif address == STOCK_SET_LIMIT:
            self.log.append(("stock limit", r1))
        elif address == AVRCP_COMMAND:
            self.sent.append(uc.mem_read(m.word(r2 + 4) + 7, 1)[0])
            r0 = 0
        elif address in (DISPATCH, L2C_OPEN, L2C_WRITE, BS_INIT, BS_PUT):
            r0 = 0
        else:
            return
        uc.reg_write(UC_ARM_REG_R0, r0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def play(self, state):
        self.m.uc.mem_write(MP + 0x79, bytes([state]))

    def route(self, value):
        self.m.uc.mem_write(self.m.MANAGER + 100, bytes([value]))

    def link(self):
        """The audio link comes up, and the resident opens the control channel on it."""
        m = self.m
        m.channels(AUDIO)
        self.route(5)
        m.now += 5000
        m.call("hb_aap_poll")
        m.channels(LINKED)
        m.word(m.CCBS + 2 * 0x88 + 0x80, m.addr("aap_sink") | 1)
        m.word(m.addr("s_tx"), 4)
        m.word(m.addr("s_hello_ms"), m.now)                 # the handshake was just sent
        m.call("hb_aap_poll")

    def receive(self, body):
        uc, data = self.m.uc, bytes([4, 0, 4, 0]) + body
        uc.mem_write(RX, data)
        for reg, value in ((UC_ARM_REG_R0, 0x62), (UC_ARM_REG_R1, RX), (UC_ARM_REG_R2, len(data)),
                           (UC_ARM_REG_R3, 0), (UC_ARM_REG_SP, 0x09F80000), (UC_ARM_REG_LR, STOP | 1)):
            uc.reg_write(reg, value)
        uc.emu_start(self.m.addr("aap_sink") | 1, STOP, count=200000)
        self.m.assert_stopped()

    def ears(self, left, right):
        self.receive(bytes([6, 0, left, right]))

    def devices(self, *addresses, joining=None):
        self.receive(bytes([0x2E, 0, 0, 0, len(addresses)]) +
                     b"".join(a + (b"\1\0" if a == joining else b"\2\0") for a in addresses))

    def source(self, address, kind=2):
        self.receive(b"\x0e\0" + address[::-1] + bytes([kind]))

    def run_ms(self, duration):
        """The EarPods task; returns what happened since the last call."""
        end = self.m.now + duration
        while self.m.now < end:
            self.m.call("stock_volume_sync_poll")
            self.m.now += 100
        out, self.log = self.log, []
        return out

    # ---- connect to this iPod
    def test_play_brings_the_airpods_back_after_a_mac_pushed_the_ipod_out(self):
        self.start(linked=True)
        self.devices(ME, PHONE)
        self.run_ms(1000)
        self.devices(ME, PHONE, MAC, joining=MAC)
        self.m.channels([])
        self.run_ms(20_000)
        self.assertEqual(self.connects, [])                 # not by itself: that would push the Mac out
        self.m.call("hb_aap_poll")
        self.assertEqual(self.settings[5], 0)               # another device used them last
        pressed = self.m.now
        self.play(1)
        self.run_ms(1000)
        self.assertEqual(len(self.connects), 1)
        self.assertLess(self.connects[0] - pressed, 500)
        self.link()
        self.source(MAC)
        self.devices(ME, MAC)                               # still playing: pressing play claims them
        self.assertEqual(self.m.uc.mem_read(self.m.addr("s_ho") + 2, 1)[0], 1)
        self.run_ms(60_000)
        self.assertEqual(len(self.connects), 1)

    def test_when_last_connected_respects_the_other_device(self):
        for last_here, expected in ((1, 1), (0, 0)):
            with self.subTest(last_here=last_here):
                self.start(prefs=EAR, last_here=last_here)
                self.run_ms(3000)
                self.play(1)
                self.run_ms(5000)
                self.assertEqual(len(self.connects), expected)

    def test_does_not_connect_when_audio_has_somewhere_to_go(self):
        for reason in ("headphones", "accessory", "speaker", "unknown"):
            with self.subTest(reason=reason):
                self.start(known=int(reason != "unknown"))
                if reason == "headphones":
                    self.m.uc.mem_write(HEADSET + 82, b"\1\0")
                elif reason == "accessory":
                    self.route(1)
                elif reason == "speaker":
                    self.m.channels([(2, 0x55, 0x19, PHONE)])
                self.run_ms(3000)
                self.play(1)
                self.run_ms(30_000)
                self.assertEqual(self.connects, [])

    def test_gives_up_out_of_reach_and_button_connects(self):
        self.start()
        self.run_ms(3000)
        self.play(1)
        self.run_ms(120_000)
        self.assertEqual(len(self.connects), 2)
        self.play(2)
        self.run_ms(5000)
        aap = self.m.addr("s_aap")
        size = self.m.word(aap + 8)
        self.m.word(aap + size - 4, 1)                      # req_connect
        self.m.call("hb_aap_poll")
        self.assertEqual(len(self.connects), 3)
        self.assertEqual(self.m.word(aap + size - 4), 0)

    # ---- settings
    def test_settings_are_loaded_changed_and_saved(self):
        self.start(prefs=AUTO)
        aap = self.m.addr("s_aap")
        prefs, request = (aap + self.m.word(aap + 8) - n for n in (16, 12))
        self.assertEqual(self.m.word(aap + 4), 12)
        self.assertEqual(self.m.word(prefs), AVAILABLE | AUTO)
        self.m.word(request, 0x80000000 | EAR)
        self.m.call("hb_aap_poll")
        self.assertEqual((self.m.word(prefs), self.m.word(request)), (AVAILABLE | EAR, 0))
        self.assertEqual((len(self.settings), self.settings[4]), (16, EAR))
        self.log.clear()
        self.m.call("hb_aap_poll")
        self.assertEqual(self.log, [])                      # no needless writes
        self.settings = b"damaged"
        self.m.call("hb_aap_init")
        self.assertEqual(self.m.word(prefs), AVAILABLE | EAR | AUTO)

    def test_remembers_the_airpods(self):
        self.start(known=0, linked=True)
        self.receive(b"\6\0\0\0")
        self.m.call("hb_aap_poll")
        self.assertEqual((self.settings[6], self.settings[7:13]), (1, PEER))

    # ---- ear detection
    def test_ear_detection_pauses_and_resumes(self):
        self.start(linked=True)
        self.devices(ME, PHONE)
        self.source(ME)
        self.play(1)
        self.ears(0, 0)
        self.assertEqual(self.run_ms(500), [])
        self.ears(1, 0)
        self.assertEqual(self.run_ms(500), ["pause"])
        self.ears(0, 0)
        self.assertEqual(self.run_ms(500), ["resume"])
        self.ears(0, 2)
        self.assertEqual(self.run_ms(500), ["pause"])
        self.source(PHONE)                                  # the phone took over
        self.run_ms(500)
        self.ears(0, 0)
        self.assertEqual(self.run_ms(500), [])

    def test_ear_detection_can_be_turned_off_and_ignores_other_outputs(self):
        for prefs, route in ((AUTO, 5), (EAR | AUTO, 0)):
            with self.subTest(prefs=prefs, route=route):
                self.start(prefs=prefs, linked=True)
                self.route(route)
                self.play(1)
                self.ears(0, 0)
                self.run_ms(500)
                self.ears(1, 1)
                self.assertEqual(self.run_ms(500), [])

    # ---- volume limit
    def stem(self, volume, response=0x082BC20C):
        self.m.event(volume, response)

    def current(self, value=None):
        return self.m.word(self.m.MANAGER + 0x6C, value)

    def set_volume(self, value):
        """What the hook does with a volume from the iPod's buttons or slider."""
        m = self.m
        for reg, v in ((UC_ARM_REG_R0, m.MANAGER), (UC_ARM_REG_R1, 5), (UC_ARM_REG_R2, value),
                       (UC_ARM_REG_SP, 0x09F80000), (UC_ARM_REG_LR, STOP | 1)):
            m.uc.reg_write(reg, v)
        m.uc.emu_start(m.addr("stock_volume_sync_limit") | 1, STOP, count=100000)
        m.assert_stopped()
        self.current(m.uc.reg_read(UC_ARM_REG_R0))
        m.call("aap_volume_sync_local_set", m.MANAGER, 5)

    def answer(self):
        self.m.word(self.m.addr("s_set_inflight"), 0)
        sent, self.sent = self.sent, []
        return sent

    def test_ipod_volume_never_asks_for_more_than_the_limit(self):
        self.start(linked=True, limit=191)
        self.play(1)
        for value, kept, asked in ((128, 128, 64), (191, 191, 94), (256, 191, None), (100, 100, 50)):
            self.set_volume(value)
            self.assertEqual(self.current(), kept)
            self.assertEqual(self.answer(), [asked] if asked else [])
        self.m.limit = 0
        self.set_volume(256)
        self.assertEqual((self.current(), self.answer()), (256, [127]))

    def test_stem_is_brought_back_to_the_limit(self):
        self.start(linked=True, limit=191)
        self.play(1)
        self.run_ms(1000)
        self.answer()
        for _ in range(2):                                  # also when the iPod already stands at its limit
            self.stem(127)
            self.run_ms(300)
            self.assertEqual(self.current(), 191)
            self.assertEqual(self.answer(), [94])
        self.stem(94)
        self.run_ms(300)
        self.assertEqual((self.current(), self.answer()), (189, []))

    def test_another_devices_volume_is_left_alone_until_this_ipod_plays(self):
        self.start(linked=True, limit=191)
        self.devices(ME, PHONE)
        self.source(PHONE)
        self.stem(120)
        self.run_ms(3000)
        self.assertEqual(self.answer(), [])
        self.play(1)
        self.source(ME)
        self.run_ms(300)
        self.assertEqual(self.answer(), [94])

    def test_limit_applies_as_they_connect_and_when_lowered(self):
        self.start(linked=True, limit=191)
        self.current(128)
        self.stem(127, 0x082BC214)                          # the first report after connecting
        self.play(1)
        self.run_ms(1500)
        self.assertEqual(self.answer(), [64])
        self.assertEqual(self.current(), 128)
        self.run_ms(5000)
        self.assertEqual(self.answer(), [])
        self.m.limit = 64
        self.run_ms(1500)
        self.assertEqual(self.current(), 64)

    def test_slider_shows_the_airpods_volume_after_connecting(self):
        self.start(linked=True)
        self.current(146)
        self.stem(20, 0x082BC214)                           # another device had turned them down
        self.run_ms(1500)
        self.assertEqual(self.current(), 146)               # not while the iPod is silent
        self.play(1)
        self.run_ms(1500)
        self.assertEqual((self.current(), self.answer()), (40, []))
        self.stem(60, 0x082BC214)
        self.set_volume(200)                                # the iPod's own change is newer
        self.run_ms(3000)
        self.assertEqual((self.current(), self.answer()), (200, [99]))

    def set_limit(self, value):
        """Settings > Volume Limit, through the volume manager's own method table."""
        m = self.m
        for reg, v in ((UC_ARM_REG_R0, m.MANAGER), (UC_ARM_REG_R1, value),
                       (UC_ARM_REG_SP, 0x09F80000), (UC_ARM_REG_LR, STOP | 1)):
            m.uc.reg_write(reg, v)
        m.uc.emu_start(m.word(LIMIT_SLOT), STOP, count=100000)
        m.assert_stopped()

    def test_limit_can_be_set_while_the_airpods_play(self):
        self.start(linked=True, limit=191)
        shown = self.m.MANAGER + 0x70
        self.m.word(shown, 256)                             # what the firmware left behind on Bluetooth
        self.current(180)
        self.run_ms(1500)
        self.assertEqual(self.m.word(shown), 191)
        self.set_limit(self.m.word(shown))                  # Settings does this as it opens
        self.assertEqual((self.m.word(shown), self.m.limit), (191, 191))
        for asked, kept in ((128, 128), (5, 25), (300, 256), (100, 100)):
            self.set_limit(asked)
            self.assertEqual((self.m.word(shown), self.m.limit), (kept, kept))
        self.play(1)
        self.run_ms(1500)
        self.assertEqual((self.current(), self.log), (100, []))

    def test_limit_setting_without_airpods_is_the_firmwares(self):
        self.start(limit=191)
        self.set_limit(128)
        self.assertEqual((self.log, self.m.limit), ([("stock limit", 128)], 191))

    def test_wired_volume_is_left_to_the_firmware(self):
        self.start(linked=True, limit=100)
        m = self.m
        for reg, v in ((UC_ARM_REG_R0, m.MANAGER), (UC_ARM_REG_R1, 0), (UC_ARM_REG_R2, 200),
                       (UC_ARM_REG_SP, 0x09F80000), (UC_ARM_REG_LR, STOP | 1)):
            m.uc.reg_write(reg, v)
        m.uc.emu_start(m.addr("stock_volume_sync_limit") | 1, STOP, count=100000)
        self.assertEqual(m.uc.reg_read(UC_ARM_REG_R0), 200)


if __name__ == "__main__":
    unittest.main()
