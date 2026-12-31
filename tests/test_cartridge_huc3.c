/*
 * HuC3 through the public cartridge interface: ROM and RAM banking, what each
 * value of the select register shows, the commands of its microcontroller
 * and its clock, which runs off the CPU clock and is in the battery save.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cartridge.h>

#include "test_util.h"

enum {
    BANK_SIZE = 0x4000,
    TYPE_HUC3 = 0xFE,
    RAM_CODE_NONE = 0x00,
    RAM_CODE_8K = 0x02,
    RAM_CODE_32K = 0x03,

    SELECT_RAM_READ_ONLY = 0x00,
    SELECT_RAM = 0x0A,
    SELECT_COMMAND = 0x0B,
    SELECT_ANSWER = 0x0C,
    SELECT_SEMAPHORE = 0x0D,
    SELECT_INFRARED = 0x0E,

    READ = 0x00,
    READ_NEXT = 0x10,
    WRITE = 0x20,
    WRITE_NEXT = 0x30,
    INDEX_LOW = 0x40,
    INDEX_HIGH = 0x50,
    GET_TIME = 0x60,
    SET_TIME = 0x61,
    STATUS = 0x62,
    TONE = 0x6E,

    FOOTER_SIZE = 136
};

#define CYCLES_PER_SECOND 4194304u
#define CYCLES_PER_MINUTE (60u * CYCLES_PER_SECOND)

static const char *rom_path = "test_huc3_rom.gb";
static const char *save_path = "test_huc3.sav";

/* Every 16 KiB bank starts with its own number, then that plus 0x80. */
static void load(Cartridge *cartridge, unsigned banks, uint8_t ram_code)
{
    size_t size = (size_t)banks * BANK_SIZE;
    uint8_t *rom = calloc(size, sizeof(uint8_t));

    assert(rom != NULL);

    for (unsigned bank = 0; bank < banks; bank++) {
        rom[(size_t)bank * BANK_SIZE] = (uint8_t)bank;
        rom[(size_t)bank * BANK_SIZE + 1] = (uint8_t)(bank + 0x80);
    }

    rom[CARTRIDGE_HEADER_TYPE] = TYPE_HUC3;
    rom[CARTRIDGE_HEADER_RAM_SIZE] = ram_code;
    test_write_file(rom_path, rom, size);
    free(rom);

    cartridge_init(cartridge);
    assert(cartridge_load(cartridge, rom_path, NULL) == CARTRIDGE_LOAD_OK);
    assert(cartridge->mapper == CARTRIDGE_MAPPER_HUC3);
}

static uint8_t read_selected(Cartridge *cartridge, uint8_t select)
{
    cartridge_write(cartridge, 0x0000, select);

    return cartridge_read_ram(cartridge, 0xA000);
}

static void write_selected(Cartridge *cartridge, uint8_t select, uint8_t value)
{
    cartridge_write(cartridge, 0x0000, select);
    cartridge_write_ram(cartridge, 0xA000, value);
}

/* What the games do for every command. Returns the answer. */
static uint8_t run(Cartridge *cartridge, uint8_t command)
{
    assert((read_selected(cartridge, SELECT_SEMAPHORE) & 1) == 1);
    write_selected(cartridge, SELECT_COMMAND, command);
    write_selected(cartridge, SELECT_SEMAPHORE, 0xFE);
    assert((read_selected(cartridge, SELECT_SEMAPHORE) & 1) == 1);

    return (uint8_t)(read_selected(cartridge, SELECT_ANSWER) & 0x0F);
}

static void set_index(Cartridge *cartridge, uint8_t index)
{
    run(cartridge, (uint8_t)(INDEX_LOW | (index & 0x0F)));
    run(cartridge, (uint8_t)(INDEX_HIGH | (index >> 4)));
}

static void write_number(Cartridge *cartridge, unsigned value)
{
    for (unsigned i = 0; i < 3; i++) {
        run(cartridge, (uint8_t)(WRITE_NEXT | ((value >> (4 * i)) & 0x0F)));
    }
}

static unsigned read_number(Cartridge *cartridge)
{
    unsigned value = 0;

    for (unsigned i = 0; i < 3; i++) {
        value |= (unsigned)run(cartridge, READ_NEXT) << (4 * i);
    }

    return value;
}

/* The way the games set the clock: the time, then a 1, then the command. */
static void set_time(Cartridge *cartridge, unsigned minutes, unsigned days)
{
    set_index(cartridge, 0x00);
    write_number(cartridge, minutes);
    write_number(cartridge, days);
    run(cartridge, WRITE_NEXT | 1);
    run(cartridge, SET_TIME);
}

