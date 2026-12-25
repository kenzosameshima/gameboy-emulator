/*
 * What cartridge_load() makes of each of the 256 header type bytes. The
 * expectations are spelled out here on their own, from the header's list of
 * cartridge types, so they check the table in cartridge.c.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <cartridge.h>

#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    HEADER_TYPE = 0x0147,
    HEADER_RAM_SIZE = 0x0149,

    /* The MBC2's own 512 half-bytes, and the MBC7's EEPROM. */
    BUILT_IN_RAM = 512,
    EEPROM_SIZE = 256
};

static const char *rom_path = "test_cartridge_types_rom.gb";

/* Where a type's RAM size comes from. */
typedef enum {
    NO_RAM,
    HEADER_RAM,
    MBC2_RAM,
    MBC7_EEPROM
} ExpectedRam;

/* Returns false for a type that must be rejected. */
static bool expected_type(
    unsigned type,
    CartridgeMapper *mapper,
    ExpectedRam *ram,
    bool *battery
)
{
    *ram = NO_RAM;
    *battery = false;

    if (type == 0x00) {
        *mapper = CARTRIDGE_MAPPER_NONE;
    } else if (type >= 0x01 && type <= 0x03) {
        *mapper = CARTRIDGE_MAPPER_MBC1;
    } else if (type == 0x05 || type == 0x06) {
        *mapper = CARTRIDGE_MAPPER_MBC2;
        *ram = MBC2_RAM;
    } else if (type >= 0x0F && type <= 0x13) {
        *mapper = CARTRIDGE_MAPPER_MBC3;
    } else if (type >= 0x19 && type <= 0x1B) {
        *mapper = CARTRIDGE_MAPPER_MBC5;
    } else if (type >= 0x1C && type <= 0x1E) {
        *mapper = CARTRIDGE_MAPPER_MBC5_RUMBLE;
    } else if (type == 0x22) {
        *mapper = CARTRIDGE_MAPPER_MBC7;
        *ram = MBC7_EEPROM;
    } else if (type == 0xFE) {
        *mapper = CARTRIDGE_MAPPER_HUC3;
    } else if (type == 0xFF) {
        *mapper = CARTRIDGE_MAPPER_HUC1;
    } else {
        return false;
    }

    if (type == 0x02 || type == 0x03 ||
        type == 0x10 || type == 0x12 || type == 0x13 ||
        type == 0x1A || type == 0x1B || type == 0x1D || type == 0x1E ||
        type == 0xFE || type == 0xFF) {
        *ram = HEADER_RAM;
    }

    *battery = type == 0x03 || type == 0x06 || type == 0x0F ||
               type == 0x10 || type == 0x13 || type == 0x1B || type == 0x1E ||
               type == 0x22 || type == 0xFE || type == 0xFF;

    return true;
}

static void write_rom(uint8_t type, uint8_t ram_code, size_t size)
{
    static uint8_t rom[ROM_SIZE];

    memset(rom, 0, sizeof(rom));
    rom[HEADER_TYPE] = type;
    rom[HEADER_RAM_SIZE] = ram_code;
    test_write_file(rom_path, rom, size);
}

static void test_every_type_byte(void)
{
    /* Each RAM size code with the bytes it stands for, and one unknown. */
    static const struct {
        uint8_t code;
        size_t size;
    } ram_codes[] = {
        { 0x00, 0 },
        { 0x01, 0x0800 },
        { 0x02, 0x2000 },
        { 0x03, 0x8000 },
        { 0x04, 0x20000 },
        { 0x05, 0x10000 },
        { 0x06, 0 }
    };

    for (unsigned type = 0; type <= 0xFF; type++) {
        for (size_t i = 0; i < sizeof(ram_codes) / sizeof(ram_codes[0]); i++) {
            CartridgeMapper mapper = CARTRIDGE_MAPPER_NONE;
            ExpectedRam ram = NO_RAM;
            bool battery = false;
            bool supported = expected_type(type, &mapper, &ram, &battery);
            Cartridge cartridge;
            uint8_t unsupported_type = 0;

            write_rom((uint8_t)type, ram_codes[i].code, ROM_SIZE);
            cartridge_init(&cartridge);

            CartridgeLoadStatus status = cartridge_load(
                &cartridge,
                rom_path,
                &unsupported_type
            );

            if (!supported) {
                assert(status == CARTRIDGE_LOAD_UNSUPPORTED_TYPE);
                assert(unsupported_type == type);
                assert(cartridge.rom == NULL);
                continue;
            }

            size_t ram_size = ram == HEADER_RAM ? ram_codes[i].size
                            : ram == MBC2_RAM ? BUILT_IN_RAM
                            : ram == MBC7_EEPROM ? EEPROM_SIZE
                            : 0;

            assert(status == CARTRIDGE_LOAD_OK);
            assert(cartridge.mapper == mapper);
            assert(cartridge.ram_size == ram_size);
            assert((cartridge.ram != NULL) == (ram_size != 0));
            assert(cartridge.has_battery == battery);
            assert(cartridge_has_rumble(&cartridge) ==
                   (type >= 0x1C && type <= 0x1E));

            cartridge_destroy(&cartridge);
        }
    }
}

/* Without a whole header the type byte is not looked at. */
static void test_rom_without_a_header(void)
{
    Cartridge cartridge;

    write_rom(0x1B, 0x03, HEADER_RAM_SIZE);
    cartridge_init(&cartridge);

    assert(cartridge_load(&cartridge, rom_path, NULL) == CARTRIDGE_LOAD_OK);
    assert(cartridge.mapper == CARTRIDGE_MAPPER_NONE);
    assert(cartridge.ram_size == 0);
    assert(!cartridge.has_battery);

    cartridge_destroy(&cartridge);
}

int main(void)
{
    test_every_type_byte();
    test_rom_without_a_header();

    assert(remove(rom_path) == 0);
    printf("Cartridge type tests passed!\n");

    return 0;
}
