/*
 * The 4-player adapter by itself, against the tables and times of Pan Docs.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../frontend/dmg07.h"

/* Swaps one byte with every console: the arguments are what they had loaded.
 * Returns what player 1 got. */
static uint32_t cycles;

static uint8_t swap(Dmg07 *adapter, uint8_t one, uint8_t two)
{
    uint8_t replies[DMG07_PLAYERS] = { one, two, 0, 0 };
    uint8_t got = dmg07_output(adapter, 0);

    cycles += dmg07_reply(adapter, replies);

    return got;
}

/* Player 1 plays a row of bytes, each the reply to the byte before. */
static void play(Dmg07 *adapter, const uint8_t (*rows)[3], size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint8_t got = swap(adapter, rows[i][1], rows[i][2]);

        if (got != rows[i][0]) {
            fprintf(stderr, "byte %zu: %02X, not %02X\n", i, got, rows[i][0]);
        }
        assert(got == rows[i][0]);
    }
}

/* What player 1 gets, and what comes back from players 1 and 2 with it. */
static void test_session(void)
{
    static const uint8_t rows[][3] = {
        /* Alone, then with player 2; the size is 2, the rate 10. */
        { 0xFE, 0x00, 0x00 }, { 0x01, 0x88, 0x00 }, { 0x01, 0x88, 0x00 },
        { 0x11, 0x10, 0x00 },
        { 0xFE, 0x02, 0x00 }, { 0x11, 0x88, 0x88 }, { 0x11, 0x88, 0x88 },
        { 0x31, 0x10, 0x10 },
        /* Two AA are not enough, and are no reply that a console is gone. */
        { 0xFE, 0x02, 0x02 }, { 0x31, 0xAA, 0x88 }, { 0x31, 0xAA, 0x88 },
        { 0x31, 0x10, 0x10 },
        { 0xFE, 0x02, 0x02 }, { 0x31, 0xAA, 0x88 }, { 0x31, 0xAA, 0x88 },
        { 0x31, 0xAA, 0x10 },
        { 0xCC, 0xAA, 0x02 }, { 0xCC, 0x00, 0x00 }, { 0xCC, 0x00, 0x00 },
        { 0xCC, 0x00, 0x00 },
        /* Only the replies to the first two bytes count. */
        { 0x00, 0x77, 0x77 }, { 0x00, 0x11, 0x21 }, { 0x00, 0x12, 0x22 },
        { 0x00, 0x77, 0x77 }, { 0x00, 0x77, 0x77 }, { 0x00, 0x77, 0x77 },
        { 0x00, 0x77, 0x77 }, { 0x00, 0x77, 0x77 },
        /* Either player ends it, after the packet. */
        { 0x11, 0x00, 0x00 }, { 0x12, 0x13, 0xFF }, { 0x21, 0x14, 0xFF },
        { 0x22, 0x00, 0xFF }, { 0x00, 0x00, 0x00 }, { 0x00, 0x00, 0x00 },
        { 0x00, 0x00, 0x00 }, { 0x00, 0x00, 0x00 },
        { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 },
        { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 },
        { 0xFF, 0x00, 0x00 }, { 0xFF, 0x00, 0x00 },
        /* Everyone has to show up again. */
        { 0xFE, 0x00, 0x00 }, { 0x01, 0x88, 0x88 }, { 0x01, 0x88, 0x88 },
        { 0x31, 0x10, 0x10 },
        { 0xFE, 0x02, 0x02 }, { 0x31, 0x88, 0x00 }, { 0x31, 0x88, 0x00 },
        { 0x11, 0x10, 0x00 }
    };
    Dmg07 adapter;

    (void)dmg07_start(&adapter);
    play(&adapter, rows, sizeof(rows) / sizeof(rows[0]));
    assert(dmg07_output(&adapter, 3) == 0xFE);
}

static double packet_ms(Dmg07 *adapter, unsigned length, const uint8_t *replies)
{
    cycles = 0;
    for (unsigned i = 0; i < length; i++) {
        (void)swap(adapter, replies == NULL ? 0 : replies[i], 0);
    }

    return cycles / 4194.304;
}

static void assert_near(double value, double expected)
{
    if (value < expected * 0.985 || value > expected * 1.015) {
        fprintf(stderr, "%.2f ms, not %.2f\n", value, expected);
        assert(0);
    }
}

/* The ends of the ranges that Pan Docs gives. */
static void test_times(void)
{
    static const uint8_t slowest[] = { 0x00, 0x88, 0x88, 0xFF };
    static const uint8_t start[] = { 0x04, 0xAA, 0xAA, 0xAA };
    Dmg07 adapter;

    (void)dmg07_start(&adapter);
    assert_near(packet_ms(&adapter, 4, NULL), 17.0);
    (void)packet_ms(&adapter, 4, slowest);
    assert_near(packet_ms(&adapter, 4, start), 4.71 + 27.21);
    (void)packet_ms(&adapter, 4, NULL);
    assert(adapter.phase == DMG07_TRANSMISSION);
    assert_near(packet_ms(&adapter, 16, NULL), 41.6);

    (void)dmg07_start(&adapter);
    (void)packet_ms(&adapter, 4, start);
    (void)packet_ms(&adapter, 4, NULL);
    assert(adapter.phase == DMG07_TRANSMISSION);
    adapter.size = 1;
    assert_near(packet_ms(&adapter, 4, NULL), 17.0);
}

int main(void)
{
    test_session();
    test_times();

    printf("DMG-07 tests passed!\n");

    return 0;
}
