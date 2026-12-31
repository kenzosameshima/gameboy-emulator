#include "dmg07.h"

#include <stdbool.h>
#include <string.h>

/* Times in T-cycles of 4.194304 MHz. */
enum {
    BYTE_CYCLES = 537,              /* 0.128 ms */
    PING_BYTE_GAP = 5956,           /* 1.42 ms */
    PING_PACKET_GAP = 51171,        /* 12.2 ms */
    RATE_PACKET_STEP = 4194,        /* 1 ms */
    DATA_BYTE_GAP = 3720,           /* 0.887 ms */
    RATE_BYTE_STEP = 445,           /* 0.106 ms */
    DATA_PACKET_CYCLES = 71303,     /* 17 ms, if its bytes take no longer */
    DATA_PACKET_GAP = 1510,         /* 0.36 ms, the least that was measured */

    PING_HEADER = 0xFE,
    PING_ACK = 0x88,
    START_REQUEST = 0xAA,
    START_BYTE = 0xCC,
    END_BYTE = 0xFF,
    IN_A_ROW = 3
};

uint32_t dmg07_start(Dmg07 *adapter)
{
    *adapter = (Dmg07){ .phase = DMG07_PING, .size = 1 };

    return PING_PACKET_GAP + BYTE_CYCLES;
}

uint8_t dmg07_output(const Dmg07 *adapter, unsigned player)
{
    switch (adapter->phase) {
        case DMG07_PING:
            return adapter->index == 0
                ? PING_HEADER : (uint8_t)(adapter->present | (player + 1));

        case DMG07_START:
            return START_BYTE;

        case DMG07_TRANSMISSION:
            return adapter->sent[adapter->index / adapter->size]
                                [adapter->index % adapter->size];

        case DMG07_END:
            break;
    }

    return END_BYTE;
}

static unsigned packet_length(const Dmg07 *adapter)
{
    return adapter->phase == DMG07_PING || adapter->phase == DMG07_START
        ? 4 : DMG07_PLAYERS * adapter->size;
}

static uint32_t cycles_to_next(const Dmg07 *adapter)
{
    bool last = adapter->index + 1 == packet_length(adapter);

    if (adapter->phase == DMG07_PING && last) {
        return BYTE_CYCLES + PING_PACKET_GAP +
               (adapter->rate & 0x0Fu) * RATE_PACKET_STEP;
    }

    if (adapter->phase == DMG07_PING || adapter->phase == DMG07_START) {
        return BYTE_CYCLES + PING_BYTE_GAP;
    }

    uint32_t byte = BYTE_CYCLES + DATA_BYTE_GAP +
                    (uint32_t)(adapter->rate >> 4) * RATE_BYTE_STEP;

    if (!last) {
        return byte;
    }

    uint32_t least = DATA_PACKET_CYCLES +
                     (adapter->rate & 0x0Fu) * RATE_PACKET_STEP;
    uint32_t bytes = byte * packet_length(adapter) + DATA_PACKET_GAP;

    return (bytes > least ? bytes : least) - byte * adapter->index;
}

/* Whether the replies to the first `count` bytes of a ping were all `byte`. */
static bool pinged_back(const Dmg07 *adapter, unsigned player, unsigned count,
                        uint8_t byte)
{
    for (unsigned i = 1; i <= count; i++) {
        if (adapter->pinged[player][i] != byte) {
            return false;
        }
    }

    return true;
}

/* Returns whether the transmission starts after this packet. */
static bool take_ping(Dmg07 *adapter, const uint8_t replies[DMG07_PLAYERS])
{
    bool start = false;

    for (unsigned player = 0; player < DMG07_PLAYERS; player++) {
        uint8_t bit = (uint8_t)(0x10u << player);

        adapter->pinged[player][adapter->index] = replies[player];

        if (adapter->index == 2) {
            if (pinged_back(adapter, player, 2, PING_ACK)) {
                adapter->present |= bit;
            } else if (!pinged_back(adapter, player, 2, START_REQUEST)) {
                adapter->present &= (uint8_t)~bit;
            }
        } else if (adapter->index == 3) {
            start = start || pinged_back(adapter, player, IN_A_ROW,
                                         START_REQUEST);
        }
    }

    /* The reply to the last byte comes with the first of the next packet. */
    if (adapter->index == 0 && replies[0] >= 1 && replies[0] <= DMG07_MAX_SIZE) {
        adapter->size = replies[0];
    } else if (adapter->index == 3 && replies[0] != 0 &&
               pinged_back(adapter, 0, 2, PING_ACK)) {
        adapter->rate = replies[0];
    }

    return start;
}

static void take_data(Dmg07 *adapter, const uint8_t replies[DMG07_PLAYERS])
{
    for (unsigned player = 0; player < DMG07_PLAYERS; player++) {
        if (adapter->index >= 1 && adapter->index <= adapter->size) {
            adapter->coming[player][adapter->index - 1] = replies[player];
        }

        /* Once there are enough it is decided. */
        if (adapter->ff_count[player] < IN_A_ROW) {
            adapter->ff_count[player] = replies[player] == END_BYTE
                ? adapter->ff_count[player] + 1 : 0;
        }
    }
}

static bool end_requested(const Dmg07 *adapter)
{
    for (unsigned player = 0; player < DMG07_PLAYERS; player++) {
        if (adapter->ff_count[player] == IN_A_ROW) {
            return true;
        }
    }

    return false;
}

uint32_t dmg07_reply(Dmg07 *adapter, const uint8_t replies[DMG07_PLAYERS])
{
    uint32_t cycles = cycles_to_next(adapter);
    bool start = false;

    if (adapter->phase == DMG07_PING) {
        start = take_ping(adapter, replies);
    } else if (adapter->phase == DMG07_TRANSMISSION) {
        take_data(adapter, replies);
    }

    adapter->index++;

    if (adapter->index < packet_length(adapter)) {
        return cycles;
    }

    adapter->index = 0;

    switch (adapter->phase) {
        case DMG07_PING:
            if (start) {
                adapter->phase = DMG07_START;
            }
            break;

        case DMG07_START:
            adapter->phase = DMG07_TRANSMISSION;
            memset(adapter->sent, 0, sizeof(adapter->sent));
            memset(adapter->coming, 0, sizeof(adapter->coming));
            memset(adapter->ff_count, 0, sizeof(adapter->ff_count));
            break;

        case DMG07_TRANSMISSION:
            memcpy(adapter->sent, adapter->coming, sizeof(adapter->sent));
            memset(adapter->coming, 0, sizeof(adapter->coming));
            if (end_requested(adapter)) {
                adapter->phase = DMG07_END;
            }
            break;

        case DMG07_END:
            adapter->phase = DMG07_PING;
            adapter->present = 0;
            break;
    }

    return cycles;
}
