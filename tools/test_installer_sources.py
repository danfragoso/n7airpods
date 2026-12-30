import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
from types import SimpleNamespace
from unittest import mock
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PIN = "31946cd88c9f54d0fd9f0f5517c1e78a2f99138e"


class CompatibleInstallerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.checkout = root / "nanoapps"
        (self.checkout / ".git").mkdir(parents=True)
        (self.checkout / "sdk").mkdir()
        (self.checkout / "system" / "silver_resident").mkdir(parents=True)
        self.bin = root / "bin"
        self.bin.mkdir()
        self.write_executable(self.bin / "git", f"""#!/bin/sh
printf '%s\\n' "$*" >> "$GIT_CALLS"
case "$3" in
    rev-parse) echo {PIN};;
    apply)
        case "$4" in
            --reverse) exit 1;;
            --check) [ "${{FAIL_PATCH:-0}}" = 0 ] || exit 1;;
        esac;;
esac
""")
        self.write_executable(self.bin / "make", """#!/bin/sh
mkdir -p "$3/build"
printf resident > "$3/build/silver_resident.hbapp"
""")
        self.write_executable(self.checkout / "start", """#!/bin/sh
if [ "$1" = install ]; then
    printf '%s|%s\\n' "$*" "$N7AIRPODS_BACKUP" >> "$INSTALL_CALLS"
    exit 0
fi
mkdir -p apps/aap_ctl/build
printf app > apps/aap_ctl/build/aap_ctl.hbapp
""")
        self.env = os.environ.copy()
        self.env["PATH"] = str(self.bin) + os.pathsep + self.env["PATH"]
        self.env["GIT_CALLS"] = str(root / "git-calls")
        self.calls = root / "install-calls"
        self.env["INSTALL_CALLS"] = str(self.calls)

    @staticmethod
    def write_executable(path, content):
        path.write_text(content)
        path.chmod(0o755)

    def run_installer(self):
        return subprocess.run(
            [str(ROOT / "install.sh"), "--build-only", "--nanoapps", str(self.checkout)],
            text=True, capture_output=True, env=self.env,
        )

    def test_usb_defaults_to_app_only_and_requires_explicit_backup_for_replacement(self):
        command = [str(ROOT / "install.sh"), "--yes", "--nanoapps", str(self.checkout)]
        backup = self.checkout.parent / "saved resident.hbapp"
        backup.write_bytes(b"backup")
        for args in (["--replace-resident"], ["--build-only", "--restore-stock"],
                     ["--replace-resident", str(backup), "--build-only"]):
            result = subprocess.run(command + args, env=self.env, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.calls.exists())
        for args in ([], ["--replace-resident", str(backup)]):
            subprocess.run(command + args, check=True, env=self.env, capture_output=True)
        self.assertEqual(self.calls.read_text().splitlines(),
                         ["install aap_ctl|", f"install aap_ctl|{backup}"])

    def test_build_uses_matching_compatible_sources(self):
        result = self.run_installer()
        self.assertEqual(result.returncode, 0, result.stderr)
        for name in ("aap_transport.c", "aap_le.c", "btlog.c", "did_spoof.c",
                     "airpods_volume_sync.c", "stock_volume_event.h",
                     "home_snapshot_impl.c"):
            self.assertEqual(
                (self.checkout / "system" / "silver_resident" / name).read_bytes(),
                (ROOT / "integration" / "compatible" / "system" / "silver_resident" / name).read_bytes(),
            )
        self.assertEqual(
            (self.checkout / "apps" / "aap_ctl" / "aap_ctl.c").read_bytes(),
            (ROOT / "app" / "aap_ctl" / "aap_ctl.c").read_bytes(),
        )
        self.assertIn("integration/compatible/nanoapps.patch",
                      Path(self.env["GIT_CALLS"]).read_text())

    def test_conflicting_patch_does_not_reset_checkout(self):
        self.env["FAIL_PATCH"] = "1"
        result = self.run_installer()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("No files were reset", result.stderr)
        self.assertNotIn("checkout", Path(self.env["GIT_CALLS"]).read_text())
        self.assertFalse((self.checkout / "apps" / "aap_ctl").exists())

    def test_existing_modified_source_is_not_overwritten(self):
        source = self.checkout / "system" / "silver_resident" / "btlog.c"
        source.write_text("local changes")
        result = self.run_installer()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("refusing to overwrite modified source", result.stderr)
        self.assertEqual(source.read_text(), "local changes")
        self.assertNotIn("apply", Path(self.env["GIT_CALLS"]).read_text())


