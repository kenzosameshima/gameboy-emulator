#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emulator.h>


static void print_serial_byte(void *context, uint8_t byte)
{
    (void)context;

    fputc(byte, stdout);
    fflush(stdout);
}

static int parse_cycles(const char *text, uint64_t *cycles)
{
    char *end = NULL;

    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);

    if (errno != 0 || end == text || *end != '\0') {
        return 0;
    }

    *cycles = value;

    return 1;
}

typedef struct Options {
    const char *rom;
    uint64_t max_cycles;
    EmulatorModel model;
} Options;

/* Says what is wrong with the options on stderr, and returns 0. */
static int parse_options(int argc, char **argv, Options *options)
{
    options->rom = NULL;
    options->max_cycles = UINT64_MAX;
    options->model = EMULATOR_MODEL_AUTO;

    int valid = 1;

    for (int i = 1; i < argc && valid; i++) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            if (!parse_cycles(argv[++i], &options->max_cycles)) {
                fprintf(stderr, "Invalid cycle count: %s\n", argv[i]);
                return 0;
            }
        } else if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            valid = emulator_model_from_name(argv[++i], &options->model);
        } else if (argv[i][0] != '-' && options->rom == NULL) {
            options->rom = argv[i];
        } else {
            valid = 0;
        }
    }

    if (!valid || options->rom == NULL) {
        fprintf(stderr,
                "Usage: %s <rom> [-c <max T-cycles>] [--model auto|dmg|cgb]\n",
                argv[0]);
        return 0;
    }

    return 1;
}

int main(int argc, char **argv)
{
    Options options;

    if (!parse_options(argc, argv, &options)) {
        return 1;
    }

    Emulator *emulator = emulator_create();

    if (emulator == NULL) {
        fprintf(stderr, "Failed to create emulator\n");
        return 1;
    }

    emulator_set_model(emulator, options.model);
    emulator_set_serial_output(emulator, print_serial_byte, NULL);

    EmulatorStatus status = emulator_load_rom(emulator, options.rom);

    if (status != EMULATOR_OK) {
        uint8_t cartridge_type;

        fprintf(
            stderr,
            "Failed to load ROM %s: %s",
            options.rom,
            emulator_status_string(status)
        );

        if (emulator_get_unsupported_cartridge_type(
            emulator,
            &cartridge_type
        )) {
            fprintf(stderr, ", header type 0x%02X", (unsigned)cartridge_type);
        }

        fputc('\n', stderr);

        emulator_destroy(emulator);
        return 1;
    }

    if (emulator_requires_cgb(emulator) && !emulator_is_cgb(emulator)) {
        fprintf(stderr, "Warning: %s needs a Game Boy Color and may not work\n",
                options.rom);
    }

    status = emulator_run_cycles(emulator, options.max_cycles);

    int exit_code = 0;

    if (status == EMULATOR_STALLED) {
        fprintf(
            stderr,
            "Stopped after %llu cycles: %s\n",
            (unsigned long long)emulator_cycles(emulator),
            emulator_status_string(status)
        );
    } else if (status != EMULATOR_OK) {
        EmulatorFault fault;

        fprintf(
            stderr,
            "Emulation failed after %llu cycles: %s",
            (unsigned long long)emulator_cycles(emulator),
            emulator_status_string(status)
        );

        if (emulator_get_fault(emulator, &fault)) {
            fprintf(
                stderr,
                " 0x%02X at PC=0x%04X",
                (unsigned)fault.opcode,
                (unsigned)fault.pc
            );
        }

        fputc('\n', stderr);
        exit_code = 1;
    }

    emulator_destroy(emulator);

    return exit_code;
}
