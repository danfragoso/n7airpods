#!/usr/bin/env python3
"""Build the AirPods-G7 app ZIP and a cleaned developer source ZIP."""

import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
NANOAPPS = ROOT / ".nanoapps"
APP_MEMBERS = {
    "AirPods.nanoapp/manifest.napp",
    "AirPods.nanoapp/app.hbapp",
    "AirPods.nanoapp/icon.bin",
}
SOURCE_MANIFEST = ROOT / "tools/release-files.txt"
ART_FILES = ("app/aap_ctl/aap_art.c", "app/aap_ctl/icon_art.png")

USER_README = """AirPods for iPod nano 7th generation

Install:
1. Copy the Apps folder to the root of the iPod disk.
2. Merge it with the existing Apps folder and replace only AirPods.nanoapp.
3. Eject the iPod safely and return to Home.

This package contains the AirPods app only. It does not contain or replace
/Library/resident.hbapp and does not add AirPods Bluetooth support to an
unknown resident. The app requires a NanoApps resident chain that already
publishes a compatible AirPods service.

Do not use an older full-resident ZIP over a Themer or Layouts installation.
Keep the resident and all existing app data unchanged unless you have a
verified resident composition and recovery path.

The app requires compatible AirPods paired with the iPod. It does not install
on or modify the AirPods themselves.
"""


def atomic_archive(output, write):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="airpods-release-", dir=output.parent) as temp:
        pending = Path(temp) / output.name
        write(pending)
        with zipfile.ZipFile(pending) as archive:
            if archive.testzip():
                raise ValueError(f"ZIP CRC check failed: {output.name}")
        pending.replace(output)
    return output


def release_environment(root=ROOT):
    for name in ART_FILES:
        path = root / name
        if not path.is_file() or path.resolve() != path.absolute():
            raise ValueError(f"missing or linked release artwork: {name}")
    return dict(os.environ, APPLE_ART="1", AAP_BENCH="0")


def verify_artwork(executable, icon):
    """Check the packaged bytes independently of the app build cache."""
    from build_apps import FMT, ICON_BASE_ID, load_meta, make_png, pack_silverdb
    from PIL import Image

    art = (ROOT / ART_FILES[0]).read_text()
    sprites = re.findall(r"static const uint8_t (\w+)_px\[\][^=]*= \{(.*?)\};", art, re.S)
    if not sprites:
        raise ValueError("no Apple product artwork found in aap_art.c")
    for name, body in sprites:
        pixels = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})", body))
        if not pixels or pixels not in executable:
            raise ValueError(f"missing Apple product artwork in packaged executable: {name}")

    with tempfile.TemporaryDirectory() as temp:
        icons = Path(temp) / "icons"
        icons.mkdir()
        png = icons / f"{ICON_BASE_ID}_{FMT:04x}.png"
        with Image.open(ROOT / ART_FILES[1]) as source:
            make_png(None, load_meta("aap_ctl", 0)["color"], png, art=source.convert("RGBA"))
        db = Path(temp) / "icons.bin"
        with db.open("wb") as out:
            pack_silverdb(out, icons)
        data = db.read_bytes()
        base, = struct.unpack_from("<I", data, 4)
        offset, length = struct.unpack_from("<II", data, 32)
        if icon != data[base + offset:base + offset + length]:
            raise ValueError("packaged icon does not match icon_art.png")


def build_app_archive(output):
    subprocess.run([str(ROOT / "install-extension.sh"), "--build-only"],
                   cwd=ROOT, check=True, env=release_environment())
    sys_path = str(NANOAPPS / "tools")
    sys.path.insert(0, sys_path)
    try:
        from package_app import package_app
        app_zip = package_app("aap_ctl")
        with zipfile.ZipFile(app_zip) as archive:
            verify_artwork(archive.read("AirPods.nanoapp/app.hbapp"),
                           archive.read("AirPods.nanoapp/icon.bin"))
    finally:
        sys.path.remove(sys_path)

    app_zip = Path(app_zip)

    def write(pending):
        with zipfile.ZipFile(app_zip) as source, zipfile.ZipFile(
                pending, "w", compression=zipfile.ZIP_DEFLATED,
                compresslevel=9) as target:
            names = set(source.namelist())
            if names != APP_MEMBERS:
                raise ValueError(f"unexpected AirPods app ZIP contents: {sorted(names)}")
            target.writestr("AirPods-G7/Apps/", b"")
            target.writestr("AirPods-G7/Data/", b"")
            for name in sorted(APP_MEMBERS):
                target.writestr(f"AirPods-G7/Apps/{name}", source.read(name))
            target.writestr("AirPods-G7/README.txt", USER_README)

    return atomic_archive(output, write)


def source_files(root=ROOT):
    """Use the same explicit manifest in a worktree and in an exported source ZIP."""
    root = Path(root)
    tracked = None
    if (root / ".git").exists():
        tracked = set(subprocess.check_output(
            ["git", "ls-files", "--cached", "-z"], cwd=root,
        ).decode().split("\0"))
    base = root.resolve()
    for name in SOURCE_MANIFEST.read_text().splitlines():
        if not name or Path(name).is_absolute() or ".." in Path(name).parts:
            raise ValueError(f"invalid release path: {name!r}")
        if tracked is not None and name not in tracked:
            continue
        path = root / name
        if path.is_file() and path.resolve() == base / name:
            yield path


def write_source_archive(output):
    output = Path(output)
    archive_root = output.stem

    def write(pending):
        with zipfile.ZipFile(pending, "w", compression=zipfile.ZIP_DEFLATED,
                             compresslevel=6) as archive:
            paths = list(source_files())
            missing = set(SOURCE_MANIFEST.read_text().splitlines()) - {
                path.relative_to(ROOT).as_posix() for path in paths
            }
            if missing:
                raise ValueError(f"missing, linked or untracked release files: {sorted(missing)}")
            for path in paths:
                relative = path.relative_to(ROOT).as_posix()
                member = zipfile.ZipInfo(f"{archive_root}/{relative}")
                member.compress_type = zipfile.ZIP_DEFLATED
                member.external_attr = (
                    0o100755 if os.access(path, os.X_OK) else 0o100644
                ) << 16
                archive.writestr(member, path.read_bytes())

    return atomic_archive(output, write)


def main():
    output = ROOT / "build" / "packages"
    output.mkdir(parents=True, exist_ok=True)
    user_zip = build_app_archive(output / "AirPods-G7.zip")
    source_zip = write_source_archive(output / "AirPods-G7-source.zip")
    print(f"User package: {user_zip}")
    print(f"Developer source: {source_zip}")


if __name__ == "__main__":
    main()
