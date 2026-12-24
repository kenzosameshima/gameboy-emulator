#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <apu.h>
#include <bus.h>
#include <cartridge.h>
#include <dma.h>
#include <hardware.h>
#include <hdma.h>
#include <joypad.h>
#include <memory.h>
#include <memory_map.h>
#include <ppu.h>
#include <serial.h>
#include <speed.h>
#include <timer.h>

/* The regions of the address map; see the table in bus.h. */
typedef enum BusRegion {
    BUS_REGION_ROM,
    BUS_REGION_VRAM,
    BUS_REGION_CART_RAM,
    BUS_REGION_WRAM,
    BUS_REGION_ECHO,
    BUS_REGION_OAM,
    BUS_REGION_JOYPAD,
    BUS_REGION_SERIAL,
    BUS_REGION_TIMER,
    BUS_REGION_IF,
    BUS_REGION_APU,
    BUS_REGION_LCD,
    BUS_REGION_DMA,
    BUS_REGION_SPEED,
    BUS_REGION_HDMA,
    BUS_REGION_CGB_MEMORY,
    BUS_REGION_HRAM,
    BUS_REGION_IE,
    BUS_REGION_UNMAPPED
} BusRegion;

/*
 * The only place that knows where each region starts and ends. Reads,
 * writes and the OAM DMA's bus conflicts all switch on its answer.
 */
static BusRegion bus_decode(uint16_t address)
{
    /* 0000-FEFF: each region starts where the one before it ends. */
    if (address <= MEM_ROM_END) {
        return BUS_REGION_ROM;
    }
    if (address <= PPU_VRAM_END) {
        return BUS_REGION_VRAM;
    }
    if (address <= MEM_CART_RAM_END) {
        return BUS_REGION_CART_RAM;
    }
    if (address <= MEM_WRAM_END) {
        return BUS_REGION_WRAM;
    }
    if (address <= MEM_ECHO_END) {
        return BUS_REGION_ECHO;
    }
    if (address <= PPU_OAM_EXTRA_END) {
        return BUS_REGION_OAM;
    }

    /* High RAM before the registers under it, since programs use it far more
     * than those. */
    if (address >= MEM_HRAM_START && address <= MEM_HRAM_END) {
        return BUS_REGION_HRAM;
    }

    /* FF00-FFFF: registers, with unused gaps between. */
    if (address == JOYPAD_ADDRESS) {
        return BUS_REGION_JOYPAD;
    }
    if (address >= SERIAL_SB_ADDRESS && address <= SERIAL_SC_ADDRESS) {
        return BUS_REGION_SERIAL;
    }
    if (address >= TIMER_DIV_ADDRESS && address <= TIMER_TAC_ADDRESS) {
        return BUS_REGION_TIMER;
    }
    if (address == INTERRUPT_FLAG_ADDRESS) {
        return BUS_REGION_IF;
    }
    if (address >= APU_REGISTERS_START && address <= APU_REGISTERS_END) {
        return BUS_REGION_APU;
    }
    if (address >= APU_WAVE_RAM_START && address <= APU_WAVE_RAM_END) {
        return BUS_REGION_APU;
    }
    if (address >= PPU_LCDC_ADDRESS && address <= PPU_LYC_ADDRESS) {
        return BUS_REGION_LCD;
    }
    if (address == DMA_ADDRESS) {
        return BUS_REGION_DMA;
    }
    if (address >= PPU_BGP_ADDRESS && address <= PPU_WX_ADDRESS) {
        return BUS_REGION_LCD;
    }
    if (address == SPEED_KEY1_ADDRESS) {
        return BUS_REGION_SPEED;
    }
    if (address == PPU_VBK_ADDRESS) {
        return BUS_REGION_LCD;
    }
    if (address >= HDMA_SOURCE_HIGH_ADDRESS &&
        address <= HDMA_CONTROL_ADDRESS) {
        return BUS_REGION_HDMA;
    }
    if (address >= PPU_BCPS_ADDRESS && address <= PPU_OPRI_ADDRESS) {
        return BUS_REGION_LCD;
    }
    if (address == MEM_SVBK_ADDRESS ||
        (address >= MEM_FF72_ADDRESS && address <= MEM_FF75_ADDRESS)) {
        return BUS_REGION_CGB_MEMORY;
    }
    if (address >= APU_PCM12_ADDRESS && address <= APU_PCM34_ADDRESS) {
        return BUS_REGION_APU;
    }
    if (address == INTERRUPT_ENABLE_ADDRESS) {
        return BUS_REGION_IE;
    }

    return BUS_REGION_UNMAPPED;
}

