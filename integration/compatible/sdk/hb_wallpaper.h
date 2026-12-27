#ifndef HB_WALLPAPER_H
#define HB_WALLPAPER_H

#include <stdbool.h>
#include <stdint.h>

#define HB_WALLPAPER_WIDTH 240u
#define HB_WALLPAPER_HEIGHT 432u
#define HB_WALLPAPER_PALETTE_SIZE 252u
#define HB_WALLPAPER_BMH_SIZE 0x19914u
#define HB_WALLPAPER_MAX_SOURCE_PIXELS 120000u

typedef bool (*hb_wallpaper_read_rgb_t)(void *context, uint32_t x, uint32_t y,
                                        uint8_t rgb[3]);

bool hb_wallpaper_bmh_from_rgb(const uint8_t *rgb, uint32_t width,
                               uint32_t height, uint8_t *bmh,
                               uint32_t bmh_capacity);
bool hb_wallpaper_bmh_from_source(uint32_t width, uint32_t height,
                                  hb_wallpaper_read_rgb_t read_rgb,
                                  void *context, uint8_t *bmh,
                                  uint32_t bmh_capacity);
bool hb_wallpaper_bmh_validate(const uint8_t *bmh, uint32_t size);
bool hb_wallpaper_bmh_matches(const uint8_t *bmh, const uint8_t *cached,
                              uint32_t size);

#endif
