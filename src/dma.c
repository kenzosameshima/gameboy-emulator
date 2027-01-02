#include <stdbool.h>
#include <stdint.h>

#include <bus.h>
#include <dma.h>
#include <ppu.h>

void dma_init(Dma *dma, Bus *bus, Ppu *ppu)
{
    dma->register_value = 0xFF;   /* what the boot ROM leaves in FF46 */
    dma->copying = false;
    dma->active_page = 0;
    dma->copied = 0;
    dma->startup = 0;
    dma->fetched = false;
    dma->byte = 0;
    dma->diverted = false;
    dma->diverted_index = 0;
    dma->bus = bus;
    dma->ppu = ppu;
}

uint8_t dma_read(const Dma *dma)
{
    return dma->register_value;
}

void dma_write(Dma *dma, uint8_t page)
{
    dma->register_value = page;
    dma->active_page = page;
    dma->startup = DMA_STARTUP_CYCLES;
}

bool dma_is_copying(const Dma *dma)
{
    return dma->copying;
}

DmaSource dma_source(const Dma *dma)
{
    if (dma->active_page >= 0xE0) {
        return DMA_SOURCE_HIGH;
    }
    if (dma->active_page >= 0xC0) {
        return DMA_SOURCE_WRAM;
    }

    return dma->active_page >= 0x80 && dma->active_page <= 0x9F
        ? DMA_SOURCE_VRAM
        : DMA_SOURCE_CARTRIDGE;
}

uint16_t dma_source_address(const Dma *dma)
{
    return (uint16_t)((dma->active_page << 8) | dma->copied);
}

uint8_t dma_fetch(Dma *dma)
{
    if (!dma->fetched) {
        dma->fetched = true;
        dma->byte = bus_dma_read(dma->bus, dma_source_address(dma));
    }

    return dma->byte;
}

void dma_replace_byte(Dma *dma, uint8_t value)
{
    dma->fetched = true;
    dma->byte = value;
}

void dma_divert(Dma *dma, uint16_t address, uint8_t value)
{
    dma_replace_byte(dma, value);
    dma->diverted = true;
    dma->diverted_index = (uint8_t)address;
}

/* Where in OAM this M-cycle's byte goes. */
static uint8_t dma_oam_index(const Dma *dma)
{
    return dma->diverted ? dma->diverted_index : dma->copied;
}

/* The bytes of this M-cycle are done with. */
static void dma_end_cycle(Dma *dma)
{
    dma->fetched = false;
    dma->diverted = false;
}

void dma_pause(Dma *dma)
{
    if (dma->copying) {
        ppu_hold_oam(dma->ppu, PPU_OAM_STANDING_STILL, dma_oam_index(dma));
    }

    dma_end_cycle(dma);
}

/* One M-cycle. */
static void dma_tick(Dma *dma)
{
    bool starting = false;
    uint8_t index = dma_oam_index(dma);

    if (dma->copying) {
        ppu_hold_oam(dma->ppu, PPU_OAM_COPYING, index);
    }

    if (dma->startup != 0) {
        dma->startup--;
        starting = dma->startup == 0;
    }

    /* A transfer that is already running carries on until it is replaced. */
    if (dma->copying && !starting) {
        if (index < PPU_OAM_SIZE) {
            ppu_oam_dma_write(dma->ppu, index, dma_fetch(dma));
        } else {
            ppu_oam_extra_dma_write(dma->ppu, index, dma_fetch(dma));
        }

        dma->copied++;

        if (dma->copied == DMA_BYTES) {
            dma->copying = false;
        }
    }

    if (starting) {
        dma->copying = true;
        dma->copied = 0;
    }

    dma_end_cycle(dma);
}

void dma_step(Dma *dma, CpuCycles cycles)
{
    for (CpuCycles m_cycle = 0; m_cycle < cycles / CYCLES_PER_MCYCLE;
         m_cycle++) {
        dma_tick(dma);
    }
}

void dma_sync_state(Dma *dma, StateIo *io)
{
    state_u8(io, &dma->register_value);
    state_bool(io, &dma->copying);
    state_u8(io, &dma->active_page);
    state_u8(io, &dma->copied);
    state_require(io, dma->copied <= DMA_BYTES);
    state_require(io, !dma->copying || dma->copied < DMA_BYTES);
    state_u8(io, &dma->startup);
    state_require(io, dma->startup <= DMA_STARTUP_CYCLES);

    /* The page of the transfer that is waiting. Older files could have another
     * here than in active_page until it started. */
    uint8_t requested_page = dma->active_page;

    state_u8(io, &requested_page);

    if (dma->startup != 0) {
        dma->active_page = requested_page;
    }

    dma_end_cycle(dma);
}