/* What an access of the CPU meets while the OAM DMA copies. */
typedef enum BusConflict {
    BUS_CONFLICT_NONE,
    BUS_CONFLICT_OAM,           /* the DMA has OAM, whatever its source */
    BUS_CONFLICT_BYTE,          /* the CPU meets the byte being copied */
    BUS_CONFLICT_WRAM_ADDRESS   /* CGB: work RAM, with a wrong address */
} BusConflict;

/*
 * The DMA holds the bus its source is on. A DMG has two: the video bus, with
 * VRAM, and the external bus, with the cartridge and work RAM. A CGB has work
 * RAM on a third.
 */
static BusConflict bus_find_conflict(const Bus *bus, BusRegion region)
{
    if (!dma_is_copying(bus->dma)) {
        return BUS_CONFLICT_NONE;
    }

    DmaSource source = dma_source(bus->dma);
    bool cgb = hardware_is_cgb(*bus->hardware);
    bool conflict = false;

    switch (region) {
        case BUS_REGION_OAM:
            return BUS_CONFLICT_OAM;

        case BUS_REGION_VRAM:
            conflict = source == DMA_SOURCE_VRAM;
            break;

        case BUS_REGION_ROM:
        case BUS_REGION_CART_RAM:
            conflict = source != DMA_SOURCE_VRAM &&
                       !(cgb && source == DMA_SOURCE_WRAM);
            break;

        case BUS_REGION_WRAM:
        case BUS_REGION_ECHO:
            if (cgb && source != DMA_SOURCE_VRAM &&
                source != DMA_SOURCE_WRAM) {
                return BUS_CONFLICT_WRAM_ADDRESS;
            }

            conflict = source != DMA_SOURCE_VRAM;
            break;

        case BUS_REGION_JOYPAD:
        case BUS_REGION_SERIAL:
        case BUS_REGION_TIMER:
        case BUS_REGION_IF:
        case BUS_REGION_APU:
        case BUS_REGION_LCD:
        case BUS_REGION_DMA:
        case BUS_REGION_SPEED:
        case BUS_REGION_HDMA:
        case BUS_REGION_CGB_MEMORY:
        case BUS_REGION_HRAM:
        case BUS_REGION_IE:
        case BUS_REGION_UNMAPPED:
            /* The I/O registers and HRAM are free. */
            break;
    }

    return conflict ? BUS_CONFLICT_BYTE : BUS_CONFLICT_NONE;
}

/* On a CGB whose DMA reads the cartridge, bit 12 of a work RAM address comes
 * from the DMA's source, so C000-CFFF and D000-DFFF can change places. */
static uint16_t bus_conflict_wram_address(const Bus *bus, uint16_t address)
{
    return (uint16_t)(MEM_WRAM_START |
                      (dma_source_address(bus->dma) & 0x1000) |
                      (address & 0x0FFF));
}

/* A read that meets the OAM DMA. */
static uint8_t bus_read_conflict(
    Bus *bus,
    BusConflict conflict,
    uint16_t address
)
{
    if (conflict == BUS_CONFLICT_WRAM_ADDRESS) {
        return memory_read(bus->memory,
                           bus_conflict_wram_address(bus, address));
    }
    if (conflict == BUS_CONFLICT_OAM) {
        return 0xFF;
    }

    uint8_t value = dma_fetch(bus->dma);

    /* On a CGB an access to VRAM leaves 0 in OAM in place of the byte. */
    if (hardware_is_cgb(*bus->hardware) &&
        dma_source(bus->dma) == DMA_SOURCE_VRAM) {
        dma_replace_byte(bus->dma, 0);
    }

    return value;
}

/* A write that meets it: the memory keeps its value, and what OAM gets
 * depends on the console and on the bus. */
static void bus_write_conflict(
    Bus *bus,
    BusConflict conflict,
    uint16_t address,
    uint8_t value
)
{
    if (conflict == BUS_CONFLICT_WRAM_ADDRESS) {
        memory_write(bus->memory, bus_conflict_wram_address(bus, address),
                     value);
        return;
    }
    if (conflict == BUS_CONFLICT_OAM) {
        return;
    }

    DmaSource source = dma_source(bus->dma);

    if (!hardware_is_cgb(*bus->hardware)) {
        bool work_ram = source == DMA_SOURCE_WRAM || source == DMA_SOURCE_HIGH;

        dma_replace_byte(bus->dma, work_ram
            ? (uint8_t)(dma_fetch(bus->dma) & value)
            : value);
    } else if (source == DMA_SOURCE_VRAM) {
        dma_replace_byte(bus->dma, 0);
    } else if (source != DMA_SOURCE_WRAM) {
        dma_replace_byte(bus->dma, value);
    }
}

