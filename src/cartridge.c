#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include <cartridge.h>
#include <memory_map.h>

#include "mapper.h"

enum {
    CARTRIDGE_TYPE_ROM_ONLY = 0x00,
    CARTRIDGE_TYPE_MBC1 = 0x01,
    CARTRIDGE_TYPE_MBC1_RAM = 0x02,
    CARTRIDGE_TYPE_MBC1_RAM_BATTERY = 0x03,
    CARTRIDGE_TYPE_MBC2 = 0x05,
    CARTRIDGE_TYPE_MBC2_BATTERY = 0x06,
    CARTRIDGE_TYPE_MBC3_TIMER_BATTERY = 0x0F,
    CARTRIDGE_TYPE_MBC3_TIMER_RAM_BATTERY = 0x10,
    CARTRIDGE_TYPE_MBC3 = 0x11,
    CARTRIDGE_TYPE_MBC3_RAM = 0x12,
    CARTRIDGE_TYPE_MBC3_RAM_BATTERY = 0x13,
    CARTRIDGE_TYPE_MBC5 = 0x19,
    CARTRIDGE_TYPE_MBC5_RAM = 0x1A,
    CARTRIDGE_TYPE_MBC5_RAM_BATTERY = 0x1B,
    CARTRIDGE_TYPE_MBC5_RUMBLE = 0x1C,
    CARTRIDGE_TYPE_MBC5_RUMBLE_RAM = 0x1D,
    CARTRIDGE_TYPE_MBC5_RUMBLE_RAM_BATTERY = 0x1E,
    CARTRIDGE_TYPE_MBC7 = 0x22,
    CARTRIDGE_TYPE_HUC3 = 0xFE,
    CARTRIDGE_TYPE_HUC1_RAM_BATTERY = 0xFF,

    /* The CGB flag: made for a Game Boy Color but runs on a DMG too, or only
     * runs on a Game Boy Color. */
    CGB_FLAG_ENHANCED = 0x80,
    CGB_FLAG_CGB_ONLY = 0xC0,

    /* MBC2 has 512 half-bytes of RAM inside the chip, whatever the header says. */
    MBC2_RAM_SIZE = 0x200,

    /* The MBC7's EEPROM, which the header says nothing about. */
    MBC7_EEPROM_SIZE = 0x100
};

/* What the ADXL202E of an MBC7 can measure, in g either way. */
#define TILT_LIMIT 2.0

/* Where a cartridge type gets its RAM from. */
typedef enum {
    RAM_NONE,
    RAM_FROM_HEADER,    /* the size the RAM size byte names */
    RAM_MBC2_BUILT_IN,
    RAM_MBC7_EEPROM
} RamSource;

typedef struct CartridgeType {
    uint8_t type;       /* header byte 0x147 */
    CartridgeMapper mapper;
    RamSource ram;
    bool has_battery;
} CartridgeType;

