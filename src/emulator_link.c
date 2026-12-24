#include "emulator_internal.h"

/*
 * The link cable, seen from a whole console. serial.c shifts the bits; here a
 * console gets something at the other end of its cable, and two of them run
 * side by side.
 */

void emulator_set_link(
    Emulator *emulator,
    EmulatorLinkFn link,
    void *context
)
{
    if (emulator == NULL) {
        return;
    }

    serial_set_link(&emulator->serial, link, context);
}

bool emulator_link_clock(Emulator *emulator, bool bit)
{
    return emulator != NULL && serial_clock(&emulator->serial, bit);
}

uint64_t emulator_transfer_cycles_left(const Emulator *emulator)
{
    if (emulator == NULL) {
        return 0;
    }

    return speed_real_cycles(
        emulator->speed.doubled,
        serial_cycles_left(&emulator->serial, emulator->timer.divider)
    );
}

static bool link_to_emulator(void *context, bool bit)
{
    return emulator_link_clock(context, bit);
}

EmulatorStatus emulator_run_linked(Emulator *a, Emulator *b, uint64_t cycles)
{
    if (a == NULL || b == NULL || a == b) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    if (a->cartridge.rom == NULL || b->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    Serial *ports[] = { &a->serial, &b->serial };
    SerialLinkFn links[] = { a->serial.link, b->serial.link };
    void *contexts[] = { a->serial.link_context, b->serial.link_context };
    uint64_t start_a = a->cycles;
    uint64_t start_b = b->cycles;

    emulator_set_link(a, link_to_emulator, b);
    emulator_set_link(b, link_to_emulator, a);
    atomic_store(&a->running, true);
    atomic_store(&b->running, true);

    while (!atomic_load(&a->stop_requested) &&
           !atomic_load(&b->stop_requested)) {
        uint64_t done_a = a->cycles - start_a;
        uint64_t done_b = b->cycles - start_b;

        /* The one behind goes next, so they are never a step apart. A locked
         * CPU is all that can go wrong in one, and its machine goes on. */
        if (done_a <= done_b) {
            if (done_a >= cycles) {
                break;
            }
            emulator_step(a);
        } else {
            if (done_b >= cycles) {
                break;
            }
            emulator_step(b);
        }
    }

    for (size_t i = 0; i < 2; i++) {
        serial_set_link(ports[i], links[i], contexts[i]);
    }

    atomic_store(&a->running, false);
    atomic_store(&b->running, false);
    atomic_store(&a->stop_requested, false);
    atomic_store(&b->stop_requested, false);

    return EMULATOR_OK;
}
