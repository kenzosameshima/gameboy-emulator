#include "prints.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../tools/png_write.h"

void prints_init(Prints *prints, PrintsFileFn file, void *context)
{
    memset(prints, 0, sizeof(*prints));
    prints->file = file;
    prints->context = context;
    prints->number = 1;
}

/* Writes a file that must not be there yet. If it fails errno says why, and
 * nothing is left of it. */
static bool write_new_file(const char *path, const uint8_t *data, size_t size)
{
    FILE *file = fopen(path, "wbx");

    if (file == NULL) {
        return false;
    }

    bool ok = fwrite(data, 1, size, file) == size;

    ok = fclose(file) == 0 && ok;

    if (!ok) {
        remove(path);
        errno = EIO;
    }

    return ok;
}

void prints_finish(Prints *prints)
{
    size_t lines = prints->lines;

    prints->lines = 0;

    if (lines == 0 || prints->prefix[0] == '\0') {
        return;
    }

    char path[PRINTS_PREFIX_CAPACITY + 16];
    size_t size = 0;
    uint8_t *png = png_encode(prints->gray, PRINTER_WIDTH, lines, 1, 1, &size);
    bool saved = false;

    /* The number is one past the last when they have run out. */
    for (;;) {
        snprintf(path, sizeof(path), "%s%03u.png", prints->prefix,
                 prints->number);

        if (png == NULL || prints->number > PRINTS_MAX_NUMBER) {
            break;
        }

        saved = write_new_file(path, png, size);

        if (!saved && errno != EEXIST) {
            break;
        }

        prints->number++;

        if (saved) {
            break;
        }
    }

    free(png);
    prints->file(prints->context, path, saved);
}

void prints_set_prefix(Prints *prints, const char *prefix)
{
    size_t length = strlen(prefix);

    prints_finish(prints);
    prints->number = 1;

    if (length >= sizeof(prints->prefix)) {
        length = 0;
    }

    memcpy(prints->prefix, prefix, length);
    prints->prefix[length] = '\0';
}

/* Makes room for `lines` more. */
static bool make_room(Prints *prints, size_t lines)
{
    size_t needed = prints->lines + lines;

    if (needed <= prints->capacity) {
        return true;
    }

    size_t capacity = needed + PRINTER_MAX_HEIGHT;
    uint8_t *gray = realloc(prints->gray, capacity * PRINTER_WIDTH);

    if (gray == NULL) {
        return false;
    }

    prints->gray = gray;
    prints->capacity = capacity;

    return true;
}

void prints_add(Prints *prints, const PrinterPicture *picture)
{
    if (picture->margin_before != 0 ||
        prints->lines + picture->height > PRINTS_MAX_LINES) {
        prints_finish(prints);
    }

    if (!make_room(prints, picture->height)) {
        prints->file(prints->context, prints->prefix, false);
        return;
    }

    size_t pixels = (size_t)picture->height * PRINTER_WIDTH;

    for (size_t i = 0; i < pixels; i++) {
        prints->gray[prints->lines * PRINTER_WIDTH + i] =
            png_gray(picture->shades[i]);
    }

    prints->lines += picture->height;

    if (picture->margin_after != 0) {
        prints_finish(prints);
    }
}

void prints_close(Prints *prints)
{
    free(prints->gray);
    prints->gray = NULL;
    prints->lines = 0;
    prints->capacity = 0;
}
