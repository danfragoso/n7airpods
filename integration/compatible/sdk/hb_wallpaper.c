#include "hb_wallpaper.h"

#define BMH_HEADER_SIZE 36u
#define BMH_PALETTE_OFFSET BMH_HEADER_SIZE
#define BMH_PIXEL_OFFSET (BMH_PALETTE_OFFSET + HB_WALLPAPER_PALETTE_SIZE * 4u)

static void put_u16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static uint16_t get_u16(const uint8_t *src)
{
    return (uint16_t)src[0] | (uint16_t)((uint16_t)src[1] << 8);
}

static uint32_t get_u32(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint8_t quantize(uint8_t value, uint8_t levels)
{
    return (uint8_t)(((uint32_t)value * (levels - 1u) + 127u) / 255u);
}

static void write_header_and_palette(uint8_t *bmh)
{
    put_u16(bmh + 0, 0x0064u);
    put_u16(bmh + 2, 1u);
    put_u16(bmh + 4, HB_WALLPAPER_WIDTH);
    put_u16(bmh + 6, 8u);
    put_u32(bmh + 8, 0u);
    put_u32(bmh + 12, 0u);
    put_u32(bmh + 16, HB_WALLPAPER_HEIGHT);
    put_u32(bmh + 20, HB_WALLPAPER_WIDTH);
    put_u32(bmh + 24, 0u);
    put_u32(bmh + 28, HB_WALLPAPER_BMH_SIZE - 32u);
    put_u32(bmh + 32, HB_WALLPAPER_PALETTE_SIZE);

    for (uint32_t i = 0; i < HB_WALLPAPER_PALETTE_SIZE; i++) {
        uint8_t red = (uint8_t)(i / 42u);
        uint8_t green = (uint8_t)((i / 6u) % 7u);
        uint8_t blue = (uint8_t)(i % 6u);
        uint8_t *color = bmh + BMH_PALETTE_OFFSET + i * 4u;
        color[0] = (uint8_t)(((uint32_t)blue * 255u + 2u) / 5u);
        color[1] = (uint8_t)(((uint32_t)green * 255u + 3u) / 6u);
        color[2] = (uint8_t)(((uint32_t)red * 255u + 2u) / 5u);
        color[3] = 0xffu;
    }
}

bool hb_wallpaper_bmh_from_source(uint32_t width, uint32_t height,
                                  hb_wallpaper_read_rgb_t read_rgb,
                                  void *context, uint8_t *bmh,
                                  uint32_t bmh_capacity)
{
    uint32_t crop_width, crop_height, crop_x, crop_y;
    uint8_t rgb[3];

    if (!width || !height || width > 4096u || height > 4096u ||
        width > HB_WALLPAPER_MAX_SOURCE_PIXELS / height ||
        !read_rgb || !bmh ||
        bmh_capacity < HB_WALLPAPER_BMH_SIZE)
        return false;

    crop_width = width;
    crop_height = height;
    crop_x = 0;
    crop_y = 0;

    if (width * HB_WALLPAPER_HEIGHT > height * HB_WALLPAPER_WIDTH) {
        crop_width = (height * HB_WALLPAPER_WIDTH) / HB_WALLPAPER_HEIGHT;
        if (!crop_width) crop_width = 1;
        crop_x = (width - crop_width) / 2u;
    } else {
        crop_height = (width * HB_WALLPAPER_HEIGHT) / HB_WALLPAPER_WIDTH;
        if (!crop_height) crop_height = 1;
        crop_y = (height - crop_height) / 2u;
    }

    write_header_and_palette(bmh);
    for (uint32_t y = 0; y < HB_WALLPAPER_HEIGHT; y++) {
        uint32_t source_y = crop_y + (y * crop_height) / HB_WALLPAPER_HEIGHT;
        for (uint32_t x = 0; x < HB_WALLPAPER_WIDTH; x++) {
            uint32_t source_x = crop_x + (x * crop_width) / HB_WALLPAPER_WIDTH;
            if (!read_rgb(context, source_x, source_y, rgb))
                return false;
            uint8_t red = quantize(rgb[0], 6u);
            uint8_t green = quantize(rgb[1], 7u);
            uint8_t blue = quantize(rgb[2], 6u);
            bmh[BMH_PIXEL_OFFSET + y * HB_WALLPAPER_WIDTH + x] =
                (uint8_t)(red * 42u + green * 6u + blue);
        }
    }
    for (uint32_t x = 0; x < HB_WALLPAPER_WIDTH; x++) {
        uint8_t last_full_row =
            bmh[BMH_PIXEL_OFFSET + (HB_WALLPAPER_HEIGHT - 3u) *
                HB_WALLPAPER_WIDTH + x];
        bmh[BMH_PIXEL_OFFSET + (HB_WALLPAPER_HEIGHT - 2u) *
            HB_WALLPAPER_WIDTH + x] = last_full_row;
        bmh[BMH_PIXEL_OFFSET + (HB_WALLPAPER_HEIGHT - 1u) *
            HB_WALLPAPER_WIDTH + x] = last_full_row;
    }
    return true;
}

typedef struct {
    const uint8_t *pixels;
    uint32_t width;
} rgb_image_t;

static bool read_rgb_image(void *context, uint32_t x, uint32_t y,
                           uint8_t rgb[3])
{
    const rgb_image_t *image = (const rgb_image_t *)context;
    const uint8_t *pixel = image->pixels + (y * image->width + x) * 3u;
    rgb[0] = pixel[0];
    rgb[1] = pixel[1];
    rgb[2] = pixel[2];
    return true;
}

bool hb_wallpaper_bmh_from_rgb(const uint8_t *rgb, uint32_t width,
                               uint32_t height, uint8_t *bmh,
                               uint32_t bmh_capacity)
{
    rgb_image_t image;
    if (!rgb) return false;
    image.pixels = rgb;
    image.width = width;
    return hb_wallpaper_bmh_from_source(width, height, read_rgb_image, &image,
                                        bmh, bmh_capacity);
}

bool hb_wallpaper_bmh_validate(const uint8_t *bmh, uint32_t size)
{
    if (!bmh || size != HB_WALLPAPER_BMH_SIZE)
        return false;
    if (get_u16(bmh + 0) != 0x0064u || get_u16(bmh + 2) != 1u ||
        get_u16(bmh + 4) != HB_WALLPAPER_WIDTH || get_u16(bmh + 6) != 8u ||
        get_u32(bmh + 16) != HB_WALLPAPER_HEIGHT ||
        get_u32(bmh + 20) != HB_WALLPAPER_WIDTH ||
        get_u32(bmh + 28) != HB_WALLPAPER_BMH_SIZE - 32u ||
        get_u32(bmh + 32) != HB_WALLPAPER_PALETTE_SIZE)
        return false;
    for (uint32_t i = 0; i < HB_WALLPAPER_WIDTH * HB_WALLPAPER_HEIGHT; i++) {
        if (bmh[BMH_PIXEL_OFFSET + i] >= HB_WALLPAPER_PALETTE_SIZE)
            return false;
    }
    return true;
}

bool hb_wallpaper_bmh_matches(const uint8_t *bmh, const uint8_t *cached,
                              uint32_t size)
{
    if (!bmh || !cached || size != HB_WALLPAPER_BMH_SIZE)
        return false;
    for (uint32_t i = 0; i < size; i++) {
        /* The bitmap property ID differs for each wallpaper cache slot. */
        if (i >= 24u && i < 28u)
            continue;
        if (bmh[i] != cached[i])
            return false;
    }
    return true;
}
