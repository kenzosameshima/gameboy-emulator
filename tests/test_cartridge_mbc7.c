/*
 * MBC7 through the public cartridge interface: ROM banking, the two enables,
 * the accelerometer's latch and the serial EEPROM, driven pin by pin as a game
 * does. Expected values are from Pan Docs' MBC7 page and, for the EEPROM, the
 * 93LC56 datasheet (Microchip DS21712).
 */

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cartridge.h>

#include "test_util.h"

enum {
    BANK_SIZE = 0x4000,
    TYPE_MBC7 = 0x22,

    ERASE_LATCH = 0xA000,
    LATCH = 0xA010,
    X_LOW = 0xA020,
    X_HIGH = 0xA030,
    Y_LOW = 0xA040,
    Y_HIGH = 0xA050
};

static const char *rom_path = "test_mbc7_rom.gb";
static const char *save_path = "test_mbc7.sav";

/* Every 16 KiB bank starts with its own number. */
static void load(Cartridge *cartridge, unsigned banks)
{
    size_t size = (size_t)banks * BANK_SIZE;
    uint8_t *rom = calloc(size, sizeof(uint8_t));

    assert(rom != NULL);

    for (unsigned bank = 0; bank < banks; bank++) {
        rom[(size_t)bank * BANK_SIZE] = (uint8_t)bank;
    }

    rom[CARTRIDGE_HEADER_TYPE] = TYPE_MBC7;
    test_write_file(rom_path, rom, size);
    free(rom);

    cartridge_init(cartridge);
    assert(cartridge_load(cartridge, rom_path, NULL) == CARTRIDGE_LOAD_OK);
    assert(cartridge->mapper == CARTRIDGE_MAPPER_MBC7);
}

static void enable(Cartridge *cartridge)
{
    cartridge_write(cartridge, 0x0000, 0x0A);
    cartridge_write(cartridge, 0x4000, 0x40);
}

static void load_enabled(Cartridge *cartridge)
{
    load(cartridge, 2);
    enable(cartridge);
}

static uint8_t get(const Cartridge *cartridge, uint16_t address)
{
    return cartridge_read_ram(cartridge, address);
}

static void put(Cartridge *cartridge, uint16_t address, uint8_t value)
{
    cartridge_write_ram(cartridge, address, value);
}

static void test_rom_banking(void)
{
    Cartridge cartridge;

    load(&cartridge, 128);
    assert(cartridge_read(&cartridge, 0x0000) == 0);
    assert(cartridge_read(&cartridge, 0x4000) == 1);

    /* Bank 0 can be chosen, as on an MBC5. */
    for (unsigned bank = 0; bank < 128; bank++) {
        cartridge_write(&cartridge, bank % 2 == 0 ? 0x2000 : 0x3FFF,
                        (uint8_t)bank);
        assert(cartridge_read(&cartridge, 0x4000) == bank);
        assert(cartridge_read(&cartridge, 0x0000) == 0);
    }

    /* The register has 7 bits. */
    cartridge_write(&cartridge, 0x2000, 0x85);
    assert(cartridge_read(&cartridge, 0x4000) == 5);
    cartridge_write(&cartridge, 0x6000, 0x07);
    assert(cartridge_read(&cartridge, 0x4000) == 5);
    cartridge_destroy(&cartridge);

    /* Numbers wrap to the size of the ROM. */
    load(&cartridge, 4);
    cartridge_write(&cartridge, 0x2000, 6);
    assert(cartridge_read(&cartridge, 0x4000) == 2);
    cartridge_destroy(&cartridge);
}

