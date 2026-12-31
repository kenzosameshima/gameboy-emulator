#include <stdlib.h>
#include <string.h>

#include "emulator_internal.h"


/*
 * Going back to normal speed costs the PPU a dot: from then on it is one dot
 * later against the CPU than the time that has passed gives. AGE's spsw-mode0,
 * verified on CGB B, C and E, needs it, and so do 14 of gambatte's speedchange
 * ROMs; gambatte moves its PPU by a cycle in the same place. That happens in
 * the first M-cycle of the pause. A switch without a pause does not lose it,
 * which is assumed.
 */
static CpuCycles emulator_dots_lost(const Emulator *emulator)
{
    return !emulator->speed.doubled &&
           emulator->cpu.speed_switch_wait == CPU_SPEED_SWITCH_MCYCLES;
}

/*
 * Advances every machine component that runs off the CPU clock, so new
 * components only need to be added here.
 *
 * `cycles` are of the CPU's clock. The timer, serial and the DMA count those;
 * the others, and emulator_cycles(), go by real time, which is half as much in
 * double speed. `switching` is true in the pause a speed switch makes.
 */
static inline void emulator_advance(
    Emulator *emulator,
    CpuCycles cycles,
    bool doubled,
    bool switching
)
{
    CpuCycles real = speed_real_cycles(doubled, cycles);

    emulator->cycles += real;

    /* The counter bits that fell this M-cycle, by counting or by a DIV write
     * the CPU made just before the tick, clock serial and the APU. */
    timer_step(&emulator->timer, cycles);
    CounterEdges fell = timer_take_falling_edges(&emulator->timer);
    serial_step(&emulator->serial, fell);

    /* A channel that moves on at the end of the M-cycle is heard from the
     * next one, so the output takes the mix before the APU steps. */
    audio_output_step(&emulator->audio_output, real);
    apu_step(&emulator->apu, real, speed_apu_edges(doubled, fell));

    /* OAM DMA stands still while the speed changes and in HALT (TCAGBD 3.8;
     * SameBoy). The first M-cycle of a HALT still copies a byte: gambatte's
     * oamdma/oamdmasrc80_halt_* and oamdma_late_halt_stat_*, checked on a DMG
     * and on a CPU CGB C, pass only with that. */
    if (switching || cpu_is_deep_in_halt(&emulator->cpu)) {
        dma_pause(&emulator->dma);
    } else {
        dma_step(&emulator->dma, cycles);
    }

    ppu_step(&emulator->ppu,
             switching ? real - emulator_dots_lost(emulator) : real);
    cartridge_step(&emulator->cartridge, real);
}

/*
 * Called by the CPU after each M-cycle it consumes. Only CGB mode has a speed
 * switch; the others have a handler of their own without it, since this runs a
 * million times a second.
 */
static void emulator_tick(void *context, CpuCycles cycles)
{
    emulator_advance(context, cycles, false, false);
}

/*
 * The VRAM DMA's transfer, with the CPU standing still and everything else
 * running on. A block of 16 bytes takes 32 real T-cycles at either speed (Pan
 * Docs), so 8 or 16 M-cycles, and the transfer one M-cycle of the CPU besides:
 * mealybug's hdma_timing-C measures that with DIV at both speeds, and SameBoy
 * and gambatte count the same. That it comes before the first byte is assumed.
 * It is not there when the CPU had read the opcode before a HALT or the pause of
 * a speed switch (gambatte's hdma_late_m3halt_m2unhalt_ly_*_3 and
 * hdma_late_m3speedchange_tima_*_ds_3 and 4).
 */
static void emulator_run_hdma(Emulator *emulator)
{
    bool doubled = emulator->speed.doubled;
    unsigned bytes = doubled ? 1 : 2;       /* in an M-cycle */

    if (!emulator->cpu.opcode_fetched) {
        emulator_advance(emulator, CYCLES_PER_MCYCLE, doubled, false);
    }

    do {
        for (unsigned i = 0; i < HDMA_BLOCK_SIZE; i += bytes) {
            hdma_copy(&emulator->hdma, bytes);
            emulator_advance(emulator, CYCLES_PER_MCYCLE, doubled, false);
        }
    } while (hdma_finish_block(&emulator->hdma));

    /* Only requests of the CPU's own M-cycle, still to come, are late. */
    emulator->interrupts.late = 0;
}

