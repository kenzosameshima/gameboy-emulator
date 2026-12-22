/*
 * The CGB flag (header byte 0x143) through the emulator.h interface: a ROM
 * that only runs on a Game Boy Color still loads, and the front end can ask
 * about it to warn the player.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include <emulator.h>

#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    HEADER_CGB_FLAG = 0x0143,
    HEADER_TYPE = 0x0147,

    CGB_FLAG_DMG = 0x00,
    CGB_FLAG_ENHANCED = 0x80,   /* uses colour, but runs on a DMG */
    CGB_FLAG_ONLY = 0xC0,

    TYPE_UNSUPPORTED = 0x20
};

static const char *rom_path = "test_emulator_cgb_rom.gb";

static void write_rom(uint8_t cgb_flag, uint8_t type, size_t size)
{
    static uint8_t rom[ROM_SIZE];

    memset(rom, 0, sizeof(rom));
    rom[HEADER_CGB_FLAG] = cgb_flag;
    rom[HEADER_TYPE] = type;
    test_write_file(rom_path, rom, size);
}

/* Loads a ROM with the given flag, which must succeed. */
static bool requires_cgb_after_load(
    Emulator *emulator,
    uint8_t cgb_flag,
    size_t size
)
{
    write_rom(cgb_flag, 0x00, size);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);

    return emulator_requires_cgb(emulator);
}

static void test_only_a_cgb_only_rom_requires_cgb(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(!emulator_requires_cgb(NULL));
    assert(!emulator_requires_cgb(emulator));

    assert(!requires_cgb_after_load(emulator, CGB_FLAG_DMG, ROM_SIZE));
    assert(requires_cgb_after_load(emulator, CGB_FLAG_ONLY, ROM_SIZE));
    assert(!requires_cgb_after_load(emulator, CGB_FLAG_ENHANCED, ROM_SIZE));

    emulator_destroy(emulator);
}

static void test_short_rom_has_no_flag(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(requires_cgb_after_load(emulator, CGB_FLAG_ONLY, ROM_SIZE));

    /* The file ends just before the byte, then just after it. */
    assert(!requires_cgb_after_load(emulator, CGB_FLAG_ONLY, HEADER_CGB_FLAG));
    assert(requires_cgb_after_load(emulator, CGB_FLAG_ONLY,
                                   HEADER_CGB_FLAG + 1));

    emulator_destroy(emulator);
}

static void test_failed_load_keeps_the_answer(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(requires_cgb_after_load(emulator, CGB_FLAG_ONLY, ROM_SIZE));

    write_rom(CGB_FLAG_DMG, TYPE_UNSUPPORTED, ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) ==
           EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE);
    assert(emulator_requires_cgb(emulator));

    assert(emulator_load_rom(emulator, "roms/does-not-exist.gb") ==
           EMULATOR_ERROR_ROM_LOAD_FAILED);
    assert(emulator_requires_cgb(emulator));

    emulator_destroy(emulator);
}

int main(void)
{
    test_only_a_cgb_only_rom_requires_cgb();
    test_short_rom_has_no_flag();
    test_failed_load_keeps_the_answer();

    assert(remove(rom_path) == 0);
    printf("Emulator CGB flag tests passed!\n");

    return 0;
}
