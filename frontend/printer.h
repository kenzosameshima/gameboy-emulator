#ifndef PRINTER_H
#define PRINTER_H

/*
 * A Game Boy Printer at the other end of the link cable. It takes the bits the
 * console's clock shifts out, answers them, and hands each printed picture to
 * its owner. It knows neither SDL nor files, and of the console it needs only
 * the time: give printer_clock() the bits of emulator_set_link().
 *
 * A packet is 88 33, a command, a compression flag, the length and that many
 * bytes of data, and a checksum: the sum of all from the command to the data.
 * Words have their low byte first. The printer answers 0 to these. Then the
 * game sends two more bytes, any, and gets 81 and the status for them. The
 * command is carried out after that, so its own status is the one from before
 * it.
 *
 *   01  initialise: empties the memory
 *   02  print: sheets, margins, palette and exposure
 *   04  data: up to 640 bytes, two rows of 20 tiles, for the memory
 *   0F  nothing, to ask for the status
 *
 * Where the sources differ, and what none of them says:
 *
 * - Bits 0-3 of the status are as in Pan Docs, with 08, 06 and 04 as before,
 *   during and after a print, as in its example and in SameBoy. Pan Docs calls
 *   bit 2 "image data full" and Furrtek "print requested"; here it is set by
 *   both. Bits 4-7 are faults of the hardware, which this one never has.
 * - A silence of 250 ms (Furrtek) empties the memory. Pan Docs says 100 ms, but
 *   Pokemon Crystal seems to wait 6 frames between two packets (pret's
 *   disassembly counts to 6), which is just more. That the same silence ends a
 *   packet cut short, and that it does not count while the paper moves, is
 *   assumed.
 * - A second prints 1.2 times 16 lines (Furrtek, measured). SameBoy takes 2.4
 *   times as long. The margins' share is not known and is left out, and no
 *   print is over in less than the time of 8 lines, which is assumed.
 * - The memory holds 200 lines (Pan Docs, SameBoy). What comes after that is
 *   lost (SameBoy, mGBA).
 * - The palette 00 prints as E4. Three games send it (R. Boichot,
 *   GameboyPrinterPaperSimulation); that they get their picture for it, and not
 *   a white one, is assumed.
 * - 0 sheets only feed paper (Pan Docs). That more than one take as many times
 *   as long is assumed; the picture is handed over once.
 * - Pan Docs says a print needs an empty data packet before it. Like SameBoy
 *   this prints without one.
 * - Data in other sizes than 640 bytes is taken as it comes (mGBA), and a row of
 *   tiles that is not whole is not printed.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PRINTER_WIDTH = 160,
    PRINTER_MAX_HEIGHT = 200,

    PRINTER_PACKET_SIZE = 640,      /* the most data one is for */
    PRINTER_MEMORY_SIZE = PRINTER_WIDTH * PRINTER_MAX_HEIGHT / 4,

    PRINTER_ALIVE = 0x81,           /* the answer before the status */

    PRINTER_CHECKSUM_ERROR = 0x01,  /* of this packet, which is ignored */
    PRINTER_PRINTING = 0x02,
    PRINTER_FULL = 0x04,            /* printed, or more data than fits */
    PRINTER_UNPROCESSED = 0x08,     /* data that waits for a print */

    /* In T-cycles, 4194304 to a second. */
    PRINTER_TIMEOUT = 1048576,
    PRINTER_LINE_CYCLES = 218453,
    PRINTER_MIN_LINES = 8           /* that a print takes the time of */
};

typedef struct PrinterPicture {
    const uint8_t *shades;      /* 0 white to 3 black, a byte each, by lines */
    unsigned height;            /* a multiple of 8, or 0: only the margins */
    uint8_t margin_before;      /* 0-15, in no known unit; 0 is none */
    uint8_t margin_after;
    uint8_t exposure;           /* 0-127, 64 is the usual darkness */
} PrinterPicture;

/* Called as a print begins, in the middle of printer_clock(). The shades are
 * there for the call only. */
typedef void (*PrinterPictureFn)(void *context, const PrinterPicture *picture);

typedef enum PrinterState {
    PRINTER_MAGIC_1,
    PRINTER_MAGIC_2,
    PRINTER_COMMAND,
    PRINTER_COMPRESSION,
    PRINTER_LENGTH_LOW,
    PRINTER_LENGTH_HIGH,
    PRINTER_DATA,
    PRINTER_CHECKSUM_LOW,
    PRINTER_CHECKSUM_HIGH,
    PRINTER_ASK_ALIVE,
    PRINTER_ASK_STATUS
} PrinterState;

typedef struct Printer {
    PrinterPictureFn print;
    void *context;

    uint64_t now;               /* of the last bit */
    uint64_t printing_left;     /* T-cycles */

    uint8_t in;                 /* the byte that comes in, bit by bit */
    uint8_t bits;               /* of it so far */
    uint8_t out;                /* the one that goes out */

    bool lost;                  /* where a byte begins is not known */
    uint16_t last_bits;         /* while it is */

    PrinterState state;
    uint8_t command;
    bool compressed;
    uint16_t length_left;
    uint16_t checksum;
    bool run_repeats;           /* one byte, run_left times */
    uint8_t run_left;
    uint8_t packet[PRINTER_PACKET_SIZE];
    size_t packet_size;

    uint8_t status;
    uint8_t memory[PRINTER_MEMORY_SIZE];    /* tiles, in rows of 20 */
    size_t memory_size;
    uint8_t shades[PRINTER_WIDTH * PRINTER_MAX_HEIGHT];
} Printer;

/* Switches it on. */
void printer_init(Printer *printer, PrinterPictureFn print, void *context);

/* One bit by the console's clock at `now`, in T-cycles of emulated time: takes
 * `bit` in and returns the one that goes out. */
bool printer_clock(Printer *printer, bool bit, uint64_t now);

/*
 * The console's time has jumped to `now`, by a new game or a save state. A
 * packet under way is dropped, since the rest of it will not come. The console
 * may now be in the middle of a byte, so the next packet is looked for at every
 * bit. The memory and a print under way are the printer's own and stay.
 */
void printer_console_changed(Printer *printer, uint64_t now);

#endif
