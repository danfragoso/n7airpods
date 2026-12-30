"""The resident must claim once per press of play and never fight, driven without the UI task."""

import os
import unittest

from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP
from unicorn import UC_HOOK_CODE

if __package__:
    from .test_stock_volume_emulator import AAP, AUDIO, STOP, Machine
else:
    from test_stock_volume_emulator import AAP, AUDIO, STOP, Machine

ME, PHONE = bytes.fromhex("020000000001"), bytes.fromhex("020000000002")
BS_INIT, BS_PUT, L2C_WRITE = 0x08410556, 0x0841057E, 0x08415AC0
SELF, MP_GLOBAL, MP, MP_VTABLE, DISPATCH = 0x08A8D790, 0x088132F8, 0x088E6000, 0x087A1AF0, 0x084173DC
RX = 0x088E7000


@unittest.skipUnless(os.environ.get("NANOAPPS"), "set NANOAPPS to the built compatible checkout")
class HandoffTests(unittest.TestCase):
    def start(self, enabled=True):
        m = self.m = Machine()
        m.mock_peer = False
        self.frames, self.rc, self.pending, self.queue = [], 0, None, []
        m.uc.hook_add(UC_HOOK_CODE, self.service)
        m.now = 10_000
        m.channels(AUDIO + [AAP])
        m.word(m.CCBS + 2 * 0x88 + 0x80, m.addr("aap_sink") | 1)
        m.word(m.addr("s_tx"), 4)
        m.word(m.addr("s_ho_on"), int(enabled))
        m.uc.mem_write(SELF, ME)
        m.word(MP_GLOBAL, MP)
        m.word(MP, MP_VTABLE)
        self.dispatches = self.seen = 0
        self.play(False)

    def service(self, uc, address, _size, _data):
        if address == BS_PUT:
            self.pending = (uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2))
            self.assertEqual(uc.reg_read(UC_ARM_REG_R3), 2)
        elif address == L2C_WRITE:
            if not self.rc:
                self.frames.append((self.pending[0], bytes(uc.mem_read(*self.pending))))
        elif address == DISPATCH:
            self.queue.append(uc.reg_read(UC_ARM_REG_R0) & ~1)
        elif address != BS_INIT:
            return
        uc.reg_write(UC_ARM_REG_R0, self.rc if address == L2C_WRITE else 0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def play(self, on):
        self.m.uc.mem_write(MP + 0x79, bytes([on]))

    def receive(self, body):
        uc, data = self.m.uc, bytes([4, 0, 4, 0]) + body
        uc.mem_write(RX, data)
        for reg, value in ((UC_ARM_REG_R0, 0x62), (UC_ARM_REG_R1, RX), (UC_ARM_REG_R2, len(data)),
                           (UC_ARM_REG_R3, 0), (UC_ARM_REG_SP, 0x09F80000), (UC_ARM_REG_LR, STOP | 1)):
            uc.reg_write(reg, value)
        uc.emu_start(self.m.addr("aap_sink") | 1, STOP, count=200000)
        self.m.assert_stopped()

    def devices(self, *addresses):
        self.receive(bytes([0x2E, 0, 0, 0, len(addresses)]) + b"".join(a + b"\2\0" for a in addresses))

    def source(self, address, kind):
        self.receive(b"\x0e\0" + address[::-1] + bytes([kind]))

    def run_ms(self, duration):
        """Returns the frames sent since the last call, as (kind, value or target)."""
        end = self.m.now + duration
        while self.m.now < end:
            self.m.call("stock_volume_sync_poll")       # what the EarPods task runs, screen on or off
            self.assertLessEqual(len(self.queue), 1)
            while self.queue:
                self.dispatches += 1
                self.assertEqual(self.queue.pop(), self.m.addr("handoff_callback"))
                self.m.call("handoff_callback")
            self.m.now += 100
        out = []
        for _, f in self.frames[self.seen:]:
            if f[4] == 9:
                self.assertEqual(len(f), 11)
                out.append((f[6], f[7]))
            else:
                self.assertEqual((f[4], f[12]), (0x10, len(f) - 14))
                kind = "hijack" if b"Hijackv2" in f else "on" if b"BYES" in f or b"CYES" in f else "off"
                out.append((kind, f[6:12][::-1]))
        self.seen = len(self.frames)
        return out

    CLAIM = [(6, 1), ("on", PHONE), ("hijack", PHONE)]

    def take(self):
        self.receive(b"\x11\0" + PHONE[::-1] + b"\x7e\0\x01\xe6[SmartRoutingKeyShowNearbyUI\x01Jlocalscore1-\x01"
                     b"FreasonHHijackv2QaudioRoutingScore\xa2_audioRoutingSetOwnershipToFalse\x01Kremotescore\xa2")
        self.receive(bytes([9, 0, 6, 0, 0, 0, 0]))

    def test_play_claims_once_then_pause_informs(self):
        self.start()
        self.devices(ME, PHONE)
        self.assertEqual(self.run_ms(3000), [])
        self.play(True)
        self.assertEqual(self.run_ms(500), self.CLAIM)
        self.source(ME, 2)
        before = self.dispatches
        self.assertEqual(self.run_ms(60_000), [])
        self.assertEqual(self.dispatches, before)       # nothing to do: the Bluetooth task is left alone
        self.play(False)
        self.assertEqual(self.run_ms(4000), [("off", PHONE)])

    def test_recorded_fight_is_not_answered(self):
        self.start()
        self.devices(ME, PHONE)
        self.play(True)
        self.assertEqual(self.run_ms(500), self.CLAIM)
        for _ in range(5):
            self.take()
            self.source(PHONE, 2)
            self.assertEqual(self.run_ms(1500), [])
        self.play(False)
        self.assertEqual(self.run_ms(3000), [])
        self.play(True)
        self.assertEqual(self.run_ms(500), self.CLAIM)

    def test_takeover_drops_unsent_frames(self):
        self.start()
        self.devices(ME, PHONE)
        self.play(True)
        self.assertEqual(self.run_ms(100), self.CLAIM[:1])
        self.take()
        self.assertEqual(self.run_ms(3000), [])

    def test_consecutive_frames_use_different_buffers(self):
        self.start()
        self.devices(ME, PHONE)
        self.play(True)
        self.run_ms(2000)
        self.assertEqual(len({address for address, _ in self.frames}), 3)

    def test_alone_unknown_or_disabled(self):
        self.start()
        self.play(True)
        self.assertEqual(self.run_ms(2000), [])         # no device list yet
        self.devices(PHONE)
        self.assertEqual(self.run_ms(2000), [])         # the nano is not in it
        self.devices(ME)
        self.assertEqual(self.run_ms(2000), [(6, 1)])
        self.start(enabled=False)
        self.devices(ME, PHONE)
        self.play(True)
        self.assertEqual(self.run_ms(5000), [])

    def test_failed_sends_are_retried_then_dropped(self):
        self.start()
        self.devices(ME, PHONE)
        self.play(True)
        self.rc = 0x194
        self.run_ms(200)
        self.rc = 0
        self.assertEqual(self.run_ms(3000), self.CLAIM)
        self.start()
        self.devices(ME, PHONE)
        self.play(True)
        self.rc = 0x194
        self.run_ms(10_000)
        self.rc = 0
        self.assertEqual(self.run_ms(3000), [])

    def test_list_sent_during_the_handshake_is_not_lost(self):
        """Recorded after a reconnect: the AirPods sent source and list before the last handshake frame."""
        for playing_first, source in ((True, ME), (True, PHONE), (False, PHONE)):
            with self.subTest(playing_first=playing_first, source=source):
                self.start()
                self.assertEqual(self.run_ms(3000), [])
                if playing_first:
                    self.play(True)
                    self.run_ms(500)
                self.m.word(self.m.addr("s_tx"), 2)
                self.m.word(self.m.addr("s_tx_tries"), 10)          # hold the handshake there
                self.source(source, 2)
                self.devices(ME, PHONE)
                self.assertEqual(self.run_ms(1000), [])
                self.m.word(self.m.addr("s_tx"), 4)
                if not playing_first:
                    self.assertEqual(self.run_ms(1000), [])
                    self.play(True)
                self.assertEqual(self.run_ms(60_000), self.CLAIM)

    def test_music_playing_all_along_does_not_take_the_airpods(self):
        self.start()
        self.run_ms(3000)
        self.play(True)
        self.run_ms(40_000)
        self.source(PHONE, 2)
        self.devices(ME, PHONE)
        self.assertEqual(self.run_ms(20_000), [])

    def test_new_session_forgets_everything(self):
        self.start()
        self.devices(ME, PHONE)
        self.play(True)
        self.run_ms(100)
        self.m.channels([])
        self.assertEqual(self.run_ms(500), [])
        self.m.word(self.m.addr("s_aap") + 28, 9)       # the poll opened a new session
        self.m.channels(AUDIO + [AAP])
        self.m.word(self.m.CCBS + 2 * 0x88 + 0x80, self.m.addr("aap_sink") | 1)
        self.devices(ME, PHONE)
        self.assertEqual(self.run_ms(2000), self.CLAIM)


if __name__ == "__main__":
    unittest.main()