static void assert_time(Cartridge *cartridge, unsigned minutes, unsigned days)
{
    run(cartridge, GET_TIME);
    set_index(cartridge, 0x00);
    assert(read_number(cartridge) == minutes);
    assert(read_number(cartridge) == days);

    /* The clock itself shows the same. */
    set_index(cartridge, 0x10);
    assert(read_number(cartridge) == minutes);
    assert(read_number(cartridge) == days);
}

static void test_rom_banking(void)
{
    Cartridge cartridge;

    load(&cartridge, 128, RAM_CODE_NONE);
    assert(cartridge_read(&cartridge, 0x0000) == 0);
    assert(cartridge_read(&cartridge, 0x4000) == 1);

    /* All 128 banks, 0 included. */
    for (uint8_t bank = 0; bank < 128; bank++) {
        cartridge_write(&cartridge, bank % 2 == 0 ? 0x2000 : 0x3FFF, bank);
        assert(cartridge_read(&cartridge, 0x4000) == bank);
        assert(cartridge_read(&cartridge, 0x4001) == (uint8_t)(bank + 0x80));
        assert(cartridge_read(&cartridge, 0x0000) == 0);
    }

    /* 7 bits are used. */
    cartridge_write(&cartridge, 0x2000, 0x85);
    assert(cartridge_read(&cartridge, 0x4000) == 5);

    cartridge_write(&cartridge, 0x1FFF, 0x02);
    cartridge_write(&cartridge, 0x4000, 0x02);
    cartridge_write(&cartridge, 0x6000, 0x01);
    assert(cartridge_read(&cartridge, 0x4000) == 5);
    cartridge_destroy(&cartridge);

    /* Bank numbers wrap to the ROM size. */
    load(&cartridge, 8, RAM_CODE_NONE);
    cartridge_write(&cartridge, 0x2000, 0x0B);
    assert(cartridge_read(&cartridge, 0x4000) == 3);
    cartridge_destroy(&cartridge);
}

static void test_ram_banking(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_32K);
    cartridge_write(&cartridge, 0x0000, SELECT_RAM);

    for (uint8_t bank = 0; bank < 4; bank++) {
        cartridge_write(&cartridge, 0x4000, bank);
        cartridge_write_ram(&cartridge, 0xA000, (uint8_t)(0x10 + bank));
        cartridge_write_ram(&cartridge, 0xBFFF, (uint8_t)(0x20 + bank));
    }

    for (uint8_t bank = 0; bank < 4; bank++) {
        cartridge_write(&cartridge, 0x5FFF, bank);
        assert(cartridge_read_ram(&cartridge, 0xA000) == 0x10 + bank);
        assert(cartridge_read_ram(&cartridge, 0xBFFF) == 0x20 + bank);
    }

    /* Bank numbers wrap to the RAM size. */
    cartridge_write(&cartridge, 0x4000, 0x06);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x12);
    cartridge_destroy(&cartridge);

    load(&cartridge, 4, RAM_CODE_NONE);
    write_selected(&cartridge, SELECT_RAM, 0x42);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0xFF);
    assert(read_selected(&cartridge, SELECT_RAM_READ_ONLY) == 0xFF);
    cartridge_destroy(&cartridge);
}

/* What each value shows, and that only RAM read/write lets the RAM change. */
static void test_select(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);

    /* A new cartridge shows the RAM, read-only. */
    cartridge.ram[0] = 0x11;
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x11);
    cartridge_write_ram(&cartridge, 0xA000, 0x22);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x11);

    write_selected(&cartridge, SELECT_RAM, 0x42);

    for (unsigned value = 0; value <= 0xFF; value++) {
        uint8_t select = (uint8_t)(value & 0x0F);

        if (select == SELECT_RAM) {
            continue;
        }

        /* The upper half is ignored. */
        write_selected(&cartridge, (uint8_t)value, 0x7F);
        assert(cartridge.ram[0] == 0x42);

        uint8_t shown = cartridge_read_ram(&cartridge, 0xA000);

        if (select == SELECT_RAM_READ_ONLY) {
            assert(shown == 0x42);
        } else if (select < SELECT_RAM || select == 0x0F) {
            assert(shown == 0xFF);
        }
    }

    assert(read_selected(&cartridge, 0xFA) == 0x42);
    cartridge_destroy(&cartridge);
}