/* Every supported cartridge type. A type without a row is rejected. */
static const CartridgeType CARTRIDGE_TYPES[] = {
    { CARTRIDGE_TYPE_ROM_ONLY,
      CARTRIDGE_MAPPER_NONE, RAM_NONE, false },
    { CARTRIDGE_TYPE_MBC1,
      CARTRIDGE_MAPPER_MBC1, RAM_NONE, false },
    { CARTRIDGE_TYPE_MBC1_RAM,
      CARTRIDGE_MAPPER_MBC1, RAM_FROM_HEADER, false },
    { CARTRIDGE_TYPE_MBC1_RAM_BATTERY,
      CARTRIDGE_MAPPER_MBC1, RAM_FROM_HEADER, true },
    { CARTRIDGE_TYPE_MBC2,
      CARTRIDGE_MAPPER_MBC2, RAM_MBC2_BUILT_IN, false },
    { CARTRIDGE_TYPE_MBC2_BATTERY,
      CARTRIDGE_MAPPER_MBC2, RAM_MBC2_BUILT_IN, true },
    { CARTRIDGE_TYPE_MBC3_TIMER_BATTERY,
      CARTRIDGE_MAPPER_MBC3, RAM_NONE, true },
    { CARTRIDGE_TYPE_MBC3_TIMER_RAM_BATTERY,
      CARTRIDGE_MAPPER_MBC3, RAM_FROM_HEADER, true },
    { CARTRIDGE_TYPE_MBC3,
      CARTRIDGE_MAPPER_MBC3, RAM_NONE, false },
    { CARTRIDGE_TYPE_MBC3_RAM,
      CARTRIDGE_MAPPER_MBC3, RAM_FROM_HEADER, false },
    { CARTRIDGE_TYPE_MBC3_RAM_BATTERY,
      CARTRIDGE_MAPPER_MBC3, RAM_FROM_HEADER, true },
    { CARTRIDGE_TYPE_MBC5,
      CARTRIDGE_MAPPER_MBC5, RAM_NONE, false },
    { CARTRIDGE_TYPE_MBC5_RAM,
      CARTRIDGE_MAPPER_MBC5, RAM_FROM_HEADER, false },
    { CARTRIDGE_TYPE_MBC5_RAM_BATTERY,
      CARTRIDGE_MAPPER_MBC5, RAM_FROM_HEADER, true },
    { CARTRIDGE_TYPE_MBC5_RUMBLE,
      CARTRIDGE_MAPPER_MBC5_RUMBLE, RAM_NONE, false },
    { CARTRIDGE_TYPE_MBC5_RUMBLE_RAM,
      CARTRIDGE_MAPPER_MBC5_RUMBLE, RAM_FROM_HEADER, false },
    { CARTRIDGE_TYPE_MBC5_RUMBLE_RAM_BATTERY,
      CARTRIDGE_MAPPER_MBC5_RUMBLE, RAM_FROM_HEADER, true },
    { CARTRIDGE_TYPE_MBC7,
      CARTRIDGE_MAPPER_MBC7, RAM_MBC7_EEPROM, true },
    { CARTRIDGE_TYPE_HUC3,
      CARTRIDGE_MAPPER_HUC3, RAM_FROM_HEADER, true },
    { CARTRIDGE_TYPE_HUC1_RAM_BATTERY,
      CARTRIDGE_MAPPER_HUC1, RAM_FROM_HEADER, true }
};

static size_t cartridge_ram_size_from_header(uint8_t code)
{
    switch (code) {
        case 0x01:
            return 0x0800;

        case 0x02:
            return 0x2000;

        case 0x03:
            return 0x8000;

        case 0x04:
            return 0x20000;

        case 0x05:
            return 0x10000;

        default:
            return 0;
    }
}

/* The row for a type byte, or NULL if the type is not supported. */
static const CartridgeType *cartridge_type_find(uint8_t type)
{
    size_t count = sizeof(CARTRIDGE_TYPES) / sizeof(CARTRIDGE_TYPES[0]);

    for (size_t i = 0; i < count; i++) {
        if (CARTRIDGE_TYPES[i].type == type) {
            return &CARTRIDGE_TYPES[i];
        }
    }

    return NULL;
}

/* Reads the header. Returns false for unsupported cartridge types. */
static bool cartridge_configure(
    const uint8_t *rom,
    size_t rom_size,
    CartridgeMapper *mapper,
    size_t *ram_size,
    bool *has_battery
)
{
    *mapper = CARTRIDGE_MAPPER_NONE;
    *ram_size = 0;
    *has_battery = false;

    if (rom_size <= CARTRIDGE_HEADER_RAM_SIZE) {
        return true;
    }

    const CartridgeType *type = cartridge_type_find(rom[CARTRIDGE_HEADER_TYPE]);

    if (type == NULL) {
        return false;
    }

    *mapper = type->mapper;
    *has_battery = type->has_battery;

    switch (type->ram) {
        case RAM_NONE:
            break;

        case RAM_FROM_HEADER:
            *ram_size = cartridge_ram_size_from_header(
                rom[CARTRIDGE_HEADER_RAM_SIZE]
            );
            break;

        case RAM_MBC2_BUILT_IN:
            *ram_size = MBC2_RAM_SIZE;
            break;

        case RAM_MBC7_EEPROM:
            *ram_size = MBC7_EEPROM_SIZE;
            break;
    }

    return true;
}

/* Number of 16 KiB banks, rounded up to a power of two, minus one. */
static size_t cartridge_rom_bank_mask(size_t rom_size)
{
    size_t banks = 1;

    while (banks * CARTRIDGE_ROM_BANK_SIZE < rom_size) {
        banks <<= 1;
    }

    return banks - 1;
}

