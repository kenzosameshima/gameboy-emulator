#include "printer.h"

#include <string.h>

enum {
    MAGIC_1 = 0x88,
    MAGIC_2 = 0x33,

    COMMAND_INITIALISE = 0x01,
    COMMAND_PRINT = 0x02,
    COMMAND_DATA = 0x04,

    PRINT_SIZE = 4,                 /* sheets, margins, palette, exposure */

    TILE_SIZE = 16,
    TILE_LINES = 8,
    ROW_SIZE = PRINTER_WIDTH / 8 * TILE_SIZE,

    USUAL_PALETTE = 0xE4
};

void printer_init(Printer *printer, PrinterPictureFn print, void *context)
{
    memset(printer, 0, sizeof(*printer));
    printer->print = print;
    printer->context = context;
}

/* 88 33 has come in: the rest of a packet follows. */
static void begin_packet(Printer *printer)
{
    printer->status = (uint8_t)(printer->status & ~PRINTER_CHECKSUM_ERROR);
    printer->checksum = 0;
    printer->packet_size = 0;
    printer->run_left = 0;
    printer->state = PRINTER_COMMAND;
}

static void forget_packet(Printer *printer)
{
    printer->state = PRINTER_MAGIC_1;
    printer->bits = 0;
    printer->out = 0;
}

static void initialise(Printer *printer)
{
    printer->status = 0;
    printer->printing_left = 0;
    printer->memory_size = 0;
}

static void take_data(Printer *printer)
{
    size_t size = printer->packet_size;
    size_t room = PRINTER_MEMORY_SIZE - printer->memory_size;

    if (size == 0) {
        return;
    }

    printer->status = (uint8_t)((printer->status & PRINTER_PRINTING) |
                                PRINTER_UNPROCESSED);

    if (size > room) {
        size = room;
        printer->status |= PRINTER_FULL;
    }

    memcpy(printer->memory + printer->memory_size, printer->packet, size);
    printer->memory_size += size;
}

/* The memory's whole rows of tiles as lines of shades. Returns how many. */
static unsigned draw(Printer *printer, uint8_t palette)
{
    unsigned height = (unsigned)(printer->memory_size / ROW_SIZE) * TILE_LINES;

    for (unsigned y = 0; y < height; y++) {
        for (unsigned x = 0; x < PRINTER_WIDTH; x++) {
            const uint8_t *line = printer->memory +
                                  y / TILE_LINES * ROW_SIZE +
                                  x / 8 * TILE_SIZE + y % TILE_LINES * 2;
            unsigned bit = 7 - x % 8;
            unsigned colour = (line[0] >> bit & 1u) |
                              (line[1] >> bit & 1u) << 1;

            printer->shades[y * PRINTER_WIDTH + x] =
                (uint8_t)(palette >> (2 * colour) & 3);
        }
    }

    return height;
}

static void print(Printer *printer)
{
    if (printer->packet_size != PRINT_SIZE) {
        return;
    }

    uint8_t sheets = printer->packet[0];
    uint8_t margins = printer->packet[1];
    uint8_t palette = printer->packet[2];
    PrinterPicture picture = {
        .shades = printer->shades,
        .height = sheets == 0
            ? 0 : draw(printer, palette == 0 ? USUAL_PALETTE : palette),
        .margin_before = margins >> 4,
        .margin_after = margins & 0x0F,
        .exposure = printer->packet[3] & 0x7F
    };
    unsigned lines = picture.height * sheets;

    if (lines < PRINTER_MIN_LINES) {
        lines = PRINTER_MIN_LINES;
    }

    printer->memory_size = 0;
    printer->status = PRINTER_PRINTING | PRINTER_FULL;
    printer->printing_left += (uint64_t)lines * PRINTER_LINE_CYCLES;
    printer->print(printer->context, &picture);
}

static void carry_out(Printer *printer)
{
    if ((printer->status & PRINTER_CHECKSUM_ERROR) != 0) {
        return;
    }

    switch (printer->command) {
        case COMMAND_INITIALISE:
            initialise(printer);
            break;

        case COMMAND_PRINT:
            print(printer);
            break;

        case COMMAND_DATA:
            take_data(printer);
            break;

        default:
            break;
    }
}

/* Puts a byte in the packet `count` times, as far as there is room. */
static void store(Printer *printer, uint8_t byte, unsigned count)
{
    while (count > 0 && printer->packet_size < PRINTER_PACKET_SIZE) {
        printer->packet[printer->packet_size++] = byte;
        count--;
    }
}

/*
 * Compressed data is made of runs. One begins with a byte whose bit 7 says that
 * a single byte follows, to be repeated as often as the other bits say plus 2;
 * else as many bytes follow as they say plus 1.
 */
