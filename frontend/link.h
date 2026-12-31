#ifndef FRONTEND_LINK_H
#define FRONTEND_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <emulator.h>

/*
 * A link cable between two copies of the front end, over TCP, or the light
 * between the infrared ports of two HuC1 cartridges, or a 4-player adapter
 * (dmg07.h) for up to four copies. One copy listens and the others connect.
 * After that two are equal; of four, the one that listens is player 1 and has
 * the adapter. Knows nothing of SDL.
 *
 * Keeping the consoles together
 *
 * Both count T-cycles from the moment they are linked, and each promises the
 * other a time before which it will not end a transfer on its own clock. No
 * console runs past the other's promise. A transfer takes at least 1920
 * T-cycles (15 clock edges, in double speed), so a promise can always be that
 * far ahead of its console and the two run at the same time, never more than
 * about half a millisecond of the game apart.
 *
 * A console that starts a transfer stops there, before its first bit, and sends
 * the byte with the time the transfer ends at. The other runs up to that time,
 * takes the byte in and answers with its own. Then the first goes on, and the
 * bits of the answer come in one by one at their right times. So the result is
 * always there before the game can look at it, and each game sees the end of
 * the transfer at the same moment of its own time.
 *
 * What differs from a real cable: the byte that waits in the other console is
 * read, and replaced, as a whole when the transfer ends. A program that changes
 * SB or SC in the middle of a transfer is not seen to do so by the other. A
 * transfer on the CGB's fast clock is shorter than a promise, so the other
 * console may be past its end by up to 1920 T-cycles. It then takes the byte at
 * once and sets its count back to that end, so the time a game leaves the other
 * to get ready is never shorter than it was meant to be.
 *
 * Light has no such warning: a cartridge can switch it at any time. Each change
 * is sent with its time and seen 1920 T-cycles after it, which is as far as the
 * promise lets the other console go. So it is never late, and pulses keep their
 * length and distance, to within an instruction.
 *
 * The adapter clocks every byte itself, in the time of the console it is with.
 * It sends each player its byte with the time it ends at, and that console runs
 * no further until it has the next. The next is sent when all have answered, so
 * the four stay within a byte of each other and the slowest one, or one that is
 * paused, holds up the rest. That takes a round trip for each byte.
 *
 * All of this waits for the network in link_run_frame(), for as long as it is
 * told to at most, and then gives control back in the middle of the frame. While
 * nobody is linked, and after a partner is lost, the console runs as with no
 * cable.
 *
 * Messages are 16 bytes, whatever they say, and one that is not expected ends
 * the connection. The partner is lost too when nothing comes from it for 10
 * seconds.
 */
typedef struct Link Link;

typedef enum LinkKind {
    LINK_CABLE,
    LINK_INFRARED,
    LINK_DMG07
} LinkKind;

typedef enum LinkRole {
    LINK_LISTEN,
    LINK_CONNECT
} LinkRole;

enum {
    LINK_MESSAGE_SIZE = 16,
    LINK_VERSION = 1,
    LINK_SILENCE_MS = 10000,    /* and the partner is lost */
    LINK_GREETING_MS = 3000,    /* the same, before the first message */
    LINK_RETRY_MS = 1000
};

/* The kinds of message, in their first byte. */
enum {
    /* The version; "GBLINK", for infrared "GBLITE" or for the adapter "GB4PLR";
     * the sender's role + 1, or from the adapter the player's number + 1
     * (3 to 5). */
    LINK_MESSAGE_HELLO = 1,
    LINK_MESSAGE_PROMISE = 2,   /* no transfer ends before this time */
    LINK_MESSAGE_BYTE = 3,      /* a byte; the time its transfer ends at */
    LINK_MESSAGE_ANSWER = 4,    /* the byte that goes back */
    LINK_MESSAGE_LIGHT = 5      /* 1 on or 0 off; when it was switched */
};

/* A clock in milliseconds that may wrap, as SDL_GetTicks(). */
typedef uint32_t (*LinkClockFn)(void);

/*
 * Puts the cable into `emulator`, whose serial output and link callbacks it
 * takes until link_close(). Infrared and the adapter do not need them.
 * `address` is "PORT" or "HOST:PORT", with the host 127.0.0.1 if it is left
 * out. LINK_LISTEN wants a numeric host, and takes port 0 for any free one. The
 * host name is looked up here; all else is done later, and nothing below waits
 * for it.
 *
 * Returns NULL with a message in `error` if it cannot be done. A partner that is
 * not there yet is no error: LINK_CONNECT keeps trying.
 */
Link *link_open(
    LinkKind kind,
    LinkRole role,
    const char *address,
    Emulator *emulator,
    LinkClockFn clock,
    char *error,
    size_t error_size
);

/* Takes the cable out. NULL does nothing. */
void link_close(Link *link);

/* Whether there is a partner, or for an adapter a second player. */
bool link_is_up(const Link *link);

/* The port LINK_LISTEN listens on, or LINK_CONNECT connects to. */
unsigned link_port(const Link *link);

/*
 * Runs the emulator to the end of a frame as emulator_run_frame() does, and
 * waits for the partner on the way for up to about `wait_ms` in all.
 *
 * Returns true at the end of the frame, with its result in `status`. False
 * means the partner is not there yet: call it again to go on with the frame.
 */
bool link_run_frame(Link *link, uint32_t wait_ms, EmulatorStatus *status);

/* To be called now and then while the machine stands still, as in a pause. The
 * partner then waits, too. */
void link_idle(Link *link);

/* Another ROM or a save state was loaded into the emulator: a transfer that was
 * in progress is no more. */
void link_machine_changed(Link *link);

/* Another ROM was loaded into the emulator: as link_machine_changed(), and for
 * a 4-player adapter restarts it as a power cycle on player 1 does. */
void link_rom_changed(Link *link);

#endif
