#include "atomic_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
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
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) {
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
    return rename(from, to) == 0;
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

    FILE *file = fopen(temporary, "wb");
    bool ok = file != NULL;

    if (file != NULL) {
        ok = (size == 0 || fwrite(data, 1, size, file) == size);
        ok = (fclose(file) == 0) && ok;
    }

    if (!ok) {
        remove(temporary);
    } else {
        /* Keep a complete temporary save if replacement fails. */
        ok = replace_file(temporary, path);
    }

    free(temporary);

    return ok;
}
