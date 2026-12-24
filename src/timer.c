#include <timer.h>

#include <interrupts.h>

enum {
    TIMER_BOOT_DIVIDER = 0xABCC,
    TIMER_RELOAD_DELAY_CYCLES = 4
};

static uint8_t timer_selected_bit(const Timer *timer)
{
    switch (timer->tac & TIMER_TAC_FREQUENCY_MASK) {
        case 0:
            return 9;

        case 1:
            return 3;

        case 2:
            return 5;

        default:
            return 7;
    }
}

static bool timer_signal(const Timer *timer)
{
    if ((timer->tac & TIMER_TAC_ENABLE) == 0) {
        return false;
    }

    uint8_t bit = timer_selected_bit(timer);
    uint16_t mask = (uint16_t)(1U << bit);

    return (timer->divider & mask) != 0;
}

static void timer_increment_tima(Timer *timer)
{
    if (timer->reload_pending) {
        return;
    }

    if (timer->tima == 0xFF) {
        timer->tima = 0;
        timer->reload_pending = true;
        timer->reload_delay = TIMER_RELOAD_DELAY_CYCLES;
        return;
    }

    timer->tima++;
}

/* Counting and DIV writes change the counter through here, so their falls
 * are recorded. The resets set it directly and clear the record. */
static void timer_set_divider(Timer *timer, uint16_t divider)
{
    timer->falling_edges =
        (CounterEdges)(timer->falling_edges | (timer->divider & ~divider));
    timer->divider = divider;
}

void timer_init(Timer *timer, InterruptRegisters *interrupts)
{
    timer->divider = 0;
    timer->tima = 0;
    timer->tma = 0;
    timer->tac = 0;
    timer->reload_pending = false;
    timer->reload_delay = 0;
    timer->reload_hold = 0;
    timer->falling_edges = 0;
    timer->interrupts = interrupts;
}

void timer_power_on(Timer *timer)
{
    timer->divider = TIMER_BOOT_DIVIDER;
    timer->falling_edges = 0;
}

static void timer_advance_reload(Timer *timer)
{
    if (timer->reload_hold != 0) {
        timer->reload_hold--;
    }

    if (!timer->reload_pending) {
        return;
    }

    timer->reload_delay--;

    if (timer->reload_delay == 0) {
        timer->tima = timer->tma;
        interrupts_request_from_counter(timer->interrupts, INTERRUPT_TIMER);
        timer->reload_pending = false;
        timer->reload_hold = TIMER_RELOAD_DELAY_CYCLES;
    }
}

uint8_t timer_read(const Timer *timer, uint16_t address)
{
    switch (address) {
        case TIMER_DIV_ADDRESS:
            return (uint8_t)(timer->divider >> 8);

        case TIMER_TIMA_ADDRESS:
            return timer->tima;

        case TIMER_TMA_ADDRESS:
            return timer->tma;

        case TIMER_TAC_ADDRESS:
            /* The unused bits read as 1. */
            return (uint8_t)(timer->tac | 0xF8);

        default:
            return 0xFF;
    }
}

void timer_write(Timer *timer, uint16_t address, uint8_t value)
{
    switch (address) {
        case TIMER_DIV_ADDRESS:
            {
                bool old_signal = timer_signal(timer);
                timer_set_divider(timer, 0);

                if (old_signal && !timer_signal(timer)) {
                    timer_increment_tima(timer);
                }
            }
            break;

        case TIMER_TIMA_ADDRESS:
            /* Ignored in the M-cycle right after the reload. */
            if (timer->reload_hold != 0) {
                break;
            }

            if (!timer->reload_pending ||
                timer->reload_delay == TIMER_RELOAD_DELAY_CYCLES) {
                timer->tima = value;

                if (timer->reload_pending) {
                    timer->reload_pending = false;
                    timer->reload_delay = 0;
                }
            }
            break;

        case TIMER_TMA_ADDRESS:
            timer->tma = value;

            /* The reload is still copying TMA, so the new value lands too. */
            if (timer->reload_hold != 0) {
                timer->tima = value;
            }
            break;

        case TIMER_TAC_ADDRESS:
            {
                bool old_signal = timer_signal(timer);
                timer->tac = (uint8_t)(value & TIMER_TAC_VALID_MASK);

                if (old_signal && !timer_signal(timer)) {
                    timer_increment_tima(timer);
                }
            }
            break;

        default:
            break;
    }
}

void timer_switch_speed(Timer *timer)
{
    uint16_t earlier = (uint16_t)(timer->divider - CYCLES_PER_MCYCLE);

    timer->divider &= (uint16_t)(earlier | 0x00FF);
    timer_write(timer, TIMER_DIV_ADDRESS, 0);
}

void timer_step(Timer *timer, CpuCycles cycles)
{
    for (CpuCycles cycle = 0; cycle < cycles; cycle++) {
        timer_advance_reload(timer);

        bool old_signal = timer_signal(timer);
        timer_set_divider(timer, (uint16_t)(timer->divider + 1));

        if (old_signal && !timer_signal(timer)) {
            timer_increment_tima(timer);
        }
    }
}

CounterEdges timer_take_falling_edges(Timer *timer)
{
    CounterEdges edges = timer->falling_edges;

    timer->falling_edges = 0;

    return edges;
}

void timer_sync_state(Timer *timer, StateIo *io)
{
    state_u16(io, &timer->divider);
    state_u8(io, &timer->tima);
    state_u8(io, &timer->tma);
    state_u8(io, &timer->tac);
    state_require(io, timer->tac <= TIMER_TAC_VALID_MASK);

    /* The delay runs from TIMER_RELOAD_DELAY_CYCLES to 1 while the reload is
     * pending, and is 0 otherwise. */
    state_bool(io, &timer->reload_pending);
    state_u8(io, &timer->reload_delay);
    state_require(io, timer->reload_delay <= TIMER_RELOAD_DELAY_CYCLES);
    state_require(io, timer->reload_pending == (timer->reload_delay != 0));
    state_u8(io, &timer->reload_hold);
    state_require(io, timer->reload_hold <= TIMER_RELOAD_DELAY_CYCLES);

    state_u16(io, &timer->falling_edges);
}
