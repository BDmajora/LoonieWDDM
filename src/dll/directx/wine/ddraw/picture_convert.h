/*
 * PROJECT:     LiberNT DirectDraw
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Conversion of whole pictures for the display
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include <assert.h>
#include <stdint.h>
#include <string.h>

template <class Convert>
static inline void DDrawConvertPicture(const uint8_t *pixels, size_t pitch, uint32_t width, uint32_t height, uint32_t pixel_bytes,
                                       uint32_t *out, uint32_t *colors, bool *ready, Convert convert)
{
    assert(pixels);
    assert(out);
    assert(pixel_bytes >= 1 && pixel_bytes <= 4);
    assert(pitch >= (size_t)width * pixel_bytes);
    if (pixel_bytes == 2 && colors)
    {
        assert(ready);
        for (uint32_t raw = 0; !*ready && raw < 65536; ++raw) colors[raw] = convert(raw);
        *ready = true;
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint16_t *from = reinterpret_cast<const uint16_t *>(pixels + y * pitch);
            uint32_t *to = out + (size_t)y * width;
            for (uint32_t x = 0; x < width; ++x) to[x] = colors[from[x]];
        }
        return;
    }
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
        {
            uint32_t raw = 0;
            memcpy(&raw, pixels + y * pitch + (size_t)x * pixel_bytes, pixel_bytes);
            out[(size_t)y * width + x] = convert(raw);
        }
}
