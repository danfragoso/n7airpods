"""Validate the release ZIP and exercise a disk upgrade without a device."""
from pathlib import Path
import sys
import tempfile
import zipfile


def verify(checkout, archive):
    nano = Path(checkout).resolve()
    sys.path.insert(0, str(nano / "tools"))
    from app_install import folder_apps, install
    from package_airpods_release import verify_artwork

    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        disk = root / "package"
        with zipfile.ZipFile(archive) as z:
            assert set(z.namelist()) == {
                "Apps/AirPods.nanoapp/" + f for f in ("app.hbapp", "icon.bin", "manifest.napp")
            } | {"READ-ME-FIRST.txt"}
            z.extractall(disk)
        apps = folder_apps(disk / "Apps", strict=True)
        assert len(apps) == 1 and apps[0][2] == (nano / "apps/aap_ctl/build/aap_ctl.hbapp").read_bytes()
        assert (nano / "system/airpods_extension/build/airpods_extension.hbapp").read_bytes() in apps[0][2]
        verify_artwork(apps[0][2], apps[0][3])
        volume = root / "volume"
        (volume / "Library").mkdir(parents=True)
        (volume / "Apps").mkdir()
        other = volume / "Apps/keep.txt"
        other.write_text("keep")
        for attempt in range(2):
            (volume / "Library/resident.hbapp").write_bytes(b"old")
            install(disk / "Apps", volume, root / "backup")
            assert (volume / "Library/resident.hbapp").read_bytes() == b"old"
            assert folder_apps(volume / "Apps", strict=True) == apps
            assert other.read_text() == "keep"
    print("Archive, add-on, manifest, install and upgrade passed")


if __name__ == "__main__":
    verify(*sys.argv[1:])
