#ifndef PRINTS_H
#define PRINTS_H

/*
 * What a printer prints, as PNG files. Pictures without a margin between them
 * are one piece of paper and become one file: a game prints a picture longer
 * than the printer's memory in parts, and asks for no margin after a part nor
 * before the next.
 *
 * So a part that asks for no margin after it is kept until the next one, or
 * prints_finish(), says whether it was the last. No file is ever written over:
 * a name that is taken gets the next number.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "printer.h"

enum {
    PRINTS_MAX_NUMBER = 9999,
    /* About a roll of paper. A longer piece is cut. */
    PRINTS_MAX_LINES = 120 * PRINTER_MAX_HEIGHT,
    PRINTS_PREFIX_CAPACITY = 1024
};

/* Told of each file: it is there now, or it could not be written and its
 * picture is lost. */
typedef void (*PrintsFileFn)(void *context, const char *path, bool saved);

typedef struct Prints {
    PrintsFileFn file;
    void *context;
    char prefix[PRINTS_PREFIX_CAPACITY];
    unsigned number;            /* of the next file, if it is not taken */
    uint8_t *gray;              /* the paper so far, a byte a pixel */
    size_t lines;
    size_t capacity;            /* in lines */
} Prints;

void prints_init(Prints *prints, PrintsFileFn file, void *context);

/*
 * The files from here on are `prefix`, a number from 001 and ".png". What is
 * not finished yet is finished under the old name. With an empty prefix, as at
 * first, or one that is too long, nothing is saved.
 */
void prints_set_prefix(Prints *prints, const char *prefix);

void prints_add(Prints *prints, const PrinterPicture *picture);

/* Nothing more will come for the last picture: saves it if it is not yet. */
void prints_finish(Prints *prints);

/* Frees the paper, finished or not. */
void prints_close(Prints *prints);

#endif