/* The four registers share most of their bits, and bit 7 floats high. */
static void test_registers(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);
    assert(read_selected(&cartridge, SELECT_COMMAND) == 0xFF);
    assert(read_selected(&cartridge, SELECT_SEMAPHORE) == 0xFF);

    /* The status request: Robopon will not start without this answer. */
    write_selected(&cartridge, SELECT_COMMAND, STATUS);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0xE2);
    assert(read_selected(&cartridge, SELECT_ANSWER) == 0xE0);

    /* Setting the semaphore asks for nothing. */
    write_selected(&cartridge, SELECT_SEMAPHORE, 0xFF);
    assert(read_selected(&cartridge, SELECT_ANSWER) == 0xE0);
    write_selected(&cartridge, SELECT_SEMAPHORE, 0xFE);
    assert(read_selected(&cartridge, SELECT_ANSWER) == 0xE1);
    assert(read_selected(&cartridge, SELECT_SEMAPHORE) == 0xE3);

    /* The answer cannot be written, and the address does not matter. */
    write_selected(&cartridge, SELECT_ANSWER, 0x00);
    assert(cartridge_read_ram(&cartridge, 0xBFFF) == 0xE1);
    cartridge_write(&cartridge, 0x0000, SELECT_COMMAND);
    cartridge_write_ram(&cartridge, 0xBFFF, 0x1D);
    assert(cartridge_read_ram(&cartridge, 0xB123) == 0x9D);
    assert(read_selected(&cartridge, SELECT_SEMAPHORE) == 0x9F);

    /* The next command shows with the last one's answer. */
    assert(read_selected(&cartridge, SELECT_ANSWER) == 0x91);
    cartridge_destroy(&cartridge);
}

static void test_infrared(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);

    /* Whatever the other bits are, no light is seen: not in an answer with
     * its low bits set, and not the cartridge's own. */
    set_index(&cartridge, 0x20);
    run(&cartridge, WRITE | 0x0F);
    assert(run(&cartridge, READ) == 0x0F);
    assert(read_selected(&cartridge, SELECT_INFRARED) == 0x8C);
    write_selected(&cartridge, SELECT_INFRARED, 0x01);
    assert((cartridge_read_ram(&cartridge, 0xA000) & 0x03) == 0);

    /* Nor is that a command. */
    assert(read_selected(&cartridge, SELECT_COMMAND) == 0x80);
    cartridge_destroy(&cartridge);
}

static void test_memory(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);

    /* The alarm of Robopon, and all the rest that can be written. */
    set_index(&cartridge, 0x20);

    for (unsigned i = 0x20; i <= 0xFF; i++) {
        run(&cartridge, (uint8_t)(WRITE_NEXT | ((i ^ (i >> 4)) & 0x0F)));
    }

    /* The index went round to 00. */
    write_number(&cartridge, 0x321);
    set_index(&cartridge, 0x00);
    assert(read_number(&cartridge) == 0x321);
    set_index(&cartridge, 0x20);

    for (unsigned i = 0x20; i <= 0xFF; i++) {
        assert(run(&cartridge, READ_NEXT) == ((i ^ (i >> 4)) & 0x0F));
    }

    /* 0 and 2 leave the index where it is. */
    set_index(&cartridge, 0x58);
    run(&cartridge, WRITE | 0x09);
    run(&cartridge, WRITE | 0x06);
    assert(run(&cartridge, READ) == 0x06);
    assert(run(&cartridge, READ) == 0x06);
    assert(run(&cartridge, READ_NEXT) == 0x06);
    assert(run(&cartridge, READ) == (0x9 ^ 0x5));

    /* The half-byte that was read stays the answer until the next one. */
    assert(run(&cartridge, WRITE | 0x03) == (0x9 ^ 0x5));
    assert(run(&cartridge, 0x70) == (0x9 ^ 0x5));
    assert(run(&cartridge, READ) == 0x03);

    /* Either half of the index is set on its own. */
    run(&cartridge, INDEX_HIGH | 0x0A);
    assert(run(&cartridge, READ) == (0x9 ^ 0xA));
    run(&cartridge, INDEX_LOW | 0x04);
    assert(run(&cartridge, READ) == (0x4 ^ 0xA));

    /* 08 to 1F are the microcontroller's, and 07 has a single bit. */
    set_index(&cartridge, 0x06);

    for (unsigned i = 0x06; i <= 0x1F; i++) {
        run(&cartridge, WRITE_NEXT | 0x0F);
    }

    set_index(&cartridge, 0x06);
    assert(run(&cartridge, READ_NEXT) == 0x0F);
    assert(run(&cartridge, READ_NEXT) == 0x01);

    for (unsigned i = 0x08; i <= 0x1F; i++) {
        assert(run(&cartridge, READ_NEXT) == 0);
    }

    /* A tone is accepted, and the memory with its number stays. */
    set_index(&cartridge, 0x27);
    run(&cartridge, WRITE | 1);
    run(&cartridge, TONE);
    run(&cartridge, TONE);
    assert(run(&cartridge, READ) == 1);
    cartridge_destroy(&cartridge);
}

