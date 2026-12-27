#!/usr/bin/env python3
"""Build the AirPods-G7 app ZIP and a cleaned developer source ZIP."""

import os
from pathlib import Path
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
EXCLUDED_DIRS = {
    ".git", ".venv", "__pycache__", "build", ".pytest_cache",
    ".nanoapps", ".nanoapps-stock", ".nanoapps-upstream", ".nanoapps-upstream-stock",
    ".nanoapps-compatible", ".nanoapps-compatible-stock",
    ".nanoapps-airpods-backup",
}
EXCLUDED_SUFFIXES = {
    ".a", ".dylib", ".elf", ".hbapp", ".ipsw", ".o", ".pyc", ".pyo",
}
EXCLUDED_FILES = {"app/aap_ctl/aap_art.c", "app/aap_ctl/icon_art.png"}
EXCLUDED_TREES = {"docs/images", "docs/screenshots"}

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


def build_app_archive(output):
    subprocess.run([str(ROOT / "install-extension.sh"), "--build-only", "--no-apple-art"],
                   cwd=ROOT, check=True)
    sys_path = str(NANOAPPS / "tools")
    sys.path.insert(0, sys_path)
    try:
        from package_app import package_app
        app_zip = package_app("aap_ctl")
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
    root = Path(root)
    for current, dirs, filenames in os.walk(root, topdown=True, followlinks=False):
        current_path = Path(current)
        dirs[:] = sorted(
            name for name in dirs
            if name not in EXCLUDED_DIRS and not (current_path / name).is_symlink()
            and (current_path / name).relative_to(root).as_posix() not in EXCLUDED_TREES
        )
        for name in sorted(filenames):
            path = current_path / name
            if (name == ".DS_Store" or path.is_symlink() or
                    path.suffix.lower() in EXCLUDED_SUFFIXES or
                    path.relative_to(root).as_posix() in EXCLUDED_FILES):
                continue
            yield path


def write_source_archive(output):
    output = Path(output)
    archive_root = output.stem

    def write(pending):
        with zipfile.ZipFile(pending, "w", compression=zipfile.ZIP_DEFLATED,
                             compresslevel=6) as archive:
            for path in sorted(source_files(), key=lambda p: p.relative_to(ROOT).as_posix()):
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
