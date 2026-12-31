/*
 * The files a printer leaves: which pictures become one, their names, and what
 * happens when one cannot be written. The files are read back with the PNG
 * reader of the tools.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../frontend/prints.h"
#include "../tools/png_read.h"
#include "../tools/png_write.h"
#include "test_util.h"

#define PREFIX "test_prints-"

static unsigned saved;
static unsigned failed;
static char last_path[2048];

static void on_file(void *context, const char *path, bool ok)
{
    assert(context == &saved);
    snprintf(last_path, sizeof(last_path), "%s", path);
    if (ok) {
        saved++;
    } else {
        failed++;
    }
}

static void start(Prints *prints, const char *prefix)
{
    saved = 0;
    failed = 0;
    last_path[0] = '\0';
    prints_init(prints, on_file, &saved);
    prints_set_prefix(prints, prefix);
}

/* A picture of one shade. */
static void add(Prints *prints, uint8_t shade, unsigned height, uint8_t before,
                uint8_t after)
{
    static uint8_t shades[PRINTER_WIDTH * PRINTER_MAX_HEIGHT];
    PrinterPicture picture = {
        .shades = shades, .height = height, .margin_before = before,
        .margin_after = after, .exposure = 0x40
    };

    memset(shades, shade, sizeof(shades));
    prints_add(prints, &picture);
}

/* Reads a file, removes it, and checks it for one gray every `each` lines. */
static void check_file(const char *path, const uint8_t *grays, size_t count,
                       unsigned each)
{
    uint8_t *rgb = NULL;
    unsigned width = 0;
    unsigned height = 0;

    assert(png_read_rgb(path, &rgb, &width, &height) == 0);
    assert(width == PRINTER_WIDTH);
    assert(height == count * each);
    for (size_t i = 0; i < (size_t)width * height * 3; i++) {
        assert(rgb[i] == grays[i / (3u * width * each)]);
    }
    free(rgb);
    assert(remove(path) == 0);
}

static bool exists(const char *path)
{
    FILE *file = fopen(path, "rb");

    if (file == NULL) {
        return false;
    }
    assert(fclose(file) == 0);

    return true;
}

static void test_one_picture(void)
{
    Prints prints;

    start(&prints, PREFIX);
    add(&prints, 2, 16, 1, 3);
    assert(saved == 1 && failed == 0);
    assert(strcmp(last_path, PREFIX "001.png") == 0);
    prints_finish(&prints);
    assert(saved == 1);
    prints_close(&prints);
    check_file(PREFIX "001.png", (const uint8_t[]){ 85 }, 1, 16);
}

static void test_pictures_without_a_margin_are_one(void)
{
    static const uint8_t grays[] = { 255, 170, 85, 0 };
    Prints prints;

    start(&prints, PREFIX);
    add(&prints, 0, 200, 1, 0);
    add(&prints, 1, 200, 0, 0);
    add(&prints, 2, 200, 0, 0);
    assert(saved == 0);
    add(&prints, 3, 200, 0, 3);
    assert(saved == 1);
    check_file(PREFIX "001.png", grays, 4, 200);

    /* A margin on either side of the gap parts them. */
    add(&prints, 0, 16, 0, 1);
    assert(saved == 2);
    add(&prints, 1, 16, 0, 0);
    assert(saved == 2);
    add(&prints, 2, 16, 1, 0);
    assert(saved == 3);
    prints_finish(&prints);
    assert(saved == 4 && failed == 0);
    prints_close(&prints);

    /* 001 was free again, but numbers go on. */
    check_file(PREFIX "002.png", grays, 1, 16);
    check_file(PREFIX "003.png", grays + 1, 1, 16);
    check_file(PREFIX "004.png", grays + 2, 1, 16);
}

/* Paper fed without a print ends a picture and is none itself. */
static void test_feed(void)
{
    Prints prints;

    start(&prints, PREFIX);
    add(&prints, 0, 0, 0, 3);
    assert(saved == 0 && failed == 0);
    add(&prints, 3, 8, 0, 0);
    add(&prints, 0, 0, 0, 0);
    assert(saved == 0);
    add(&prints, 0, 0, 0, 3);
    assert(saved == 1);
    add(&prints, 3, 8, 0, 0);
    add(&prints, 0, 0, 1, 0);
    assert(saved == 2);
    prints_close(&prints);
    check_file(PREFIX "001.png", (const uint8_t[]){ 0 }, 1, 8);
    check_file(PREFIX "002.png", (const uint8_t[]){ 0 }, 1, 8);
}