static const MapperOps *const MAPPER_TABLE[] = {
    [CARTRIDGE_MAPPER_NONE] = &MAPPER_ROM_ONLY,
    [CARTRIDGE_MAPPER_MBC1] = &MAPPER_MBC1,
    [CARTRIDGE_MAPPER_MBC2] = &MAPPER_MBC2,
    [CARTRIDGE_MAPPER_MBC3] = &MAPPER_MBC3,
    [CARTRIDGE_MAPPER_MBC5] = &MAPPER_MBC5,
    [CARTRIDGE_MAPPER_MBC5_RUMBLE] = &MAPPER_MBC5_RUMBLE,
    [CARTRIDGE_MAPPER_MBC7] = &MAPPER_MBC7,
    [CARTRIDGE_MAPPER_HUC1] = &MAPPER_HUC1,
    [CARTRIDGE_MAPPER_HUC3] = &MAPPER_HUC3
};

const MapperOps *cartridge_mapper_ops(CartridgeMapper mapper)
{
    return MAPPER_TABLE[mapper];
}

uint8_t cartridge_rom_byte(const Cartridge *cartridge, size_t offset)
{
    return offset < cartridge->rom_size ? cartridge->rom[offset] : 0xFF;
}

void cartridge_init(Cartridge *cartridge)
{
    if (cartridge == NULL) {
        return;
    }

    cartridge->rom = NULL;
    cartridge->rom_size = 0;
    cartridge->rom_bank_mask = 0;
    cartridge->mapper = CARTRIDGE_MAPPER_NONE;
    cartridge->ram = NULL;
    cartridge->ram_size = 0;
    cartridge->has_battery = false;
    cartridge->supports_cgb = false;
    cartridge->requires_cgb = false;
    cartridge->tilt_x = 0.0;
    cartridge->tilt_y = 0.0;
    memset(&cartridge->state, 0, sizeof(cartridge->state));
}

CartridgeLoadStatus cartridge_load(
    Cartridge *cartridge,
    const char *path,
    uint8_t *unsupported_type
)
{
    if (cartridge == NULL || path == NULL) {
        return CARTRIDGE_LOAD_INVALID_ARGUMENT;
    }

    FILE *file = fopen(path, "rb");

    if (file == NULL) {
        return CARTRIDGE_LOAD_IO_ERROR;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return CARTRIDGE_LOAD_IO_ERROR;
    }

    long size = ftell(file);

    if (size <= 0) {
        fclose(file);
        return CARTRIDGE_LOAD_IO_ERROR;
    }

    rewind(file);

    size_t rom_size = (size_t)size;

    uint8_t *rom = malloc(rom_size);

    if (rom == NULL) {
        fclose(file);
        return CARTRIDGE_LOAD_OUT_OF_MEMORY;
    }

    size_t read = fread(
        rom,
        1,
        rom_size,
        file
    );

    fclose(file);

    if (read != rom_size) {
        free(rom);

        return CARTRIDGE_LOAD_IO_ERROR;
    }

    CartridgeMapper mapper;
    size_t ram_size;
    bool has_battery;

    if (!cartridge_configure(rom, rom_size, &mapper, &ram_size,
                             &has_battery)) {
        /* Only a ROM with a complete header can be unsupported. */
        if (unsupported_type != NULL) {
            *unsupported_type = rom[CARTRIDGE_HEADER_TYPE];
        }

        free(rom);

        return CARTRIDGE_LOAD_UNSUPPORTED_TYPE;
    }

    uint8_t *ram = NULL;

    if (ram_size != 0) {
        ram = calloc(ram_size, sizeof(uint8_t));

        if (ram == NULL) {
            free(rom);

            return CARTRIDGE_LOAD_OUT_OF_MEMORY;
        }
    }

    cartridge_destroy(cartridge);
    cartridge_init(cartridge);
    cartridge->rom = rom;
    cartridge->rom_size = rom_size;
    cartridge->rom_bank_mask = cartridge_rom_bank_mask(rom_size);
    cartridge->mapper = mapper;
    cartridge->ram = ram;
    cartridge->ram_size = ram_size;
    cartridge->has_battery = has_battery;

    uint8_t cgb_flag = rom_size > CARTRIDGE_HEADER_CGB_FLAG
        ? rom[CARTRIDGE_HEADER_CGB_FLAG]
        : 0;

    cartridge->requires_cgb = cgb_flag == CGB_FLAG_CGB_ONLY;
    cartridge->supports_cgb = cartridge->requires_cgb ||
                              cgb_flag == CGB_FLAG_ENHANCED;
    cartridge_mapper_ops(mapper)->reset(cartridge);

    return CARTRIDGE_LOAD_OK;
}

