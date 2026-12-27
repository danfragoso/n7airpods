"""Exercise the resident Home timer and save hook without a device."""

import os
import struct
import unittest

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R2

if __package__:
    from .test_stock_volume_emulator import BASE, Machine
else:
    from test_stock_volume_emulator import BASE, Machine


@unittest.skipUnless(os.environ.get("NANOAPPS"), "set NANOAPPS to the built compatible checkout")
class HomeSnapshotTests(unittest.TestCase):
    ORIGINAL_SAVE = 0x08499380

    def setUp(self):
        m = self.m = Machine()
        self.state = BASE + m.syms["s_home_snapshot"]
        m.word(BASE + m.syms["s_snapshot_state"], self.state)
        m.uc.mem_write(BASE + m.syms["s_refresh_timer_initialized"], b"\1")
        m.uc.mem_write(BASE + m.syms["s_home_plist_probes_ready"], b"\1")
        m.word(BASE + m.syms["s_home_plist_save_original"], self.ORIGINAL_SAVE | 1)
        m.word(BASE + m.syms["s_postpone_release"], m.addr("hb_postpone_snapshot_release") | 1)
        m.word(m.FRAME + 4, 16)
        m.word(m.FRAME + 8, BASE + m.syms["s_refresh_timer"])
        self.delays = []
        self.view_ready = False
        self.loads = self.refreshes = self.writes = self.saves = 0
        m.uc.hook_add(UC_HOOK_CODE, self.service)

    def service(self, uc, address, size, data):
        m = self.m
        result = 0
        if address == m.addr("hb_silver_home_reload_checked"):
            self.refreshes += 1
            result = 2 if self.view_ready else 0
        elif address == 0x0841CD7A:  # timer_set
            self.delays.append(uc.reg_read(UC_ARM_REG_R2))
        elif address == m.addr("hb_fs_size"):
            self.loads += 1  # No snapshot is available on disk.
        elif address == m.addr("hb_fs_write"):
            self.writes += 1  # Simulate failure to acknowledge the request.
        elif address == self.ORIGINAL_SAVE:
            self.saves += 1
            result = 1
        elif address != 0x0842484C:  # timer_start
            return
        uc.reg_write(UC_ARM_REG_R0, result)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def arm(self, *, applied=1, request=0, pending=1):
        # home_snapshot_state_t after startup, before the first refresh timer.
        self.m.uc.mem_write(self.state, struct.pack(
            "<I8BI", 2, 1, 1, 1, applied, request, 1, pending, 0, self.m.now))

    def tick(self):
        self.m.now += 500
        self.m.call("hb_home_message_hook", self.m.DEVICE, self.m.FRAME)

    def assert_can_save(self):
        self.assertEqual(self.m.call("hb_home_plist_save_probe", self.m.DEVICE), 1)
        self.assertEqual(self.saves, 1)

    def test_missing_view_stops_at_twenty_without_reapplying_layout(self):
        self.arm()
        for _ in range(23):
            self.tick()
        self.assertEqual((self.loads, self.writes, self.refreshes), (0, 0, 20))
        self.assertEqual(self.delays, [500] * 19)
        self.assert_can_save()

    def test_view_recovers_and_failed_acknowledgment_releases_saves(self):
        self.arm(request=1)
        self.tick()
        self.view_ready = True
        self.tick()
        self.m.now += 30000
        self.tick()
        self.assertEqual(self.delays, [500, 30000])
        self.assertEqual((self.loads, self.writes, self.refreshes), (0, 1, 2))
        self.assert_can_save()

    def test_missing_initial_snapshot_releases_saves(self):
        self.arm(applied=0, pending=0)
        self.m.call("hb_home_apply_pending_snapshot")
        self.assertGreater(self.loads, 0)
        self.assert_can_save()

    def test_saves_resume_even_if_timer_never_fires_across_uptime_wrap(self):
        self.m.now = 0xFFFFFF00
        self.arm(pending=0)
        self.m.now = (self.m.now + 39000) & 0xFFFFFFFF
        self.m.call("hb_home_plist_save_probe", self.m.DEVICE)
        self.assertEqual(self.saves, 0)
        self.assertEqual(self.delays, [1000])
        self.m.now += 1000
        self.assert_can_save()


if __name__ == "__main__":
    unittest.main()