static void test_clock(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);
    assert_time(&cartridge, 0, 0);

    /* One cycle short of a minute, and the minute. */
    cartridge_step(&cartridge, CYCLES_PER_MINUTE - 1);
    assert_time(&cartridge, 0, 0);
    cartridge_step(&cartridge, 1);
    assert_time(&cartridge, 1, 0);

    /* What the game read stays until it asks again. */
    cartridge_step(&cartridge, CYCLES_PER_MINUTE);
    set_index(&cartridge, 0x00);
    assert(read_number(&cartridge) == 1);
    assert_time(&cartridge, 2, 0);

    /* Every digit carries. */
    set_time(&cartridge, 0x0FF, 0);
    cartridge_step(&cartridge, CYCLES_PER_MINUTE);
    assert_time(&cartridge, 0x100, 0);

    /* 23:59 is minute 1439. */
    set_time(&cartridge, 1438, 0x0FF);
    cartridge_step(&cartridge, CYCLES_PER_MINUTE);
    assert_time(&cartridge, 1439, 0x0FF);
    cartridge_step(&cartridge, CYCLES_PER_MINUTE);
    assert_time(&cartridge, 0, 0x100);

    /* The day after 4095 is 0. */
    set_time(&cartridge, 1439, 4095);
    assert_time(&cartridge, 1439, 4095);
    cartridge_step(&cartridge, CYCLES_PER_MINUTE);
    assert_time(&cartridge, 0, 0);

    /* The largest step there is, 1024 seconds less a cycle, after most of a
     * minute: 18 minutes, and 3 seconds of the next. */
    set_time(&cartridge, 0, 0);
    cartridge_step(&cartridge, 59 * CYCLES_PER_SECOND);
    cartridge_step(&cartridge, UINT32_MAX);
    assert_time(&cartridge, 18, 0);
    cartridge_step(&cartridge, 57 * CYCLES_PER_SECOND);
    assert_time(&cartridge, 18, 0);
    cartridge_step(&cartridge, 1);
    assert_time(&cartridge, 19, 0);
    cartridge_destroy(&cartridge);
}

static void test_setting_the_clock(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);

    /* An alarm, which moves only if the game moves it. */
    set_index(&cartridge, 0x58);
    write_number(&cartridge, 0x123);
    write_number(&cartridge, 0x456);

    /* The minute starts again. */
    cartridge_step(&cartridge, CYCLES_PER_MINUTE - 1);
    set_time(&cartridge, 100, 7);
    cartridge_step(&cartridge, CYCLES_PER_MINUTE - 1);
    assert_time(&cartridge, 100, 7);
    cartridge_step(&cartridge, 1);
    assert_time(&cartridge, 101, 7);

    set_index(&cartridge, 0x58);
    assert(read_number(&cartridge) == 0x123);
    assert(read_number(&cartridge) == 0x456);

    /* The 1 in 06 was used up, so the command alone does nothing. */
    set_index(&cartridge, 0x06);
    assert(run(&cartridge, READ) == 0);
    set_index(&cartridge, 0x00);
    write_number(&cartridge, 500);
    write_number(&cartridge, 9);
    run(&cartridge, SET_TIME);
    set_index(&cartridge, 0x10);
    assert(read_number(&cartridge) == 101);
    assert(read_number(&cartridge) == 7);

    /* Nor does it with a 1 in 07. */
    set_index(&cartridge, 0x06);
    run(&cartridge, WRITE_NEXT | 1);
    run(&cartridge, WRITE | 1);
    run(&cartridge, SET_TIME);
    set_index(&cartridge, 0x10);
    assert(read_number(&cartridge) == 101);

    set_index(&cartridge, 0x07);
    run(&cartridge, WRITE | 0);
    run(&cartridge, SET_TIME);
    assert_time(&cartridge, 500, 9);
    cartridge_destroy(&cartridge);
}

