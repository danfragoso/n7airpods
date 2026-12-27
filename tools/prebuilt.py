"""Package the pinned NanoApps build, including a bootable resident slot."""
import hashlib
import os
from pathlib import Path
import sys
import tempfile
import zipfile

root = Path(__file__).resolve().parents[1]
nano = Path(sys.argv[1]).resolve()
sys.path.insert(0, str(nano / "tools"))
from app_install import folder_apps
from build_apps import main as stage
from wrap_resident_slot import wrap_slot, validate_slot


def package(version):
    out = root / "build"
    out.mkdir(exist_ok=True)
    archive = out / f"n7airpods-{version}-prebuilt.zip"
    resident = (nano / "system/silver_resident/build/silver_resident.hbapp").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        disk = Path(tmp) / "disk"
        os.chdir(nano)
        stage(["aap_ctl"], disk)
        apps = folder_apps(disk / "Apps", strict=True)
        if len(apps) != 1 or apps[0][0] != "AirPods.nanoapp":
            raise ValueError("expected exactly one AirPods app")
        slot = wrap_slot(resident)
        if validate_slot(slot)[0] != resident:
            raise ValueError("resident validation failed")
        with zipfile.ZipFile(archive, "w") as z:
            for path in sorted(disk.rglob("*")):
                if path.is_file():
                    z.writestr(zipfile.ZipInfo(path.relative_to(disk).as_posix()), path.read_bytes(),
                               compress_type=zipfile.ZIP_DEFLATED)
            z.writestr(zipfile.ZipInfo("Optional-Resident/resident.hbapp"), slot, compress_type=zipfile.ZIP_DEFLATED)
            z.writestr(zipfile.ZipInfo("READ-ME-FIRST.txt"), (root / "docs/INSTALL.txt").read_bytes())
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    (out / "SHA256SUMS").write_text(f"{digest}  {archive.name}\n")
    print(digest, archive)


if __name__ == "__main__":
    package(sys.argv[2])
