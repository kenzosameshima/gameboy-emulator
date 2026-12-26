/*
 * The printer by itself, bit by bit: every command and its answers, the time a
 * print takes, compression, and what a wrong, cut or endless packet does.
 * Packets are built by hand from Pan Docs.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../frontend/printer.h"

enum {
    BIT = 512,                      /* the usual clock, in T-cycles */
    SECOND = 4194304,
    FULL_ROWS = 25                  /* of tiles in the memory */
};

static Printer printer;
static uint64_t now;

static unsigned prints;
static PrinterPicture last;
static uint8_t last_shades[PRINTER_WIDTH * PRINTER_MAX_HEIGHT];

static void on_print(void *context, const PrinterPicture *picture)
{
    assert(context == &prints);
    assert(picture->height <= PRINTER_MAX_HEIGHT);
    prints++;
    last = *picture;
    memcpy(last_shades, picture->shades,
           (size_t)PRINTER_WIDTH * picture->height);
}

static void switch_on(void)
{
    now = 1000;
    prints = 0;
    printer_init(&printer, on_print, &prints);
}

static uint8_t swap(uint8_t byte)
{
    uint8_t answer = 0;

    for (int bit = 7; bit >= 0; bit--) {
        now += BIT;
        answer = (uint8_t)(answer << 1 |
                           printer_clock(&printer, (byte >> bit & 1) != 0,
                                         now));
    }

    return answer;
}

static void send_bytes(const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        assert(swap(bytes[i]) == 0);
    }
}

/* Sends a packet whose checksum is off by `error` and returns the status. */
static uint8_t packet_off(uint8_t command, bool compressed,
                          const uint8_t *data, size_t size, uint16_t error)
{
    const uint8_t header[] = {
        0x88, 0x33, command, compressed, (uint8_t)size, (uint8_t)(size >> 8)
    };
    uint16_t sum = error;

    for (size_t i = 2; i < sizeof(header); i++) {
        sum = (uint16_t)(sum + header[i]);
    }
    for (size_t i = 0; i < size; i++) {
        sum = (uint16_t)(sum + data[i]);
    }

    const uint8_t end[] = { (uint8_t)sum, (uint8_t)(sum >> 8) };

    send_bytes(header, sizeof(header));
    send_bytes(data, size);
    send_bytes(end, sizeof(end));
    assert(swap(0) == 0x81);

    return swap(0);
}

static uint8_t packet(uint8_t command, const uint8_t *data, size_t size)
{
    return packet_off(command, false, data, size, 0);
}

static uint8_t status(void)
{
    /* As Pan Docs spells it. */
    static const uint8_t bytes[] = {
        0x88, 0x33, 0x0F, 0x00, 0x00, 0x00, 0x0F, 0x00
    };

    send_bytes(bytes, sizeof(bytes));
    assert(swap(0) == 0x81);

    return swap(0);
}

static uint8_t initialise(void)
{
    return packet(0x01, NULL, 0);
}

static uint8_t print(uint8_t sheets, uint8_t margins, uint8_t palette,
                     uint8_t exposure)
{
    const uint8_t data[] = { sheets, margins, palette, exposure };

    return packet(0x02, data, sizeof(data));
}

/* A packet of two rows of tiles, all of one byte. */
static uint8_t data_of(uint8_t byte)
{
    static uint8_t data[640];

    memset(data, byte, sizeof(data));

    return packet(0x04, data, sizeof(data));
}

static uint8_t shade_at(unsigned x, unsigned y)
{
    assert(x < PRINTER_WIDTH && y < last.height);

    return last_shades[y * PRINTER_WIDTH + x];
}

static void check_all(uint8_t shade, unsigned height)
{
    assert(last.height == height);
    for (size_t i = 0; i < (size_t)PRINTER_WIDTH * height; i++) {
        assert(last_shades[i] == shade);
    }
}

/* The example in Pan Docs, with the statuses it gives. */
static void test_order_of_the_statuses(void)
{
    switch_on();
    assert(initialise() == 0x00);
    assert(data_of(0xFF) == 0x00);
    assert(status() == 0x08);
    assert(packet(0x04, NULL, 0) == 0x08);
    assert(prints == 0);
    assert(print(1, 0x13, 0xE4, 0x40) == 0x08);
    assert(prints == 1);

    uint64_t start = now;

    while (status() == 0x06) {
        assert(now - start < 2 * SECOND);
    }
    /* 16 lines, 1.2 times a second. A poll takes 10 bytes. */
    assert(now - start >= SECOND * 10ull / 12 - 100);
    assert(now - start <= SECOND * 10ull / 12 + 2 * 10 * 8 * BIT);
    assert(status() == 0x04);
    assert(initialise() == 0x00);
    assert(status() == 0x00);
    assert(prints == 1);
}