/*
 * The VRAM DMA stops the CPU here, by not returning until the bytes are moved:
 * the CPU's M-cycle just lasts longer, and the CPU knows nothing of it. It is
 * done in the M-cycle that fetches an opcode and before the time of that cycle
 * passes, so between the fetch of one instruction and all it does, where
 * SameBoy and gambatte have it. In an interrupt dispatch it is the first M-cycle
 * too, before PC is pushed (gambatte's hdma_vs_* and late_hdma_vs_* in
 * irq_precedence, where the pushed bytes are in the block's source).
 *
 * The DMA looks at the PPU as an M-cycle ends, so the CPU's access in the next
 * one is too late to stop a block (gambatte's hdma_late_disable_2 and the
 * like), and once more in the fetch, which may be the first cycle after a HALT.
 */
static void emulator_tick_cgb(void *context, CpuCycles cycles)
{
    Emulator *emulator = context;

    if (cpu_is_fetching_opcode(&emulator->cpu)) {
        hdma_step(&emulator->hdma);

        if (hdma_request(&emulator->hdma) != HDMA_REQUEST_NONE) {
            emulator_run_hdma(emulator);
        }
    }

    emulator_advance(emulator, cycles, emulator->speed.doubled,
                     emulator->cpu.speed_switch_wait != 0);

    if (!cpu_is_waiting(&emulator->cpu)) {
        hdma_step(&emulator->hdma);
    }
}

/* The boot ROM leaves the cartridge's logo in VRAM. */
static void emulator_load_boot_tiles(Emulator *emulator)
{
    uint8_t logo[PPU_LOGO_SIZE];

    for (unsigned i = 0; i < PPU_LOGO_SIZE; i++) {
        logo[i] = emulator->cartridge.rom == NULL
            ? 0
            : cartridge_read(&emulator->cartridge, (uint16_t)(0x0104 + i));
    }

    ppu_load_boot_tiles(&emulator->ppu, logo);
}

/* The machine the wanted model gives with the loaded ROM. */
static HardwareMode emulator_choose_hardware(const Emulator *emulator)
{
    bool made_for_cgb = emulator->cartridge.supports_cgb;

    if (emulator->model == EMULATOR_MODEL_DMG ||
        (emulator->model == EMULATOR_MODEL_AUTO && !made_for_cgb)) {
        return HARDWARE_DMG;
    }

    return made_for_cgb ? HARDWARE_CGB : HARDWARE_CGB_COMPATIBILITY;
}

/*
 * Starts a new machine execution state on the console in `hardware`. Does not
 * touch the cartridge, the serial output callback or the audio sample rate.
 */
static void emulator_reset(Emulator *emulator)
{
    memory_init(&emulator->memory, &emulator->hardware);
    interrupts_init(&emulator->interrupts);

    /* The boot ROM leaves with the first VBlank still pending. */
    interrupts_request(&emulator->interrupts, INTERRUPT_VBLANK);
    emulator->interrupts.all_late = hardware_is_cgb(emulator->hardware);

    timer_init(&emulator->timer, &emulator->interrupts);
    timer_power_on(&emulator->timer);
    ppu_init(
        &emulator->ppu,
        &emulator->interrupts,
        &emulator->hardware,
        &emulator->speed
    );
    ppu_enter_boot_phase(&emulator->ppu);
    emulator_load_boot_tiles(emulator);
    dma_init(&emulator->dma, &emulator->bus, &emulator->ppu);
    joypad_init(&emulator->joypad, &emulator->interrupts);
    apu_init(&emulator->apu, &emulator->hardware, &emulator->speed);
    audio_output_reset(&emulator->audio_output);
    serial_reset(&emulator->serial);
    speed_init(&emulator->speed, &emulator->hardware);
    hdma_init(&emulator->hdma, &emulator->bus, &emulator->ppu,
              &emulator->hardware);
    cpu_init(&emulator->cpu, &emulator->bus, &emulator->interrupts);
    cpu_set_tick_handler(
        &emulator->cpu,
        hardware_in_cgb_mode(emulator->hardware) ? emulator_tick_cgb
                                                 : emulator_tick,
        emulator
    );

    /* The components start as the DMG's boot ROM leaves them. */
    if (hardware_is_cgb(emulator->hardware)) {
        emulator_apply_cgb_boot_state(emulator);
    } else {
        ppu_load_boot_map(&emulator->ppu);
    }

    emulator->cycles = 0;
    atomic_store(&emulator->running, false);
    atomic_store(&emulator->stop_requested, false);
}


