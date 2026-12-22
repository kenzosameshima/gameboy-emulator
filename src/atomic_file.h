#ifndef ATOMIC_FILE_H
#define ATOMIC_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Writes a whole file, or leaves the old one alone: the data goes to
 * `path` with ".tmp" added, which is then renamed over `path`. If only the
 * rename fails, the complete temporary file is kept.
 */
bool atomic_file_write(const char *path, const uint8_t *data, size_t size);

#endif
