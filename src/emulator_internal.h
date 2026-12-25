#ifndef EMULATOR_INTERNAL_H
#define EMULATOR_INTERNAL_H

#include <stdatomic.h>
#include <stdint.h>

#include <apu.h>
#include <audio_output.h>
#include <bus.h>
#include <cartridge.h>
#include <cpu.h>
#include <dma.h>
#include <emulator.h>
#include <hardware.h>
#include <hdma.h>
#include <interrupts.h>
#include <joypad.h>
#include <memory.h>
#include <ppu.h>
#include <serial.h>
#include <speed.h>
#include <state_io.h>
#include <timer.h>

struct Emulator {
    /* What the front end asked for; the next ROM load reads it. */
    EmulatorModel model;

    /* The buttons the next ROM load finds held while the CGB boots. */
    uint8_t boot_buttons;

    /* What the machine is, from the last ROM load on. Components read it
     * through a pointer; see hardware.h. */
    HardwareMode hardware;

    Cartridge cartridge;
    Memory memory;
    InterruptRegisters interrupts;
    Timer timer;
    Serial serial;
    Ppu ppu;
    Dma dma;
    Joypad joypad;
    Apu apu;
    AudioOutput audio_output;
    SpeedSwitch speed;
    Hdma hdma;
    Bus bus;
    CPU cpu;

    uint64_t cycles;

    /* Why the last emulator_load_rom() failed, if it was the cartridge type. */
    bool unsupported_cartridge;
    uint8_t unsupported_cartridge_type;

    atomic_bool running;

    /* Set by emulator_stop(), cleared by the run that ends because of it. */
    atomic_bool stop_requested;
};

/* emulator_stop() is documented as async-signal-safe, which needs this. */
static_assert(
    ATOMIC_BOOL_LOCK_FREE == 2,
    "atomic_bool must be lock-free for emulator_stop()"
);

/*
 * Changes a machine that was just reset to its DMG boot state, with
 * `hardware` set, into what the CGB's boot ROM leaves (emulator_boot_cgb.c).
 */
void emulator_apply_cgb_boot_state(Emulator *emulator);

/*
 * Saves or loads every component, for save states (emulator_state.c). The
 * number of bytes depends only on the loaded cartridge.
 */
void emulator_sync_state(Emulator *emulator, StateIo *io);

#endif
