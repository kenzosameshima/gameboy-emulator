#include "png_write.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum {
    STORED_BLOCK_MAX = 65535,
    HEADER_SIZE = 13,
    CHUNK_EXTRA = 12,               /* its length, name and CRC */
    /* What the file has besides its pixels, without the deflate blocks. */
    PNG_EXTRA = 8 + 3 * CHUNK_EXTRA + HEADER_SIZE + 2 + 4,
    PNG_SIDE_MAX = 1000000
};

uint8_t png_gray(uint8_t shade)
{
    return (uint8_t)(255 - shade * 85);
}

static uint32_t crc32_of(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];

        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }

    return crc ^ 0xFFFFFFFFu;
}

static uint8_t *put_u32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;

    return out + 4;
}

/* Puts a length and a name before the `size` bytes of data that are already 8
 * behind `chunk`, and a CRC after them. Returns the end. */
static uint8_t *close_chunk(uint8_t *chunk, const char *type, size_t size)
{
    put_u32(chunk, (uint32_t)size);
    memcpy(chunk + 4, type, 4);

    return put_u32(chunk + 8 + size, crc32_of(chunk + 4, size + 4));
}

/* A byte of the image data: each row of the picture has a 0, for no filter,
 * before it. */
static uint8_t raw_byte(const uint8_t *pixels, size_t width, size_t channels,
                        size_t scale, size_t row_size, size_t at)
{
    size_t y = at / row_size / scale;
    size_t in_row = at % row_size;

    if (in_row == 0) {
        return 0;
    }

    size_t x = (in_row - 1) / channels / scale;

    return pixels[(y * width + x) * channels + (in_row - 1) % channels];
}

uint8_t *png_encode(const uint8_t *pixels, size_t width, size_t height,
                    size_t channels, size_t scale, size_t *size)
{
    static const uint8_t signature[8] = {
        0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A
    };

    if (width == 0 || height == 0 || scale == 0 ||
        width > PNG_SIDE_MAX / scale || height > PNG_SIDE_MAX / scale) {
        return NULL;
    }

    uint64_t row_size = (uint64_t)width * scale * channels + 1;
    uint64_t raw_size = row_size * height * scale;

    /* A chunk's length has 31 bits. */
    if (raw_size > INT32_MAX / 2) {
        return NULL;
    }

    size_t blocks = ((size_t)raw_size + STORED_BLOCK_MAX - 1) /
                    STORED_BLOCK_MAX;
    uint8_t *png = malloc((size_t)raw_size + blocks * 5 + PNG_EXTRA);

    if (png == NULL) {
        return NULL;
    }

    memcpy(png, signature, sizeof(signature));

    uint8_t *chunk = png + sizeof(signature);
    uint8_t *out = chunk + 8;

    out = put_u32(out, (uint32_t)(width * scale));
    out = put_u32(out, (uint32_t)(height * scale));
    *out++ = 8;                             /* bits */
    *out++ = channels == 3 ? 2 : 0;         /* RGB or grayscale */
    *out++ = 0;
    *out++ = 0;
    *out++ = 0;
    chunk = close_chunk(chunk, "IHDR", HEADER_SIZE);

    /* A zlib stream made of stored deflate blocks. */
    uint32_t a = 1;
    uint32_t b = 0;

    out = chunk + 8;
    *out++ = 0x78;
    *out++ = 0x01;

    for (size_t at = 0; at < raw_size; at++) {
        if (at % STORED_BLOCK_MAX == 0) {
            size_t length = (size_t)raw_size - at;
            bool last = length <= STORED_BLOCK_MAX;

            length = last ? length : STORED_BLOCK_MAX;
            *out++ = last ? 1 : 0;
            *out++ = (uint8_t)(length & 0xFF);
            *out++ = (uint8_t)(length >> 8);
            *out++ = (uint8_t)(~length & 0xFF);
            *out++ = (uint8_t)(~length >> 8 & 0xFF);
        }

        uint8_t byte = raw_byte(pixels, width, channels, scale,
                                (size_t)row_size, at);

        *out++ = byte;
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }

    out = put_u32(out, b << 16 | a);
    chunk = close_chunk(chunk, "IDAT", (size_t)(out - (chunk + 8)));
    chunk = close_chunk(chunk, "IEND", 0);
    *size = (size_t)(chunk - png);

    return png;
}
