#include "aap_present.h"
#include "hb_lv_surface.h"
#include <stdint.h>

/* The SDK's fast presenter is tied to its full-screen back buffer. This
 * equivalent writes to the direct-render framebuffer without that allocation. */
void aap_present565(const void *pic, int stride, int pic_h, int sy)
{
    static uint32_t red[32], green[64], blue[32];
    static int initialized;
    uint32_t *fb = hb_lv_framebuffer();
    int w = hb_lv_fb_width(), h = hb_lv_fb_height();
    if (!fb || !pic || w <= 0 || h <= 0 || (w & 1) ||
        stride <= 0 || (stride & 3) || w > stride / 2 || pic_h < h)
        return;
    if (sy > pic_h - h) sy = pic_h - h;
    if (sy < 0) return;
    if (!initialized) {
        for (int x = 0; x < 32; x++) {
            red[x] = (uint32_t)((x * 2106) >> 8) << 16;
            blue[x] = (uint32_t)((x * 2106) >> 8);
        }
        for (int x = 0; x < 64; x++)
            green[x] = (uint32_t)((x * 1037) >> 8) << 8;
        initialized = 1;
    }
    for (int y = 0; y < h; y++) {
        const uint32_t *src = (const uint32_t *)((const uint8_t *)pic + (sy + y) * stride);
        uint32_t *dst = fb + y * w;
        for (int x = 0; x < w / 2; x++) {
            uint32_t two = src[x], a = two & 0xffffu, b = two >> 16;
            dst[2 * x] = 0xff000000u | red[a >> 11] | green[(a >> 5) & 63u] | blue[a & 31u];
            dst[2 * x + 1] = 0xff000000u | red[b >> 11] | green[(b >> 5) & 63u] | blue[b & 31u];
        }
    }
}
