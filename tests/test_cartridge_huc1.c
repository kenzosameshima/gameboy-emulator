/*
 * HuC1 through the public cartridge interface: ROM and RAM banking, RAM that
 * is never disabled, and the infrared port with nobody on the other side.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <cartridge.h>

#include "test_util.h"

enum {
    BANK_SIZE = 0x4000,
    TYPE_HUC1 = 0xFF,
    RAM_CODE_NONE = 0x00,
    RAM_CODE_8K = 0x02,
    RAM_CODE_32K = 0x03,
    RAM_CODE_64K = 0x05,

    SELECT_INFRARED = 0x0E,
    NO_LIGHT = 0xC0
};

static const char *rom_path = "test_huc1_rom.gb";
static const char *save_path = "test_huc1.sav";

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

    rom[CARTRIDGE_HEADER_TYPE] = TYPE_HUC1;
    rom[CARTRIDGE_HEADER_RAM_SIZE] = ram_code;
    test_write_file(rom_path, rom, size);
    free(rom);

    cartridge_init(cartridge);
    assert(cartridge_load(cartridge, rom_path, NULL) == CARTRIDGE_LOAD_OK);
    assert(cartridge->mapper == CARTRIDGE_MAPPER_HUC1);
}

static void test_rom_banking(void)
{
    Cartridge cartridge;

    load(&cartridge, 64, RAM_CODE_NONE);
    assert(cartridge_read(&cartridge, 0x0000) == 0);
    assert(cartridge_read(&cartridge, 0x4000) == 1);
    assert(cartridge_read(&cartridge, 0x4001) == 0x81);

    /* All 64 banks, 0 included, through either end of the register. */
    for (uint8_t bank = 0; bank < 64; bank++) {
        cartridge_write(&cartridge, bank % 2 == 0 ? 0x2000 : 0x3FFF, bank);
        assert(cartridge_read(&cartridge, 0x4000) == bank);
        assert(cartridge_read(&cartridge, 0x4001) == bank + 0x80);
        assert(cartridge_read(&cartridge, 0x0000) == 0);
    }

    /* 6 bits are used. */
    cartridge_write(&cartridge, 0x2000, 0xC5);
    assert(cartridge_read(&cartridge, 0x4000) == 5);

    /* The other registers, and 6000-7FFF, leave the ROM alone. */
    cartridge_write(&cartridge, 0x0000, 0x02);
    cartridge_write(&cartridge, 0x1FFF, 0x02);
    cartridge_write(&cartridge, 0x4000, 0x02);
    cartridge_write(&cartridge, 0x5FFF, 0x02);
    cartridge_write(&cartridge, 0x6000, 0x01);
    cartridge_write(&cartridge, 0x7FFF, 0x01);
    assert(cartridge_read(&cartridge, 0x4000) == 5);
    assert(cartridge_read(&cartridge, 0x0000) == 0);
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
    assert(cartridge.ram_size == 0x8000);

    for (uint8_t bank = 0; bank < 4; bank++) {
        cartridge_write(&cartridge, 0x4000, bank);
        cartridge_write_ram(&cartridge, 0xA000, (uint8_t)(0x10 + bank));
        cartridge_write_ram(&cartridge, 0xBFFF, (uint8_t)(0x20 + bank));
    }

    for (uint8_t bank = 0; bank < 4; bank++) {
        cartridge_write(&cartridge, 0x5FFF, bank);
        assert(cartridge_read_ram(&cartridge, 0xA000) == 0x10 + bank);
        assert(cartridge_read_ram(&cartridge, 0xBFFF) == 0x20 + bank);
        assert(cartridge.ram[(size_t)bank * 0x2000] == 0x10 + bank);
    }

    /* 6000-7FFF is not the MBC1's banking mode: bank 3 stays. */
    cartridge_write(&cartridge, 0x6000, 0x00);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x13);

    /* Bank numbers wrap to the RAM size. */
    cartridge_write(&cartridge, 0x4000, 0x06);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x12);
    cartridge_destroy(&cartridge);

    load(&cartridge, 4, RAM_CODE_8K);
    cartridge_write_ram(&cartridge, 0xA000, 0x42);
    cartridge_write(&cartridge, 0x4000, 0x03);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x42);
    cartridge_destroy(&cartridge);

    /* The highest of 8 banks is not one of the first 4. */
    load(&cartridge, 4, RAM_CODE_64K);
    cartridge_write(&cartridge, 0x4000, 0x07);
    cartridge_write_ram(&cartridge, 0xBFFF, 0x77);
    assert(cartridge.ram[0xFFFF] == 0x77);
    cartridge_destroy(&cartridge);
}

