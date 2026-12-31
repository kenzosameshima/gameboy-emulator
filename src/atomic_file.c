#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "atomic_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#ifndef _WIN32
/* Best effort: virtual filesystems may refuse to sync a directory. */
static void sync_parent(const char *path)
{
    const char *slash = strrchr(path, '/');
    int fd;

    if (slash == NULL) {
        fd = open(".", O_RDONLY | O_DIRECTORY);
    } else {
        size_t length = slash == path ? 1 : (size_t)(slash - path);
        char *dir = malloc(length + 1);

        if (dir == NULL) {
            return;
        }

        memcpy(dir, path, length);
        dir[length] = '\0';
        fd = open(dir, O_RDONLY | O_DIRECTORY);
        free(dir);
    }

    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
}
#endif

/* Moves `from` over `to`, replacing it. */
static bool replace_file(const char *from, const char *to)
{
#ifdef _WIN32
    /*
     * Virus scanners, the search indexer and sync clients such as OneDrive
     * hold files open for a moment, and while one holds the old save the
     * move fails. Those failures are waited out for a while.
     * ponytail: a fixed budget of 10 x 50 ms; a longer hold still fails and
     * leaves the new save in the temporary file.
     */
    for (int attempt = 1;; attempt++) {
        if (MoveFileExA(from, to,
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return true;
        }

        DWORD error = GetLastError();
        bool held = error == ERROR_ACCESS_DENIED ||
                    error == ERROR_SHARING_VIOLATION ||
                    error == ERROR_LOCK_VIOLATION;

        if (!held || attempt == 10) {
            return false;
        }

        Sleep(50);
    }
#else
    if (rename(from, to) != 0) {
        return false;
    }

    sync_parent(to);

    return true;
#endif
}

bool atomic_file_write(
    const char *path,
    const uint8_t *data,
    size_t size
)
{
    size_t name_length = strlen(path);
    char *temporary = malloc(name_length + sizeof(".tmp"));

    if (temporary == NULL) {
        return false;
    }

    memcpy(temporary, path, name_length);
    memcpy(temporary + name_length, ".tmp", sizeof(".tmp"));

    /* Unlink any leftover file or symlink without touching a target. */
    (void)remove(temporary);

    FILE *file = fopen(temporary, "wbx");
    bool ok = false;

    if (file != NULL) {
        ok = (size == 0 || fwrite(data, 1, size, file) == size);
        ok = ok && fflush(file) == 0;
#ifdef _WIN32
        ok = ok && _commit(_fileno(file)) == 0;
#else
        ok = ok && fsync(fileno(file)) == 0;
#endif
        ok = (fclose(file) == 0) && ok;

        if (!ok) {
            remove(temporary);
        } else {
            /* Keep a complete temporary save if replacement fails. */
            ok = replace_file(temporary, path);
        }
    }

    free(temporary);

    return ok;
}