void cartridge_destroy(Cartridge *cartridge)
{
    if (cartridge == NULL) {
        return;
    }

    free(cartridge->rom);
    free(cartridge->ram);

    cartridge->rom = NULL;
    cartridge->rom_size = 0;
    cartridge->rom_bank_mask = 0;
    cartridge->ram = NULL;
    cartridge->ram_size = 0;
    cartridge->has_battery = false;
    cartridge->supports_cgb = false;
    cartridge->requires_cgb = false;
}

uint8_t cartridge_read(
    const Cartridge *cartridge,
    uint16_t address
)
{
    if (cartridge == NULL ||
        cartridge->rom == NULL ||
        address > MEM_ROM_END) {
        return 0xFF;
    }

    return cartridge_mapper_ops(cartridge->mapper)->read_rom(
        cartridge,
        address
    );
}

void cartridge_write(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    if (cartridge == NULL || address > MEM_ROM_END) {
        return;
    }

    cartridge_mapper_ops(cartridge->mapper)->write_rom(
        cartridge,
        address,
        value
    );
}

void cartridge_step(Cartridge *cartridge, CpuCycles cycles)
{
    if (cartridge == NULL) {
        return;
    }

    const MapperOps *ops = cartridge_mapper_ops(cartridge->mapper);

    if (ops->step != NULL) {
        ops->step(cartridge, cycles);
    }
}

bool cartridge_has_rumble(const Cartridge *cartridge)
{
    return cartridge != NULL &&
           cartridge_mapper_ops(cartridge->mapper)->take_rumble != NULL;
}

uint16_t cartridge_take_rumble(Cartridge *cartridge)
{
    return cartridge_has_rumble(cartridge)
        ? cartridge_mapper_ops(cartridge->mapper)->take_rumble(cartridge)
        : 0;
}

bool cartridge_take_tone(Cartridge *cartridge)
{
    if (cartridge == NULL || cartridge->mapper != CARTRIDGE_MAPPER_HUC3) {
        return false;
    }

    bool requested = cartridge->state.huc3.tone_requested;

    cartridge->state.huc3.tone_requested = false;

    return requested;
}

void cartridge_set_infrared_light(Cartridge *cartridge, bool light)
{
    if (cartridge != NULL && cartridge->mapper == CARTRIDGE_MAPPER_HUC1) {
        cartridge->state.huc1.infrared_light = light;
    }
}

bool cartridge_infrared_led(const Cartridge *cartridge)
{
    return cartridge != NULL && cartridge->mapper == CARTRIDGE_MAPPER_HUC1 &&
           cartridge->state.huc1.infrared_led;
}

bool cartridge_has_tilt_sensor(const Cartridge *cartridge)
{
    return cartridge != NULL && cartridge->mapper == CARTRIDGE_MAPPER_MBC7;
}

/* `g` within what the sensor measures. A NaN, which compares as neither, is 0. */
static double tilt_in_range(double g)
{
    if (g > TILT_LIMIT) {
        return TILT_LIMIT;
    }

    if (g < -TILT_LIMIT) {
        return -TILT_LIMIT;
    }

    return g >= -TILT_LIMIT ? g : 0.0;
}

void cartridge_set_tilt(Cartridge *cartridge, double x, double y)
{
    if (!cartridge_has_tilt_sensor(cartridge)) {
        return;
    }

    cartridge->tilt_x = tilt_in_range(x);
    cartridge->tilt_y = tilt_in_range(y);
}

uint8_t cartridge_read_ram(
    const Cartridge *cartridge,
    uint16_t address
)
{
    if (cartridge == NULL ||
        address < MEM_CART_RAM_START ||
        address > MEM_CART_RAM_END) {
        return 0xFF;
    }

    return cartridge_mapper_ops(cartridge->mapper)->read_ram(
        cartridge,
        address
    );
}

void cartridge_write_ram(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    if (cartridge == NULL ||
        address < MEM_CART_RAM_START ||
        address > MEM_CART_RAM_END) {
        return;
    }

    cartridge_mapper_ops(cartridge->mapper)->write_ram(
        cartridge,
        address,
        value
    );
}

void cartridge_sync_state(Cartridge *cartridge, StateIo *io)
{
    cartridge_mapper_ops(cartridge->mapper)->sync_state(cartridge, io);
    state_bytes(io, cartridge->ram, cartridge->ram_size);
}