static void test_both_enables_are_needed(void)
{
    static const struct {
        uint8_t first;
        uint8_t second;
        bool open;
    } cases[] = {
        { 0x0A, 0x40, true },
        { 0x00, 0x40, false },
        { 0x0A, 0x00, false },
        { 0x1A, 0x40, false },
        { 0x0A, 0x41, false },
        { 0x0A, 0xC0, false },
        { 0x40, 0x0A, false }
    };
    Cartridge cartridge;

    load(&cartridge, 2);
    assert(get(&cartridge, 0xA060) == 0xFF);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        /* A060 always reads 00 when the registers are open. */
        enable(&cartridge);
        cartridge_write(&cartridge, 0x1FFF, cases[i].first);
        cartridge_write(&cartridge, 0x5FFF, cases[i].second);
        assert(get(&cartridge, 0xA060) == (cases[i].open ? 0x00 : 0xFF));
    }

    /* The second alone, then the first: the order does not matter. */
    cartridge_write(&cartridge, 0x0000, 0x00);
    cartridge_write(&cartridge, 0x4000, 0x40);
    cartridge_write(&cartridge, 0x0000, 0x0A);
    assert(get(&cartridge, 0xA060) == 0x00);

    /* Writes do nothing while it is closed. */
    put(&cartridge, ERASE_LATCH, 0x55);
    cartridge_write(&cartridge, 0x4000, 0x00);
    put(&cartridge, LATCH, 0xAA);
    cartridge_write(&cartridge, 0x4000, 0x40);
    assert(get(&cartridge, X_LOW) == 0x00 && get(&cartridge, X_HIGH) == 0x80);
    cartridge_destroy(&cartridge);
}

static void test_register_map(void)
{
    /* What each of the 16 registers reads at power on. */
    static const uint8_t registers[16] = {
        0xFF, 0xFF, 0x00, 0x80, 0x00, 0x80, 0x00, 0xFF,
        0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };
    Cartridge cartridge;

    load_enabled(&cartridge);

    /* Only bits 4 to 7 count, and nothing answers in B000-BFFF. */
    for (uint16_t at = 0; at < 0x2000; at++) {
        assert(get(&cartridge, (uint16_t)(0xA000 + at)) ==
               (at < 0x1000 ? registers[at >> 4 & 0x0F] : 0xFF));
    }

    cartridge_destroy(&cartridge);
}

static uint16_t sensor_x(const Cartridge *cartridge)
{
    return (uint16_t)(get(cartridge, X_LOW) | get(cartridge, X_HIGH) << 8);
}

static uint16_t sensor_y(const Cartridge *cartridge)
{
    return (uint16_t)(get(cartridge, Y_LOW) | get(cartridge, Y_HIGH) << 8);
}

static void sample(Cartridge *cartridge, double x, double y)
{
    cartridge_set_tilt(cartridge, x, y);
    put(cartridge, ERASE_LATCH, 0x55);
    put(cartridge, LATCH, 0xAA);
}

static void test_tilt_units(void)
{
    /* 81D0 is level and 1 g is 70. The right and the bottom are lower. */
    static const struct {
        double g;
        uint16_t reads;
    } cases[] = {
        { 0.0, 0x81D0 },
        { 1.0, 0x8160 },
        { -1.0, 0x8240 },
        { 0.5, 0x8198 },
        { 0.006, 0x81CF },      /* 0.67 of a step: to the nearest */
        { -0.006, 0x81D1 },
        { 0.004, 0x81D0 },      /* 0.45 */
        { 2.0, 0x80F0 },
        /* The ADXL202E measures up to 2 g. */
        { 2.5, 0x80F0 },
        { -1e300, 0x82B0 },
        { (double)INFINITY, 0x80F0 },
        { (double)NAN, 0x81D0 }
    };
    Cartridge cartridge;

    load_enabled(&cartridge);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        sample(&cartridge, cases[i].g, 0.25);
        assert(sensor_x(&cartridge) == cases[i].reads);
        assert(sensor_y(&cartridge) == 0x81B4);
        sample(&cartridge, 0.25, cases[i].g);
        assert(sensor_x(&cartridge) == 0x81B4);
        assert(sensor_y(&cartridge) == cases[i].reads);
    }

    cartridge_destroy(&cartridge);
}

