#include <speed.h>

enum {
    KEY1_ARMED = 0x01,
    KEY1_DOUBLED = 0x80,
    KEY1_UNUSED_BITS = 0x7E,
    KEY1_ABSENT = 0xFF
};

void speed_init(SpeedSwitch *speed, const HardwareMode *hardware)
{
    speed->doubled = false;
    speed->armed = false;
    speed->hardware = hardware;
}

/*
 * The unused bits read 1: Pan Docs gives 7E as the value after the boot ROM,
 * and SameBoy (Core/memory.c) and TCAGBD (3.7) say the same. Both also have
 * FF outside CGB mode.
 */
uint8_t speed_read(const SpeedSwitch *speed)
{
    if (!hardware_in_cgb_mode(*speed->hardware)) {
        return KEY1_ABSENT;
    }

    return (uint8_t)(KEY1_UNUSED_BITS |
                     (speed->doubled ? KEY1_DOUBLED : 0) |
                     (speed->armed ? KEY1_ARMED : 0));
}

void speed_write(SpeedSwitch *speed, uint8_t value)
{
    if (hardware_in_cgb_mode(*speed->hardware)) {
        speed->armed = (value & KEY1_ARMED) != 0;
    }
}

void speed_toggle(SpeedSwitch *speed)
{
    speed->doubled = !speed->doubled;
    speed->armed = false;
}

void speed_sync_state(SpeedSwitch *speed, StateIo *io)
{
    bool available = hardware_in_cgb_mode(*speed->hardware);

    state_bool(io, &speed->doubled);
    state_require(io, available || !speed->doubled);
    state_bool(io, &speed->armed);
    state_require(io, available || !speed->armed);
}
