#ifndef STATE_IO_H
#define STATE_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The reader and writer of save states. Each component has one
 * *_sync_state() function that passes its fields through a StateIo, which
 * copies each field to the buffer when saving and from it when loading. With
 * one list of fields for both directions, they cannot disagree about the
 * order or the size of anything.
 *
 * Numbers are little-endian and as wide as the function name says, booleans
 * are one byte, 0 or 1. A component always takes the same number of bytes, so
 * the size of a state depends only on the cartridge.
 *
 * Files are not trusted: a component calls state_require() for everything
 * that later code indexes, counts, shifts or loops with. A failure is
 * remembered in `ok` rather than returned, so the caller checks once at the
 * end; until it has, the loaded fields may hold anything and the component
 * must not run.
 */
typedef struct StateIo {
    uint8_t *data;      /* NULL to only count the bytes, in `at` */
    size_t size;
    size_t at;
    bool loading;
    bool ok;
} StateIo;

StateIo state_io_counter(void);
StateIo state_io_writer(uint8_t *data, size_t size);
StateIo state_io_reader(uint8_t *data, size_t size);

void state_u8(StateIo *io, uint8_t *value);
void state_u16(StateIo *io, uint16_t *value);
void state_u32(StateIo *io, uint32_t *value);
void state_u64(StateIo *io, uint64_t *value);
void state_bool(StateIo *io, bool *value);
void state_bytes(StateIo *io, uint8_t *bytes, size_t size);

/*
 * Marks the state as invalid unless `valid`. It applies to saving too: a
 * machine that breaks its own rules is not written, since it could not be
 * loaded back.
 */
void state_require(StateIo *io, bool valid);

/* The CRC-32 of zlib, PNG and Ethernet. */
uint32_t state_crc32(const uint8_t *data, size_t size);

#endif