static void test_latch_protocol(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);
    cartridge_set_tilt(&cartridge, 1.0, -1.0);
    assert(sensor_x(&cartridge) == 0x8000 && sensor_y(&cartridge) == 0x8000);

    /* Other values do nothing. */
    put(&cartridge, ERASE_LATCH, 0xAA);
    put(&cartridge, LATCH, 0x55);
    put(&cartridge, LATCH, 0xAB);
    assert(sensor_x(&cartridge) == 0x8000);

    /* Any address with the same bits 4 to 7 will do. */
    put(&cartridge, 0xAF0F, 0x55);
    put(&cartridge, 0xAF1F, 0xAA);
    assert(sensor_x(&cartridge) == 0x8160 && sensor_y(&cartridge) == 0x8240);

    /* What is latched stays, also when latched again without an erase. */
    cartridge_set_tilt(&cartridge, 0.0, 0.0);
    assert(sensor_x(&cartridge) == 0x8160);
    put(&cartridge, LATCH, 0xAA);
    assert(sensor_x(&cartridge) == 0x8160 && sensor_y(&cartridge) == 0x8240);
    put(&cartridge, ERASE_LATCH, 0x54);
    assert(sensor_x(&cartridge) == 0x8160);

    put(&cartridge, ERASE_LATCH, 0x55);
    assert(sensor_x(&cartridge) == 0x8000 && sensor_y(&cartridge) == 0x8000);
    put(&cartridge, LATCH, 0xAA);
    assert(sensor_x(&cartridge) == 0x81D0 && sensor_y(&cartridge) == 0x81D0);

    /* A new cartridge starts level. */
    cartridge_set_tilt(&cartridge, 1.0, 1.0);
    assert(cartridge_load(&cartridge, rom_path, NULL) == CARTRIDGE_LOAD_OK);
    enable(&cartridge);
    put(&cartridge, LATCH, 0xAA);
    assert(sensor_x(&cartridge) == 0x81D0 && sensor_y(&cartridge) == 0x81D0);
    cartridge_destroy(&cartridge);
}

/* ---- The EEPROM ---- */

enum {
    PINS = 0xA080,
    CS = 0x80,
    CLK = 0x40,
    DI = 0x02,
    DO = 0x01,

    /* The two bits after the start bit, then eight of address. */
    EWDS = 0x000,
    WRAL = 0x040,
    ERAL = 0x080,
    EWEN = 0x0C0,
    WRITE = 0x100,
    READ = 0x200,
    ERASE = 0x300,

    /* The datasheet's typical 4, 8 and 16 ms, of 4194304 Hz. */
    WORD_CYCLES = 16777,
    ERAL_CYCLES = 33554,
    WRAL_CYCLES = 67109,

    WORDS = 128
};

static unsigned data_out(const Cartridge *cartridge)
{
    return get(cartridge, PINS) & DO;
}

/* One bit in with a rising edge of CLK. Returns DO after it. */
static unsigned clock_bit(Cartridge *cartridge, unsigned bit)
{
    uint8_t di = bit != 0 ? DI : 0;

    put(cartridge, PINS, (uint8_t)(CS | di));
    put(cartridge, PINS, (uint8_t)(CS | CLK | di));

    return data_out(cartridge);
}

static void send_bits(Cartridge *cartridge, unsigned bits, unsigned count)
{
    while (count > 0) {
        clock_bit(cartridge, bits >> --count & 1);
    }
}

static void deselect(Cartridge *cartridge)
{
    put(cartridge, PINS, 0x00);
}

/* CS low, CS high, the 0 that games send first, the start bit, 10 bits. */
static void command(Cartridge *cartridge, unsigned bits)
{
    deselect(cartridge);
    put(cartridge, PINS, CS);
    send_bits(cartridge, 0x400 | bits, 12);
}

static unsigned take_word(Cartridge *cartridge)
{
    unsigned word = 0;

    for (unsigned i = 0; i < 16; i++) {
        word = word << 1 | clock_bit(cartridge, 0);
    }

    return word;
}