void bus_init(
    Bus *bus,
    Cartridge *cartridge,
    Memory *memory,
    InterruptRegisters *interrupts,
    Timer *timer,
    Serial *serial,
    Ppu *ppu,
    Dma *dma,
    Joypad *joypad,
    Apu *apu,
    SpeedSwitch *speed,
    Hdma *hdma,
    const HardwareMode *hardware
)
{
    bus->cartridge = cartridge;
    bus->memory = memory;
    bus->interrupts = interrupts;
    bus->timer = timer;
    bus->serial = serial;
    bus->ppu = ppu;
    bus->dma = dma;
    bus->joypad = joypad;
    bus->apu = apu;
    bus->speed = speed;
    bus->hdma = hdma;
    bus->hardware = hardware;
}

static uint8_t bus_read_region(Bus *bus, BusRegion region, uint16_t address)
{
    switch (region) {
        case BUS_REGION_ROM:
            return cartridge_read(bus->cartridge, address);

        case BUS_REGION_CART_RAM:
            return cartridge_read_ram(bus->cartridge, address);

        case BUS_REGION_WRAM:
        case BUS_REGION_HRAM:
        case BUS_REGION_CGB_MEMORY:
            return memory_read(bus->memory, address);

        case BUS_REGION_ECHO:
            return memory_read(
                bus->memory,
                (uint16_t)(address - MEM_ECHO_OFFSET)
            );

        case BUS_REGION_VRAM:
        case BUS_REGION_OAM:
        case BUS_REGION_LCD:
            return ppu_read(bus->ppu, address);

        case BUS_REGION_APU:
            return apu_read(bus->apu, address);

        case BUS_REGION_JOYPAD:
            return joypad_read(bus->joypad);

        case BUS_REGION_DMA:
            return dma_read(bus->dma);

        case BUS_REGION_SPEED:
            return speed_read(bus->speed);

        case BUS_REGION_HDMA:
            return hdma_read(bus->hdma, address);

        case BUS_REGION_SERIAL:
            return serial_read(bus->serial, address);

        case BUS_REGION_TIMER:
            return timer_read(bus->timer, address);

        case BUS_REGION_IF:
            /* The upper three bits of IF read as 1. */
            return (uint8_t)(bus->interrupts->interrupt_flag | 0xE0);

        case BUS_REGION_IE:
            return bus->interrupts->interrupt_enable;

        case BUS_REGION_UNMAPPED:
            break;
    }

    return 0xFF;
}

/* The CPU put `address` on the bus. The CGB has no OAM bug, whatever it runs
 * (Pan Docs, "OAM Corruption Bug"). */
static void bus_oam_bug(Bus *bus, uint16_t address, PpuOamBug kind)
{
    if ((address & 0xFF00) == PPU_OAM_START &&
        !hardware_is_cgb(*bus->hardware)) {
        ppu_oam_bug(bus->ppu, kind);
    }
}

static uint8_t bus_read_value(Bus *bus, uint16_t address)
{
    BusRegion region = bus_decode(address);

    BusConflict conflict = bus_find_conflict(bus, region);

    if (conflict != BUS_CONFLICT_NONE) {
        return bus_read_conflict(bus, conflict, address);
    }

    return bus_read_region(bus, region, address);
}

uint8_t bus_read(Bus *bus, uint16_t address)
{
    bus_oam_bug(bus, address, PPU_OAM_BUG_READ);

    return bus_read_value(bus, address);
}

void bus_increment(Bus *bus, uint16_t address)
{
    bus_oam_bug(bus, address, PPU_OAM_BUG_WRITE);
}

uint8_t bus_read_increment(Bus *bus, uint16_t address)
{
    bus_oam_bug(bus, address, PPU_OAM_BUG_READ_INCREASE);

    return bus_read_value(bus, address);
}

uint8_t bus_dma_read(Bus *bus, uint16_t address)
{
    if (address >= MEM_ECHO_START) {
        if (hardware_is_cgb(*bus->hardware)) {
            return 0xFF;
        }

        address = (uint16_t)(address - MEM_ECHO_OFFSET);
    }

    BusRegion region = bus_decode(address);

    /* Not through ppu_read(), which keeps the CPU out while the PPU draws. */
    if (region == BUS_REGION_VRAM) {
        return bus->ppu->vram[(size_t)bus->ppu->vbk * PPU_VRAM_SIZE +
                              (address - PPU_VRAM_START)];
    }

    return bus_read_region(bus, region, address);
}