static void test_picture(void)
{
    static uint8_t data[640];

    /* The first tile of all, the last of the first row, and the last. */
    memset(data, 0, sizeof(data));
    data[0] = 0xC0;                     /* line 0: 3, 1, 0, ... */
    data[1] = 0x80;
    data[19 * 16 + 14] = 0x01;          /* line 7: ..., 0, 1 */
    data[39 * 16 + 1] = 0x01;           /* line 8: ..., 0, 2 */

    switch_on();
    assert(packet(0x04, data, sizeof(data)) == 0x00);
    assert(data_of(0xFF) == 0x08);
    assert(print(1, 0x2D, 0xE4, 0xFF) == 0x08);
    assert(prints == 1);
    assert(last.height == 32);
    assert(last.margin_before == 2 && last.margin_after == 13);
    assert(last.exposure == 0x7F);
    assert(shade_at(0, 0) == 3 && shade_at(1, 0) == 1 && shade_at(2, 0) == 0);
    assert(shade_at(159, 7) == 1 && shade_at(158, 7) == 0);
    assert(shade_at(159, 8) == 2 && shade_at(158, 8) == 0);
    assert(shade_at(0, 16) == 3 && shade_at(159, 31) == 3);

    unsigned dark = 0;

    for (unsigned y = 0; y < 16; y++) {
        for (unsigned x = 0; x < PRINTER_WIDTH; x++) {
            dark += shade_at(x, y) != 0;
        }
    }
    assert(dark == 4);
}

static void test_palettes(void)
{
    static const struct {
        uint8_t palette;
        uint8_t shades[4];          /* of the colours 0 to 3 */
    } cases[] = {
        { 0xE4, { 0, 1, 2, 3 } },
        { 0x1B, { 3, 2, 1, 0 } },
        { 0xD2, { 2, 0, 1, 3 } },
        { 0xFF, { 3, 3, 3, 3 } },
        { 0x00, { 0, 1, 2, 3 } }
    };
    static uint8_t data[640];

    for (size_t i = 0; i < sizeof(data); i += 2) {
        data[i] = 0x55;                 /* 0, 1, 2, 3, 0, ... */
        data[i + 1] = 0x33;
    }

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        switch_on();
        packet(0x04, data, sizeof(data));
        print(1, 0, cases[i].palette, 0x40);
        assert(prints == 1);
        for (unsigned x = 0; x < PRINTER_WIDTH; x++) {
            assert(shade_at(x, 5) == cases[i].shades[x % 4]);
        }
    }
}

/* A print empties the memory, and so does an initialise. */
static void test_memory_is_emptied(void)
{
    switch_on();
    data_of(0xFF);
    print(1, 0, 0xE4, 0x40);
    check_all(3, 16);
    now += 2 * SECOND;
    data_of(0x00);
    print(1, 0, 0xE4, 0x40);
    check_all(0, 16);
    assert(prints == 2);

    now += 2 * SECOND;
    data_of(0xFF);
    initialise();
    data_of(0x00);
    print(1, 0, 0xE4, 0x40);
    check_all(0, 16);
}

static uint64_t time_to_print(void)
{
    uint64_t start = now;

    assert(status() == 0x06);
    while ((status() & 0x02) != 0) {
        assert(now - start < 60ull * SECOND);
    }

    return now - start;
}

static void test_time_to_print(void)
{
    const uint64_t slack = 2 * 10 * 8 * BIT;

    switch_on();
    for (int i = 0; i < 9; i++) {
        data_of(0xFF);
    }
    print(1, 0x13, 0xE4, 0x40);

    uint64_t page = time_to_print();        /* 144 lines */

    assert(page > SECOND * 75ull / 10 - 200 &&
           page < SECOND * 75ull / 10 + slack);

    /* Two sheets are one picture and take twice as long. */
    data_of(0xFF);
    print(2, 0x13, 0xE4, 0x40);
    assert(prints == 2);

    uint64_t two = time_to_print();

    assert(two > SECOND * 20ull / 12 - 200 &&
           two < SECOND * 20ull / 12 + slack);
}