static unsigned read_word(Cartridge *cartridge, unsigned address)
{
    command(cartridge, READ | address);
    /* A zero comes before the data. */
    assert(data_out(cartridge) == 0);

    unsigned word = take_word(cartridge);

    deselect(cartridge);

    return word;
}

/* The program cycle that CS starts by going low has to last `cycles`. */
static void assert_busy_for(Cartridge *cartridge, CpuCycles cycles)
{
    deselect(cartridge);
    put(cartridge, PINS, CS);
    assert(data_out(cartridge) == 0);
    cartridge_step(cartridge, cycles - 1);
    assert(data_out(cartridge) == 0);
    cartridge_step(cartridge, 1);
    assert(data_out(cartridge) == 1);
    deselect(cartridge);
}

static void write_word(Cartridge *cartridge, unsigned address, unsigned word)
{
    command(cartridge, WRITE | address);
    send_bits(cartridge, word, 16);
    deselect(cartridge);
    cartridge_step(cartridge, WORD_CYCLES);
}

static void test_pins_read_back(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);

    /* DO floats high. The other bits are not pins. */
    put(&cartridge, PINS, 0xFF);
    assert(get(&cartridge, PINS) == (CS | CLK | DI | DO));
    put(&cartridge, PINS, 0x3C);
    assert(get(&cartridge, PINS) == DO);
    put(&cartridge, 0xAF8F, CLK);
    assert(get(&cartridge, PINS) == (CLK | DO));
    put(&cartridge, PINS, DI);
    assert(get(&cartridge, PINS) == (DI | DO));

    /* 9 to F are not the EEPROM. */
    put(&cartridge, 0xA090, CS);
    assert(get(&cartridge, PINS) == (DI | DO));
    cartridge_destroy(&cartridge);
}

static void test_new_eeprom_is_erased(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);

    for (unsigned i = 0; i < WORDS; i++) {
        assert(read_word(&cartridge, i) == 0xFFFF);
    }

    cartridge_destroy(&cartridge);
}

static void test_write_and_read(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);
    command(&cartridge, EWEN);

    for (unsigned i = 0; i < WORDS; i++) {
        write_word(&cartridge, i, i * 0x0203 ^ 0xA5C3);
    }

    for (unsigned i = 0; i < WORDS; i++) {
        assert(read_word(&cartridge, i) == ((i * 0x0203 ^ 0xA5C3) & 0xFFFF));
    }

    /* The eighth address bit is ignored: the chip has 128 words. */
    assert(read_word(&cartridge, 0x80 | 5) == read_word(&cartridge, 5));
    write_word(&cartridge, 0x80 | 6, 0x1234);
    assert(read_word(&cartridge, 6) == 0x1234);

    /* The high byte of a word is first in the save. */
    assert(cartridge.ram_size == 256);
    assert(cartridge.ram[12] == 0x12 && cartridge.ram[13] == 0x34);

    /* A write erases first: bits can go from 0 to 1. */
    write_word(&cartridge, 6, 0xEDCB);
    assert(read_word(&cartridge, 6) == 0xEDCB);
    cartridge_destroy(&cartridge);
}

/* With CS held high the words follow each other, with no zero between. */
static void test_sequential_read(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);
    command(&cartridge, EWEN);
    write_word(&cartridge, 126, 0x8001);
    write_word(&cartridge, 127, 0x7FFE);
    write_word(&cartridge, 0, 0x5AA5);

    command(&cartridge, READ | 126);
    assert(data_out(&cartridge) == 0);
    assert(take_word(&cartridge) == 0x8001);
    assert(take_word(&cartridge) == 0x7FFE);
    assert(take_word(&cartridge) == 0x5AA5);
    assert(take_word(&cartridge) == 0xFFFF);

    /* DO holds its bit between the edges, and floats again without CS. */
    command(&cartridge, READ | 127);
    assert(clock_bit(&cartridge, 1) == 0);
    put(&cartridge, PINS, CS);
    assert(data_out(&cartridge) == 0);
    deselect(&cartridge);
    assert(data_out(&cartridge) == 1);
    cartridge_destroy(&cartridge);
}

