#include <state_io.h>

#include <string.h>

StateIo state_io_counter(void)
{
    return (StateIo){ .size = SIZE_MAX, .ok = true };
}

StateIo state_io_writer(uint8_t *data, size_t size)
{
    return (StateIo){ .data = data, .size = size, .ok = true };
}

StateIo state_io_reader(uint8_t *data, size_t size)
{
    return (StateIo){
        .data = data, .size = size, .loading = true, .ok = true
    };
}

/* The next `size` bytes of the buffer, or NULL if there is nothing to copy. */
static uint8_t *state_advance(StateIo *io, size_t size)
{
    if (size > io->size - io->at) {
        io->ok = false;
        return NULL;
    }

    uint8_t *bytes = io->data == NULL ? NULL : io->data + io->at;

    io->at += size;

    return bytes;
}

/* Saves `value`, or returns the one loaded in its place. */
static uint64_t state_number(StateIo *io, uint64_t value, unsigned size)
{
    uint8_t *bytes = state_advance(io, size);

    if (bytes == NULL) {
        return value;
    }

    if (io->loading) {
        value = 0;

        for (unsigned i = 0; i < size; i++) {
            value |= (uint64_t)bytes[i] << (8 * i);
        }
    } else {
        for (unsigned i = 0; i < size; i++) {
            bytes[i] = (uint8_t)(value >> (8 * i));
        }
    }

    return value;
}

void state_u8(StateIo *io, uint8_t *value)
{
    *value = (uint8_t)state_number(io, *value, 1);
}

void state_u16(StateIo *io, uint16_t *value)
{
    *value = (uint16_t)state_number(io, *value, 2);
}

void state_u32(StateIo *io, uint32_t *value)
{
    *value = (uint32_t)state_number(io, *value, 4);
}

void state_u64(StateIo *io, uint64_t *value)
{
    *value = state_number(io, *value, 8);
}

void state_bool(StateIo *io, bool *value)
{
    uint8_t byte = !io->loading && *value ? 1 : 0;

    state_u8(io, &byte);
    state_require(io, byte <= 1);
    *value = byte != 0;
}

void state_bytes(StateIo *io, uint8_t *bytes, size_t size)
{
    uint8_t *saved = state_advance(io, size);

    if (saved == NULL || size == 0) {
        return;
    }

    if (io->loading) {
        memcpy(bytes, saved, size);
    } else {
        memcpy(saved, bytes, size);
    }
}

void state_require(StateIo *io, bool valid)
{
    if (!valid) {
        io->ok = false;
    }
}

uint32_t state_crc32(const uint8_t *data, size_t size)
{
    /* The reflected polynomial EDB88320, four bits at a time. */
    static const uint32_t table[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC,
        0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
        0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C
    };
    uint32_t crc = 0xFFFFFFFF;

    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        crc = (crc >> 4) ^ table[crc & 0x0F];
        crc = (crc >> 4) ^ table[crc & 0x0F];
    }

    return ~crc;
}
