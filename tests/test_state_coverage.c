/*
 * No field of the machine may be left out of a save state by accident. The
 * compiler cannot say so, but it knows which bytes of a struct are padding:
 *
 * The same state is loaded over an Emulator filled with 00 and over one
 * filled with FF. A byte that came from the state is the same in both; any
 * other still differs. Those must be padding or belong to a field listed
 * below as left out on purpose, so a field added to any component fails this
 * test until it is saved or listed.
 *
 * It needs GCC 14 or newer for __builtin_clear_padding() (GCC 13 leaves some
 * struct padding uncleared, and Clang 21 lacks the builtin).
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/emulator_internal.h"
#include "test_util.h"

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 14
#ifdef __has_builtin
#if __has_builtin(__builtin_clear_padding)
#define CAN_FIND_PADDING
#endif
#endif
#endif

#ifdef CAN_FIND_PADDING

typedef struct Field {
    const char *name;
    size_t offset;
    size_t size;
} Field;

#define FIELD(field) \
    { #field, offsetof(Emulator, field), sizeof(((Emulator *)0)->field) }

static const Field left_out[] = {
    /* Wiring between the components. */
    FIELD(bus),
    FIELD(cpu.bus),
    FIELD(cpu.interrupts),
    FIELD(cpu.tick),
    FIELD(cpu.tick_context),
    FIELD(timer.interrupts),
    FIELD(serial.interrupts),
    FIELD(joypad.interrupts),
    FIELD(ppu.interrupts),
    FIELD(dma.bus),
    FIELD(dma.ppu),
    FIELD(ppu.hardware),
    FIELD(ppu.speed),
    FIELD(memory.hardware),
    FIELD(serial.hardware),
    FIELD(apu.hardware),
    FIELD(apu.speed),
    FIELD(speed.hardware),
    FIELD(hdma.bus),
    FIELD(hdma.ppu),
    FIELD(hdma.hardware),

    /* In the header of the file: a state is only loaded on the same one. */
    FIELD(hardware),

    /* Of the M-cycle under way: a state is saved between instructions. */
    FIELD(dma.fetched),
    FIELD(dma.byte),
    FIELD(dma.diverted),
    FIELD(dma.diverted_index),
    FIELD(interrupts.second_half),
    FIELD(interrupts.first_dot),

    /* Follows from the console. */
    FIELD(interrupts.all_late),

    /* The host's side. */
    FIELD(model),
    FIELD(boot_buttons),
    FIELD(serial.output),
    FIELD(serial.output_context),
    FIELD(serial.link),
    FIELD(serial.link_context),
    FIELD(joypad.pressed),
    FIELD(cartridge.tilt_x),
    FIELD(cartridge.tilt_y),
    FIELD(audio_output),
    FIELD(running),
    FIELD(stop_requested),

    /* Set by loading the ROM, which the state must match. */
    FIELD(cartridge.rom),
    FIELD(cartridge.rom_size),
    FIELD(cartridge.rom_bank_mask),
    FIELD(cartridge.mapper),
    FIELD(cartridge.ram),
    FIELD(cartridge.ram_size),
    FIELD(cartridge.has_battery),
    FIELD(cartridge.supports_cgb),
    FIELD(cartridge.requires_cgb),
    FIELD(unsupported_cartridge),
    FIELD(unsupported_cartridge_type),

    /* Set to 0 as every step begins. */
    FIELD(cpu.step_cycles)
};

static const Field mbc1_left_out = FIELD(cartridge.state.mbc1.multicart);
static const Field mbc3_left_out = FIELD(cartridge.state.mbc3.has_clock);
static const Field huc1_left_out = FIELD(cartridge.state.huc1.infrared_light);

/* Only rumble cartridges have a motor. What was measured of it is the
 * host's, which a load starts over. */
static const Field mbc5_left_out = FIELD(cartridge.state.mbc5.motor);
static const Field rumble_left_out[] = {
    FIELD(cartridge.state.mbc5.on_cycles),
    FIELD(cartridge.state.mbc5.period_cycles)
};

/* 1 for each byte that must come from the state. */
static uint8_t must_load[sizeof(Emulator)];

static void leave_out(const Field *field)
{
    memset(must_load + field->offset, 0, field->size);
}

