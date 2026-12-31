#ifndef EMULATOR_H
#define EMULATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


typedef struct Emulator Emulator;


enum {
    EMULATOR_SCREEN_WIDTH = 160,
    EMULATOR_SCREEN_HEIGHT = 144
};


/* What emulator_take_rumble() gives for a motor that never stopped. */
enum {
    EMULATOR_RUMBLE_MAX = 0xFFFF
};


/* Bits of the mask given to emulator_set_buttons(). */
enum {
    EMULATOR_BUTTON_RIGHT = 0x01,
    EMULATOR_BUTTON_LEFT = 0x02,
    EMULATOR_BUTTON_UP = 0x04,
    EMULATOR_BUTTON_DOWN = 0x08,
    EMULATOR_BUTTON_A = 0x10,
    EMULATOR_BUTTON_B = 0x20,
    EMULATOR_BUTTON_SELECT = 0x40,
    EMULATOR_BUTTON_START = 0x80
};


/*
 * Result of emulator operations. EMULATOR_OK is zero, so callers that only
 * care about success can keep testing for non-zero.
 */
typedef enum {
    EMULATOR_OK = 0,
    EMULATOR_ERROR_INVALID_ARGUMENT,
    EMULATOR_ERROR_NO_ROM,
    /* The ROM file could not be opened or read, or it is empty. */
    EMULATOR_ERROR_ROM_LOAD_FAILED,
    /* The ROM's cartridge type is not implemented; see
     * emulator_get_unsupported_cartridge_type(). */
    EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE,
    EMULATOR_ERROR_OUT_OF_MEMORY,
    /*
     * The CPU reached one of the undefined opcodes, which lock it until another
     * ROM or a save state is loaded; see emulator_get_fault(). The rest of the
     * machine goes on, so this can be treated like EMULATOR_STALLED.
     */
    EMULATOR_ERROR_ILLEGAL_OPCODE,
    /*
     * The CPU is halted with no interrupt that could ever wake it up (HALT
     * with IE = 0), so running further would spin forever. STOP is never
     * stalled: a button press ends it. Not an emulation error.
     */
    EMULATOR_STALLED,
    /* Loading a battery save or a save state: there is no file yet, which is
     * normal the first time and not an error. */
    EMULATOR_NO_SAVE_FILE,
    /* The cartridge has no battery, so there is nothing to save or load. */
    EMULATOR_ERROR_NOT_BATTERY_BACKED,
    /* A battery save or a save state could not be read or written. */
    EMULATOR_ERROR_SAVE_IO,
    /* The battery save is not the size this cartridge saves. */
    EMULATOR_ERROR_SAVE_SIZE,
    /* The save state was made with another ROM. */
    EMULATOR_ERROR_STATE_WRONG_ROM,
    /* The save state is damaged, not a save state at all, or in a version of
     * the format this build does not read. */
    EMULATOR_ERROR_STATE_INVALID,
    /* The save state is fine, but was made on the other model; see
     * emulator_set_model(). */
    EMULATOR_ERROR_STATE_WRONG_MODEL
} EmulatorStatus;

/* The console to be; see emulator_set_model(). */
typedef enum {
    /* A CGB for a ROM whose header names it (byte 0x143 is 0x80 or 0xC0),
     * otherwise a DMG. */
    EMULATOR_MODEL_AUTO,
    EMULATOR_MODEL_DMG,
    EMULATOR_MODEL_CGB
} EmulatorModel;

typedef struct EmulatorFault {
    uint16_t pc;
    uint8_t opcode;
} EmulatorFault;

/* Called with each byte the game sends through the serial port. */
typedef void (*EmulatorSerialFn)(void *context, uint8_t byte);


/**
 * Creates and initializes an emulator instance.
 *
 * @return Pointer to the emulator, or NULL on failure.
 */
Emulator *emulator_create(void);


/**
 * Chooses the console the next emulator_load_rom() starts. The machine that
 * runs now does not change. The choice stays for every later load.
 *
 * The default is EMULATOR_MODEL_AUTO: a Game Boy Color for a ROM that says it
 * is made for one, and the DMG for every other.
 */
void emulator_set_model(Emulator *emulator, EmulatorModel model);


/**
 * Reads a model's name as a command line gives it: "auto", "dmg" or "cgb".
 *
 * @return true and fills `model`, or false if `name` is none of them.
 */
bool emulator_model_from_name(const char *name, EmulatorModel *model);


/**
 * Whether the machine that runs now is a Game Boy Color, also when it runs a
 * ROM for the DMG. False before the first ROM is loaded.
 */
