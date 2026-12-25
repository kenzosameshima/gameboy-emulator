#include <stddef.h>

#include <serial.h>

enum {
    /* The internal clock turns over on each fall of this system counter bit. */
    SERIAL_CLOCK_BIT = 0x0080,
    SERIAL_FAST_CLOCK_BIT = 0x0004
};

/*
 * The bits of SC that exist; the rest read 1. The clock speed bit is there in
 * CGB mode only (Pan Docs, "Serial Data Transfer"; SameBoy, Core/memory.c). In
 * compatibility mode SC reads 7E on a real console (Mooneye misc/boot_hwio-C),
 * as on a DMG. In CGB mode this gives 7C after the boot ROM. Pan Docs' table of
 * power-up values says 7F, which would have bit 0 set as well; no test ROM at
 * hand settles it.
 */
static uint8_t serial_control_bits(const Serial *serial)
{
    return (uint8_t)(SERIAL_SC_START | SERIAL_SC_INTERNAL_CLOCK |
                     (hardware_in_cgb_mode(*serial->hardware)
                          ? SERIAL_SC_FAST_CLOCK : 0));
}

void serial_reset(Serial *serial)
{
    serial->sb = 0;
    serial->sc = 0;
    serial->transferring = false;
    serial->edges_remaining = 0;
}

void serial_init(
    Serial *serial,
    InterruptRegisters *interrupts,
    const HardwareMode *hardware
)
{
    serial_reset(serial);
    serial->interrupts = interrupts;
    serial->hardware = hardware;
    serial->output = NULL;
    serial->output_context = NULL;
    serial->link = NULL;
    serial->link_context = NULL;
}

void serial_set_output(Serial *serial, SerialOutputFn output, void *context)
{
    serial->output = output;
    serial->output_context = context;
}

void serial_set_link(Serial *serial, SerialLinkFn link, void *context)
{
    serial->link = link;
    serial->link_context = context;
}

uint8_t serial_read(const Serial *serial, uint16_t address)
{
    switch (address) {
        case SERIAL_SB_ADDRESS:
            return serial->sb;

        case SERIAL_SC_ADDRESS:
            return (uint8_t)(serial->sc |
                             (uint8_t)~serial_control_bits(serial));

        default:
            return 0xFF;
    }
}

void serial_write(Serial *serial, uint16_t address, uint8_t value)
{
    switch (address) {
        case SERIAL_SB_ADDRESS:
            serial->sb = value;
            break;

        case SERIAL_SC_ADDRESS:
            serial->sc = (uint8_t)(value & serial_control_bits(serial));

            if ((serial->sc & SERIAL_SC_START) == 0) {
                serial->transferring = false;
                break;
            }

            serial->transferring =
                (serial->sc & SERIAL_SC_INTERNAL_CLOCK) != 0;
            serial->edges_remaining = SERIAL_CLOCK_EDGES;

            if (serial->transferring && serial->output != NULL) {
                serial->output(serial->output_context, serial->sb);
            }
            break;

        default:
            break;
    }
}

/* The counter bit that clocks. Bit 1 of SC is never set where it does not
 * exist. */
static CounterEdges serial_clock_bit(const Serial *serial)
{
    return (serial->sc & SERIAL_SC_FAST_CLOCK) != 0
        ? SERIAL_FAST_CLOCK_BIT : SERIAL_CLOCK_BIT;
}

/* Gives the highest bit away and takes `bit` in at the other end. */
static void serial_shift(Serial *serial, bool bit)
{
    serial->sb = (uint8_t)(serial->sb << 1 | (bit ? 1 : 0));
}

bool serial_clock(Serial *serial, bool bit)
{
    if ((serial->sc & SERIAL_SC_START) == 0) {
        return false;
    }

    if ((serial->sc & SERIAL_SC_INTERNAL_CLOCK) != 0) {
        return true;
    }

    bool out = (serial->sb & 0x80) != 0;

    serial_shift(serial, bit);

    if (serial->edges_remaining > 2) {
        serial->edges_remaining = (uint8_t)(serial->edges_remaining - 2);
        return out;
    }

    serial->edges_remaining = 0;
    serial->sc = (uint8_t)(serial->sc & ~SERIAL_SC_START);
    interrupts_request(serial->interrupts, INTERRUPT_SERIAL);

    return out;
}

CpuCycles serial_cycles_left(const Serial *serial, uint16_t counter)
{
    if (!serial->transferring) {
        return 0;
    }

    /* The bit falls when it and those below it wrap. */
    CpuCycles period = 2u * serial_clock_bit(serial);
    CpuCycles first = period - (counter & (period - 1));

    return first + (serial->edges_remaining - 1u) * period;
}

void serial_step(Serial *serial, CounterEdges fell)
{
    if (!serial->transferring || (fell & serial_clock_bit(serial)) == 0) {
        return;
    }

    serial->edges_remaining--;

    /* A bit moves as the clock goes back to where it began. */
    if (serial->edges_remaining % 2 != 0) {
        return;
    }

    serial_shift(serial, serial->link == NULL ||
                 serial->link(serial->link_context, (serial->sb & 0x80) != 0));

    if (serial->edges_remaining != 0) {
        return;
    }

    serial->transferring = false;
    serial->sc = (uint8_t)(serial->sc & ~SERIAL_SC_START);
    interrupts_request_from_counter(serial->interrupts, INTERRUPT_SERIAL);
}

void serial_sync_state(Serial *serial, StateIo *io)
{
    state_u8(io, &serial->sb);
    state_u8(io, &serial->sc);
    state_require(io, (serial->sc & ~serial_control_bits(serial)) == 0);
    state_bool(io, &serial->transferring);
    state_u8(io, &serial->edges_remaining);
    state_require(io, serial->edges_remaining <= SERIAL_CLOCK_EDGES);
    state_require(io, !serial->transferring || serial->edges_remaining != 0);
}
