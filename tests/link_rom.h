#ifndef LINK_ROM_H
#define LINK_ROM_H

/*
 * A small game for two consoles joined by a link cable, for the tests. The two
 * swap LINK_ROM_COUNT bytes, polling SC. What a console receives goes to its
 * cartridge RAM, which has a battery, and LINK_ROM_DONE behind it at the end.
 *
 * The side with the internal clock begins by sending LINK_ROM_HELLO until it
 * gets the answer, so it does not matter who starts first or when the cable is
 * put in. After each byte it leaves the other side the time to get ready.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    LINK_ROM_SIZE = 0x8000,
    LINK_ROM_RAM_SIZE = 0x2000,
    LINK_ROM_COUNT = 200,
    LINK_ROM_DONE_AT = 0x00FF,
    LINK_ROM_DONE = 0x99,
    LINK_ROM_HELLO = 0x5A,
    LINK_ROM_ANSWER = 0xA5
};

typedef struct LinkRom {
    bool internal_clock;
    bool cgb;               /* made for a Game Boy Color */
    bool fast_clock;        /* these two in CGB mode only */
    bool double_speed;
} LinkRom;

/* The byte each side sends at `index`. */
static inline uint8_t link_rom_byte(bool internal_clock, unsigned index)
{
    return (uint8_t)(internal_clock ? 0x03 + 7 * index : 0x81 + 5 * index);
}

static inline void link_rom_put(uint8_t *rom, size_t *at,
                                const uint8_t *code, size_t size)
{
    memcpy(rom + *at, code, size);
    *at += size;
}

#define LINK_ROM_PUT(...)                                                    \
    do {                                                                     \
        const uint8_t code_[] = { __VA_ARGS__ };                             \
        link_rom_put(rom, &at, code_, sizeof(code_));                        \
    } while (0)

/* The operand of a JR to `target` whose opcode is at `at`. */
static inline uint8_t link_rom_jump(size_t at, size_t target)
{
    return (uint8_t)(target - (at + 2));
}

static inline void link_rom_build(uint8_t *rom, LinkRom kind)
{
    const uint8_t control = (uint8_t)(
        0x80 | (kind.internal_clock ? 0x01 : 0) | (kind.fast_clock ? 0x02 : 0)
    );
    const uint8_t step = (uint8_t)(link_rom_byte(kind.internal_clock, 1) -
                                   link_rom_byte(kind.internal_clock, 0));
    size_t at = 0x0100;

    memset(rom, 0, LINK_ROM_SIZE);
    LINK_ROM_PUT(0x00, 0xC3, 0x50, 0x01);           /* JP 0150 */
    rom[0x0143] = kind.cgb ? 0x80 : 0x00;
    rom[0x0147] = 0x03;                             /* MBC1, RAM, battery */
    rom[0x0149] = 0x02;                             /* 8 KiB of it */

    at = 0x0150;
    LINK_ROM_PUT(0xF3, 0x3E, 0x0A, 0xEA, 0x00, 0x00);   /* DI, RAM on */

    if (kind.double_speed) {
        LINK_ROM_PUT(0x3E, 0x01, 0xE0, 0x4D, 0x10, 0x00);
    }

    size_t hello = at;

    LINK_ROM_PUT(0x3E, kind.internal_clock ? LINK_ROM_HELLO : LINK_ROM_ANSWER,
                 0xE0, 0x01);                       /* SB */
    LINK_ROM_PUT(0x3E, control, 0xE0, 0x02);        /* SC */
    LINK_ROM_PUT(0xF0, 0x02, 0xCB, 0x7F, 0x20, 0xFA);   /* until bit 7 is 0 */

    if (kind.internal_clock) {
        LINK_ROM_PUT(0x06, 0x00, 0x05, 0x20, 0xFD);     /* 4096 T-cycles */
    }

    LINK_ROM_PUT(0xF0, 0x01, 0xFE,
                 kind.internal_clock ? LINK_ROM_ANSWER : LINK_ROM_HELLO);

    if (kind.internal_clock) {
        LINK_ROM_PUT(0x20, link_rom_jump(at, hello));
    } else {
        /* Got ready in the middle of a byte: waits before the next try, or
         * it would be as many bits behind forever. */
        LINK_ROM_PUT(0x28, 0x07);
        LINK_ROM_PUT(0x06, 0x00, 0x05, 0x20, 0xFD);
        LINK_ROM_PUT(0x18, link_rom_jump(at, hello));
    }

    LINK_ROM_PUT(0x21, 0x00, 0xA0);                 /* LD HL,A000 */
    LINK_ROM_PUT(0x0E, LINK_ROM_COUNT);             /* LD C,count */
    LINK_ROM_PUT(0x16, link_rom_byte(kind.internal_clock, 0));  /* LD D,.. */

    size_t loop = at;

    LINK_ROM_PUT(0x7A, 0xE0, 0x01, 0x3E, control, 0xE0, 0x02);
    LINK_ROM_PUT(0xF0, 0x02, 0xCB, 0x7F, 0x20, 0xFA);
    LINK_ROM_PUT(0xF0, 0x01, 0x22);                 /* SB to (HL+) */
    LINK_ROM_PUT(0x7A, 0xC6, step, 0x57);           /* the next D */

    if (kind.internal_clock) {
        LINK_ROM_PUT(0x06, 0x00, 0x05, 0x20, 0xFD);
    }

    LINK_ROM_PUT(0x0D);                             /* DEC C */
    LINK_ROM_PUT(0x20, link_rom_jump(at, loop));
    LINK_ROM_PUT(0x3E, LINK_ROM_DONE, 0xEA, LINK_ROM_DONE_AT, 0xA0);
    LINK_ROM_PUT(0x18, 0xFE);
}

/* Whether `ram` is what a console has when it is through. */
static inline bool link_rom_passed(const uint8_t *ram, bool internal_clock)
{
    for (unsigned i = 0; i < LINK_ROM_COUNT; i++) {
        if (ram[i] != link_rom_byte(!internal_clock, i)) {
            return false;
        }
    }

    return ram[LINK_ROM_DONE_AT] == LINK_ROM_DONE;
}

#endif
