#!/usr/bin/env python3
"""Build the matching 1.1.3 app/resident ZIP and developer source ZIP."""

import hashlib
import os
from pathlib import Path
import subprocess
import sys

from package_airpods_release import release_environment, write_source_archive

ROOT = Path(__file__).resolve().parents[1]
VERSION = "1.1.3"
RELEASE_EPOCH = "1798336559"
NANOAPPS = Path(os.environ.get("NANOAPPS", ROOT / ".nanoapps-compatible")).resolve()
PREBUILT = ROOT / "build" / f"n7airpods-{VERSION}-prebuilt.zip"
SOURCE = ROOT / "build" / "packages" / f"n7airpods-{VERSION}-source.zip"
CHECKSUM = ROOT / "build" / "SHA256SUMS"


def main():
    for path in (PREBUILT, SOURCE, CHECKSUM):
        if path.exists():
            raise FileExistsError(f"release artifact already exists: {path}")
    env = release_environment()
    env["SOURCE_DATE_EPOCH"] = RELEASE_EPOCH
    subprocess.run([str(ROOT / "install.sh"), "--build-only",
                    "--nanoapps", str(NANOAPPS)],
                   cwd=ROOT, check=True, env=env)
    subprocess.run([sys.executable, str(ROOT / "tools/prebuilt.py"), str(NANOAPPS), VERSION],
                   cwd=ROOT, check=True, env=env)
    subprocess.run([sys.executable, str(ROOT / "tools/test_prebuilt.py"), str(NANOAPPS),
                    str(PREBUILT)], cwd=ROOT, check=True, env=env)
    write_source_archive(SOURCE)
    with CHECKSUM.open("a") as sums:
        sums.write(f"{hashlib.sha256(SOURCE.read_bytes()).hexdigest()}  {SOURCE.name}\n")
    print(f"Prebuilt package: {PREBUILT}")
    print(f"Developer source: {SOURCE}")


if __name__ == "__main__":
    main()
