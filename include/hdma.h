#ifndef HDMA_H
#define HDMA_H

#include <stdbool.h>
#include <stdint.h>

#include <hardware.h>
#include <state_io.h>

typedef struct Bus Bus;
typedef struct Ppu Ppu;

enum {
    HDMA_SOURCE_HIGH_ADDRESS = 0xFF51,          /* HDMA1 */
    HDMA_SOURCE_LOW_ADDRESS = 0xFF52,           /* HDMA2 */
    HDMA_DESTINATION_HIGH_ADDRESS = 0xFF53,     /* HDMA3 */
    HDMA_DESTINATION_LOW_ADDRESS = 0xFF54,      /* HDMA4 */
    HDMA_CONTROL_ADDRESS = 0xFF55,              /* HDMA5 */

    HDMA_BLOCK_SIZE = 16,
    HDMA_MAX_BLOCKS = 128
};

/* What waits for the CPU to let go of the bus. Save states hold these. */
typedef enum HdmaRequest {
    HDMA_REQUEST_NONE = 0,
    HDMA_REQUEST_BLOCK = 1,         /* one block of an HBlank transfer */
    HDMA_REQUEST_GENERAL = 2        /* a whole general-purpose transfer */
} HdmaRequest;

typedef struct Hdma {
    /* Where the next block comes from and goes to; the low 4 bits are 0. VRAM
     * gets the low 13 bits of the destination, but all 16 count. */
    uint16_t source;
    uint16_t destination;

    uint8_t length;                 /* blocks left, less one: 0-127 */
    bool hblank_transfer;           /* one is under way */
    HdmaRequest request;

    /* Whether an HBlank transfer was under way in an HBlank when hdma_step()
     * last looked. It is the rise of this that copies a block. */
    bool in_hblank;

    Bus *bus;
    Ppu *ppu;
    const HardwareMode *hardware;
} Hdma;

/*
 * The CGB's VRAM DMA, which copies blocks of 16 bytes into the VRAM bank in
 * VBK. HDMA1 to HDMA4 take the addresses. Writing HDMA5 with bit 7 clear copies
 * the 1 to 128 blocks of bits 0-6 at once (the general-purpose transfer); with
 * bit 7 set one block is copied at each HBlank.
 *
 * The CPU stands still while bytes move. This component does not stop it: it
 * asks (hdma_request()), and the Emulator, which owns the clock, moves the
 * bytes with hdma_copy() while it lets the rest of the machine run. The longest
 * transfer, 128 blocks, holds the CPU for 4100 T-cycles of real time. See
 * emulator_run_hdma().
 */

/* Nothing under way, both addresses 0. `hardware` must outlive it. */
void hdma_init(
    Hdma *hdma,
    Bus *bus,
    Ppu *ppu,
    const HardwareMode *hardware
);

/* HDMA1 to HDMA5. Only CGB mode has them: elsewhere they read FF and ignore
 * writes. */
uint8_t hdma_read(const Hdma *hdma, uint16_t address);
void hdma_write(Hdma *hdma, uint16_t address, uint8_t value);

/*
 * Looks for the start of an HBlank. For every M-cycle in which the CPU is not
 * waiting in HALT, STOP or for a speed switch: an HBlank transfer stands still
 * with it.
 */
void hdma_step(Hdma *hdma);

static inline HdmaRequest hdma_request(const Hdma *hdma)
{
    return hdma->request;
}

/*
 * For a STOP that switches the speed, `to_double` or back, once its two
 * M-cycles are over. True if a block had fallen due in the first of them.
 *
 * On the way to double speed the block is copied at once, which takes no time,
 * and ends the transfer without being counted: HDMA5 then has the length from
 * before it and bit 7 set. On the way back it stays asked for, and is copied
 * and counted as always once the pause is over.
 */
bool hdma_meet_speed_switch(Hdma *hdma, bool to_double);

/* Copies the next `count` bytes of a block. */
void hdma_copy(Hdma *hdma, unsigned count);

/* After the 16 bytes of a block. True if another follows at once. */
bool hdma_finish_block(Hdma *hdma);

void hdma_sync_state(Hdma *hdma, StateIo *io);

#endif