static void test_write_protection(void)
{
    static const unsigned programs[] = { WRITE | 3, WRAL, ERASE | 3, ERAL };
    Cartridge cartridge;

    load_enabled(&cartridge);
    command(&cartridge, EWEN);
    write_word(&cartridge, 3, 0x1234);
    deselect(&cartridge);

    /* EWEN stays in force until EWDS, and after that nothing programs. */
    command(&cartridge, EWDS | 0x3F);

    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
        command(&cartridge, programs[i]);
        send_bits(&cartridge, 0x0F0F, 16);
        deselect(&cartridge);
        put(&cartridge, PINS, CS);
        assert(data_out(&cartridge) == 1);
        assert(read_word(&cartridge, 3) == 0x1234);
    }

    /* The low six bits of these commands are ignored. */
    command(&cartridge, EWEN | 0x2A);
    write_word(&cartridge, 3, 0x4321);
    assert(read_word(&cartridge, 3) == 0x4321);
    cartridge_destroy(&cartridge);

    /* It powers up disabled. */
    load_enabled(&cartridge);
    write_word(&cartridge, 3, 0x1234);
    assert(read_word(&cartridge, 3) == 0xFFFF);
    cartridge_destroy(&cartridge);
}

static void test_erase_and_all_words(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);
    command(&cartridge, EWEN);

    command(&cartridge, WRAL | 0x15);
    send_bits(&cartridge, 0xBEEF, 16);
    assert_busy_for(&cartridge, WRAL_CYCLES);

    for (unsigned i = 0; i < WORDS; i++) {
        assert(read_word(&cartridge, i) == 0xBEEF);
    }

    command(&cartridge, ERASE | 9);
    assert_busy_for(&cartridge, WORD_CYCLES);

    for (unsigned i = 0; i < WORDS; i++) {
        assert(read_word(&cartridge, i) == (i == 9 ? 0xFFFF : 0xBEEF));
    }

    command(&cartridge, WRITE | 9);
    send_bits(&cartridge, 0x0000, 16);
    assert_busy_for(&cartridge, WORD_CYCLES);
    assert(read_word(&cartridge, 9) == 0x0000);

    command(&cartridge, ERAL | 0x2A);
    assert_busy_for(&cartridge, ERAL_CYCLES);

    for (unsigned i = 0; i < WORDS; i++) {
        assert(read_word(&cartridge, i) == 0xFFFF);
    }

    cartridge_destroy(&cartridge);
}

static void test_busy(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);
    command(&cartridge, EWEN);
    command(&cartridge, WRITE | 1);
    send_bits(&cartridge, 0x1111, 16);

    /* Nothing starts, and DO says nothing, before CS goes low. */
    cartridge_step(&cartridge, WORD_CYCLES);
    assert(data_out(&cartridge) == 1);
    assert(cartridge.ram[2] == 0xFF);
    deselect(&cartridge);
    assert(data_out(&cartridge) == 1);
    put(&cartridge, PINS, CS);
    assert(data_out(&cartridge) == 0);

    /* The status can be asked for again and again. */
    put(&cartridge, PINS, CS | CLK);
    assert(data_out(&cartridge) == 0);
    deselect(&cartridge);
    put(&cartridge, PINS, CS);
    assert(data_out(&cartridge) == 0);

    /* A busy chip takes no command. */
    command(&cartridge, WRITE | 2);
    send_bits(&cartridge, 0x2222, 16);
    assert(data_out(&cartridge) == 0);
    deselect(&cartridge);

    /* Nor do the closed registers or a far too long step stop the cycle. */
    cartridge_write(&cartridge, 0x0000, 0x00);
    cartridge_step(&cartridge, WORD_CYCLES + 1000);
    cartridge_write(&cartridge, 0x0000, 0x0A);
    assert(read_word(&cartridge, 1) == 0x1111);
    assert(read_word(&cartridge, 2) == 0xFFFF);
    cartridge_destroy(&cartridge);
}