/* No sheets: the paper moves on and nothing is printed. */
static void test_feed(void)
{
    switch_on();
    data_of(0xFF);
    print(0, 0x03, 0xE4, 0x40);
    assert(prints == 1);
    assert(last.height == 0);
    assert(last.margin_before == 0 && last.margin_after == 3);
    /* Long enough for a game to see it. */
    assert(time_to_print() > SECOND / 4);

    /* Nor is there a picture without data. */
    print(1, 0x10, 0xE4, 0x40);
    assert(prints == 2 && last.height == 0);
    assert(last.margin_before == 1);
}

static void test_wrong_checksum(void)
{
    static uint8_t data[640];
    const uint8_t page[] = { 1, 0x13, 0xE4, 0x40 };

    switch_on();
    memset(data, 0xFF, sizeof(data));

    /* Each byte of the sum counts, and the command is not carried out. */
    assert(packet_off(0x04, false, data, sizeof(data), 1) == 0x01);
    assert(status() == 0x00);
    assert(packet_off(0x04, false, data, sizeof(data), 0x100) == 0x01);
    assert(status() == 0x00);
    assert(packet(0x04, data, sizeof(data)) == 0x00);
    assert(packet_off(0x02, false, page, sizeof(page), 1) == 0x09);
    assert(prints == 0);
    assert(packet_off(0x01, false, NULL, 0, 1) == 0x09);
    assert(status() == 0x08);
    print(1, 0x13, 0xE4, 0x40);
    check_all(3, 16);
    assert(packet_off(0x0F, false, NULL, 0, 1) == 0x07);
}

static void test_compression(void)
{
    /* The example of shonumi's article: five FF as they are, then runs. */
    static const uint8_t example[] = {
        0x82, 0xFF, 0x04, 0xFE, 0x02, 0x55, 0x33, 0x90
    };
    static const uint8_t expected[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0x02, 0x55, 0x33, 0x90
    };
    uint8_t data[64];
    size_t size = 0;

    memcpy(data, example, sizeof(example));
    size = sizeof(example);
    /* 640 in all: 9 + 129 * 4 + 1 + 114. */
    for (int i = 0; i < 4; i++) {
        data[size++] = 0xFF;            /* the longest run: 129 */
        data[size++] = 0x00;
    }
    data[size++] = 0x00;                /* the shortest of other bytes: 1 */
    data[size++] = 0x00;
    data[size++] = 0xF0;                /* 114 */
    data[size++] = 0xFF;

    switch_on();
    assert(packet_off(0x04, true, data, size, 0) == 0x00);
    assert(status() == 0x08);
    print(1, 0, 0xE4, 0x40);
    assert(last.height == 16);

    for (unsigned y = 0; y < 5; y++) {
        for (unsigned x = 0; x < 8; x++) {
            unsigned low = expected[2 * y] >> (7 - x) & 1;
            unsigned high = 2 * y + 1 < sizeof(expected)
                ? expected[2 * y + 1] >> (7 - x) & 1u : 0;

            assert(shade_at(x, y) == (low | high << 1));
        }
    }
    /* Byte 526, line 7 of tile 32, is where the last run begins. */
    assert(shade_at(12 * 8, 8 + 6) == 0);
    assert(shade_at(12 * 8, 8 + 7) == 3);
    assert(shade_at(159, 15) == 3);

    /* The same bytes without the flag are data as they are. */
    switch_on();
    packet_off(0x04, false, data, size, 0);
    print(1, 0, 0xE4, 0x40);
    assert(last.height == 0);
}

/* A run that says more than its packet has ends with it, and one that gives
 * more than a packet holds is cut. */
static void test_bad_runs(void)
{
    static uint8_t data[640];
    const uint8_t open[] = { 0x7F, 0x11, 0x22 };
    const uint8_t alone[] = { 0xFF };

    switch_on();
    assert(packet_off(0x04, true, open, sizeof(open), 0) == 0x00);
    initialise();
    /* The beginning of a new run, and not a byte of the last one. */
    assert(packet_off(0x04, true, alone, sizeof(alone), 0) == 0x00);
    assert(status() == 0x00);
    initialise();

    for (size_t i = 0; i < sizeof(data); i += 2) {
        data[i] = 0xFF;
        data[i + 1] = 0xFF;
    }
    assert(packet_off(0x04, true, data, sizeof(data), 0) == 0x00);
    assert(status() == 0x08);
    print(1, 0, 0xE4, 0x40);
    check_all(3, 16);
}

