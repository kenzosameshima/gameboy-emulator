#ifndef FRONTEND_DMG07_H
#define FRONTEND_DMG07_H

#include <stdint.h>

/*
 * The DMG-07, Nintendo's 4-player adapter. It clocks all four consoles at once,
 * byte by byte, whether they are ready or not. Knows nothing of networks or
 * emulators: its user takes a byte for each console from dmg07_output(), swaps
 * it for what is in the console's port, and gives those four to dmg07_reply().
 *
 * A console loads its reply to a byte after it has got it, so the reply comes
 * back with the next byte. The adapter sends packets:
 *
 *   ping         FE and three times the status: who is there in the high half,
 *                the console's own number in the low one. The replies are 88,
 *                88, a rate and a size. Three AA instead start the
 *                transmission.
 *   start        CC CC CC CC
 *   transmission `size` bytes of each console, from the packet before. New ones
 *                come as the replies to the first `size` bytes. Three FF in a
 *                row end it.
 *   end          a packet of FF; then pings again
 *
 * Source: Pan Docs, "4-Player Adapter", for this and the times. Not known, and
 * chosen here: that player 1 alone sets rate and size, and that the first
 * packet of a transmission holds zeros (a real one has leftovers in it).
 */
enum {
    DMG07_PLAYERS = 4,
    DMG07_MAX_SIZE = 4
};

typedef enum Dmg07Phase {
    DMG07_PING,
    DMG07_START,
    DMG07_TRANSMISSION,
    DMG07_END
} Dmg07Phase;

typedef struct Dmg07 {
    Dmg07Phase phase;
    unsigned index;             /* of the next byte in its packet */
    unsigned size;
    uint8_t rate;
    uint8_t present;            /* players, in bits 4 to 7 */
    uint8_t pinged[DMG07_PLAYERS][4];   /* what came with each ping byte */
    uint8_t sent[DMG07_PLAYERS][DMG07_MAX_SIZE];    /* the last packet's data */
    uint8_t coming[DMG07_PLAYERS][DMG07_MAX_SIZE];  /* and this one's */
    unsigned ff_count[DMG07_PLAYERS];   /* FF in a row */
} Dmg07;

/* Switches it on. Returns the T-cycles until the end of the first byte. */
uint32_t dmg07_start(Dmg07 *adapter);

/* The byte that goes to a player (0 to 3) next. */
uint8_t dmg07_output(const Dmg07 *adapter, unsigned player);

/* Takes what came back for it, 0 from where there is no console. Returns the
 * T-cycles from the end of this byte to the end of the next. */
uint32_t dmg07_reply(Dmg07 *adapter, const uint8_t replies[DMG07_PLAYERS]);

#endif