/* No value of the first register keeps the RAM from being used but the one
 * that puts the infrared port in its place. */
static void test_ram_is_never_disabled(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);

    /* From the start, with nothing written. */
    cartridge_write_ram(&cartridge, 0xA000, 0x5A);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x5A);

    for (unsigned value = 0; value <= 0xFF; value++) {
        uint8_t byte = (uint8_t)(value ^ 0x3C);

        cartridge_write(&cartridge, 0x0000, (uint8_t)value);
        cartridge_write_ram(&cartridge, 0xA123, byte);

        if ((value & 0x0F) == SELECT_INFRARED) {
            assert(cartridge_read_ram(&cartridge, 0xA123) == NO_LIGHT);
        } else {
            assert(cartridge_read_ram(&cartridge, 0xA123) == byte);
        }
    }

    cartridge_destroy(&cartridge);
}

static void test_infrared(void)
{
    Cartridge cartridge;

    load(&cartridge, 4, RAM_CODE_8K);
    cartridge_write_ram(&cartridge, 0xA000, 0x42);

    cartridge_write(&cartridge, 0x1FFF, SELECT_INFRARED);
    assert(cartridge_read_ram(&cartridge, 0xA000) == NO_LIGHT);
    assert(cartridge_read_ram(&cartridge, 0xBFFF) == NO_LIGHT);

    cartridge_set_infrared_light(&cartridge, true);
    assert(cartridge_read_ram(&cartridge, 0xA000) == (NO_LIGHT | 1));

    /* The port's output LED is independent of its input sensor. */
    cartridge_write_ram(&cartridge, 0xA000, 0x01);
    assert(cartridge_infrared_led(&cartridge));
    assert(cartridge_read_ram(&cartridge, 0xA000) == (NO_LIGHT | 1));
    cartridge_write_ram(&cartridge, 0xA000, 0x00);
    assert(!cartridge_infrared_led(&cartridge));
    assert(cartridge_read_ram(&cartridge, 0xA000) == (NO_LIGHT | 1));

    cartridge_write(&cartridge, 0x0000, 0x00);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0x42);
    cartridge_set_infrared_light(&cartridge, false);
    cartridge_destroy(&cartridge);

    /* The port is there without RAM too. */
    load(&cartridge, 4, RAM_CODE_NONE);
    cartridge_write_ram(&cartridge, 0xA000, 0x42);
    assert(cartridge_read_ram(&cartridge, 0xA000) == 0xFF);
    cartridge_write(&cartridge, 0x0000, SELECT_INFRARED);
    assert(cartridge_read_ram(&cartridge, 0xA000) == NO_LIGHT);
    cartridge_destroy(&cartridge);
}

/* The battery save is the RAM and nothing else. */
static void test_battery(void)
{
    Cartridge cartridge;
    static uint8_t saved[0x8001];

    load(&cartridge, 4, RAM_CODE_32K);
    cartridge_write(&cartridge, 0x4000, 0x03);
    cartridge_write_ram(&cartridge, 0xBFFF, 0x99);
    assert(cartridge_save_battery(&cartridge, save_path, 1000) ==
           CARTRIDGE_SAVE_OK);
    cartridge_destroy(&cartridge);

    FILE *file = fopen(save_path, "rb");

    assert(file != NULL);
    assert(fread(saved, 1, sizeof(saved), file) == 0x8000);
    fclose(file);
    assert(saved[0x7FFF] == 0x99);

    load(&cartridge, 4, RAM_CODE_32K);
    assert(cartridge_load_battery(&cartridge, save_path, 2000) ==
           CARTRIDGE_SAVE_OK);
    cartridge_write(&cartridge, 0x4000, 0x03);
    assert(cartridge_read_ram(&cartridge, 0xBFFF) == 0x99);
    cartridge_destroy(&cartridge);
    assert(remove(save_path) == 0);
}

int main(void)
{
    test_rom_banking();
    test_ram_banking();
    test_ram_is_never_disabled();
    test_infrared();
    test_battery();

    assert(remove(rom_path) == 0);

    printf("HuC1 cartridge tests passed!\n");

    return 0;
}
