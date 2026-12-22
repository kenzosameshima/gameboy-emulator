#ifndef HARDWARE_H
#define HARDWARE_H

#include <stdbool.h>

/*
 * Which console the machine is and how it runs the cartridge: the one place
 * for both facts. The Emulator holds the value and sets it when a ROM is
 * loaded, before the components are reset. A component whose behaviour
 * depends on it keeps a pointer to that value, as it does for the interrupt
 * registers, and asks one of the two questions below; nothing copies the
 * answer.
 *
 * One value rather than two flags, since a DMG in CGB mode does not exist.
 * Save states hold these numbers, so do not change them.
 */
typedef enum HardwareMode {
    HARDWARE_DMG = 0,

    /* A CGB running a ROM without the CGB flag. The console is the newer one,
     * with its timing and without the DMG's bugs, but the CGB's own features
     * (banks, palettes, double speed) are locked. */
    HARDWARE_CGB_COMPATIBILITY = 1,

    /* A CGB running a ROM made for it. */
    HARDWARE_CGB = 2
} HardwareMode;

/* The console is a CGB, whatever it runs. For what the chip itself does. */
static inline bool hardware_is_cgb(HardwareMode mode)
{
    return mode != HARDWARE_DMG;
}

/* The CGB's own features are there. */
static inline bool hardware_in_cgb_mode(HardwareMode mode)
{
    return mode == HARDWARE_CGB;
}

#endif