/* The memory keeps what it has when it is full, and says so. */
static void test_overflow(void)
{
    switch_on();
    data_of(0xFF);
    for (int i = 0; i < 11; i++) {
        data_of(0x00);
    }
    assert(status() == 0x08);
    data_of(0xFF);                      /* half of it fits */
    assert(status() == 0x0C);
    data_of(0x00);
    assert(status() == 0x0C);
    print(1, 0, 0xE4, 0x40);
    assert(last.height == FULL_ROWS * 8);
    assert(shade_at(0, 15) == 3 && shade_at(0, 16) == 0);
    assert(shade_at(159, 191) == 0 && shade_at(159, 199) == 3);
}

/* More data than a packet is for is read to its end and the rest dropped. */
static void test_long_packet(void)
{
    static uint8_t data[0xFFFF];

    memset(data, 0xFF, sizeof(data));
    switch_on();
    assert(packet(0x04, data, sizeof(data)) == 0x00);
    print(1, 0, 0xE4, 0x40);
    check_all(3, 16);
}

/* Data in other sizes adds up. A row of tiles that is not whole is left out. */
static void test_odd_sizes(void)
{
    static uint8_t data[640];

    memset(data, 0xFF, sizeof(data));
    switch_on();
    packet(0x04, data, 100);
    packet(0x04, data, 220);
    packet(0x04, data, 319);
    print(1, 0, 0xE4, 0x40);
    check_all(3, 8);
}

/* Prints that are not four bytes, and commands that do not exist. */
static void test_unknown_packets(void)
{
    static const uint8_t data[] = { 1, 0x13, 0xE4, 0x40, 0 };

    switch_on();
    data_of(0xFF);
    packet(0x02, data, 3);
    packet(0x02, data, 5);
    packet(0x02, NULL, 0);
    packet(0x03, data, 4);
    packet(0x12, data, 4);
    packet(0x00, NULL, 0);
    assert(prints == 0);
    assert(status() == 0x08);
}

/* What is not a packet gets zeros, and the next 88 33 begins one. */
static void test_noise_before_a_packet(void)
{
    static const uint8_t noise[] = {
        0x00, 0x33, 0x88, 0x00, 0x33, 0x0F, 0xFF, 0x88
    };

    switch_on();
    send_bytes(noise, sizeof(noise));   /* 88, and then 88 33 */
    assert(status() == 0x00);
}

static void test_cut_packet(void)
{
    static const uint8_t start[] = { 0x88, 0x33, 0x04, 0x00, 0x80, 0x02, 0xFF };

    /* Without a pause the packet goes on, whatever comes. */
    switch_on();
    send_bytes(start, sizeof(start));
    send_bytes((const uint8_t[]){ 0x88, 0x33, 0x0F, 0, 0, 0, 0x0F, 0, 0, 0 },
               10);

    /* After a silence it is forgotten, with the bits of a byte cut short. */
    printer_clock(&printer, true, now += BIT);
    now += SECOND / 4;
    assert(status() == 0x00);

    /* One just short of it does nothing. */
    switch_on();
    data_of(0xFF);
    send_bytes(start, 1);
    now += SECOND / 4 - 2 * BIT;
    send_bytes((const uint8_t[]){ 0x33, 0x0F, 0, 0, 0, 0x0F, 0 }, 7);
    assert(swap(0) == 0x81 && swap(0) == 0x08);
}

static void test_silence_empties_the_memory(void)
{
    switch_on();
    data_of(0xFF);
    now += SECOND / 5;                  /* 12 frames */
    assert(status() == 0x08);
    now += SECOND / 4;
    assert(status() == 0x00);
    print(1, 0, 0xE4, 0x40);
    assert(last.height == 0);

    /* It counts from the end of a print. */
    switch_on();
    data_of(0xFF);
    print(1, 0, 0xE4, 0x40);
    now += SECOND / 2;
    assert(status() == 0x06);
    now += SECOND / 2;
    assert(status() == 0x04);
    now += SECOND / 4;
    assert(status() == 0x00);

    /* A packet cut short is forgotten during a print too. */
    switch_on();
    data_of(0xFF);
    print(1, 0, 0xE4, 0x40);
    send_bytes((const uint8_t[]){ 0x88, 0x33, 0x04, 0, 0x80, 0x02 }, 6);
    now += SECOND / 4;
    assert(status() == 0x06);
}

