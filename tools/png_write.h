#ifndef PNG_WRITE_H
#define PNG_WRITE_H

#include <stddef.h>
#include <stdint.h>

/*
 * A picture as the bytes of a PNG file, uncompressed, 8 bits a channel. A pixel
 * is one byte of gray, or three with `channels` 3: red, green and blue. Each is
 * drawn as a square of `scale` by `scale`. Returns `*size` bytes to be freed, or
 * NULL without memory for them or if the picture is empty or too large.
 */
uint8_t *png_encode(const uint8_t *pixels, size_t width, size_t height,
                    size_t channels, size_t scale, size_t *size);

/* The gray of a DMG shade: 0 is white and 3 black. */
uint8_t png_gray(uint8_t shade);

#endif