@unittest.skipUnless(os.environ.get("NANOAPPS"), "set NANOAPPS to the built compatible checkout")
class ResidentGuardTests(unittest.TestCase):
    def setUp(self):
        nano = Path(os.environ["NANOAPPS"]).resolve()
        with mock.patch.object(sys, "path", sys.path.copy()):
            self.deploy = runpy.run_path(str(nano / "start"))["_install_disk"]
            from wrap_resident_slot import wrap_slot
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.volume = self.root / "volume"
        self.current = self.volume / "Library/resident.hbapp"
        self.current.parent.mkdir(parents=True)
        self.saved = self.root / "backup.hbapp"
        resident = Path("system/silver_resident/build/silver_resident.hbapp")
        (self.root / resident).parent.mkdir(parents=True)
        image = (nano / resident).read_bytes()
        (self.root / resident).write_bytes(image)
        self.previous = wrap_slot(image, 100)
        self.future = wrap_slot(image, 300)
        self.current.write_bytes(self.previous)
        self.saved.write_bytes(self.previous)
        report = bytearray(512)
        struct.pack_into("<I", report, 0x2C, 0x32505452)
        struct.pack_into("<3I", report, 0x160, 2, 4, 0x4449534B)
        self.tr = SimpleNamespace(mode="local", darwin=True, peek=lambda *_: report,
                                  mac=SimpleNamespace(mount=lambda: self.volume))
        # Stop at the first publication call. No USB or real filesystem install.
        self.publish = mock.Mock(side_effect=StopIteration)
        self.firmware = mock.Mock(side_effect=AssertionError("unexpected firmware setup"))

    def deploy_with(self, backup):
        with mock.patch.dict(os.environ, N7AIRPODS_BACKUP=str(backup), SOURCE_DATE_EPOCH="200"), \
             mock.patch.dict(self.deploy.__globals__, ROOT=self.root,
                             install_app_files=self.publish, setup_firmware=self.firmware):
            self.deploy(self.tr, self.root, False, False)

    def test_app_install_passes_no_resident(self):
        with self.assertRaises(StopIteration):
            self.deploy_with("")
        self.assertIsNone(self.publish.call_args.args[3])

    def test_unknown_runtime_blocks_firmware_setup(self):
        self.tr.peek = lambda *_: b""
        with self.assertRaisesRegex(SystemExit, "running NanoApps"):
            self.deploy_with("")
        self.publish.assert_not_called()

    def test_replacement_requires_exact_external_backup_and_no_downgrade(self):
        with self.assertRaisesRegex(SystemExit, "off the iPod"):
            self.deploy_with(self.current)
        self.current.write_bytes(self.future)
        with self.assertRaisesRegex(SystemExit, "does not match"):
            self.deploy_with(self.saved)
        self.saved.write_bytes(self.future)
        with self.assertRaisesRegex(SystemExit, "downgrade"):
            self.deploy_with(self.saved)
        self.publish.assert_not_called()
        self.current.write_bytes(self.previous)
        self.saved.write_bytes(self.previous)
        with self.assertRaises(StopIteration):
            self.deploy_with(self.saved)
        from wrap_resident_slot import validate_slot
        self.assertEqual(validate_slot(self.publish.call_args.args[3].read_bytes())[1], 200)

    @staticmethod
    def with_themer(slot, pad=0):
        """Append a stand-in with the V10 layout (marker, wrapper, target slot), as Themer does."""
        import themer_carry as carry
        from wrap_resident_slot import validate_slot, wrap_slot
        raw, version = validate_slot(slot)
        image, span, relocs = carry._parse(raw)
        base = span + pad
        ext = bytearray(0x2708)
        ext[0x100:0x100 + len(carry.MARKER)] = carry.MARKER
        struct.pack_into("<I", ext, 0x200, base + 0x100)
        call, original = carry._registration_call(image)
        struct.pack_into("<I", ext, carry.TARGET_SLOT_OFFSET, original | 1)
        out = bytearray(image) + bytes(base - len(image)) + ext
        out[call:call + 4] = carry._encode_bl(call, base + carry.WRAPPER_OFFSET)
        relocs += [base + 0x200, base + carry.TARGET_SLOT_OFFSET]
        header = bytearray(raw[:24])
        struct.pack_into("<3I", header, 8, len(out), base + 0x3000, len(relocs))
        return wrap_slot(bytes(header + out) + struct.pack(f"<{len(relocs)}I", *relocs), version)

    def test_replacement_keeps_installed_themer(self):
        from wrap_resident_slot import wrap_slot
        image = (self.root / "system/silver_resident/build/silver_resident.hbapp").read_bytes()
        # The old resident has a different span, so every extension address must move.
        installed = self.with_themer(self.previous, pad=0x40)
        self.current.write_bytes(installed)
        self.saved.write_bytes(installed)
        with self.assertRaises(StopIteration):
            self.deploy_with(self.saved)
        self.assertEqual(self.publish.call_args.args[3].read_bytes(),
                         self.with_themer(wrap_slot(image, 200)))

    def test_unrecognized_themer_layout_stops_before_writing(self):
        import themer_carry as carry
        from wrap_resident_slot import validate_slot, wrap_slot
        raw = bytearray(validate_slot(self.previous)[0])
        raw[24 + 0x9000:24 + 0x9000 + len(carry.MARKER)] = carry.MARKER
        self.current.write_bytes(wrap_slot(bytes(raw), 100))
        self.saved.write_bytes(self.current.read_bytes())
        with self.assertRaisesRegex(SystemExit, "Themer"):
            self.deploy_with(self.saved)
        self.publish.assert_not_called()


if __name__ == "__main__":
    unittest.main()
