#ifndef MEMORY_H
#define MEMORY_H

#include <stdint.h>

#include <memory_map.h>
#include <state_io.h>

typedef struct Memory {
    uint8_t wram[MEM_WRAM_SIZE];
    uint8_t hram[MEM_HRAM_SIZE];
} Memory;

void memory_init(Memory *memory);

uint8_t memory_read(const Memory *memory, uint16_t address);
void memory_write(Memory *memory, uint16_t address, uint8_t value);

void memory_sync_state(Memory *memory, StateIo *io);

#endif