Emulator *emulator_create(void)
{
    Emulator *emulator = malloc(sizeof(Emulator));

    if (emulator == NULL) {
        return NULL;
    }

    /*
     * Initialize components.
     *
     * The Emulator owns all components, while the Bus
     * only keeps references to them.
     */
    atomic_init(&emulator->running, false);
    atomic_init(&emulator->stop_requested, false);
    emulator->unsupported_cartridge = false;
    emulator->unsupported_cartridge_type = 0;
    emulator->model = EMULATOR_MODEL_AUTO;
    emulator->boot_buttons = 0;
    emulator->hardware = HARDWARE_DMG;
    cartridge_init(&emulator->cartridge);
    interrupts_init(&emulator->interrupts);
    serial_init(&emulator->serial, &emulator->interrupts,
                &emulator->hardware);
    audio_output_init(&emulator->audio_output, &emulator->apu);

    bus_init(
        &emulator->bus,
        &emulator->cartridge,
        &emulator->memory,
        &emulator->interrupts,
        &emulator->timer,
        &emulator->serial,
        &emulator->ppu,
        &emulator->dma,
        &emulator->joypad,
        &emulator->apu,
        &emulator->speed,
        &emulator->hdma,
        &emulator->hardware
    );

    emulator_reset(emulator);

    return emulator;
}


