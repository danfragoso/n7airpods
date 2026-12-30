#include "aap_present.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t fb[8];
static int width = 4, height = 2;

void *hb_lv_framebuffer(void) { return fb; }
int hb_lv_fb_width(void) { return width; }
int hb_lv_fb_height(void) { return height; }

int main(void)
{
    const uint32_t picture[] = {
        0x07e0f800u, 0xffff001fu,
        0x001f07e0u, 0x0000f800u,
        0xffff0000u, 0x07e0001fu,
    };
    const uint32_t expected[] = {
        0xff00ff00u, 0xff0000ffu, 0xffff0000u, 0xff000000u,
        0xff000000u, 0xffffffffu, 0xff0000ffu, 0xff00ff00u,
    };
    aap_present565(picture, 8, 3, 10);
    assert(memcmp(fb, expected, sizeof fb) == 0);

    memset(fb, 0, sizeof fb);
    aap_present565(picture, 8, 3, -1);
    aap_present565(picture, 4, 3, 0);
    aap_present565(picture, 8, 1, 0);
    width = 3;
    aap_present565(picture, 8, 3, 0);
    for (unsigned i = 0; i < sizeof fb / sizeof fb[0]; i++)
        assert(fb[i] == 0);
    puts("AirPods presenter tests passed");
    return 0;
}
