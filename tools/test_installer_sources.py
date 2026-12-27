import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PIN = "da072f0159c5c1af324c8a679cc618624fa9007a"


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
mkdir -p apps/aap_ctl/build
printf app > apps/aap_ctl/build/aap_ctl.hbapp
""")
        self.env = os.environ.copy()
        self.env["PATH"] = str(self.bin) + os.pathsep + self.env["PATH"]
        self.env["GIT_CALLS"] = str(root / "git-calls")

    @staticmethod
    def write_executable(path, content):
        path.write_text(content)
        path.chmod(0o755)

    def run_installer(self):
        return subprocess.run(
            [str(ROOT / "install.sh"), "--build-only", "--nanoapps", str(self.checkout)],
            text=True, capture_output=True, env=self.env,
        )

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


if __name__ == "__main__":
    unittest.main()