bool emulator_is_cgb(const Emulator *emulator);


/**
 * Says which buttons, a mask of EMULATOR_BUTTON_* bits, the player holds
 * while the next emulator_load_rom() boots. The machine that runs now does not
 * change. The choice stays for every later load, until this is called again;
 * the default is 0, none.
 *
 * On a Game Boy Color running a DMG game, whoever published it, a direction,
 * alone or with A or B, picks one of 12 palettes in place of the one picked by
 * the title. Any other mask (A, B, Start or Select without one of these, two
 * directions, A with B, or Start or Select added) picks none, as on a console.
 * Either way a held button leaves the joypad interrupt requested. A DMG, and a
 * CGB running a game made for it, ignore the setting.
 *
 * It only tells how the boot went: the buttons are not held in the machine
 * that starts, which gets them from emulator_set_buttons(), and what that call
 * holds at the time of a load has no effect on the boot. It is a setting of
 * the host, so a save state neither holds nor changes it; the state has the
 * colours of the machine that was saved.
 */
void emulator_set_boot_buttons(Emulator *emulator, uint8_t pressed);


/**
 * Loads a Game Boy ROM into the emulator.
 *
 * @param emulator Emulator instance.
 * @param path Path to the ROM file.
 *
 * Paths here and in the battery calls are opened with fopen(), so they are
 * in the process code page. That is UTF-8 on Linux and macOS, and on
 * Windows for programs linked with windows/utf8.manifest, as every program
 * this makefile builds is.
 *
 * A successful load starts a new machine state and resets CPU, Memory,
 * Timer, Serial and the cycle counter.
 * A failed load leaves the currently loaded ROM unchanged.
 *
 * @return EMULATOR_OK on success, EMULATOR_ERROR_ROM_LOAD_FAILED if the
 *         file cannot be read, EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE if its
 *         header names an unimplemented cartridge type, or
 *         EMULATOR_ERROR_OUT_OF_MEMORY.
 */
EmulatorStatus emulator_load_rom(
    Emulator *emulator,
    const char *path
);

/*
 * Advances the whole machine by one CPU step (one instruction, one
 * interrupt dispatch or one halted M-cycle). The other components are
 * advanced in lockstep, once per M-cycle the CPU consumes. A step takes at
 * most 24 T-cycles, and up to 4100 more when a CGB's VRAM DMA falls in it.
 * CPU HALT is a valid step; emulator_stop() is the machine stop request.
 */
EmulatorStatus emulator_step(Emulator *emulator);


/**
 * Runs the emulation loop until at least `cycles` T-cycles have elapsed,
 * emulator_stop() is called, or an error occurs. Can overshoot the budget
 * by less than one step; see emulator_step().
 *
 * T-cycles are real time here and everywhere in this interface, 4194304 to a
 * second, also while a CGB runs at double speed: the CPU then does twice as
 * much in the same budget.
 *
 * @return EMULATOR_OK when the budget was used up or a stop was requested,
 *         EMULATOR_STALLED if the CPU can never wake up again, otherwise
 *         the error that ended the run.
 */
EmulatorStatus emulator_run_cycles(Emulator *emulator, uint64_t cycles);

/* Runs to the next VBlank entry, or at least 70224 T-cycles when the LCD
 * is off, which is as long in double speed. May overshoot by less than one
 * step, which is always far shorter than a frame. Stop requests and errors end
 * the run. With a stalled or locked CPU the picture and sound are still clocked
 * to the frame boundary; the result is then EMULATOR_STALLED or
 * EMULATOR_ERROR_ILLEGAL_OPCODE. */
EmulatorStatus emulator_run_frame(Emulator *emulator);


/**
 * Runs the emulation loop with no cycle budget: until emulator_stop() is
 * called, the CPU stalls, or an error occurs.
 */
EmulatorStatus emulator_run(Emulator *emulator);


/**
 * Requests the emulation loop to stop. Safe to call from a serial callback,
 * a signal handler or another thread.
 *
 * The request is not lost if the loop has not started yet: the next
 * emulator_run*() call returns EMULATOR_OK without executing anything. The
 * run that observes the request consumes it, and emulator_load_rom() drops
 * a pending one.
 *
 * @param emulator Emulator instance.
 */
void emulator_stop(Emulator *emulator);


/**
 * Checks whether the emulator is currently running.
 *
 * @param emulator Emulator instance.
 *
 * @return true if running, false otherwise.
 */
bool emulator_is_running(
    const Emulator *emulator
);