static void test_no_file_is_written_over(void)
{
    static const uint8_t other[] = "something else";
    uint8_t found[sizeof(other)];
    Prints prints;

    test_write_file(PREFIX "001.png", other, sizeof(other));
    test_write_file(PREFIX "002.png", other, sizeof(other));
    start(&prints, PREFIX);
    add(&prints, 1, 8, 0, 1);
    assert(saved == 1);
    assert(strcmp(last_path, PREFIX "003.png") == 0);
    prints_close(&prints);
    check_file(PREFIX "003.png", (const uint8_t[]){ 170 }, 1, 8);

    FILE *file = fopen(PREFIX "001.png", "rb");

    assert(file != NULL);
    assert(fread(found, 1, sizeof(found), file) == sizeof(found));
    assert(memcmp(found, other, sizeof(other)) == 0);
    assert(fclose(file) == 0);
    assert(remove(PREFIX "001.png") == 0);
    assert(remove(PREFIX "002.png") == 0);
}

/* When the numbers have run out nothing is written, not even over the last. */
static void test_numbers_run_out(void)
{
    Prints prints;

    start(&prints, PREFIX);
    prints.number = PRINTS_MAX_NUMBER;
    add(&prints, 1, 8, 0, 1);
    assert(saved == 1);
    assert(strcmp(last_path, PREFIX "9999.png") == 0);
    add(&prints, 1, 8, 0, 1);
    assert(saved == 1 && failed == 1);
    prints_close(&prints);
    check_file(PREFIX "9999.png", (const uint8_t[]){ 170 }, 1, 8);
    assert(!exists(PREFIX "10000.png"));
}

/* Another game: what is not finished goes under the old name. */
static void test_new_prefix(void)
{
    Prints prints;

    start(&prints, PREFIX);
    add(&prints, 1, 8, 0, 0);
    prints_set_prefix(&prints, PREFIX "b-");
    assert(saved == 1);
    add(&prints, 2, 8, 0, 1);
    assert(saved == 2);
    assert(strcmp(last_path, PREFIX "b-001.png") == 0);
    prints_close(&prints);
    check_file(PREFIX "001.png", (const uint8_t[]){ 170 }, 1, 8);
    check_file(PREFIX "b-001.png", (const uint8_t[]){ 85 }, 1, 8);
}

static void test_failures(void)
{
    static char long_prefix[PRINTS_PREFIX_CAPACITY + 1];
    Prints prints;

    start(&prints, "test_prints_no_such_directory/x-");
    add(&prints, 1, 8, 0, 1);
    assert(saved == 0 && failed == 1);
    assert(strstr(last_path, "no_such_directory/x-001.png") != NULL);

    /* It is lost, and the next one is tried. */
    prints_finish(&prints);
    assert(failed == 1);
    prints_set_prefix(&prints, PREFIX);
    add(&prints, 1, 8, 0, 1);
    assert(saved == 1 && failed == 1);
    assert(remove(PREFIX "001.png") == 0);

    /* No name, no file. */
    memset(long_prefix, 'x', PRINTS_PREFIX_CAPACITY);
    prints_set_prefix(&prints, long_prefix);
    add(&prints, 1, 8, 0, 1);
    prints_set_prefix(&prints, "");
    add(&prints, 1, 8, 0, 1);
    assert(saved == 1 && failed == 1);
    prints_close(&prints);
}