static void set_memory(Cartridge *cartridge, uint8_t index, uint8_t value)
{
    set_index(cartridge, index);
    run(cartridge, (uint8_t)(WRITE | value));
}

static void test_tone(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);

    /* Two commands make one tone, with a 1 in 27. */
    set_memory(&cartridge, 0x27, 1);
    run(&cartridge, TONE);
    assert(!cartridge_take_tone(&cartridge));
    run(&cartridge, TONE);
    assert(cartridge_take_tone(&cartridge));
    assert(!cartridge_take_tone(&cartridge));

    set_memory(&cartridge, 0x27, 3);
    run(&cartridge, TONE);
    run(&cartridge, TONE);
    assert(!cartridge_take_tone(&cartridge));
    cartridge_destroy(&cartridge);
}

static void test_alarm(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);
    set_time(&cartridge, 100, 7);
    set_index(&cartridge, 0x58);
    write_number(&cartridge, 102);
    write_number(&cartridge, 7);
    set_memory(&cartridge, 0x5F, 1);
    set_memory(&cartridge, 0x07, 1);

    /* Once, as its minute begins. */
    cartridge_step(&cartridge, 2 * CYCLES_PER_MINUTE - 1);
    assert(!cartridge_take_tone(&cartridge));
    cartridge_step(&cartridge, 1);
    assert(cartridge_take_tone(&cartridge));
    cartridge_step(&cartridge, CYCLES_PER_MINUTE);
    assert(!cartridge_take_tone(&cartridge));

    /* Either switch keeps it quiet, and so does another day. */
    static const uint8_t off[][3] = { { 0, 1, 7 }, { 1, 0, 7 }, { 1, 1, 8 } };

    for (size_t i = 0; i < sizeof(off) / sizeof(off[0]); i++) {
        set_memory(&cartridge, 0x07, 0);
        set_time(&cartridge, 101, off[i][2]);
        set_memory(&cartridge, 0x07, off[i][0]);
        set_memory(&cartridge, 0x5F, off[i][1]);
        cartridge_step(&cartridge, CYCLES_PER_MINUTE);
        assert(!cartridge_take_tone(&cartridge));
    }

    cartridge_destroy(&cartridge);
}

static void read_save(uint8_t *data, size_t size)
{
    FILE *file = fopen(save_path, "rb");

    assert(file != NULL);
    assert(fread(data, 1, size, file) == size);
    assert(fgetc(file) == EOF);
    fclose(file);
}

/* mGBA's footer, byte for byte. */
static void test_battery_format(void)
{
    static uint8_t saved[0x2000 + FOOTER_SIZE];
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);
    write_selected(&cartridge, SELECT_RAM, 0x42);
    set_time(&cartridge, 0x123, 0x456);
    set_index(&cartridge, 0x58);
    write_number(&cartridge, 0x321);
    set_index(&cartridge, 0xFF);
    run(&cartridge, WRITE | 0x0E);

    /* 7 seconds into the minute, which began at 1122334455667788. */
    cartridge_step(&cartridge, 7 * CYCLES_PER_SECOND + 5);
    assert(cartridge_save_battery(&cartridge, save_path,
                                  0x112233445566778Full) == CARTRIDGE_SAVE_OK);
    cartridge_destroy(&cartridge);

    read_save(saved, sizeof(saved));
    assert(saved[0] == 0x42);

    const uint8_t *footer = saved + 0x2000;

    /* 00 to 05, then the 1 that was used up; the time; the alarm; FF. */
    static const uint8_t copy[4] = { 0x23, 0x61, 0x45, 0x00 };

    assert(memcmp(footer, copy, sizeof(copy)) == 0);
    assert(memcmp(footer + 0x08, copy, sizeof(copy)) == 0);
    assert(footer[0x2C] == 0x21 && footer[0x2D] == 0x03);
    assert(footer[0x7F] == 0xE0);

    static const uint8_t time[8] = {
        0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11
    };

    assert(memcmp(footer + 0x80, time, sizeof(time)) == 0);
    assert(remove(save_path) == 0);
}

static void load_save(Cartridge *cartridge, uint64_t unix_time)
{
    load(cartridge, 4, RAM_CODE_8K);
    assert(cartridge_load_battery(cartridge, save_path, unix_time) ==
           CARTRIDGE_SAVE_OK);
}

