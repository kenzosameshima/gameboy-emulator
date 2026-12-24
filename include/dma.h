#ifndef DMA_H
#define DMA_H

#include <stdbool.h>
#include <stdint.h>

#include <cycles.h>
#include <state_io.h>

typedef struct Bus Bus;
typedef struct Ppu Ppu;

enum {
    DMA_ADDRESS = 0xFF46,
    DMA_BYTES = 160,
    /* M-cycles from the write until the transfer takes the bus. */
    DMA_STARTUP_CYCLES = 2
};

/* What the source of a transfer is on; the Bus finds conflicts by it. */
typedef enum DmaSource {
    DMA_SOURCE_CARTRIDGE,     /* ROM and cartridge RAM */
    DMA_SOURCE_VRAM,
    DMA_SOURCE_WRAM,
    DMA_SOURCE_HIGH           /* E000 up: work RAM on a DMG, nothing on a CGB */
} DmaSource;

typedef struct Dma {
    uint8_t register_value;   /* last value written to FF46 */

    /* The transfer in progress, which owns its source bus. A write to FF46
     * changes the page at once, also for one already running. */
    bool copying;
    uint8_t active_page;
    uint8_t copied;           /* bytes copied so far */

    /* A requested transfer waiting for its start-up cycles to pass. */
    uint8_t startup;          /* 0 when none is waiting */

    /* The byte of this M-cycle, if the CPU's access already had it read, and
     * whether it is one of the VRAM DMA's, which goes to a place of its own in
     * OAM. All are done with when the M-cycle ends. */
    bool fetched;
    uint8_t byte;
    bool diverted;
    uint8_t diverted_index;

    Bus *bus;
    Ppu *ppu;
} Dma;

/*
 * OAM DMA. Writing a page number XX to FF46 copies the 160 bytes at XX00
 * into OAM, one per M-cycle. Counting the write as M-cycle 0, the CPU can
 * still use every bus at M = 1, the transfer takes over from M = 2 and
 * copies during M = 2 to M = 161, and everything is free again at M = 162.
 * Sources from E000 up read the work RAM mirror on a DMG and 0xFF on a CGB.
 *
 * While it copies, OAM is unreachable, also to the PPU's scan (ppu_hold_oam()),
 * and an access of the CPU to the bus the source is on meets the transfer: see
 * bus.h for what comes of it. The I/O registers and high RAM are always free.
 *
 * A write while a transfer is running does not stop it at once: it holds the
 * bus through the start-up cycles, after the write itself already that of the
 * new page (gambatte oamdma_src8000_srcchange0000_busyinc), and the new
 * transfer begins after them.
 */

void dma_init(Dma *dma, Bus *bus, Ppu *ppu);

/* FF46 reads back the last page written. */
uint8_t dma_read(const Dma *dma);
void dma_write(Dma *dma, uint8_t page);

/* True while a transfer holds its source bus and OAM. */
bool dma_is_copying(const Dma *dma);

/*
 * For the Bus, only while dma_is_copying(): where the transfer reads, the
 * address it reads in this M-cycle, and the byte there. dma_replace_byte() has
 * OAM get another value in its place.
 */
DmaSource dma_source(const Dma *dma);
uint16_t dma_source_address(const Dma *dma);
uint8_t dma_fetch(Dma *dma);
void dma_replace_byte(Dma *dma, uint8_t value);

/*
 * The VRAM DMA of a CGB read `value` at `address` in this M-cycle. It has the
 * bus, so the transfer does not get its own byte: OAM takes this one, at the low
 * byte of its address, and the transfer moves on as if it had copied. At normal
 * speed the VRAM DMA reads two bytes in an M-cycle, and the second counts.
 *
 * Dumps of OAM from a CPU CGB C show it, those that come with gambatte's
 * oamdma/oamdmasrc*_gdmasrc*_oamdumper ROMs. A place past the end of OAM is in
 * the memory at FEA0, which does not get the byte here.
 */
void dma_divert(Dma *dma, uint16_t address, uint8_t value);

void dma_step(Dma *dma, CpuCycles cycles);

/* In place of dma_step() while the DMA stands still. A transfer under way keeps
 * OAM. */
void dma_pause(Dma *dma);

void dma_sync_state(Dma *dma, StateIo *io);

#endif
