#ifndef BUS_H
#define BUS_H

#include <stdbool.h>
#include <stdint.h>

#include <hardware.h>
#include <interrupts.h>

typedef struct Cartridge Cartridge;
typedef struct Memory Memory;
typedef struct Timer Timer;
typedef struct Serial Serial;
typedef struct Ppu Ppu;
typedef struct Dma Dma;
typedef struct Joypad Joypad;
typedef struct Apu Apu;
typedef struct SpeedSwitch SpeedSwitch;
typedef struct Hdma Hdma;

typedef struct Bus {
    Cartridge *cartridge;
    Memory *memory;
    InterruptRegisters *interrupts;
    Timer *timer;
    Serial *serial;
    Ppu *ppu;
    Dma *dma;
    Joypad *joypad;
    Apu *apu;
    SpeedSwitch *speed;
    Hdma *hdma;
    const HardwareMode *hardware;
} Bus;

/*
 * The address map, in the order bus.c decodes it:
 * 0000-7FFF cartridge ROM; writes program the cartridge mapper
 * 8000-9FFF video RAM, on a CGB the bank in VBK
 * A000-BFFF cartridge RAM
 * C000-DFFF work RAM; on a CGB D000-DFFF is the bank in SVBK
 * E000-FDFF echo of C000-DDFF
 * FE00-FE9F OAM
 * FEA0-FEFF 24 bytes on a CGB; on a DMG 0, and writes are ignored
 * FF00      joypad (P1)
 * FF01-FF02 serial registers
 * FF04-FF07 timer registers
 * FF0F      interrupt flag (IF)
 * FF10-FF26 sound registers
 * FF30-FF3F wave RAM
 * FF40-FF45 LCD registers
 * FF46      OAM DMA
 * FF47-FF4B LCD registers
 * FF4D      KEY1, the speed switch (CGB)
 * FF4F      VBK, the video RAM bank (CGB)
 * FF51-FF55 HDMA1 to HDMA5, the video RAM DMA (CGB)
 * FF68-FF6B palette memory (CGB)
 * FF6C      OPRI, the sprite priority mode (CGB)
 * FF70      SVBK, the work RAM bank (CGB)
 * FF72-FF75 undocumented registers (CGB)
 * FF76-FF77 PCM12 and PCM34, the sound channels' output (CGB)
 * FF80-FFFE high RAM
 * FFFF      interrupt enable (IE)
 * Everything else (the unused I/O addresses) reads 0xFF and ignores writes. So
 * do the CGB's registers on a DMG.
 *
 * While OAM DMA is copying, bus_read() gives 0xFF for FE00-FEFF and bus_write()
 * ignores it. An access to the bus the DMA's source is on conflicts with it.
 * Those buses are the video bus (VRAM) and the external bus (ROM, cartridge
 * RAM and, on a DMG, work RAM with its echo); a CGB has work RAM on its own.
 *  - A read gives the byte the DMA is copying. On a CGB with a VRAM source, OAM
 *    then gets 0 in its place.
 *  - A write does not reach its address. On a DMG, OAM gets the CPU's value, or
 *    with a work RAM source the AND of it and the byte. On a CGB, OAM gets the
 *    CPU's value with a cartridge source, 0 with a VRAM source, and the byte as
 *    always with a work RAM source.
 *  - On a CGB with a cartridge source, or one from E000 up, work RAM answers
 *    the CPU, but bit 12 of the address is that of the source.
 * The I/O registers and high RAM stay reachable. These are the rules of
 * gambatte, whose oamdma ROMs were checked on a DMG and on a CPU CGB C. The DMA
 * itself reads through bus_dma_read().
 */

/*
 * Every device is required and must outlive the bus, and so must `hardware`.
 * The bus only keeps the pointers, so the devices may be initialised after it;
 * the DMAs, which keep a pointer to the bus, usually are.
 */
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
);

/* On a DMG a read or write of FE00-FEFF during the OAM scan corrupts OAM (the
 * OAM bug, see ppu_oam_bug()). */
uint8_t bus_read(Bus *bus, uint16_t address);
void bus_write(Bus *bus, uint16_t address, uint8_t value);

/*
 * The CPU's 16-bit incrementer drove `address` onto the bus: on its own
 * (INC rr, DEC rr, SP before a push) or in the same M-cycle as a read of it
 * (LD A,[HL+], LD A,[HL-], the first read of a pop). In FE00-FEFF this is
 * an OAM bug write, or a read with increment.
 */
void bus_increment(Bus *bus, uint16_t address);
uint8_t bus_read_increment(Bus *bus, uint16_t address);

/*
 * A read for the OAM DMA: not blocked by the transfer itself. Addresses from
 * E000 up read the work RAM mirror on a DMG, and nothing (0xFF) on a CGB.
 *
 * VRAM answers while the PPU draws too. On a console the two addresses then
 * meet, so that the byte comes from another one, which is not modelled: in the
 * dumps of OAM that come with gambatte's oamdma_src80_oambusy_dumper_1 its low
 * byte has only bits of the DMA's own on a CPU CGB C, and at least those on a
 * DMG. None of the bytes is FF.
 */
uint8_t bus_dma_read(Bus *bus, uint16_t address);

/*
 * A read for the CGB's video RAM DMA, whose sources are ROM, cartridge RAM and
 * work RAM (Pan Docs). Video RAM and E000 up do not answer it: SameBoy and
 * gambatte give it what was last on the bus, which is not modelled, so it reads
 * 0xFF, as everything that does not answer does here. An OAM DMA in progress
 * does not block it, but gets the byte: see dma_divert().
 */
uint8_t bus_vram_dma_read(Bus *bus, uint16_t address);

/* Whether a block of the VRAM DMA waits for the CPU to let go of the bus. */
bool bus_vram_dma_block_is_due(const Bus *bus);

/* Whether KEY1 asks for the speed to change at the next STOP. */
bool bus_speed_switch_armed(const Bus *bus);

/* A STOP is about to switch the speed: see hdma_meet_speed_switch(). */
bool bus_vram_dma_meets_switch(Bus *bus);

/*
 * The moment the speed changes: DIV is reset (see timer_switch_speed()), and
 * from then on the CPU's clock has the other rate. The counter bits that fall
 * with the reset are handed to serial and the APU here, since the APU takes
 * another bit afterwards.
 */
void bus_switch_speed(Bus *bus);

#endif