EmulatorStatus emulator_load_rom(
    Emulator *emulator,
    const char *path
)
{
    if (emulator == NULL || path == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    emulator->unsupported_cartridge = false;

    switch (cartridge_load(
        &emulator->cartridge,
        path,
        &emulator->unsupported_cartridge_type
    )) {
        case CARTRIDGE_LOAD_OK:
            break;

        case CARTRIDGE_LOAD_INVALID_ARGUMENT:
            return EMULATOR_ERROR_INVALID_ARGUMENT;

        case CARTRIDGE_LOAD_OUT_OF_MEMORY:
            return EMULATOR_ERROR_OUT_OF_MEMORY;

        case CARTRIDGE_LOAD_UNSUPPORTED_TYPE:
            emulator->unsupported_cartridge = true;
            return EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE;

        case CARTRIDGE_LOAD_IO_ERROR:
            return EMULATOR_ERROR_ROM_LOAD_FAILED;
    }

    /* Loading a ROM starts a new machine execution state. */
    emulator->hardware = emulator_choose_hardware(emulator);
    emulator_reset(emulator);

    return EMULATOR_OK;
}

EmulatorStatus emulator_step(Emulator *emulator)
{
    if (emulator == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    if (emulator->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    /* The CPU ticks the other components as it consumes M-cycles. */
    cpu_step(&emulator->cpu);

    if (emulator->cpu.step_status == CPU_STEP_LOCKED) {
        return EMULATOR_ERROR_ILLEGAL_OPCODE;
    }

    return EMULATOR_OK;
}


EmulatorStatus emulator_run_cycles(Emulator *emulator, uint64_t cycles)
{
    if (emulator == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    if (emulator->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    uint64_t start = emulator->cycles;
    EmulatorStatus status = EMULATOR_OK;

    atomic_store(&emulator->running, true);

    while (!atomic_load(&emulator->stop_requested) &&
           emulator->cycles - start < cycles) {
        status = emulator_step(emulator);

        if (status != EMULATOR_OK) {
            break;
        }

        if (emulator_is_stalled(emulator)) {
            status = EMULATOR_STALLED;
            break;
        }
    }

    /* The run that observed a stop request consumes it. */
    atomic_store(&emulator->running, false);
    atomic_store(&emulator->stop_requested, false);

    return status;
}


EmulatorStatus emulator_run_frame(Emulator *emulator)
{
    if (emulator == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }
    if (emulator->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    uint64_t start = emulator->cycles;
    uint64_t frame = emulator->ppu.frames;
    EmulatorStatus status = EMULATOR_OK;

    atomic_store(&emulator->running, true);
    while (!atomic_load(&emulator->stop_requested) &&
           emulator->ppu.frames == frame) {
        if ((emulator->ppu.lcdc & PPU_LCDC_LCD_ENABLE) == 0 &&
            emulator->cycles - start >= 70224) {
            break;
        }
        /* The only error a step has is a locked CPU, for which the rest of the
         * machine goes on as for a stalled one. */
        status = emulator_step(emulator);
    }
    if (status == EMULATOR_OK && emulator->cycles != start &&
        emulator_is_stalled(emulator)) {
        status = EMULATOR_STALLED;
    }
    atomic_store(&emulator->running, false);
    atomic_store(&emulator->stop_requested, false);
    return status;
}


EmulatorStatus emulator_run(Emulator *emulator)
{
    return emulator_run_cycles(emulator, UINT64_MAX);
}


void emulator_stop(Emulator *emulator)
{
    if (emulator == NULL) {
        return;
    }

    atomic_store(&emulator->stop_requested, true);
    atomic_store(&emulator->running, false);
}


bool emulator_is_running(const Emulator *emulator)
{
    if (emulator == NULL) {
        return false;
    }

    return atomic_load(&emulator->running);
}


bool emulator_is_stalled(const Emulator *emulator)
{
    if (emulator == NULL) {
        return false;
    }

    return cpu_is_stalled(&emulator->cpu);
}


uint64_t emulator_cycles(const Emulator *emulator)
{
    if (emulator == NULL) {
        return 0;
    }

    return emulator->cycles;
}


void emulator_set_buttons(Emulator *emulator, uint8_t pressed)
{
    if (emulator == NULL) {
        return;
    }

    joypad_set_pressed(&emulator->joypad, pressed);
}


bool emulator_has_tilt_sensor(const Emulator *emulator)
{
    return emulator != NULL && cartridge_has_tilt_sensor(&emulator->cartridge);
}


void emulator_set_tilt(Emulator *emulator, double x, double y)
{
    if (emulator == NULL) {
        return;
    }

    cartridge_set_tilt(&emulator->cartridge, x, y);
}


const uint16_t *emulator_framebuffer(const Emulator *emulator)
{
    return emulator == NULL ? NULL : emulator->ppu.framebuffer;
}


uint64_t emulator_frame_count(const Emulator *emulator)
{
    return emulator == NULL ? 0 : emulator->ppu.frames;
}


void emulator_set_audio_sample_rate(Emulator *emulator, unsigned rate)
{
    if (emulator == NULL) {
        return;
    }

    audio_output_set_rate(&emulator->audio_output, rate);
}


size_t emulator_take_audio(
    Emulator *emulator,
    int16_t *out,
    size_t max_frames
)
{
    if (emulator == NULL || out == NULL) {
        return 0;
    }

    return audio_output_take(&emulator->audio_output, out, max_frames);
}


bool emulator_get_fault(const Emulator *emulator, EmulatorFault *fault)
{
    if (emulator == NULL || fault == NULL ||
        emulator->cpu.step_status != CPU_STEP_LOCKED) {
        return false;
    }

    fault->pc = emulator->cpu.fault_pc;
    fault->opcode = emulator->cpu.fault_opcode;

    return true;
}


bool emulator_get_unsupported_cartridge_type(
    const Emulator *emulator,
    uint8_t *type
)
{
    if (emulator == NULL || type == NULL || !emulator->unsupported_cartridge) {
        return false;
    }

    *type = emulator->unsupported_cartridge_type;

    return true;
}


/* Maps a battery save result to the emulator status. */
static EmulatorStatus emulator_save_status(CartridgeSaveStatus status)
{
    switch (status) {
        case CARTRIDGE_SAVE_OK:
            return EMULATOR_OK;

        case CARTRIDGE_SAVE_NOT_BATTERY_BACKED:
            return EMULATOR_ERROR_NOT_BATTERY_BACKED;

        case CARTRIDGE_SAVE_NO_FILE:
            return EMULATOR_NO_SAVE_FILE;

        case CARTRIDGE_SAVE_BAD_SIZE:
            return EMULATOR_ERROR_SAVE_SIZE;

        case CARTRIDGE_SAVE_IO_ERROR:
            break;
    }

    return EMULATOR_ERROR_SAVE_IO;
}


void emulator_set_model(Emulator *emulator, EmulatorModel model)
{
    if (emulator == NULL) {
        return;
    }

    emulator->model = model;
}


void emulator_set_boot_buttons(Emulator *emulator, uint8_t pressed)
{
    if (emulator == NULL) {
        return;
    }

    emulator->boot_buttons = pressed;
}


bool emulator_model_from_name(const char *name, EmulatorModel *model)
{
    static const struct {
        const char *name;
        EmulatorModel model;
    } models[] = {
        { "auto", EMULATOR_MODEL_AUTO },
        { "dmg", EMULATOR_MODEL_DMG },
        { "cgb", EMULATOR_MODEL_CGB }
    };

    if (name == NULL || model == NULL) {
        return false;
    }

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        if (strcmp(name, models[i].name) == 0) {
            *model = models[i].model;
            return true;
        }
    }

    return false;
}


bool emulator_is_cgb(const Emulator *emulator)
{
    return emulator != NULL && hardware_is_cgb(emulator->hardware);
}


bool emulator_requires_cgb(const Emulator *emulator)
{
    return emulator != NULL && emulator->cartridge.rom != NULL &&
           emulator->cartridge.requires_cgb;
}

bool emulator_has_battery(const Emulator *emulator)
{
    return emulator != NULL && emulator->cartridge.rom != NULL &&
           emulator->cartridge.has_battery;
}


bool emulator_has_rumble(const Emulator *emulator)
{
    return emulator != NULL && cartridge_has_rumble(&emulator->cartridge);
}


uint16_t emulator_take_rumble(Emulator *emulator)
{
    return emulator == NULL ? 0 : cartridge_take_rumble(&emulator->cartridge);
}


bool emulator_take_tone(Emulator *emulator)
{
    return emulator != NULL && cartridge_take_tone(&emulator->cartridge);
}


void emulator_set_infrared_light(Emulator *emulator, bool light)
{
    if (emulator != NULL) {
        cartridge_set_infrared_light(&emulator->cartridge, light);
    }
}


bool emulator_infrared_led(const Emulator *emulator)
{
    return emulator != NULL && cartridge_infrared_led(&emulator->cartridge);
}


EmulatorStatus emulator_save_battery(
    const Emulator *emulator,
    const char *path,
    uint64_t unix_time
)
{
    if (emulator == NULL || path == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    if (emulator->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    return emulator_save_status(
        cartridge_save_battery(&emulator->cartridge, path, unix_time)
    );
}


EmulatorStatus emulator_load_battery(
    Emulator *emulator,
    const char *path,
    uint64_t unix_time
)
{
    if (emulator == NULL || path == NULL) {
        return EMULATOR_ERROR_INVALID_ARGUMENT;
    }

    if (emulator->cartridge.rom == NULL) {
        return EMULATOR_ERROR_NO_ROM;
    }

    return emulator_save_status(
        cartridge_load_battery(&emulator->cartridge, path, unix_time)
    );
}


const char *emulator_status_string(EmulatorStatus status)
{
    switch (status) {
        case EMULATOR_OK:
            return "ok";

        case EMULATOR_ERROR_INVALID_ARGUMENT:
            return "invalid argument";

        case EMULATOR_ERROR_NO_ROM:
            return "no ROM loaded";

        case EMULATOR_ERROR_ROM_LOAD_FAILED:
            return "ROM file could not be read or is empty";

        case EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE:
            return "unsupported cartridge type (supported: ROM-only, MBC1, MBC2, MBC3, MBC5, MBC7, HuC1, HuC3)";

        case EMULATOR_ERROR_OUT_OF_MEMORY:
            return "out of memory";

        case EMULATOR_ERROR_ILLEGAL_OPCODE:
            return "undefined opcode";

        case EMULATOR_STALLED:
            return "CPU halted with no possible wake-up source";

        case EMULATOR_NO_SAVE_FILE:
            return "no save file yet";

        case EMULATOR_ERROR_NOT_BATTERY_BACKED:
            return "the cartridge has no battery";

        case EMULATOR_ERROR_SAVE_IO:
            return "the save file could not be read or written";

        case EMULATOR_ERROR_SAVE_SIZE:
            return "the save file is not the size this cartridge saves";

        case EMULATOR_ERROR_STATE_WRONG_ROM:
            return "the save state was made with another ROM";

        case EMULATOR_ERROR_STATE_INVALID:
            return "the save state is damaged or in an unsupported version";

        case EMULATOR_ERROR_STATE_WRONG_MODEL:
            return "the save state was made on another Game Boy model";
    }

    return "unknown status";
}


void emulator_set_serial_output(
    Emulator *emulator,
    EmulatorSerialFn output,
    void *context
)
{
    if (emulator == NULL) {
        return;
    }

    serial_set_output(&emulator->serial, output, context);
}


void emulator_destroy(Emulator *emulator)
{
    if (emulator == NULL) {
        return;
    }

    atomic_store(&emulator->running, false);

    cartridge_destroy(&emulator->cartridge);

    free(emulator);
}
