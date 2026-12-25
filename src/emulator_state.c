#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atomic_file.h"
#include "emulator_internal.h"

/*
 * Save states: a header, then the fields of every component, back to back.
 * README.md documents the format. Whenever a component's fields or their
 * order change, raise STATE_VERSION: a file in another version is refused.
 */
enum {
    STATE_VERSION = 18,
    STATE_MAGIC_SIZE = 8,
    STATE_HEADER_SIZE = STATE_MAGIC_SIZE + 4 + 8 + 4 + 1 + 4
};

static const uint8_t STATE_MAGIC[STATE_MAGIC_SIZE] = {
    'G', 'B', 'S', 'T', 'A', 'T', 'E', 0x1A
};

typedef struct StateHeader {
    uint8_t magic[STATE_MAGIC_SIZE];
    uint32_t version;

    /* The ROM the state belongs to. */
    uint64_t rom_size;
    uint32_t rom_crc;

    /* The console, a HardwareMode. Here and not among the fields, so that it
     * is compared before anything is loaded: a state does not move the
     * machine to another console. */
    uint8_t hardware;

    uint32_t payload_crc;
} StateHeader;

static void header_sync(StateHeader *header, StateIo *io)
{
    state_bytes(io, header->magic, sizeof(header->magic));
    state_u32(io, &header->version);
    state_u64(io, &header->rom_size);
    state_u32(io, &header->rom_crc);
    state_u8(io, &header->hardware);
    state_u32(io, &header->payload_crc);
}

void emulator_sync_state(Emulator *emulator, StateIo *io)
{
    state_u64(io, &emulator->cycles);
    cpu_sync_state(&emulator->cpu, io);
    interrupts_sync_state(&emulator->interrupts, io);
    timer_sync_state(&emulator->timer, io);
    serial_sync_state(&emulator->serial, io);
    joypad_sync_state(&emulator->joypad, io);
    dma_sync_state(&emulator->dma, io);
    apu_sync_state(&emulator->apu, io);
    ppu_sync_state(&emulator->ppu, io);
    memory_sync_state(&emulator->memory, io);
    speed_sync_state(&emulator->speed, io);
    hdma_sync_state(&emulator->hdma, io);

    /* Only CGB mode has a switch to wait for. The CPU cannot tell. */
    state_require(io, (emulator->cpu.speed_switch_wait == 0 &&
                       !emulator->cpu.opcode_fetched) ||
                      hardware_in_cgb_mode(emulator->hardware));

    /* Last, as the only one whose size differs between games. */
    cartridge_sync_state(&emulator->cartridge, io);
}

static size_t payload_size(Emulator *emulator)
{
    StateIo io = state_io_counter();

    emulator_sync_state(emulator, &io);

    return io.at;
}

