from pathlib import Path
import tempfile
import unittest

from package_airpods_release import source_files


class ReleaseSourceTests(unittest.TestCase):
    def test_source_archive_excludes_artwork_and_local_checkouts(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for name in (
                "app/aap_ctl/aap_art.c",
                "app/aap_ctl/icon_art.png",
                "app/aap_ctl/aap_art.h",
                "app/aap_ctl/aap_art_none.c",
                "docs/screenshots/page.png",
                "docs/images/hero.jpg",
                ".nanoapps-upstream/private.c",
                ".nanoapps-airpods-backup/private.c",
            ):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"fixture")
            files = {path.relative_to(root).as_posix() for path in source_files(root)}
            self.assertEqual(files, {"app/aap_ctl/aap_art.h", "app/aap_ctl/aap_art_none.c"})


if __name__ == "__main__":
    unittest.main()
