"""The app's resident installer (app/aap_ctl/aap_install.c), run on the desktop against made-up and real residents.

    NANOAPPS=<tree built by install.sh --build-only> python3 tools/test_aap_install.py

RESIDENT_SAMPLES may name directories (separated by ":") with real resident*.hbapp files, and THEMER_PATCHER a host
build of Themer's patcher (called with a file to patch in place); those tests are skipped without them."""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
NANO = Path(os.environ.get("NANOAPPS", ROOT / ".nanoapps-compatible"))
BLOB = (NANO / "system/airpods_extension/build/airpods_extension.hbapp").read_bytes()
MARK = b"N7AIRPODS_EXTENSION_REC\0"
(NONE, READY, UPDATE, WORKING, RESTART, NEWER, BUILT_IN, MISSING, DAMAGED, TOO_BIG, NO_MEMORY, WRITE_FAILED,
 BROKEN) = range(13)

SHIM = r"""
#include <stdlib.h>
#include <string.h>
#include "hb_sdk.h"
#include "aap_install.h"
typedef struct { char path[64]; uint8_t data[1 << 20]; uint32_t n; } file_t;
static file_t f[2];
int fail_writes, damage_writes, allocs_left = 100, live;       /* faults, counted down */
static file_t *at(const char *p) { return &f[strcmp(p, AAP_RESIDENT_PATH) != 0]; }
void put(int i, const uint8_t *d, uint32_t n) { memcpy(f[i].data, d, n); f[i].n = n; }
uint32_t get(int i, uint8_t *d) { memcpy(d, f[i].data, f[i].n); return f[i].n; }
uint32_t hb_fs_size(const char *p) { return at(p)->n; }
uint32_t hb_fs_read_chunked(const char *p, void *d, uint32_t n)
{ file_t *x = at(p); if (n > x->n) n = x->n; memcpy(d, x->data, n); return n; }
bool hb_fs_write(const char *p, const void *d, uint32_t n)
{
    file_t *x = at(p);
    int bit = x == f ? 1 : 2;                                   /* 1 = the resident, 2 = the backup */
    if (fail_writes & bit) { memcpy(x->data, d, n / 2); x->n = n / 2; fail_writes >>= 2; return false; }
    memcpy(x->data, d, n); x->n = n;
    if (damage_writes & bit) { x->data[n / 3] ^= 1; damage_writes >>= 2; }
    return true;
}
void *hb_os_alloc(uint32_t n) { if (allocs_left-- <= 0) return 0; live++; return malloc(n); }
void hb_os_free(void *p) { live--; free(p); }
"""


def fnv(data):
    h = 0x811C9DC5
    for byte in data:
        h = (h ^ byte) * 0x01000193 & 0xFFFFFFFF
    return h


def seal(body, version=0x1234):
    if version is not None:
        body += struct.pack("<4I", 0x52564248, 2, 0x01010002, version)
    return body + struct.pack("<I", fnv(body))


def parse(data):
    """The boot loader's checks."""
    magic, entry, size, span, count, align = struct.unpack_from("<6I", data)
    assert magic == 0x314C5248 and align in (1, 2, 4, 8, 16, 32) and size <= span <= 1 << 20 and entry < size
    body = 24 + size + 4 * count
    assert len(data) - body in (4, 20) and fnv(data[:-4]) == struct.unpack("<I", data[-4:])[0]
    relocs = struct.unpack_from(f"<{count}I", data, 24 + size)
    assert all(not r & 3 and r <= size - 4 for r in relocs)
    assert all(b >= a + 4 for a, b in zip(relocs, relocs[1:]))
    return dict(entry=entry, image=data[24:24 + size], span=span, relocs=relocs, align=align, trailer=data[body:-4])


def pack(image, span, entry, relocs, align=16, version=0x1234):
    return seal(struct.pack("<6I", 0x314C5248, entry, len(image), span, len(relocs), align) + image +
                struct.pack(f"<{len(relocs)}I", *relocs), version)