EmulatorStatus emulator_save_state(Emulator *emulator, const char *path)
{
    if (emulator == NULL || path == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    const Cartridge *cartridge = &emulator->cartridge;

    if (cartridge->rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    size_t size = payload_size(emulator);
    uint8_t *file = malloc(STATE_HEADER_SIZE + size);

    if (file == NULL) {
        return EMULATOR_ERROR_OUT_OF_MEMORY;
    }

    uint8_t *payload = file + STATE_HEADER_SIZE;
    StateIo io = state_io_writer(payload, size);
    EmulatorStatus status = EMULATOR_OK;

    emulator_sync_state(emulator, &io);

    if (!io.ok) {
        status = EMULATOR_ERROR_STATE_INVALID;
    } else {
        StateHeader header = {
            .version = STATE_VERSION,
            .rom_size = cartridge->rom_size,
            .rom_crc = state_crc32(cartridge->rom, cartridge->rom_size),
            .hardware = (uint8_t)emulator->hardware,
            .payload_crc = state_crc32(payload, size)
        };

        memcpy(header.magic, STATE_MAGIC, sizeof(header.magic));
        io = state_io_writer(file, STATE_HEADER_SIZE);
        header_sync(&header, &io);

        if (!atomic_file_write(path, file, STATE_HEADER_SIZE + size)) {
            status = EMULATOR_ERROR_SAVE_IO;
        }
    }

    free(file);

    return status;
}

/* Reads at most `capacity` bytes of the file and sets `size` to how many. */
static EmulatorStatus read_file(
    const char *path,
    uint8_t *data,
    size_t capacity,
    size_t *size
)
{
    FILE *file = fopen(path, "rb");

    if (file == NULL) {
        return errno == ENOENT ? EMULATOR_NO_SAVE_FILE
                               : EMULATOR_ERROR_SAVE_IO;
    }

    *size = fread(data, 1, capacity, file);

    bool failed = ferror(file) != 0;

    fclose(file);

    return failed ? EMULATOR_ERROR_SAVE_IO : EMULATOR_OK;
}

/* Everything that can be checked before the machine is touched. */
static EmulatorStatus check_file(
    const Emulator *emulator,
    uint8_t *file,
    size_t size,
    size_t expected_size
)
{
    const Cartridge *cartridge = &emulator->cartridge;

    if (size < STATE_HEADER_SIZE) {
        return EMULATOR_ERROR_STATE_INVALID;
    }

    StateHeader header = {0};
    StateIo io = state_io_reader(file, STATE_HEADER_SIZE);

    header_sync(&header, &io);

    if (memcmp(header.magic, STATE_MAGIC, sizeof(header.magic)) != 0 ||
        header.version != STATE_VERSION) {
        return EMULATOR_ERROR_STATE_INVALID;
    }

    /* Before the size, which depends on the game's cartridge RAM. */
    if (header.rom_size != cartridge->rom_size ||
        header.rom_crc != state_crc32(cartridge->rom, cartridge->rom_size)) {
        return EMULATOR_ERROR_STATE_WRONG_ROM;
    }

    if (header.hardware > HARDWARE_CGB) {
        return EMULATOR_ERROR_STATE_INVALID;
    }

    if (header.hardware != (uint8_t)emulator->hardware) {
        return EMULATOR_ERROR_STATE_WRONG_MODEL;
    }

    if (size != expected_size ||
        header.payload_crc != state_crc32(file + STATE_HEADER_SIZE,
                                          size - STATE_HEADER_SIZE)) {
        return EMULATOR_ERROR_STATE_INVALID;
    }

    return EMULATOR_OK;
}

/*
 * Loads the payload into the machine. Only then are its fields checked, so
 * the machine is saved to `backup` first and put back if one is bad.
 */
static bool load_payload(
    Emulator *emulator,
    uint8_t *payload,
    uint8_t *backup,
    size_t size
)
{
    StateIo io = state_io_writer(backup, size);

    emulator_sync_state(emulator, &io);
    io = state_io_reader(payload, size);
    emulator_sync_state(emulator, &io);

    if (io.ok) {
        return true;
    }

    io = state_io_reader(backup, size);
    emulator_sync_state(emulator, &io);

    return false;
}

EmulatorStatus emulator_load_state(Emulator *emulator, const char *path)
{
    if (emulator == NULL || path == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    if (emulator->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    size_t payload = payload_size(emulator);
    size_t expected = STATE_HEADER_SIZE + payload;

    /* One byte more than a valid file tells a too-long one. */
    uint8_t *file = malloc(expected + 1);
    uint8_t *backup = malloc(payload);
    size_t size = 0;
    EmulatorStatus status = file == NULL || backup == NULL
        ? EMULATOR_ERROR_OUT_OF_MEMORY
        : read_file(path, file, expected + 1, &size);

    if (status == EMULATOR_OK) {
        status = check_file(emulator, file, size, expected);
    }

    if (status == EMULATOR_OK &&
        !load_payload(emulator, file + STATE_HEADER_SIZE, backup, payload)) {
        status = EMULATOR_ERROR_STATE_INVALID;
    }

    free(backup);
    free(file);

    if (status == EMULATOR_OK) {
        /* The host's side: the buttons held now, and no sound or measured
         * rumble left over from the machine that was replaced. */
        joypad_set_pressed(&emulator->joypad, emulator->joypad.pressed);
        audio_output_reset(&emulator->audio_output);
        (void)cartridge_take_rumble(&emulator->cartridge);
    }

    return status;
}