/* A game that never asks for a margin does not fill the memory. */
static void test_endless_paper(void)
{
    Prints prints;

    start(&prints, PREFIX);
    for (unsigned i = 0; i < 120; i++) {
        add(&prints, 3, PRINTER_MAX_HEIGHT, 0, 0);
    }
    assert(saved == 0);
    add(&prints, 2, 8, 0, 0);
    assert(saved == 1);
    prints_finish(&prints);
    assert(saved == 2);
    prints_close(&prints);

    /* Too long for the reader: 160 by 24000, in the header. */
    static const uint8_t sides[] = { 0, 0, 0, 160, 0, 0, 0x5D, 0xC0 };
    uint8_t header[24];
    FILE *file = fopen(PREFIX "001.png", "rb");

    assert(file != NULL);
    assert(fread(header, 1, sizeof(header), file) == sizeof(header));
    assert(fclose(file) == 0);
    assert(memcmp(header + 16, sides, sizeof(sides)) == 0);
    assert(remove(PREFIX "001.png") == 0);
    check_file(PREFIX "002.png", (const uint8_t[]){ 85 }, 1, 8);
}

/* The writer itself, in color and scaled, against the reader. */
static void test_png(void)
{
    static const uint8_t pixels[] = {
        1, 2, 3, 4, 5, 6,
        7, 8, 9, 250, 251, 252
    };
    size_t size = 0;
    uint8_t *png = png_encode(pixels, 2, 2, 3, 200, &size);
    uint8_t *rgb = NULL;
    unsigned width = 0;
    unsigned height = 0;

    assert(png != NULL);
    test_write_file(PREFIX "color.png", png, size);
    free(png);
    assert(png_read_rgb(PREFIX "color.png", &rgb, &width, &height) == 0);
    assert(width == 400 && height == 400);
    for (unsigned y = 0; y < height; y++) {
        for (unsigned x = 0; x < width; x++) {
            assert(memcmp(rgb + (y * width + x) * 3,
                          pixels + (y / 200 * 2 + x / 200) * 3, 3) == 0);
        }
    }
    free(rgb);
    assert(remove(PREFIX "color.png") == 0);

    assert(png_encode(pixels, 0, 1, 1, 1, &size) == NULL);
    assert(png_encode(pixels, 1, 0, 1, 1, &size) == NULL);
    assert(png_encode(pixels, 1, 1, 1, 0, &size) == NULL);
    assert(png_encode(pixels, 1, 1, 1, SIZE_MAX, &size) == NULL);
    assert(png_encode(pixels, 2, 2, 3, 400000, &size) == NULL);
}

/* The exact bytes of the smallest picture; the CRCs and the Adler-32 are
 * zlib's, from Python. */
static void test_png_bytes(void)
{
    static const uint8_t expected[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00,
        0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x08, 0x00, 0x00, 0x00, 0x00, 0x3A,
        0x7E, 0x9B, 0x55, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41,
        0x54, 0x78, 0x01, 0x01, 0x02, 0x00, 0xFD, 0xFF, 0x00, 0x55,
        0x00, 0x57, 0x00, 0x56, 0x11, 0x8E, 0x65, 0x65, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
    };
    const uint8_t pixel = 0x55;
    size_t size = 0;
    uint8_t *png = png_encode(&pixel, 1, 1, 1, 1, &size);

    assert(png != NULL);
    assert(size == sizeof(expected));
    assert(memcmp(png, expected, size) == 0);
    free(png);
}

static void test_png_zero_length_idats(void)
{
    static const uint8_t bytes[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x00, 'I', 'D', 'A', 'T', 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 'I', 'D', 'A', 'T', 0x00, 0x00, 0x00, 0x00
    };
    const char *path = PREFIX "empty-idat.png";
    uint8_t *rgb = NULL;
    unsigned width = 0;
    unsigned height = 0;

    static_assert(sizeof(bytes) == 32, "expected 32-byte PNG");
    test_write_file(path, bytes, sizeof(bytes));
    assert(png_read_rgb(path, &rgb, &width, &height) != 0);
    assert(rgb == NULL);
    assert(remove(path) == 0);
}

int main(void)
{
    /* What a run that failed left. */
    remove(PREFIX "001.png");
    remove(PREFIX "002.png");
    remove(PREFIX "003.png");
    remove(PREFIX "004.png");
    test_one_picture();
    test_pictures_without_a_margin_are_one();
    test_feed();
    test_no_file_is_written_over();
    test_numbers_run_out();
    test_new_prefix();
    test_failures();
    test_endless_paper();
    test_png();
    test_png_bytes();
    test_png_zero_length_idats();
    assert(!exists(PREFIX "001.png"));

    printf("Prints tests passed!\n");

    return 0;
}