/**
 * Checks whether the CPU will never run again: halted with no interrupt that
 * could ever wake it up (HALT with IE = 0), or locked by an undefined opcode.
 * STOP is never stalled: a button press ends it.
 */
bool emulator_is_stalled(const Emulator *emulator);


/** T-cycles elapsed since the last ROM load, or in the machine a save state
 * was loaded from: 4194304 to a second of emulated time at either speed. */
uint64_t emulator_cycles(const Emulator *emulator);


/**
 * Describes the undefined opcode that locked the CPU.
 *
 * @return true and fills `fault` if the CPU is locked.
 */
bool emulator_get_fault(const Emulator *emulator, EmulatorFault *fault);


/**
 * Reports the cartridge type byte (header address 0x0147) that made the
 * last emulator_load_rom() fail with EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE.
 *
 * @return true and fills `type` if the last load failed for that reason.
 */
bool emulator_get_unsupported_cartridge_type(
    const Emulator *emulator,
    uint8_t *type
);


/**
 * The LCD picture: EMULATOR_SCREEN_WIDTH x EMULATOR_SCREEN_HEIGHT pixels,
 * row-major. What a pixel holds depends on emulator_is_cgb():
 *
 * - on a DMG, a shade from 0 (lightest) to 3 (darkest), after the palette
 *   registers;
 * - on a CGB, in either mode, a colour as its palette memory has it, RGB555:
 *   red in bits 0-4, green in 5-9, blue in 10-14 and bit 15 zero.
 *   emulator_rgb555_channel() widens one channel to 8 bits. A DMG game gets
 *   the colours the boot ROM gives it, by its title or by
 *   emulator_set_boot_buttons().
 *
 * It is drawn line by line as the machine runs, so a complete picture is
 * there once emulator_frame_count() has gone up. A new machine, or one with
 * the LCD off, shows white. The pointer stays valid for the life of the
 * emulator.
 *
 * @return the framebuffer, or NULL if `emulator` is NULL.
 */
const uint16_t *emulator_framebuffer(const Emulator *emulator);


/**
 * One channel of a CGB pixel as 8 bits: `shift` 0 for red, 5 for green, 10
 * for blue. The 5 bits x become (x << 3) | (x >> 2), as the test suites'
 * reference pictures have them, so that 0 and 31 give 0 and 255.
 */
static inline uint8_t emulator_rgb555_channel(uint16_t pixel, unsigned shift)
{
    unsigned value = ((unsigned)pixel >> shift) & 31u;

    return (uint8_t)((value << 3) | (value >> 2));
}


/**
 * Frames completed (VBlank entered), counted as emulator_cycles() is. Stands
 * still while the LCD is off, so to run for a number of frames, count the
 * calls of emulator_run_frame() instead.
 */
uint64_t emulator_frame_count(const Emulator *emulator);


/**
 * Audio output. With a sample rate set, the machine queues stereo frames of
 * 16-bit samples (interleaved left, right) as it runs, at that many frames
 * a second; with the default rate of 0 it produces none. The samples are the
 * raw mix of the four channels. Real hardware high-pass filters it, which a
 * front end can do. Setting the rate discards what is queued and survives
 * loading a ROM.
 *
 * A few thousand frames fit; if they are not taken the oldest are dropped.
 * Neither call is safe to make while the emulator runs on another thread.
 */
void emulator_set_audio_sample_rate(Emulator *emulator, unsigned rate);


/**
 * Moves up to `max_frames` queued frames into `out` (2 * max_frames
 * samples).
 *
 * @return the number of frames written.
 */
size_t emulator_take_audio(
    Emulator *emulator,
    int16_t *out,
    size_t max_frames
);


/**
 * Reports which buttons are held down, as a mask of EMULATOR_BUTTON_* bits.
 * Call it whenever the set changes; it replaces the previous set. Pressing
 * a button requests the joypad interrupt (and ends STOP) as on hardware.
 * The set is cleared by a ROM load.
 */
void emulator_set_buttons(Emulator *emulator, uint8_t pressed);


/**
 * Whether the loaded cartridge has a tilt sensor (MBC7: Kirby Tilt 'n' Tumble
 * and Command Master).
 */
bool emulator_has_tilt_sensor(const Emulator *emulator);


/**
 * Reports how the player holds the console, as what the sensor of an MBC7
 * cartridge feels along the two axes of the screen, in g, the acceleration of
 * gravity. `x` is positive when the right side is down and `y` when the bottom
 * edge is, so a ball on the screen would roll to +x, +y as on a picture. A
 * console tilted by an angle feels the sine of it: 0 flat, 0.5 at 30 degrees
 * and 1 on its side. A shake goes further. The values are kept within the 2 g
 * that the sensor measures, and a NaN is 0.
 *
 * Call it whenever the tilt changes; the game sees it when it next takes a
 * sample. A ROM load lays the console flat, and a save state does not have it.
 * Other cartridges ignore it.
 */