def made_up(size=4096, bss=904, version=0x1234):
    image = bytearray((i * 7 + (i >> 8)) & 0xFF for i in range(size))
    relocs = list(range(64, size - 4, 128))
    for r in relocs:
        struct.pack_into("<I", image, r, r // 2)
    return pack(bytes(image), size + bss, 0x100, relocs, version=version)


def add_on(data, size=600, entry=True):
    """Another app's add-on on top of `data`, the way Themer and Layouts do it."""
    p = parse(data)
    own = bytearray(b"other add-on ".ljust(size, b"\x5a"))
    start = p["span"]
    struct.pack_into("<I", own, 64, start + 32)
    return pack(p["image"].ljust(start, b"\0") + bytes(own), start + size + 100,
                start + 16 if entry else p["entry"], list(p["relocs"]) + [start + 64], p["align"])


def record(image, nth=0):
    at = -1
    for _ in range(nth + 1):
        at = image.index(MARK, at + 1)
    return at, struct.unpack_from("<6I", image, at + 24)


def with_version(blob, version):
    out = bytearray(blob)
    struct.pack_into("<I", out, out.index(MARK) + 24, version)
    return bytes(out)


VERSION = record(BLOB)[1][0]


class InstallTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        (d / "shim.c").write_text(SHIM + "const uint8_t aap_extension_blob[] = {" + ",".join(map(str, BLOB)) +
                                  "};\nconst uint32_t aap_extension_blob_size = sizeof aap_extension_blob;\n")
        subprocess.run(["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-shared", "-fPIC", "-I", ROOT / "app/aap_ctl",
                        "-I", NANO / "sdk", "-I", ROOT / "integration/compatible/system/airpods_extension",
                        "-o", d / "install.so", d / "shim.c", ROOT / "app/aap_ctl/aap_install.c"], check=True)
        cls.lib = ctypes.CDLL(str(d / "install.so"))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def compose(self, old, ext=BLOB):
        n = ctypes.c_uint32()
        work = ctypes.create_string_buffer(old, len(old))
        dry = self.lib.aap_install_compose(work, len(old), ext, len(ext), None, ctypes.byref(n))
        if dry not in (READY, UPDATE):
            return dry, None
        out = ctypes.create_string_buffer(n.value)
        work = ctypes.create_string_buffer(old, len(old))
        self.assertEqual(self.lib.aap_install_compose(work, len(old), ext, len(ext), out, ctypes.byref(n)), dry)
        return dry, out.raw

    def check_added(self, old, new, blob=BLOB, changed=()):
        """Everything of the old resident is where it was; the add-on is complete, relocated and first."""
        a, b, x = parse(old), parse(new), parse(seal(blob, None))
        start = (a["span"] + 15) & ~15
        keep = bytearray(b["image"][:len(a["image"])])
        for at, before in changed:
            keep[at:at + len(before)] = before
        self.assertEqual(bytes(keep), a["image"])
        self.assertFalse(any(b["image"][len(a["image"]):start]))
        self.assertEqual(b["relocs"], a["relocs"] + tuple(start + r for r in x["relocs"]))
        self.assertEqual((b["span"], b["trailer"]), (start + x["span"], a["trailer"]))
        at, (_, off, first, end, entry, following) = record(b["image"][start:])
        self.assertEqual((off, first, end, following), (0, start, start + parse_end(x), a["entry"]))
        self.assertEqual(b["entry"], entry & ~1)
        own = bytearray(b["image"][start:])
        for r in x["relocs"]:
            struct.pack_into("<I", own, r, (struct.unpack_from("<I", own, r)[0] - start) & 0xFFFFFFFF)
        struct.pack_into("<I", own, at + 24 + 8, struct.unpack_from("<I", x["image"], at + 24 + 8)[0])
        struct.pack_into("<I", own, at + 24 + 20, struct.unpack_from("<I", x["image"], at + 24 + 20)[0])
        self.assertEqual(bytes(own), x["image"])

    def test_added_to_a_plain_resident_and_to_one_with_add_ons(self):
        for version in (0x1234, None):
            base = made_up(version=version)
            for old in (base, add_on(base), add_on(add_on(base), entry=False)):
                status, new = self.compose(old)
                self.assertEqual(status, READY)
                self.check_added(old, new)
                self.assertEqual(self.compose(new)[0], RESTART)
                self.assertEqual(self.compose(add_on(new))[0], RESTART)

    def test_update_replaces_the_last_add_on(self):
        for base in (made_up(), add_on(made_up())):
            _, first = self.compose(base)
            status, second = self.compose(first, with_version(BLOB, VERSION + 1))
            self.assertEqual(status, UPDATE)
            self.assertEqual(second, self.compose(base, with_version(BLOB, VERSION + 1))[1])
            self.assertEqual(self.compose(second)[0], NEWER)

    def test_update_under_other_add_ons_switches_the_old_one_off(self):
        newer = with_version(BLOB, VERSION + 1)
        for entry in (True, False):
            old = add_on(self.compose(made_up())[1], entry=entry)
            status, new = self.compose(old, newer)
            self.assertEqual(status, UPDATE)
            at, fields = record(parse(old)["image"])
            self.assertEqual(fields[1], 0)
            self.assertEqual(record(parse(new)["image"])[1][:2], (VERSION, 1))
            image = parse(new)["image"]
            self.assertEqual(record(image, 1)[1][:2], (VERSION + 1, 0))
            self.assertEqual(record(image, 1)[1][5], parse(old)["entry"])
            self.assertEqual(image[:at + 28] + bytes(4) + image[at + 32:len(parse(old)["image"])], parse(old)["image"])
            # and once more: only the newest is replaced
            status, third = self.compose(new, with_version(BLOB, VERSION + 2))
            self.assertEqual((status, len(third)), (UPDATE, len(new)))

    def test_nothing_looks_like_themers_registration_call(self):
        image = parse(seal(BLOB, None))["image"]
        code = struct.unpack(f"<{len(image) // 2}H", image[:len(image) & ~1])
        for a, b, c, d, e in zip(code, code[1:], code[2:], code[3:], code[4:]):
            self.assertFalse(a >> 8 == 0x4B and b & 0xF800 == 0xF000 and c & 0xD000 == 0xD000 and d >> 8 == 0x4B
                             and e == 0x6018)

    def test_unknown_built_in_support_is_refused(self):
        p = parse(made_up())
        image = bytearray(p["image"])
        image[2001:2009] = b"AAPOPEN "
        self.assertEqual(self.compose(pack(bytes(image), p["span"], p["entry"], p["relocs"]))[0], BUILT_IN)
        built = NANO / "system/silver_resident/build/silver_resident.hbapp"
        self.assertEqual(self.compose(seal(built.read_bytes()))[0], BUILT_IN)

    def test_damaged_files_are_refused(self):
        good = made_up()
        for n in list(range(0, 60)) + [len(good) - 1, len(good) - 4, len(good) - 20]:
            self.assertEqual(self.compose(good[:n] or b"\0")[0], DAMAGED, n)
        for at in range(0, len(good), 37):
            bad = bytearray(good)
            bad[at] ^= 0x10
            self.assertEqual(self.compose(bytes(bad))[0], DAMAGED, at)
        for word, value in ((1, 0xFFFFFFFE), (2, 0xFFFFFFF0), (3, 0xFFFFFFFF), (4, 0x40000000), (5, 0), (5, 24)):
            bad = bytearray(good[:-4])
            struct.pack_into("<I", bad, 4 * word, value)
            self.assertEqual(self.compose(bytes(bad) + struct.pack("<I", fnv(bad)))[0], DAMAGED)
        self.assertEqual(self.compose(good + b"\0" * 4)[0], DAMAGED)

    def test_loader_limit(self):
        room = (1 << 20) - parse(seal(BLOB, None))["span"] & ~15
        p = parse(made_up())
        fits = pack(p["image"], room, p["entry"], p["relocs"])
        # The file has to stay below 1 MB, too, and here it is almost all image.
        self.assertIn(self.compose(fits)[0], (READY, TOO_BIG))
        self.assertEqual(self.compose(pack(p["image"], room + 1, p["entry"], p["relocs"]))[0], TOO_BIG)
        self.assertEqual(self.compose(pack(p["image"], 700 * 1024, p["entry"], p["relocs"]))[0], READY)

    # ---- the files ----
    def fault(self, **kw):
        for name in ("fail_writes", "damage_writes"):
            ctypes.c_int.in_dll(self.lib, name).value = kw.get(name, 0)
        ctypes.c_int.in_dll(self.lib, "allocs_left").value = kw.get("allocs_left", 100)

    def files(self):
        out = []
        for i in (0, 1):
            buf = ctypes.create_string_buffer(1 << 20)
            n = self.lib.get(i, buf)
            out.append(buf.raw[:n])
        return out

    def test_install_writes_backup_and_resident(self):
        self.fault()
        old = add_on(made_up())
        self.lib.put(0, old, len(old))
        self.lib.put(1, b"", 0)
        self.assertEqual(self.lib.aap_install_check(), READY)
        self.assertEqual(self.files(), [old, b""])
        self.assertEqual(self.lib.aap_install_run(), RESTART)
        self.assertEqual(self.files(), [self.compose(old)[1], old])
        self.assertEqual(self.lib.aap_install_check(), RESTART)
        self.assertEqual(self.lib.aap_install_run(), RESTART)
        self.assertEqual(self.files()[1], old)
        self.lib.put(0, b"", 0)
        self.assertEqual(self.lib.aap_install_run(), MISSING)

    def test_failures_leave_the_old_resident(self):
        old = made_up()
        cases = [(dict(allocs_left=n), NO_MEMORY) for n in range(3)]
        for kind in ("fail_writes", "damage_writes"):
            cases += [({kind: 2}, WRITE_FAILED), ({kind: 1}, WRITE_FAILED)]
        for faults, expected in cases:
            self.lib.put(0, old, len(old))
            self.lib.put(1, b"", 0)
            self.fault(**faults)
            self.assertEqual(self.lib.aap_install_run(), expected, faults)
            self.assertEqual(self.files()[0], old, faults)
            self.assertEqual(ctypes.c_int.in_dll(self.lib, "live").value, 0)
        self.lib.put(0, old, len(old))
        self.fault(fail_writes=1 | 1 << 2)
        self.assertEqual(self.lib.aap_install_run(), BROKEN)
        self.assertEqual(self.files()[1], old)

    # ---- real residents ----
    def samples(self):
        dirs = os.environ.get("RESIDENT_SAMPLES")
        if not dirs:
            self.skipTest("RESIDENT_SAMPLES not set")
        seen = {}
        for d in dirs.split(":"):
            for f in sorted(Path(d).rglob("resident*.hbapp")):
                seen.setdefault(f.read_bytes(), f)
        return seen

    def test_real_residents(self):
        count = {}
        for data, path in self.samples().items():
            status, new = self.compose(data)
            count[status] = count.get(status, 0) + 1
            if status != READY:
                continue
            changed = [(i, parse(data)["image"][i:i + 4]) for i in SITES
                       if parse(new)["image"][i:i + 4] != parse(data)["image"][i:i + 4]]
            self.check_added(data, new, changed=changed)
            if changed:
                self.assertIn(len(changed), (4, 6), path)
            self.assertEqual(self.compose(new)[0], RESTART)
            status, newer = self.compose(new, with_version(BLOB, VERSION + 1))
            self.assertEqual((status, newer), (UPDATE, self.compose(data, with_version(BLOB, VERSION + 1))[1]), path)
        print("real residents by status:", count)

    def test_themer_before_and_after(self):
        tool = os.environ.get("THEMER_PATCHER")
        if not tool:
            self.skipTest("THEMER_PATCHER not set")
        tried = 0
        for data, path in self.samples().items():
            if b"THEMER_V" in data or b"WPBOOT  " in data or self.compose(data)[0] != READY:
                continue
            with tempfile.TemporaryDirectory() as d:
                t = Path(d) / "t.hbapp"
                t.write_bytes(data)
                subprocess.run([tool, t], cwd=d, capture_output=True)
                themed = t.read_bytes()
                if themed == data:
                    continue
                t.write_bytes(self.compose(data)[1])
                subprocess.run([tool, t], cwd=d, capture_output=True)
                after = t.read_bytes()
            tried += 1
            self.assertEqual(self.compose(themed)[0], READY, path)
            self.assertIn(b"THEMER_V10_ICONS_10", after, path)
            p = parse(after)
            self.assertEqual(p["entry"], record(p["image"])[1][4] & ~1)
            self.assertEqual(self.compose(after)[0], RESTART)
            self.assertEqual(self.compose(after, with_version(BLOB, VERSION + 1))[0], UPDATE)
        print("residents Themer accepted before and after:", tried)
        self.assertTrue(tried)


SITES = [0x5CAC, 0x582C, 0x4DA0, 0x5034, 0x855C, 0x87D0, 0x6948, 0x7D10, 0x789C, 0x747C]


def parse_end(x):
    return record(x["image"])[1][3]


if __name__ == "__main__":
    unittest.main()