uint8_t bus_vram_dma_read(Bus *bus, uint16_t address)
{
    BusRegion region = bus_decode(address);
    bool answers = region == BUS_REGION_ROM || region == BUS_REGION_CART_RAM ||
                   region == BUS_REGION_WRAM;
    uint8_t value = answers ? bus_read_region(bus, region, address) : 0xFF;

    if (dma_is_copying(bus->dma)) {
        dma_divert(bus->dma, address, value);
    }

    return value;
}

bool bus_speed_switch_armed(const Bus *bus)
{
    return bus->speed->armed;
}

bool bus_vram_dma_block_is_due(const Bus *bus)
{
    return hdma_request(bus->hdma) == HDMA_REQUEST_BLOCK;
}

bool bus_vram_dma_meets_switch(Bus *bus)
{
    return hdma_meet_speed_switch(bus->hdma, !bus->speed->doubled);
}

void bus_switch_speed(Bus *bus)
{
    timer_switch_speed(bus->timer);

    CounterEdges fell = timer_take_falling_edges(bus->timer);

    /*
     * On a CGB the reset does tick the APU's sequencer, in both directions
     * (AGE spsw-ch2-lc-delay). That the bit is the one of the speed being left
     * is assumed: it is the one the sequencer was watching.
     */
    serial_step(bus->serial, fell);
    fell = speed_apu_edges(bus->speed->doubled, fell);
    speed_toggle(bus->speed);
    apu_switch_speed(bus->apu, fell);
}

/*
 * The counter as the APU sees it when a write reaches it: at the end of the
 * write's M-cycle, which the timer has yet to count. All eight of gambatte's
 * sound/ch2_late_reset_nr52 ROMs, for both speeds, pass only with that.
 */
static uint16_t bus_apu_counter(const Bus *bus)
{
    return speed_apu_counter(
        bus->speed->doubled,
        (uint16_t)(bus->timer->divider + CYCLES_PER_MCYCLE));
}

void bus_write(Bus *bus, uint16_t address, uint8_t value)
{
    BusRegion region = bus_decode(address);

    bus_oam_bug(bus, address, PPU_OAM_BUG_WRITE);

    BusConflict conflict = bus_find_conflict(bus, region);

    if (conflict != BUS_CONFLICT_NONE) {
        bus_write_conflict(bus, conflict, address, value);
        return;
    }

    /* A write that changes a bank is too late for the byte of its M-cycle. */
    if (dma_is_copying(bus->dma)) {
        dma_fetch(bus->dma);
    }

    switch (region) {
        case BUS_REGION_ROM:
            cartridge_write(bus->cartridge, address, value);
            break;

        case BUS_REGION_CART_RAM:
            cartridge_write_ram(bus->cartridge, address, value);
            break;

        case BUS_REGION_WRAM:
        case BUS_REGION_HRAM:
        case BUS_REGION_CGB_MEMORY:
            memory_write(bus->memory, address, value);
            break;

        case BUS_REGION_ECHO:
            memory_write(
                bus->memory,
                (uint16_t)(address - MEM_ECHO_OFFSET),
                value
            );
            break;

        case BUS_REGION_VRAM:
        case BUS_REGION_OAM:
        case BUS_REGION_LCD:
            ppu_write(bus->ppu, address, value);
            break;

        case BUS_REGION_JOYPAD:
            joypad_write(bus->joypad, value);
            break;

        case BUS_REGION_APU:
            apu_write(bus->apu, address, value, bus_apu_counter(bus));
            break;

        case BUS_REGION_DMA:
            dma_write(bus->dma, value);
            break;

        case BUS_REGION_SPEED:
            speed_write(bus->speed, value);
            break;

        case BUS_REGION_HDMA:
            hdma_write(bus->hdma, address, value);
            break;

        case BUS_REGION_SERIAL:
            serial_write(bus->serial, address, value);
            break;

        case BUS_REGION_TIMER:
            timer_write(bus->timer, address, value);
            break;

        case BUS_REGION_IF:
            bus->interrupts->interrupt_flag =
                (uint8_t)(value & INTERRUPT_VALID_MASK);
            break;

        case BUS_REGION_IE:
            /* IE keeps all 8 bits, though only the low five are sources. */
            bus->interrupts->interrupt_enable = value;
            break;

        case BUS_REGION_UNMAPPED:
            break;
    }
}