static void find_fields(CartridgeMapper mapper)
{
    static Emulator filled;
    Mbc1State mbc1;
    Mbc2State mbc2;
    Mbc3State mbc3;
    Mbc5State mbc5;
    Mbc7State mbc7;
    Huc1State huc1;
    Huc3State huc3;

    memset(&filled, 0xFF, sizeof(filled));
    memset(&mbc1, 0xFF, sizeof(mbc1));
    memset(&mbc2, 0xFF, sizeof(mbc2));
    memset(&mbc3, 0xFF, sizeof(mbc3));
    memset(&mbc5, 0xFF, sizeof(mbc5));
    memset(&mbc7, 0xFF, sizeof(mbc7));
    memset(&huc1, 0xFF, sizeof(huc1));
    memset(&huc3, 0xFF, sizeof(huc3));
    __builtin_clear_padding(&filled);
    __builtin_clear_padding(&mbc1);
    __builtin_clear_padding(&mbc2);
    __builtin_clear_padding(&mbc3);
    __builtin_clear_padding(&mbc5);
    __builtin_clear_padding(&mbc7);
    __builtin_clear_padding(&huc1);
    __builtin_clear_padding(&huc3);

    /* The registers share a union, whose padding depends on the mapper. */
    uint8_t *state = (uint8_t *)&filled.cartridge.state;

    memset(state, 0, sizeof(filled.cartridge.state));

    switch (mapper) {
        case CARTRIDGE_MAPPER_NONE:
            break;

        case CARTRIDGE_MAPPER_MBC1:
            memcpy(state, &mbc1, sizeof(mbc1));
            break;

        case CARTRIDGE_MAPPER_MBC2:
            memcpy(state, &mbc2, sizeof(mbc2));
            break;

        case CARTRIDGE_MAPPER_MBC3:
            memcpy(state, &mbc3, sizeof(mbc3));
            break;

        case CARTRIDGE_MAPPER_MBC5:
        case CARTRIDGE_MAPPER_MBC5_RUMBLE:
            memcpy(state, &mbc5, sizeof(mbc5));
            break;

        case CARTRIDGE_MAPPER_MBC7:
            memcpy(state, &mbc7, sizeof(mbc7));
            break;

        case CARTRIDGE_MAPPER_HUC1:
            memcpy(state, &huc1, sizeof(huc1));
            break;

        case CARTRIDGE_MAPPER_HUC3:
            memcpy(state, &huc3, sizeof(huc3));
            break;
    }

    const uint8_t *bytes = (const uint8_t *)&filled;

    for (size_t i = 0; i < sizeof(must_load); i++) {
        must_load[i] = bytes[i] != 0;
    }

    for (size_t i = 0; i < sizeof(left_out) / sizeof(left_out[0]); i++) {
        leave_out(&left_out[i]);
    }

    if (mapper == CARTRIDGE_MAPPER_MBC1) {
        leave_out(&mbc1_left_out);
    } else if (mapper == CARTRIDGE_MAPPER_MBC3) {
        leave_out(&mbc3_left_out);
    } else if (mapper == CARTRIDGE_MAPPER_MBC5) {
        leave_out(&mbc5_left_out);
        leave_out(&rumble_left_out[0]);
        leave_out(&rumble_left_out[1]);
    } else if (mapper == CARTRIDGE_MAPPER_MBC5_RUMBLE) {
        leave_out(&rumble_left_out[0]);
        leave_out(&rumble_left_out[1]);
    } else if (mapper == CARTRIDGE_MAPPER_HUC1) {
        leave_out(&huc1_left_out);
    }
}

/* Loads the payload over a machine whose every byte is `fill`. */
static void load_over(
    Emulator *emulator,
    int fill,
    const Cartridge *cartridge,
    uint8_t *payload,
    size_t size
)
{
    memset(emulator, fill, sizeof(*emulator));
    emulator->cartridge.mapper = cartridge->mapper;
    emulator->cartridge.ram = cartridge->ram;
    emulator->cartridge.ram_size = cartridge->ram_size;

    /* These read it to know what a state may hold. */
    emulator->hardware = HARDWARE_DMG;
    emulator->ppu.hardware = &emulator->hardware;
    emulator->ppu.speed = &emulator->speed;
    emulator->memory.hardware = &emulator->hardware;
    emulator->serial.hardware = &emulator->hardware;
    emulator->apu.hardware = &emulator->hardware;
    emulator->apu.speed = &emulator->speed;
    emulator->speed.hardware = &emulator->hardware;
    emulator->hdma.hardware = &emulator->hardware;

    StateIo io = state_io_reader(payload, size);

    emulator_sync_state(emulator, &io);
    assert(io.ok && io.at == size);
}

static void test_mapper(uint8_t type, CartridgeMapper mapper)
{
    static const char *rom_path = "test_state_coverage_rom.gb";
    static uint8_t rom[0x8000];
    static Emulator zeros;
    static Emulator ones;

    rom[0x0100] = 0x18;
    rom[0x0101] = 0xFE;
    rom[CARTRIDGE_HEADER_TYPE] = type;
    test_write_file(rom_path, rom, sizeof(rom));

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_DMG);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(emulator->cartridge.mapper == mapper);
    assert(remove(rom_path) == 0);

    StateIo io = state_io_counter();

    emulator_sync_state(emulator, &io);

    size_t size = io.at;
    uint8_t *payload = malloc(size);

    assert(payload != NULL);
    io = state_io_writer(payload, size);
    emulator_sync_state(emulator, &io);
    assert(io.ok && io.at == size);

    load_over(&zeros, 0x00, &emulator->cartridge, payload, size);
    load_over(&ones, 0xFF, &emulator->cartridge, payload, size);
    find_fields(mapper);

    const uint8_t *a = (const uint8_t *)&zeros;
    const uint8_t *b = (const uint8_t *)&ones;
    unsigned missing = 0;

    for (size_t i = 0; i < sizeof(Emulator); i++) {
        if (must_load[i] != 0 && a[i] != b[i]) {
            fprintf(stderr, "mapper %d: byte %zu of Emulator is not saved\n",
                    (int)mapper, i);
            missing++;
        }
    }

    assert(missing == 0);

    free(payload);
    emulator_destroy(emulator);
}

int main(void)
{
    test_mapper(0x00, CARTRIDGE_MAPPER_NONE);
    test_mapper(0x03, CARTRIDGE_MAPPER_MBC1);
    test_mapper(0x06, CARTRIDGE_MAPPER_MBC2);
    test_mapper(0x10, CARTRIDGE_MAPPER_MBC3);
    test_mapper(0x1B, CARTRIDGE_MAPPER_MBC5);
    test_mapper(0x1E, CARTRIDGE_MAPPER_MBC5_RUMBLE);
    test_mapper(0x22, CARTRIDGE_MAPPER_MBC7);
    test_mapper(0xFF, CARTRIDGE_MAPPER_HUC1);
    test_mapper(0xFE, CARTRIDGE_MAPPER_HUC3);

    printf("Save state coverage tests passed!\n");

    return 0;
}

#else

int main(void)
{
    printf("Save state coverage tests skipped: this compiler cannot tell "
           "which bytes are padding\n");

    return 0;
}

#endif
