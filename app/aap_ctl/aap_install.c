/* aap_install.c: see aap_install.h. File layout (tools/mkrelocapp.py, wrap_resident_slot.py in NanoApps):
 *   6 words: 'HRL1', entry, image size, span (image + zeroed memory), relocation count, alignment
 *   image, relocation offsets, optionally 'HBVR' + ABI + firmware + version, FNV-1a of everything before it */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "aap_install.h"
#include "airpods_extension.h"
#include <stddef.h>
#include <string.h>

#define HRL1      0x314c5248u
#define HBVR      0x52564248u
#define HEAD      24u
#define MAX_SPAN  (1024u * 1024u)       /* the boot loader's limit */
#define MAX_FILE  (1024u * 1024u)
#define NO_RECORD 0xffffffffu

extern const uint8_t aap_extension_blob[];
extern const uint32_t aap_extension_blob_size;

static uint32_t rd(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void wr(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t fnv(const uint8_t *p, uint32_t n)
{
    uint32_t h = 0x811c9dc5u;
    while (n--) h = (h ^ *p++) * 0x01000193u;
    return h;
}

typedef struct { uint32_t entry, image, span, relocs, align; } head_t;

/* The boot loader's own checks: header, sizes and relocations of a packed image that is `n` bytes without trailer. */
static int read_head(const uint8_t *f, uint32_t n, head_t *h)
{
    if (n < HEAD || rd(f) != HRL1) return 0;
    h->entry = rd(f + 4); h->image = rd(f + 8); h->span = rd(f + 12); h->relocs = rd(f + 16); h->align = rd(f + 20);
    if (!h->align || h->align > 32u || (h->align & (h->align - 1u)) || h->image < 4u || h->image > h->span ||
        h->span > MAX_SPAN || h->entry >= h->image || (h->entry & 1u) || h->image > n - HEAD ||
        h->relocs > (n - HEAD - h->image) / 4u)
        return 0;
    const uint8_t *r = f + HEAD + h->image;
    for (uint32_t i = 0, prior = 0; i < h->relocs; i++) {
        uint32_t off = rd(r + 4u * i);
        if ((off & 3u) || off > h->image - 4u || (i && off <= prior)) return 0;
        prior = off;
    }
    return 1;
}

/* The next add-on record at or after `from`, as an image offset. */
static uint32_t find_record(const uint8_t *image, uint32_t n, uint32_t from)
{
    for (uint32_t o = from; n >= sizeof(airpods_ext_record_t) && o <= n - sizeof(airpods_ext_record_t); o += 4u)
        if (image[o] == 'N' && memcmp(image + o, AIRPODS_EXT_MARKER, sizeof AIRPODS_EXT_MARKER) == 0) return o;
    return NO_RECORD;
}
#define FIELD(o, f) ((o) + (uint32_t)offsetof(airpods_ext_record_t, f))

/* The two released residents with AirPods support built in. Their hooks return at once when these functions do, so
 * the add-on can take over; they are recognised by the exact code at all of the places. */
typedef struct { uint32_t off; uint8_t code[8]; } site_t;
static const site_t k_v012[] = {
    { 0x5cac, { 0x08,0xb5,0x0b,0x22,0x13,0x4b,0xff,0x20 } },     /* hb_aap_init       */
    { 0x582c, { 0xa1,0x4b,0x2d,0xe9,0xf0,0x4f,0x87,0xb0 } },     /* hb_aap_poll       */
    { 0x4da0, { 0x2d,0xe9,0xf7,0x4f,0x69,0x4e,0x33,0x68 } },     /* btlog_install     */
    { 0x5034, { 0x13,0xb5,0x1d,0x4a,0x1d,0x49,0x1e,0x4c } },     /* did_spoof_install */
};
static const site_t k_v113[] = {
    { 0x855c, { 0x08,0xb5,0x0b,0x22,0x13,0x4b,0xff,0x20 } },     /* hb_aap_init            */
    { 0x87d0, { 0xa5,0x4b,0x2d,0xe9,0xf0,0x4f,0x8b,0xb0 } },     /* hb_aap_poll            */
    { 0x6948, { 0x2d,0xe9,0xf7,0x4f,0x98,0x48,0x05,0xf0 } },     /* btlog_install          */
    { 0x7d10, { 0x13,0xb5,0x1d,0x4a,0x1d,0x49,0x1e,0x4c } },     /* did_spoof_install      */
    { 0x789c, { 0xf7,0xb5,0x06,0x46,0x24,0x4d,0x2b,0x68 } },     /* aap_volume_sync_init   */
    { 0x747c, { 0x10,0xb5,0x04,0x46,0x1b,0x48,0x05,0xf0 } },     /* stock_volume_sync_init */
};
static const uint8_t k_return_0[4] = { 0x00,0x20, 0x70,0x47 };   /* movs r0, #0; bx lr */

/* 1 = these are the built-in functions (now switched off), 0 = some other resident. */
static int switch_off(uint8_t *image, uint32_t n, const site_t *s, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *p = image + s[i].off;
        if (s[i].off + 8u > n || memcmp(p + 4, s[i].code + 4, 4) != 0 ||
            (memcmp(p, s[i].code, 4) != 0 && memcmp(p, k_return_0, 4) != 0))
            return 0;
    }
    for (unsigned i = 0; i < count; i++) memcpy(image + s[i].off, k_return_0, 4);
    return 1;
}

/* A trace tag that every version of the AirPods code has. */
static int has_airpods_code(const uint8_t *image, uint32_t from, uint32_t to)
{
    for (; from + 8u <= to; from++)
        if (image[from] == 'A' && memcmp(image + from, "AAPOPEN ", 8) == 0) return 1;
    return 0;
}

aap_install_t aap_install_compose(uint8_t *old, uint32_t old_n, const uint8_t *ext, uint32_t ext_n,
                                  uint8_t *out, uint32_t *out_n)
{
    head_t b, x;
    uint32_t body, rec, xrec, from, align, start, image_n, relocs_n, i;
    uint8_t *image = old + HEAD, *p;
    const uint8_t *relocs, *trailer;
    aap_install_t result = AAP_INST_READY;
    int known;

    if (!read_head(ext, ext_n, &x) || ext_n != HEAD + x.image + 4u * x.relocs ||
        (xrec = find_record(ext + HEAD, x.image, 0)) == NO_RECORD)
        return AAP_INST_DAMAGED;
    if (old_n < HEAD + 4u || !read_head(old, old_n - 4u, &b)) return AAP_INST_DAMAGED;
    body = HEAD + b.image + 4u * b.relocs;
    if ((old_n - body != 4u && old_n - body != 20u) || (old_n - body == 20u && rd(old + body) != HBVR) ||
        fnv(old, old_n - 4u) != rd(old + old_n - 4u))
        return AAP_INST_DAMAGED;
    relocs = image + b.image;
    trailer = old + body;

    /* AirPods support that is part of the resident itself: a released version is switched off, others refused. */
    known = switch_off(image, b.image, k_v113, sizeof k_v113 / sizeof k_v113[0]) ||
            switch_off(image, b.image, k_v012, sizeof k_v012 / sizeof k_v012[0]);
    /* Add-ons of ours that are already there. */
    from = 0;
    for (rec = 0; (rec = find_record(image, b.image, rec)) != NO_RECORD; rec += 4u) {
        uint32_t version = rd(image + FIELD(rec, version)), first = rd(image + FIELD(rec, start));
        uint32_t end = rd(image + FIELD(rec, end)), entry = rd(image + FIELD(rec, entry)) & ~1u;
        uint32_t next = rd(image + FIELD(rec, next_entry)) & ~1u;
        if (first > rec || end <= rec || end > b.span || entry < first || entry >= b.image || next >= first)
            return AAP_INST_DAMAGED;
        if (!known && has_airpods_code(image, from, first)) return AAP_INST_BUILT_IN;
        if (!rd(image + FIELD(rec, disabled))) {
            uint32_t mine = rd(ext + HEAD + FIELD(xrec, version));
            if (version == mine) return AAP_INST_RESTART;
            if (version > mine) return AAP_INST_NEWER;
            result = AAP_INST_UPDATE;
            if (b.entry == entry && b.span - end < 32u) {       /* nothing came after it: take it out */
                while (b.relocs && rd(relocs + 4u * (b.relocs - 1u)) >= first) b.relocs--;
                b.span = b.image = first;
                b.entry = next;
                break;
            }
            wr(image + FIELD(rec, disabled), 1u);                /* others did: leave it, switched off */
        }
        from = end < b.image ? end : b.image;
    }
    if (!known && has_airpods_code(image, from, b.image))
        return AAP_INST_BUILT_IN;

    align = b.align > x.align ? b.align : x.align;
    start = (b.span + align - 1u) & ~(align - 1u);
    if (x.span > MAX_SPAN || start > MAX_SPAN - x.span) return AAP_INST_TOO_BIG;
    image_n = start + x.image;
    relocs_n = b.relocs + x.relocs;
    *out_n = HEAD + image_n + 4u * relocs_n + (old_n - body);
    if (*out_n > MAX_FILE) return AAP_INST_TOO_BIG;
    if (!out) return result;

    wr(out, HRL1);
    wr(out + 8, image_n);
    wr(out + 12, start + x.span);
    wr(out + 16, relocs_n);
    wr(out + 20, align);
    p = out + HEAD;
    memcpy(p, image, b.image);
    memset(p + b.image, 0, start - b.image);                     /* its zeroed memory, now inside the file */
    memcpy(p + start, ext + HEAD, x.image);
    memcpy(p + image_n, relocs, 4u * b.relocs);
    for (i = 0; i < x.relocs; i++) {
        uint32_t off = rd(ext + HEAD + x.image + 4u * i);
        wr(p + start + off, rd(p + start + off) + start);
        wr(p + image_n + 4u * (b.relocs + i), start + off);
    }
    wr(p + start + FIELD(xrec, start), start);
    wr(p + start + FIELD(xrec, next_entry), b.entry);
    wr(out + 4, rd(p + start + FIELD(xrec, entry)) & ~1u);
    memcpy(out + *out_n - (old_n - body), trailer, old_n - body);
    wr(out + *out_n - 4u, fnv(out, *out_n - 4u));
    return result;
}

/* ---- the files ---- */
static aap_install_t load(uint8_t **file, uint32_t *n)
{
    *file = 0;
    if (!aap_extension_blob_size) return AAP_INST_NONE;          /* built without the add-on */
    *n = hb_fs_size(AAP_RESIDENT_PATH);
    if (!*n) return AAP_INST_MISSING;
    if (*n > MAX_FILE) return AAP_INST_DAMAGED;
    *file = (uint8_t *)hb_os_alloc(*n);
    if (!*file) return AAP_INST_NO_MEMORY;
    if (hb_fs_read_chunked(AAP_RESIDENT_PATH, *file, *n) == *n) return AAP_INST_READY;
    hb_os_free(*file);
    *file = 0;
    return AAP_INST_DAMAGED;
}

/* Writes the file and compares what the disk then holds; `back` has room for all of it. */
static int write_file(const char *path, const uint8_t *data, uint32_t n, uint8_t *back)
{
    return hb_fs_write(path, data, n) && hb_fs_size(path) == n && hb_fs_read_chunked(path, back, n) == n &&
           memcmp(back, data, n) == 0;
}

aap_install_t aap_install_check(void)
{
    uint8_t *old;
    uint32_t n, out_n;
    aap_install_t r = load(&old, &n);
    if (r != AAP_INST_READY) return r;
    r = aap_install_compose(old, n, aap_extension_blob, aap_extension_blob_size, 0, &out_n);
    hb_os_free(old);
    return r;
}

aap_install_t aap_install_run(void)
{
    uint8_t *old, *out, *back;
    uint32_t n, out_n = 0;
    aap_install_t r = load(&old, &n);
    if (r != AAP_INST_READY) return r;

    /* The backup comes first, and from the bytes just read: composing changes them. */
    r = aap_install_compose(old, n, aap_extension_blob, aap_extension_blob_size, 0, &out_n);
    if (r != AAP_INST_READY && r != AAP_INST_UPDATE) { hb_os_free(old); return r; }
    out = (uint8_t *)hb_os_alloc(out_n);
    back = out ? (uint8_t *)hb_os_alloc(out_n > n ? out_n : n) : 0;      /* everything is at hand before writing */
    if (!back) {
        if (out) hb_os_free(out);
        hb_os_free(old);
        return AAP_INST_NO_MEMORY;
    }
    if (hb_fs_read_chunked(AAP_RESIDENT_PATH, old, n) != n || !write_file(AAP_RESIDENT_BACKUP_PATH, old, n, back)) {
        hb_os_free(back); hb_os_free(out); hb_os_free(old);
        return AAP_INST_WRITE_FAILED;
    }
    r = aap_install_compose(old, n, aap_extension_blob, aap_extension_blob_size, out, &out_n);
    if (r == AAP_INST_READY || r == AAP_INST_UPDATE) {
        if (write_file(AAP_RESIDENT_PATH, out, out_n, back)) {
            r = AAP_INST_RESTART;
        } else {
            /* Put the old one back, from the verified backup. */
            r = hb_fs_read_chunked(AAP_RESIDENT_BACKUP_PATH, old, n) == n &&
                rd(old + n - 4u) == fnv(old, n - 4u) && write_file(AAP_RESIDENT_PATH, old, n, back)
                ? AAP_INST_WRITE_FAILED : AAP_INST_BROKEN;
        }
    }
    hb_os_free(back);
    hb_os_free(out);
    hb_os_free(old);
    return r;
}
