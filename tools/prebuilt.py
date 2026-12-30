"""Package the app for the pinned NanoApps build. It carries its resident add-on, so no resident is included."""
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


def package(version):
    out = root / "build"
    out.mkdir(exist_ok=True)
    archive = out / f"n7airpods-{version}-prebuilt.zip"
    with tempfile.TemporaryDirectory() as tmp:
        disk = Path(tmp) / "disk"
        os.chdir(nano)
        stage(["aap_ctl"], disk)
        apps = folder_apps(disk / "Apps", strict=True)
        if len(apps) != 1 or apps[0][0] != "AirPods.nanoapp":
            raise ValueError("expected exactly one AirPods app")
        if (nano / "system/airpods_extension/build/airpods_extension.hbapp").read_bytes() not in apps[0][2]:
            raise ValueError("the app does not carry the current resident add-on")
        with zipfile.ZipFile(archive, "w") as z:
            for path in sorted(disk.rglob("*")):
                if path.is_file():
                    z.writestr(zipfile.ZipInfo(path.relative_to(disk).as_posix()), path.read_bytes(),
                               compress_type=zipfile.ZIP_DEFLATED)
            z.writestr(zipfile.ZipInfo("READ-ME-FIRST.txt"), (root / "docs/INSTALL.txt").read_bytes())
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    (out / "SHA256SUMS").write_text(f"{digest}  {archive.name}\n")
    print(digest, archive)


if __name__ == "__main__":
    package(sys.argv[2])
