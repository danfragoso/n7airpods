"""The Home timer must bring up AAP and volume sync without the AirPods app or Home dispatch."""

import os
import unittest

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1,
                               UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_SP)

if __package__:
    from .test_stock_volume_emulator import AAP, AUDIO, BASE, STOP, Machine
else:
    from test_stock_volume_emulator import AAP, AUDIO, BASE, STOP, Machine

TIMER_CTOR, TIMER_SET, TIMER_START = 0x0841BDD0, 0x0841CD7A, 0x0842484C
TIMER_STOP, TIMER_DESTROY = 0x0841C42C, 0x0841CD68
L2C_OPEN, L2C_WRITE = 0x083D8A60, 0x08415AC0
BS_INIT, BS_PUT = 0x08410556, 0x0841057E
AVRCP_COMMAND = 0x080F0948


def m_byte(machine, address):
    return machine.uc.mem_read(address, 1)[0]


@unittest.skipUnless(os.environ.get("NANOAPPS"), "set NANOAPPS to the built compatible checkout")
class BackgroundTransportTests(unittest.TestCase):
    def setUp(self):
        m = self.m = Machine()
        m.mock_peer = False
        self.word("s_aap", 1, offset=16)  # want_open, set by hb_aap_init
        self.opens, self.frames, self.sent = [], 0, []
        self.hellos, self.body = [], 0
        self.timers, self.delay = [], None
        m.uc.hook_add(UC_HOOK_CODE, self.service)
        m.channels([])
        m.now = 10_000

    def word(self, symbol, value=None, offset=0):
        return self.m.word(BASE + (self.m.syms[symbol] & ~1) + offset, value)

    def service(self, uc, address, _size, _data):
        r0 = 0
        if address in (TIMER_CTOR, TIMER_STOP, TIMER_DESTROY):
            self.timers.append((address, uc.reg_read(UC_ARM_REG_R1)))
        elif address == TIMER_SET:
            self.delay = uc.reg_read(UC_ARM_REG_R2)
        elif address == L2C_OPEN:
            self.opens.append(self.m.now)
        elif address == L2C_WRITE:
            self.frames += 1
            if m_byte(self.m, self.body) == 0:
                self.hellos.append(self.m.now)
        elif address == AVRCP_COMMAND:
            body = self.m.word(uc.reg_read(UC_ARM_REG_R2) + 4)
            self.sent.append(uc.mem_read(body + 7, 1)[0])
        elif address == self.m.addr("hb_fs_write"):     # the AirPods are remembered
            r0 = 1
        elif address == BS_PUT:
            self.body = uc.reg_read(UC_ARM_REG_R1)
        elif address not in (TIMER_START, BS_INIT):
            return
        uc.reg_write(UC_ARM_REG_R0, r0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def tick(self):
        m = self.m
        m.word(m.FRAME + 4, 16)
        m.word(m.FRAME + 8, BASE + m.syms["s_aap_timer"])
        self.delay = None
        self.assertEqual(m.call("hb_home_message_hook", 0x09D80000, m.FRAME), 1)
        self.assertIsNotNone(self.delay, "timer was not re-armed")
        m.now += self.delay

    def run_ms(self, duration):
        end = self.m.now + duration
        while self.m.now < end:
            self.tick()

    def aap_open(self):
        m = self.m
        m.channels(AUDIO + [AAP])
        m.word(m.CCBS + 2 * 0x88 + 0x80, m.addr("aap_sink") | 1)

    def sink(self, data=b""):
        """A call from the firmware: a packet, or without data the event that the channel is open."""
        uc = self.m.uc
        if data:
            uc.mem_write(0x088E7000, data)
        for reg, value in ((UC_ARM_REG_R0, 0x62), (UC_ARM_REG_R1, 0x088E7000 if data else 0x3FF),
                           (UC_ARM_REG_R2, len(data)), (UC_ARM_REG_R3, 0), (UC_ARM_REG_SP, 0x09F80000),
                           (UC_ARM_REG_LR, STOP | 1)):
            uc.reg_write(reg, value)
        uc.emu_start(self.m.addr("aap_sink") | 1, STOP, count=200000)
        self.m.assert_stopped()

    def set_volume(self, value):
        self.m.word(self.m.MANAGER + 0x6C, value)
        self.m.call("aap_volume_sync_local_set", self.m.MANAGER, 5)

    def test_volume_reaches_airpods_without_app_or_home_dispatch(self):
        self.word("s_active", 1)
        self.word("s_outbound_only", 1)
        self.run_ms(5000)
        self.assertEqual(self.opens, [])
        self.m.channels(AUDIO)
        linked = self.m.now
        self.set_volume(128)
        self.assertEqual(self.sent, [])         # the reported failure: audio, but no AAP peer
        self.run_ms(4000)
        self.assertEqual(len(self.opens), 1)
        self.assertGreaterEqual(self.opens[0] - linked, 2000)
        self.aap_open()
        self.sink()
        self.sink(b"\x01\0\x04\0\0\0\x01\0")
        self.run_ms(3000)
        self.assertEqual(self.frames, 4)        # hello, subscribe, features, key request
        self.assertEqual(self.delay, 1000)
        self.set_volume(128)
        self.assertEqual(self.sent, [64])

    def test_handshake_waits_until_the_channel_is_open(self):
        """Recorded: a first frame sent 5 ms before the firmware's open event was never answered."""
        self.m.channels(AUDIO)
        self.run_ms(4000)
        self.aap_open()
        self.run_ms(4000)
        self.assertEqual(self.frames, 0)
        self.sink()
        self.assertEqual(self.frames, 1)
        self.sink(b"\x01\0\x04\0\0\0\x01\0")
        self.run_ms(60_000)
        self.assertEqual((self.frames, len(self.hellos)), (4, 1))

    def test_handshake_starts_over_when_the_airpods_stay_silent(self):
        self.m.channels(AUDIO)
        self.run_ms(4000)
        self.aap_open()
        self.sink()
        self.run_ms(3500)
        self.assertGreaterEqual(len(self.hellos), 2)
        self.assertLess(self.hellos[1] - self.hellos[0], 2600)
        self.sink(b"\x01\0\x04\0\0\0\x01\0")
        said = len(self.hellos)                     # an answer, however late, ends it
        self.run_ms(30_000)
        self.assertEqual((len(self.hellos), self.word("s_tx")), (said, 4))

    def test_handshake_without_event_or_answer_is_bounded(self):
        self.m.channels(AUDIO)
        self.run_ms(4000)
        self.aap_open()
        self.run_ms(120_000)
        self.assertEqual(len(self.hellos), 6)

    def test_link_flap_restarts_settle_and_rejection_stops_after_three(self):
        self.m.channels(AUDIO)
        self.run_ms(1500)
        self.m.channels([])
        self.run_ms(1000)
        self.m.channels(AUDIO)
        self.run_ms(1500)
        self.assertEqual(self.opens, [])
        self.run_ms(60_000)
        self.assertEqual(len(self.opens), 3)

    def test_overlapping_poll_is_refused(self):
        self.m.channels(AUDIO)
        self.word("s_poll_busy", 1)
        self.m.call("hb_aap_poll")
        self.assertEqual(self.opens, [])
        self.word("s_poll_busy", 0)
        self.m.call("hb_aap_poll")
        self.assertEqual(len(self.opens), 1)
        self.assertEqual(self.word("s_poll_busy"), 0)

    def test_timer_binds_once_and_follows_a_new_home_controller(self):
        for owner in (0x09D80000, 0x09D80000, 0x09D90000):
            self.m.call("hb_aap_timer_bind", owner)
        self.assertEqual([(a, b) for a, b in self.timers if a == TIMER_CTOR],
                         [(TIMER_CTOR, 0x09D80000), (TIMER_CTOR, 0x09D90000)])
        self.assertEqual([a for a, _ in self.timers],
                         [TIMER_CTOR, TIMER_STOP, TIMER_DESTROY, TIMER_CTOR])


if __name__ == "__main__":
    unittest.main()