void emulator_set_tilt(Emulator *emulator, double x, double y);


/**
 * Whether the loaded cartridge has a battery: RAM, and for some MBC3 and
 * all HuC3 cartridges a clock, that a real console keeps while it is off.
 */
bool emulator_has_battery(const Emulator *emulator);


/**
 * Whether the loaded cartridge has a rumble motor (MBC5 types 0x1C-0x1E).
 */
bool emulator_has_rumble(const Emulator *emulator);


/**
 * How long the game had the motor on since the last call, as a share of the
 * emulated time that passed: 0 to EMULATOR_RUMBLE_MAX. Games pulse the motor
 * to vary its strength, so this is the strength to give a host's motor; call
 * it once per shown frame. Each call starts a new period, as do loading a ROM
 * and a save state. 0 when no time has passed and for a cartridge without a
 * motor.
 */
uint16_t emulator_take_rumble(Emulator *emulator);

/*
 * Whether a HuC3 cartridge has started its tone since the last call: the game
 * asked for it or the alarm went off. How it sounds is up to the caller. False
 * for other cartridges.
 */
bool emulator_take_tone(Emulator *emulator);

/*
 * The infrared port of a HuC1 cartridge: the light its receiver sees, which
 * stays until the next call, and whether its own is on. Other cartridges see
 * none and are always off. A loaded ROM starts with no light seen.
 */
void emulator_set_infrared_light(Emulator *emulator, bool light);
bool emulator_infrared_led(const Emulator *emulator);


/*
 * Whether the loaded ROM's header says it runs only on a Game Boy Color
 * (byte 0x143 is 0xC0). It still loads and runs on a DMG, where it may not
 * work, so a front end should say so unless emulator_is_cgb(). This is about
 * the ROM, not the machine. False for a ROM that also
 * supports the DMG and for one too short to have the byte.
 */
bool emulator_requires_cgb(const Emulator *emulator);


/**
 * Saves the cartridge RAM (and the MBC3 or HuC3 clock) to `path`: a raw dump
 * of the RAM, which other emulators read too, with the 48-byte clock footer
 * BGB and VBA-M use when there is a clock, or mGBA's 136 bytes for a HuC3.
 * For an MBC7 it is the EEPROM, 256 bytes with the high byte of each word
 * first. The file is written to a temporary name and renamed into place, so a
 * failed save leaves the old one alone.
 *
 * The core has no clock: `unix_time` is the current time in seconds since
 * 1970, recorded with the clock so a later load can add the time that
 * passed.
 *
 * @return EMULATOR_OK, EMULATOR_ERROR_NOT_BATTERY_BACKED,
 *         EMULATOR_ERROR_SAVE_IO or EMULATOR_ERROR_NO_ROM.
 */
EmulatorStatus emulator_save_battery(
    const Emulator *emulator,
    const char *path,
    uint64_t unix_time
);


/**
 * Loads a save written by emulator_save_battery() into the cartridge, and
 * advances its clock by the time between the save and `unix_time`, unless it
 * is an MBC3's that is halted. Call it after emulator_load_rom(), which
 * clears the RAM.
 * Nothing changes if it fails.
 *
 * @return EMULATOR_OK; EMULATOR_NO_SAVE_FILE if there is no file yet (not an
 *         error); EMULATOR_ERROR_SAVE_SIZE for a file of the wrong size; or
 *         EMULATOR_ERROR_NOT_BATTERY_BACKED, EMULATOR_ERROR_SAVE_IO,
 *         EMULATOR_ERROR_NO_ROM.
 */
EmulatorStatus emulator_load_battery(
    Emulator *emulator,
    const char *path,
    uint64_t unix_time
);


/**
 * Writes the state of the whole machine to `path`, so emulator_load_state()
 * can go on from this exact point later. README.md documents the format. The
 * file is written to a temporary name and renamed into place, so a failed
 * save leaves the old one alone.
 *
 * Left out is what belongs to the host: the held buttons, the tilt, the audio
 * rate and queued sound, the serial callback and a pending emulator_stop().
 *
 * Neither call may be made while the emulator runs: not from the serial
 * callback, nor from another thread. Saving does not change the machine; the
 * pointer is not const because saving and loading share their code.
 *
 * @return EMULATOR_OK, EMULATOR_ERROR_SAVE_IO, EMULATOR_ERROR_OUT_OF_MEMORY,
 *         EMULATOR_ERROR_NO_ROM or EMULATOR_ERROR_INVALID_ARGUMENT.
 *         EMULATOR_ERROR_STATE_INVALID would mean a bug in this core: the
 *         machine is in a state that emulator_load_state() would refuse.
 */
