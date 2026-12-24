#ifndef MEMORY_H
#define MEMORY_H

#include <stdint.h>

#include <hardware.h>
#include <memory_map.h>
#include <state_io.h>

/*
 * The CGB's registers kept here: SVBK, the work RAM bank, and four with no
 * known purpose, which only store bits. src/memory.c says what each reads.
 */
enum {
    MEM_SVBK_ADDRESS = 0xFF70,
    MEM_FF72_ADDRESS = 0xFF72,
    MEM_FF73_ADDRESS = 0xFF73,
    MEM_FF74_ADDRESS = 0xFF74,
    MEM_FF75_ADDRESS = 0xFF75
};

typedef struct Memory {
    /* Bank after bank; a DMG uses the first two. */
    uint8_t wram[MEM_WRAM_BANKS * MEM_WRAM_BANK_SIZE];
    uint8_t hram[MEM_HRAM_SIZE];

    /* The bits last written, 0 after a reset. */
    uint8_t svbk;           /* 0-7; 0 selects bank 1 too */
    uint8_t ff72;
    uint8_t ff73;
    uint8_t ff74;
    uint8_t ff75;           /* bits 4-6 only */

    const HardwareMode *hardware;
} Memory;

/* As at power on: a DMG's work RAM has a pattern, and everything else is 0.
 * `hardware` must outlive the Memory. */
void memory_init(Memory *memory, const HardwareMode *hardware);

/* Work RAM, high RAM and the registers above; anything else reads 0xFF and
 * ignores writes. */
uint8_t memory_read(const Memory *memory, uint16_t address);
void memory_write(Memory *memory, uint16_t address, uint8_t value);

void memory_sync_state(Memory *memory, StateIo *io);

#endif
