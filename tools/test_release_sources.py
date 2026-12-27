import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock
import zipfile

from package_airpods_release import (ART_FILES, ROOT, SOURCE_MANIFEST, release_environment,
                                     source_files, write_source_archive)


class ReleaseSourceTests(unittest.TestCase):
    def test_only_listed_regular_files_are_included(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            allowed = set(ART_FILES) | {"README.md", "app/aap_ctl/aap_art.h"}
            for name in allowed | {
                ".env", "osos.bin", ".nanoapps-review/sdk/example.h", "app/aap_ctl/private.c",
                "docs/screenshots/page.png", "docs/images/hero.jpg", "tools/backup.py",
                ".nanoapps-upstream/private.c", ".nanoapps-airpods-backup/private.c",
            }:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"fixture")
            (root / "LICENSE").symlink_to(root / ".env")
            (root / "private").mkdir()
            (root / "private/prebuilt.py").write_text("private")
            (root / "tools").rename(root / "other")
            (root / "tools").symlink_to(root / "private", target_is_directory=True)

            def members():
                return {p.relative_to(root).as_posix() for p in source_files(root)}

            self.assertEqual(members(), allowed)
            subprocess.run(["git", "init", "-q"], cwd=root, check=True)
            subprocess.run(["git", "add", "README.md", "LICENSE", "app/aap_ctl/private.c"],
                           cwd=root, check=True)
            self.assertEqual(members(), {"README.md"})

    def test_release_forces_artwork_and_requires_both_sources(self):
        with mock.patch.dict(os.environ, APPLE_ART="0"):
            self.assertEqual(release_environment()["APPLE_ART"], "1")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            path = root / ART_FILES[0]
            path.parent.mkdir(parents=True)
            path.touch()
            with self.assertRaisesRegex(ValueError, "icon_art.png"):
                release_environment(root)

    def test_source_zip_matches_manifest_and_includes_artwork(self):
        with tempfile.TemporaryDirectory() as temp:
            archive = write_source_archive(Path(temp) / "release.zip")
            with zipfile.ZipFile(archive) as source:
                self.assertEqual(source.namelist(), [
                    "release/" + name for name in SOURCE_MANIFEST.read_text().splitlines()
                ])
                for name in ART_FILES:
                    self.assertEqual(source.read("release/" + name), (ROOT / name).read_bytes())


if __name__ == "__main__":
    unittest.main()