EmulatorStatus emulator_save_state(Emulator *emulator, const char *path);


/**
 * Loads a state written by emulator_save_state() with the same ROM loaded,
 * on the same model.
 * Nothing changes if it fails. The file is checked field by field, so a
 * damaged or crafted one is refused or at worst runs as a strange machine.
 *
 * - The buttons held now stay held. One that was not held when the state was
 *   saved counts as pressed right after the load.
 * - What was measured of the rumble motor is dropped, see
 *   emulator_take_rumble(). The motor itself is as the state has it.
 * - Queued sound is dropped, since it belongs to the machine that was
 *   replaced. The audio rate stays, and a new sample starts at the load.
 * - Cartridge RAM and the cartridge's clock go back to what they were too, and
 *   the clock does not catch up on the time since. A front end that then calls
 *   emulator_save_battery() replaces a newer battery save with the old
 *   contents: this is what loading a state means, but one that saves on its
 *   own may want to keep a copy of the battery save first.
 *
 * @return EMULATOR_OK; EMULATOR_NO_SAVE_FILE if there is no file (not an
 *         error); EMULATOR_ERROR_STATE_WRONG_ROM;
 *         EMULATOR_ERROR_STATE_WRONG_MODEL; EMULATOR_ERROR_STATE_INVALID; or
 *         EMULATOR_ERROR_SAVE_IO, EMULATOR_ERROR_OUT_OF_MEMORY,
 *         EMULATOR_ERROR_NO_ROM, EMULATOR_ERROR_INVALID_ARGUMENT.
 */
EmulatorStatus emulator_load_state(Emulator *emulator, const char *path);


/** Human-readable text for a status value. */
const char *emulator_status_string(EmulatorStatus status);


/**
 * Sets the serial output callback. Blargg-style test ROMs report their
 * results through it. Pass NULL to remove it.
 */
void emulator_set_serial_output(
    Emulator *emulator,
    EmulatorSerialFn output,
    void *context
);


/**
 * The other end of a link cable: called with each bit this console's own
 * serial clock shifts out, highest first, it returns the bit that comes in. It
 * is called in the middle of a step, so it must not run this emulator nor save
 * or load its state.
 */
typedef bool (*EmulatorLinkFn)(void *context, bool bit);

/**
 * Puts a link cable in the serial port, or takes it out if `link` is NULL, as
 * it is at first. Without one every bit that comes in is a 1. Like the serial
 * output callback it stays through loads of a ROM or of a state.
 */
void emulator_set_link(
    Emulator *emulator,
    EmulatorLinkFn link,
    void *context
);


/**
 * The clock of the console at the other end shifts one bit: `bit` comes in, and
 * the one that goes out is returned. The 8th ends a transfer that waits for it
 * (SC = 80) and requests its interrupt. A port that does not wait for it keeps
 * its byte: it gives a 0, or a 1 if it uses its own clock. Not to be called
 * while this emulator is in a step.
 */
bool emulator_link_clock(Emulator *emulator, bool bit);


/**
 * T-cycles until this console's own clock ends the transfer in progress, if the
 * program lets it: more than 3840 and at most 4096 from its start with the
 * usual clock, half of that in double speed. 0 with no such transfer.
 */
uint64_t emulator_transfer_cycles_left(const Emulator *emulator);


/**
 * Runs two consoles joined by a link cable for at least `cycles` T-cycles each,
 * or until emulator_stop() is called on either. The one that is behind always
 * takes the next step, so they stay within a step of each other and the same
 * machines always do the same. The cable is there for this call only; what
 * emulator_set_link() set comes back after it.
 *
 * A console whose CPU is stalled or locked goes on, as in emulator_run_frame().
 *
 * @return EMULATOR_OK, EMULATOR_ERROR_NO_ROM, or EMULATOR_ERROR_INVALID_ARGUMENT
 *         also when both are the same emulator.
 */
EmulatorStatus emulator_run_linked(Emulator *a, Emulator *b, uint64_t cycles);


/**
 * Destroys an emulator instance and releases its resources.
 *
 * @param emulator Emulator instance.
 */
void emulator_destroy(Emulator *emulator);

#endif