static void test_clock_catches_up(void)
{
    enum { SAVED_AT = 100000, DAY = 24 * 60 * 60 };
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);
    set_index(&cartridge, 0x58);
    write_number(&cartridge, 0x321);
    set_time(&cartridge, 1438, 10);
    cartridge_step(&cartridge, 50 * CYCLES_PER_SECOND);
    assert(cartridge_save_battery(&cartridge, save_path, SAVED_AT) ==
           CARTRIDGE_SAVE_OK);
    cartridge_destroy(&cartridge);

    /* At once: the seconds are kept too. */
    load_save(&cartridge, SAVED_AT);
    assert_time(&cartridge, 1438, 10);
    set_index(&cartridge, 0x58);
    assert(read_number(&cartridge) == 0x321);
    cartridge_step(&cartridge, 10 * CYCLES_PER_SECOND - 1);
    assert_time(&cartridge, 1438, 10);
    cartridge_step(&cartridge, 1);
    assert_time(&cartridge, 1439, 10);
    cartridge_destroy(&cartridge);

    /* 9 seconds on, 10, 70, and then 600 days. */
    load_save(&cartridge, SAVED_AT + 9);
    assert_time(&cartridge, 1438, 10);
    cartridge_destroy(&cartridge);
    load_save(&cartridge, SAVED_AT + 10);
    assert_time(&cartridge, 1439, 10);
    cartridge_destroy(&cartridge);
    load_save(&cartridge, SAVED_AT + 70);
    assert_time(&cartridge, 0, 11);
    cartridge_destroy(&cartridge);
    load_save(&cartridge, SAVED_AT + 600ull * DAY);
    assert_time(&cartridge, 1438, 610);
    cartridge_destroy(&cartridge);

    /* The day counter goes round. */
    load_save(&cartridge, SAVED_AT + 4096ull * DAY + 70);
    assert_time(&cartridge, 0, 11);
    cartridge_destroy(&cartridge);

    /* The host's clock went back: nothing happens. */
    load_save(&cartridge, 5);
    assert_time(&cartridge, 1438, 10);
    cartridge_destroy(&cartridge);

    /* A save without the footer, from a program that knows no clock. */
    static const uint8_t ram_only[0x2000] = { 0x42 };

    test_write_file(save_path, ram_only, sizeof(ram_only));
    load_save(&cartridge, SAVED_AT);
    assert(read_selected(&cartridge, SELECT_RAM) == 0x42);
    assert_time(&cartridge, 0, 0);
    cartridge_destroy(&cartridge);
    assert(remove(save_path) == 0);
}

/* A footer can hold anything. */
static void test_strange_footers(void)
{
    static uint8_t data[0x2000 + FOOTER_SIZE];
    static const uint64_t times[] = { 0, 1000, UINT64_MAX };
    Cartridge cartridge;

    memset(data, 0xFF, sizeof(data));

    /* The time of the save far ahead, and then 1970. */
    for (size_t round = 0; round < 2; round++) {
        test_write_file(save_path, data, sizeof(data));

        for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
            load_save(&cartridge, times[i]);

            for (size_t at = 0; at < 0x100; at++) {
                assert(cartridge.state.huc3.memory[at] <= 0x0F);
            }

            assert(cartridge.state.huc3.memory[7] == 1);

            /* Minute 4095 is put right by the next. */
            cartridge_step(&cartridge, CYCLES_PER_MINUTE);
            set_index(&cartridge, 0x10);
            assert(read_number(&cartridge) < 1440);
            cartridge_destroy(&cartridge);
        }

        memset(data + sizeof(data) - 8, 0, 8);
    }

    /* A clock on the host that is itself near 1970. */
    load(&cartridge, 4, RAM_CODE_8K);
    cartridge_step(&cartridge, 50 * CYCLES_PER_SECOND);
    assert(cartridge_save_battery(&cartridge, save_path, 20) ==
           CARTRIDGE_SAVE_OK);
    cartridge_destroy(&cartridge);
    load_save(&cartridge, 20);
    assert_time(&cartridge, 0, 0);
    cartridge_destroy(&cartridge);
    assert(remove(save_path) == 0);
}

int main(void)
{
    test_rom_banking();
    test_ram_banking();
    test_select();
    test_registers();
    test_infrared();
    test_memory();
    test_clock();
    test_setting_the_clock();
    test_tone();
    test_alarm();
    test_battery_format();
    test_clock_catches_up();
    test_strange_footers();

    assert(remove(rom_path) == 0);

    printf("HuC3 cartridge tests passed!\n");

    return 0;
}