static void test_framing(void)
{
    Cartridge cartridge;

    load_enabled(&cartridge);
    command(&cartridge, EWEN);
    write_word(&cartridge, 7, 0x1234);

    /* No zero is needed before the start bit, and any number will do. */
    deselect(&cartridge);
    send_bits(&cartridge, 0x400 | READ | 7, 11);
    assert(take_word(&cartridge) == 0x1234);
    deselect(&cartridge);
    send_bits(&cartridge, 0x400 | READ | 7, 31);
    assert(take_word(&cartridge) == 0x1234);

    /* CS going low cuts a command short, at every length. */
    for (unsigned bits = 1; bits < 26; bits++) {
        deselect(&cartridge);
        send_bits(&cartridge, (0x400u | WRITE | 7) << 16 >> (27 - bits), bits);
        deselect(&cartridge);
        put(&cartridge, PINS, CS);
        assert(data_out(&cartridge) == 1);
        assert(read_word(&cartridge, 7) == 0x1234);
    }

    /* One with a bit left out is not carried out either. */
    command(&cartridge, WRITE | 7);
    send_bits(&cartridge, 0x7FFF, 15);
    deselect(&cartridge);
    assert(read_word(&cartridge, 7) == 0x1234);

    /* Only a rising CLK takes a bit: not a second write with it high, nor
     * one while CS is low. */
    deselect(&cartridge);
    put(&cartridge, PINS, CS | DI);
    put(&cartridge, PINS, CS | CLK | DI);
    put(&cartridge, PINS, CS | CLK);
    put(&cartridge, PINS, CS | CLK | DI);
    send_bits(&cartridge, READ | 7, 10);
    assert(take_word(&cartridge) == 0x1234);
    deselect(&cartridge);
    put(&cartridge, PINS, CLK | DI);
    put(&cartridge, PINS, DI);
    send_bits(&cartridge, 0x400 | READ | 7, 11);
    assert(take_word(&cartridge) == 0x1234);

    /* A new command needs CS to go low first. */
    command(&cartridge, EWDS);
    send_bits(&cartridge, 0x400 | EWEN, 11);
    write_word(&cartridge, 7, 0x4321);
    assert(read_word(&cartridge, 7) == 0x1234);
    cartridge_destroy(&cartridge);
}

static void test_battery_save(void)
{
    Cartridge cartridge;
    uint8_t saved[257];

    load_enabled(&cartridge);
    command(&cartridge, EWEN);
    write_word(&cartridge, 0, 0x0102);
    write_word(&cartridge, 127, 0xF1F2);
    assert(cartridge_save_battery(&cartridge, save_path, 0) ==
           CARTRIDGE_SAVE_OK);
    cartridge_destroy(&cartridge);

    /* 256 bytes, the high byte of each word first. */
    FILE *file = fopen(save_path, "rb");

    assert(file != NULL);
    assert(fread(saved, 1, sizeof(saved), file) == 256);
    fclose(file);
    assert(saved[0] == 0x01 && saved[1] == 0x02 && saved[2] == 0xFF);
    assert(saved[254] == 0xF1 && saved[255] == 0xF2);

    load_enabled(&cartridge);
    assert(cartridge_load_battery(&cartridge, save_path, 0) ==
           CARTRIDGE_SAVE_OK);
    assert(read_word(&cartridge, 0) == 0x0102);
    assert(read_word(&cartridge, 127) == 0xF1F2);
    cartridge_destroy(&cartridge);
}

int main(void)
{
    test_rom_banking();
    test_both_enables_are_needed();
    test_register_map();
    test_tilt_units();
    test_latch_protocol();
    test_pins_read_back();
    test_new_eeprom_is_erased();
    test_write_and_read();
    test_sequential_read();
    test_write_protection();
    test_erase_and_all_words();
    test_busy();
    test_framing();
    test_battery_save();

    remove(save_path);
    assert(remove(rom_path) == 0);
    printf("MBC7 tests passed!\n");

    return 0;
}