static void data_byte(Printer *printer, uint8_t byte)
{
    if (!printer->compressed) {
        store(printer, byte, 1);
    } else if (printer->run_left == 0) {
        printer->run_repeats = (byte & 0x80) != 0;
        printer->run_left = (uint8_t)((byte & 0x7F) +
                                      (printer->run_repeats ? 2 : 1));
    } else if (printer->run_repeats) {
        store(printer, byte, printer->run_left);
        printer->run_left = 0;
    } else {
        store(printer, byte, 1);
        printer->run_left--;
    }
}

/* A whole byte has come in. Leaves in `out` what goes out during the next. */
static void receive(Printer *printer, uint8_t byte)
{
    PrinterState state = printer->state;

    printer->out = 0;

    if (state >= PRINTER_COMMAND && state <= PRINTER_DATA) {
        printer->checksum = (uint16_t)(printer->checksum + byte);
    }

    switch (state) {
        case PRINTER_MAGIC_1:
            if (byte == MAGIC_1) {
                printer->state = PRINTER_MAGIC_2;
            }
            break;

        case PRINTER_MAGIC_2:
            if (byte == MAGIC_2) {
                begin_packet(printer);
            } else if (byte != MAGIC_1) {
                printer->state = PRINTER_MAGIC_1;
            }
            break;

        case PRINTER_COMMAND:
            printer->command = byte;
            printer->state = PRINTER_COMPRESSION;
            break;

        case PRINTER_COMPRESSION:
            printer->compressed = byte != 0 &&
                                  printer->command == COMMAND_DATA;
            printer->state = PRINTER_LENGTH_LOW;
            break;

        case PRINTER_LENGTH_LOW:
            printer->length_left = byte;
            printer->state = PRINTER_LENGTH_HIGH;
            break;

        case PRINTER_LENGTH_HIGH:
            printer->length_left =
                (uint16_t)(printer->length_left | byte << 8);
            printer->state = printer->length_left != 0
                ? PRINTER_DATA : PRINTER_CHECKSUM_LOW;
            break;

        case PRINTER_DATA:
            data_byte(printer, byte);
            printer->length_left--;
            if (printer->length_left == 0) {
                printer->state = PRINTER_CHECKSUM_LOW;
            }
            break;

        case PRINTER_CHECKSUM_LOW:
            printer->checksum = (uint16_t)(printer->checksum - byte);
            printer->state = PRINTER_CHECKSUM_HIGH;
            break;

        case PRINTER_CHECKSUM_HIGH:
            printer->checksum = (uint16_t)(printer->checksum - (byte << 8));
            if (printer->checksum != 0) {
                printer->status |= PRINTER_CHECKSUM_ERROR;
            }
            printer->out = PRINTER_ALIVE;
            printer->state = PRINTER_ASK_ALIVE;
            break;

        case PRINTER_ASK_ALIVE:
            /* Initialising is always answered with 0 (Pan Docs, SameBoy). */
            printer->out = printer->command == COMMAND_INITIALISE &&
                           (printer->status & PRINTER_CHECKSUM_ERROR) == 0
                ? 0 : printer->status;
            printer->state = PRINTER_ASK_STATUS;
            break;

        case PRINTER_ASK_STATUS:
            printer->state = PRINTER_MAGIC_1;
            carry_out(printer);
            break;

        default:
            printer->state = PRINTER_MAGIC_1;
            break;
    }
}

/* The time since the last bit: first a print's, then a silence. */
static void pass_time(Printer *printer, uint64_t now)
{
    uint64_t passed = now > printer->now ? now - printer->now : 0;

    printer->now = now;

    if (passed >= PRINTER_TIMEOUT) {
        forget_packet(printer);
    }

    if (passed < printer->printing_left) {
        printer->printing_left -= passed;
        return;
    }

    passed -= printer->printing_left;
    printer->printing_left = 0;
    printer->status = (uint8_t)(printer->status & ~PRINTER_PRINTING);

    if (passed >= PRINTER_TIMEOUT) {
        initialise(printer);
    }
}

bool printer_clock(Printer *printer, bool bit, uint64_t now)
{
    pass_time(printer, now);

    bool out = (printer->out & 0x80) != 0;

    if (printer->lost) {
        printer->last_bits = (uint16_t)(printer->last_bits << 1 |
                                        (bit ? 1 : 0));
        if (printer->last_bits == (MAGIC_1 << 8 | MAGIC_2)) {
            printer->lost = false;
            begin_packet(printer);
        }
        return false;
    }

    printer->out = (uint8_t)(printer->out << 1);
    printer->in = (uint8_t)(printer->in << 1 | (bit ? 1 : 0));
    printer->bits++;

    if (printer->bits == 8) {
        printer->bits = 0;
        receive(printer, printer->in);
    }

    return out;
}

void printer_console_changed(Printer *printer, uint64_t now)
{
    forget_packet(printer);
    printer->lost = true;
    printer->last_bits = 0;
    printer->now = now;
}
