#ifndef PRINTER_ROM_H
#define PRINTER_ROM_H

/*
 * A small game that prints, for the tests. It sends the packets it was built
 * with and leaves the two answers of each in cartridge RAM: 81 and the status.
 * Between two prints, where it was told to, and at the end it asks for the
 * status until it is 04, "printed", and leaves each new one it sees as an
 * answer too. At the end PRINTER_ROM_DONE follows the answers.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "link_rom.h"

enum {
    PRINTER_ROM_SIZE = 0x8000,
    PRINTER_ROM_PACKETS_AT = 0x1000,
    PRINTER_ROM_STATUS_AT = 0x0F00,     /* the packet that asks for it */
    PRINTER_ROM_WAIT = 0xFF,            /* in place of a length's high byte */
    PRINTER_ROM_DONE = 0x99
};

typedef struct PrinterRom {
    uint8_t bytes[PRINTER_ROM_SIZE];
    size_t at;
} PrinterRom;

static inline void printer_rom_begin(PrinterRom *rom, bool cgb, bool fast_clock,
                                     bool double_speed)
{
    static const uint8_t ask[] = {
        0x88, 0x33, 0x0F, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00
    };
    const uint8_t control = fast_clock ? 0x83 : 0x81;
    uint8_t *bytes = rom->bytes;
    size_t at = 0x0100;

#define PUT(...)                                                             \
    do {                                                                     \
        const uint8_t code_[] = { __VA_ARGS__ };                             \
        link_rom_put(bytes, &at, code_, sizeof(code_));                      \
    } while (0)

    memset(bytes, 0, sizeof(rom->bytes));
    PUT(0x00, 0xC3, 0x50, 0x01);                /* JP 0150 */
    bytes[0x0143] = cgb ? 0x80 : 0x00;
    bytes[0x0147] = 0x03;                       /* MBC1, RAM, battery */
    bytes[0x0149] = 0x02;
    memcpy(bytes + PRINTER_ROM_STATUS_AT, ask, sizeof(ask));

    /* send, at 0200: BC bytes from HL; the last two answers go to FF81 and
     * FF80, and the last one is in A. */
    at = 0x0200;
    PUT(0x2A, 0xE0, 0x01);                      /* LD A,(HL+); SB */
    PUT(0x3E, control, 0xE0, 0x02);             /* SC */
    PUT(0xF0, 0x02, 0xCB, 0x7F, 0x20, 0xFA);    /* until bit 7 is 0 */
    PUT(0xF0, 0x80, 0xE0, 0x81);
    PUT(0xF0, 0x01, 0xE0, 0x80);
    PUT(0x0B, 0x78, 0xB1);                      /* DEC BC; is it 0? */
    PUT(0x20, link_rom_jump(at, 0x0200));
    PUT(0xF0, 0x80, 0xC9);                      /* RET */

    /* keep, at 0240: the two answers to (DE+). */
    at = 0x0240;
    PUT(0xF0, 0x81, 0x12, 0x13, 0xF0, 0x80, 0x12, 0x13, 0xC9);

    /* wait, at 0260: asks until 04 and keeps each new status. */
    at = 0x0260;
    PUT(0xE5, 0x3E, 0xFF, 0xE0, 0x82);          /* PUSH HL; none seen */
    size_t ask_again = at;
    PUT(0x21, 0x00, PRINTER_ROM_STATUS_AT >> 8, 0x01, 0x0A, 0x00);
    PUT(0xCD, 0x00, 0x02);                      /* CALL send */
    PUT(0x47, 0xF0, 0x82, 0xB8);                /* LD B,A; the last one? */
    PUT(0x28, link_rom_jump(at, ask_again));
    PUT(0x78, 0xE0, 0x82, 0xCD, 0x40, 0x02);    /* CALL keep */
    PUT(0xF0, 0x82, 0xFE, 0x04);
    PUT(0x20, link_rom_jump(at, ask_again));
    PUT(0xE1, 0xC9);

    at = 0x0150;
    PUT(0xF3, 0x3E, 0x0A, 0xEA, 0x00, 0x00);    /* DI, RAM on */
    if (double_speed) {
        PUT(0x3E, 0x01, 0xE0, 0x4D, 0x10, 0x00);
    }
    PUT(0x21, 0x00, PRINTER_ROM_PACKETS_AT >> 8, 0x11, 0x00, 0xA0);
    size_t next = at;
    PUT(0x2A, 0x4F, 0x2A, 0x47, 0xB1);          /* BC = length; 0? */
    PUT(0x28, 0x12);                            /* JR Z,end */
    PUT(0x78, 0xFE, PRINTER_ROM_WAIT);
    PUT(0x28, 0x08);                            /* JR Z,pause */
    PUT(0xCD, 0x00, 0x02, 0xCD, 0x40, 0x02);
    PUT(0x18, link_rom_jump(at, next));
    PUT(0xCD, 0x60, 0x02);                      /* pause: until printed */
    PUT(0x18, link_rom_jump(at, next));
    PUT(0xCD, 0x60, 0x02);                      /* end: the last print */
    PUT(0x3E, PRINTER_ROM_DONE, 0x12);
    PUT(0x18, 0xFE);
#undef PUT

    rom->at = PRINTER_ROM_PACKETS_AT;
}

/* Adds a packet, with its checksum and the two bytes that ask for answers. */
static inline void printer_rom_packet(PrinterRom *rom, uint8_t command,
                                      const uint8_t *data, size_t size)
{
    size_t whole = size + 10;

    assert(rom->at + 2 + whole + 2 <= PRINTER_ROM_SIZE);

    uint8_t *out = rom->bytes + rom->at;
    unsigned sum = command + (unsigned)(size & 0xFF) + (unsigned)(size >> 8);

    out[0] = (uint8_t)whole;
    out[1] = (uint8_t)(whole >> 8);
    out[2] = 0x88;
    out[3] = 0x33;
    out[4] = command;
    out[6] = (uint8_t)size;
    out[7] = (uint8_t)(size >> 8);
    for (size_t i = 0; i < size; i++) {
        out[8 + i] = data[i];
        sum += data[i];
    }
    out[8 + size] = (uint8_t)sum;
    out[9 + size] = (uint8_t)(sum >> 8);
    rom->at += 2 + whole;
}

/* A print as games make it: 01, a packet of data all of `byte`, an empty one,
 * and 02 with these margins. */
static inline void printer_rom_print(PrinterRom *rom, uint8_t byte,
                                     uint8_t margins)
{
    const uint8_t page[] = { 1, margins, 0xE4, 0x40 };
    static uint8_t data[640];

    memset(data, byte, sizeof(data));
    printer_rom_packet(rom, 0x01, NULL, 0);
    printer_rom_packet(rom, 0x04, data, sizeof(data));
    printer_rom_packet(rom, 0x04, NULL, 0);
    printer_rom_packet(rom, 0x02, page, sizeof(page));
}

/* Waits here until the last print is over. */
static inline void printer_rom_wait(PrinterRom *rom)
{
    rom->bytes[rom->at + 1] = PRINTER_ROM_WAIT;
    rom->at += 2;
}

#endif
