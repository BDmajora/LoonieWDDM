/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A 16-bit picture is shown without converting each of its pixels by itself
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <stdio.h>
#include <vector>
#include "../../../dll/directx/wine/ddraw/picture_convert.h"

static unsigned checks, failures, conversions;
#define CHECK(e) do { ++checks; if (!(e)) { ++failures; fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #e); } } while (0)

static uint32_t From565(uint32_t raw)
{
    ++conversions;
    return 0xFF000000u | ((raw >> 11) * 255 / 31) << 16 | ((raw >> 5 & 63) * 255 / 63) << 8 | (raw & 31) * 255 / 31;
}

static uint32_t From24(uint32_t raw)
{
    ++conversions;
    return raw | 0xFF000000u;
}

static uint32_t Inverted(uint32_t raw)
{
    ++conversions;
    return ~raw;
}

int main()
{
    enum { WIDTH = 640, HEIGHT = 480, PITCH = WIDTH * 2 + 6 };
    std::vector<uint8_t> pixels(PITCH * HEIGHT);
    std::vector<uint32_t> out(WIDTH * HEIGHT), colors(65536);
    bool ready = false, same = true;

    for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i)
    {
        uint16_t raw = (uint16_t)i;
        memcpy(&pixels[i / WIDTH * PITCH + i % WIDTH * 2], &raw, 2);
    }
    DDrawConvertPicture(pixels.data(), PITCH, WIDTH, HEIGHT, 2, out.data(), colors.data(), &ready, From565);
    CHECK(conversions <= 65536);
    for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) same = same && out[i] == From565((uint16_t)i);
    CHECK(same);

    conversions = 0;
    DDrawConvertPicture(pixels.data(), PITCH, WIDTH, HEIGHT, 2, out.data(), colors.data(), &ready, From565);
    CHECK(conversions == 0);
    CHECK(out[31] == 0xFF0000FFu && out[0xF800] == 0xFFFF0000u);

    ready = false;
    DDrawConvertPicture(pixels.data(), PITCH, WIDTH, HEIGHT, 2, out.data(), colors.data(), &ready, Inverted);
    CHECK(out[5] == ~5u);

    conversions = 0;
    const uint8_t wide[] = {1, 2, 3, 4, 5, 6, 0, 7, 8, 9, 10, 11, 12, 0};
    DDrawConvertPicture(wide, 7, 2, 2, 3, out.data(), colors.data(), &ready, From24);
    CHECK(out[0] == 0xFF030201u && out[1] == 0xFF060504u && out[2] == 0xFF090807u && out[3] == 0xFF0C0B0Au);
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