/* The next picture may come while the paper still moves. */
static void test_data_during_a_print(void)
{
    switch_on();
    data_of(0xFF);
    print(1, 0, 0xE4, 0x40);
    assert(data_of(0x00) == 0x06);
    assert(status() == 0x0A);
    now += SECOND * 3 / 10;
    assert(status() == 0x08);
    print(1, 0, 0xE4, 0x40);
    assert(prints == 2);
    check_all(0, 16);
}

/* A new game or a state: the console's time jumps, the printer's does not. */
static void test_console_changes(void)
{
    switch_on();
    data_of(0xFF);
    send_bytes((const uint8_t[]){ 0x88, 0x33, 0x04 }, 3);
    printer_clock(&printer, true, now += BIT);
    now += 100ull * SECOND;
    printer_console_changed(&printer, now);
    assert(status() == 0x08);

    print(1, 0, 0xE4, 0x40);
    now = 0;
    printer_console_changed(&printer, now);
    assert(status() == 0x06);
    now += SECOND;
    assert(status() == 0x04);

    /* An answer on its way is not finished either. */
    send_bytes((const uint8_t[]){ 0x88, 0x33, 0x0F, 0, 0, 0, 0x0F, 0 }, 8);
    printer_console_changed(&printer, now);
    assert(status() == 0x04);

    /* It may be in the middle of a byte. */
    printer_console_changed(&printer, now);
    for (int i = 0; i < 3; i++) {
        assert(!printer_clock(&printer, true, now += BIT));
    }
    assert(status() == 0x04);

    /* Time that goes back unannounced is no time. */
    now = 0;
    assert(status() == 0x04);
}

/* Whatever comes: nothing out of bounds (the sanitizers look), and after a
 * silence it works again. */
static void test_random_input(void)
{
    static const uint8_t commands[] = { 0x01, 0x02, 0x04, 0x04, 0x04, 0x0F };
    static uint8_t data[1000];
    uint32_t seed = 1;

#define RANDOM() (seed = seed * 1664525u + 1013904223u, seed >> 16)
    switch_on();
    for (int i = 0; i < 100000; i++) {
        now += RANDOM() % 32 == 0 ? RANDOM() * 40ull : 16;
        printer_clock(&printer, (RANDOM() & 1) != 0, now);
    }

    for (int round = 0; round < 3000; round++) {
        size_t size = RANDOM() % 3 == 0 ? 4 : RANDOM() % sizeof(data);
        size_t sent = RANDOM() % 8 == 0 ? RANDOM() % 700 : 0xFFFF;
        uint8_t command = commands[RANDOM() % sizeof(commands)];
        uint8_t header[] = {
            0x88, 0x33, command, RANDOM() & 1, (uint8_t)size,
            (uint8_t)(size >> 8)
        };
        uint16_t sum = 0;

        for (size_t i = 2; i < sizeof(header); i++) {
            sum = (uint16_t)(sum + header[i]);
        }
        for (size_t i = 0; i < sizeof(header); i++) {
            swap(header[i]);
        }
        for (size_t i = 0; i < size && i < sent; i++) {
            data[i] = (uint8_t)RANDOM();
            sum = (uint16_t)(sum + data[i]);
            swap(data[i]);
        }
        swap((uint8_t)sum);
        swap((uint8_t)(sum >> 8));
        swap(0);
        swap(0);
        if (sent != 0xFFFF) {
            now += SECOND / 4;
        }
    }
#undef RANDOM
    assert(prints > 100);

    now += 1000ull * SECOND;
    assert(status() == 0x00);
    data_of(0xFF);
    print(1, 0, 0xE4, 0x40);
    check_all(3, 16);
}

int main(void)
{
    test_order_of_the_statuses();
    test_picture();
    test_palettes();
    test_memory_is_emptied();
    test_time_to_print();
    test_feed();
    test_wrong_checksum();
    test_compression();
    test_bad_runs();
    test_overflow();
    test_long_packet();
    test_odd_sizes();
    test_unknown_packets();
    test_noise_before_a_packet();
    test_cut_packet();
    test_silence_empties_the_memory();
    test_data_during_a_print();
    test_console_changes();
    test_random_input();

    printf("Printer tests passed!\n");

    return 0;
}
