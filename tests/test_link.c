/*
 * The link between two copies of the front end, over the loopback interface:
 * two of them in one process that take turns, and one against a partner made
 * of a bare socket, which can say anything.
 */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET Socket;
#define TEST_NO_SOCKET INVALID_SOCKET
#define close_socket closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int Socket;
#define TEST_NO_SOCKET (-1)
#define close_socket close
#endif

#include "../frontend/link.h"
#include "../src/emulator_internal.h"
#include "link_rom.h"
#include "test_util.h"

static const char *rom_path = "test_link.gb";

/* The links' clock: real time, plus what a test lets pass. */
static uint32_t skipped_ms;

static uint32_t real_ms(void)
{
#ifdef _WIN32
    return (uint32_t)GetTickCount();
#else
    struct timespec now;

    assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (uint32_t)((uint64_t)now.tv_sec * 1000 +
                      (uint64_t)now.tv_nsec / 1000000);
#endif
}

static uint32_t test_clock(void)
{
    return real_ms() + skipped_ms;
}

static Emulator *boot_rom(const uint8_t *rom, EmulatorModel model)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, model);
    test_write_file(rom_path, rom, LINK_ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(remove(rom_path) == 0);

    return emulator;
}

static Emulator *boot(LinkRom kind, EmulatorModel model)
{
    static uint8_t rom[LINK_ROM_SIZE];

    link_rom_build(rom, kind);

    return boot_rom(rom, model);
}

/* A machine that leaves the port to the test. */
static Emulator *boot_idle(void)
{
    static uint8_t rom[LINK_ROM_SIZE];

    rom[0x0100] = 0x18;     /* spin */
    rom[0x0101] = 0xFE;

    return boot_rom(rom, EMULATOR_MODEL_DMG);
}

static Link *open_link(LinkRole role, const char *address, Emulator *emulator)
{
    char error[256] = "";
    Link *link = link_open(LINK_CABLE, role, address, emulator, test_clock, error,
                           sizeof(error));

    if (link == NULL) {
        fprintf(stderr, "link_open: %s\n", error);
    }
    assert(link != NULL);

    return link;
}

static Link *connect_to(const Link *listener, Emulator *emulator)
{
    char address[32];

    snprintf(address, sizeof(address), "127.0.0.1:%u", link_port(listener));

    return open_link(LINK_CONNECT, address, emulator);
}

static bool step_frame(Link *link, uint32_t wait_ms)
{
    EmulatorStatus status = EMULATOR_ERROR_NO_ROM;
    bool done = link_run_frame(link, wait_ms, &status);

    assert(!done || status == EMULATOR_OK);

    return done;
}

static void settle(Link *a, Link *b)
{
    uint32_t start = real_ms();

    while (!link_is_up(a) || !link_is_up(b)) {
        link_idle(a);
        link_idle(b);
        assert(real_ms() - start < 5000);
    }
}

/* Short pulses of light, faster than any network: each one arrives. */
static void test_infrared(void)
{
    static uint8_t rom[LINK_ROM_SIZE];
    static const uint8_t sender[] = {
        0x3E, 0x0E, 0xEA, 0x00, 0x00,       /* the infrared port */
        0x21, 0x00, 0xA0, 0x11, 0x00, 0x00, /* HL its address, DE counts */
        0x36, 0x01, 0x13,                   /* on */
        0x06, 0x0C, 0x05, 0x20, 0xFD,       /* about 200 T-cycles */
        0x36, 0x00, 0x13,                   /* off */
        0x06, 0x0C, 0x05, 0x20, 0xFD,
        0x18, 0xEE
    };
    static const uint8_t receiver[] = {
        0x3E, 0x0E, 0xEA, 0x00, 0x00,
        0x21, 0x00, 0xA0, 0x11, 0x00, 0x00,
        0x06, 0xC0,                         /* B what it saw last: dark */
        0x7E, 0xB8, 0x28, 0xFC,             /* until that changes */
        0x47, 0x13, 0x18, 0xF8              /* DE counts */
    };

    rom[0x0100] = 0xC3;                     /* JP 0150 */
    rom[0x0101] = 0x50;
    rom[0x0102] = 0x01;
    rom[0x0147] = 0xFF;                     /* HuC1 */
    memcpy(rom + 0x0150, receiver, sizeof(receiver));
    Emulator *b = boot_rom(rom, EMULATOR_MODEL_DMG);

    memcpy(rom + 0x0150, sender, sizeof(sender));
    Emulator *a = boot_rom(rom, EMULATOR_MODEL_DMG);

    char error[256] = "";
    char address[32];
    Link *listener = link_open(LINK_INFRARED, LINK_LISTEN, "0", a, test_clock,
                               error, sizeof(error));

    assert(listener != NULL);
    snprintf(address, sizeof(address), "127.0.0.1:%u", link_port(listener));

    Link *caller = link_open(LINK_INFRARED, LINK_CONNECT, address, b,
                             test_clock, error, sizeof(error));

    assert(caller != NULL);
    settle(listener, caller);

    unsigned a_frames = 0;
    unsigned b_frames = 0;
    uint32_t start = real_ms();

    while (a_frames < 10 || b_frames < 10) {
        a_frames += a_frames < 10 && step_frame(listener, 0);
        b_frames += b_frames < 10 && step_frame(caller, 0);
        assert(real_ms() - start < 20000);
    }

    unsigned sent = (unsigned)(a->cpu.registers.d << 8 | a->cpu.registers.e);
    unsigned seen = (unsigned)(b->cpu.registers.d << 8 | b->cpu.registers.e);

    /* The last ones are on their way: 1920 T-cycles, and as much again that
     * the two can be apart. */
    assert(sent > 2500);
    assert(seen <= sent && sent - seen < 25);

    /* A partner that goes takes its light along. */
    link_close(listener);
    emulator_set_infrared_light(b, true);
    link_idle(caller);
    assert(!link_is_up(caller));
    assert(cartridge_read_ram(&b->cartridge, 0xA000) == 0xC0);

    link_close(caller);
    emulator_destroy(a);
    emulator_destroy(b);
}

/* Double-speed light toggles every 4 T-cycles while the receiver runs 2 KiB
 * VRAM DMAs must fit in the light ring without dropping the link. */
static void test_infrared_gdma(void)
{
    uint8_t rom[0x8000];

    memset(rom, 0, sizeof(rom));
    rom[0x0100] = 0xC3;
    rom[0x0101] = 0x50;
    rom[0x0102] = 0x01;
    rom[0x0143] = 0x80;                     /* CGB */
    rom[0x0147] = 0xFF;                     /* HuC1 */

    uint8_t *p = rom + 0x0150;
    static const uint8_t sender_head[] = {
        0x3E, 0x01, 0xE0, 0x4D, 0x10, 0x00, 0x00,
        0x3E, 0x0E, 0xEA, 0x00, 0x00,
        0x21, 0x00, 0xA0,
        0x3E, 0x01,
        0x06, 0x00
    };

    memcpy(p, sender_head, sizeof(sender_head));
    p += sizeof(sender_head);
    for (unsigned i = 0; i < 64; i++) {
        *p++ = 0x77;                        /* LD (HL), A */
        *p++ = 0x70;                        /* LD (HL), B */
    }
    *p++ = 0xC3;
    *p++ = 0x63;
    *p++ = 0x01;
    Emulator *a = boot_rom(rom, EMULATOR_MODEL_CGB);

    memset(rom + 0x0150, 0, 200);
    static const uint8_t receiver[] = {
        0x3E, 0x01, 0xE0, 0x4D, 0x10, 0x00, 0x00,
        0x3E, 0xC0, 0xE0, 0x51,
        0xAF, 0xE0, 0x52,
        0x3E, 0x80, 0xE0, 0x53,
        0xAF, 0xE0, 0x54,
        0x3E, 0x7F, 0xE0, 0x55,
        0x18, 0xEC
    };

    memcpy(rom + 0x0150, receiver, sizeof(receiver));
    Emulator *b = boot_rom(rom, EMULATOR_MODEL_CGB);

    char error[256] = "";
    char address[32];
    Link *listener = link_open(LINK_INFRARED, LINK_LISTEN, "0", a, test_clock,
                               error, sizeof(error));

    assert(listener != NULL);
    snprintf(address, sizeof(address), "127.0.0.1:%u", link_port(listener));

    Link *caller = link_open(LINK_INFRARED, LINK_CONNECT, address, b,
                             test_clock, error, sizeof(error));

    assert(caller != NULL);
    settle(listener, caller);

    unsigned a_frames = 0;
    unsigned b_frames = 0;
    uint32_t start = real_ms();

    while (a_frames < 10 || b_frames < 10) {
        a_frames += a_frames < 10 && step_frame(listener, 1);
        b_frames += b_frames < 10 && step_frame(caller, 1);
        assert(link_is_up(listener) && link_is_up(caller));
        assert(real_ms() - start < 20000);
    }

    link_close(caller);
    link_close(listener);
    emulator_destroy(a);
    emulator_destroy(b);
}

enum { LOGGED = 40 };

/* A game for the 4-player adapter, as they are written: an interrupt keeps the
 * byte that came at C100, loads the reply to it and listens for the next, while
 * the main loop counts in DE. Player `player` (1 to 4) sends two bytes. */
static Emulator *boot_four_player(unsigned player)
{
    static uint8_t rom[LINK_ROM_SIZE];
    static const uint8_t handler[] = {
        0xF5, 0xE5,                         /* PUSH AF, HL */
        0xF0, 0x80, 0x6F,                   /* L = count */
        0x26, 0xC1, 0xF0, 0x01, 0x77,       /* (C100 + L) = SB */
        0x26, 0x03, 0x7E, 0xE0, 0x01,       /* SB = (0300 + L) */
        0x7D, 0x3C, 0xE0, 0x80,             /* count++ */
        0xFE, LOGGED, 0x28, 0x04,           /* enough? */
        0x3E, 0x80, 0xE0, 0x02,             /* SC = 80 */
        0xE1, 0xF1, 0xD9                    /* POP HL, AF; RETI */
    };
    static const uint8_t program[] = {
        0xAF, 0xE0, 0x80, 0xE0, 0x0F, 0x57, 0x5F,   /* 0 in count, IF, DE */
        0x3E, 0x08, 0xE0, 0xFF,             /* IE = serial */
        0x3E, 0x80, 0xE0, 0x02, 0xFB,       /* SC = 80, EI */
        0x13, 0x18, 0xFD                    /* INC DE for ever */
    };
    uint8_t *reply = rom + 0x0300;

    memset(rom, 0, sizeof(rom));
    rom[0x0058] = 0xC3;                     /* JP 0200 */
    rom[0x005A] = 0x02;
    rom[0x0100] = 0xC3;                     /* JP 0150 */
    rom[0x0101] = 0x50;
    rom[0x0102] = 0x01;
    memcpy(rom + 0x0150, program, sizeof(program));
    memcpy(rom + 0x0200, handler, sizeof(handler));

    for (unsigned packet = 0; packet < 2; packet++) {
        memcpy(reply + 4 * packet, (const uint8_t[]){ 0x88, 0x88, 0x10, 2 }, 4);
    }
    if (player == 1) {
        memset(reply + 4, 0xAA, 4);
    }
    reply[12] = (uint8_t)(0x10 * player + 1);
    reply[13] = (uint8_t)(0x10 * player + 2);
    if (player == 2) {
        memset(reply + 20, 0xFF, 4);
    }

    return boot_rom(rom, EMULATOR_MODEL_DMG);
}

typedef struct Four {
    Emulator *machines[4];
    Link *links[4];
} Four;

static void open_four(Four *four, Emulator *(*boot_player)(unsigned player))
{
    char address[32] = "0";
    char error[256] = "";

    for (unsigned i = 0; i < 4; i++) {
        four->machines[i] = boot_player(i + 1);
        four->links[i] = link_open(LINK_DMG07,
                                   i == 0 ? LINK_LISTEN : LINK_CONNECT,
                                   address, four->machines[i], test_clock,
                                   error, sizeof(error));
        assert(four->links[i] != NULL);

        /* One after the other, so that the numbers are known. */
        if (i == 0) {
            snprintf(address, sizeof(address), "127.0.0.1:%u",
                     link_port(four->links[0]));
        } else {
            settle(four->links[0], four->links[i]);
        }
    }
}

static void close_four(Four *four)
{
    for (unsigned i = 0; i < 4; i++) {
        link_close(four->links[i]);
        emulator_destroy(four->machines[i]);
    }
}

static void run_four(Four *four, unsigned frames)
{
    unsigned done[4] = { 0 };
    uint32_t start = real_ms();

    while (done[0] < frames || done[1] < frames || done[2] < frames ||
           done[3] < frames) {
        for (unsigned i = 0; i < 4; i++) {
            done[i] += done[i] < frames && step_frame(four->links[i], 0);
        }
        assert(real_ms() - start < 20000);
    }
}

/* A whole session: pings, a transmission, and back to pings. */
static void test_four_players(void)
{
    static const uint8_t expected[LOGGED] = {
        0xFE, 0x00, 0x00, 0xF0, 0xFE, 0xF0, 0xF0, 0xF0,
        0xCC, 0xCC, 0xCC, 0xCC,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x11, 0x12, 0x21, 0x22, 0x31, 0x32, 0x41, 0x42,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFE, 0x00, 0x00, 0x00
    };
    Four four;

    open_four(&four, boot_four_player);
    run_four(&four, 12);

    for (unsigned i = 0; i < 4; i++) {
        Emulator *machine = four.machines[i];

        for (unsigned at = 0; at < LOGGED; at++) {
            uint8_t want = expected[at];
            uint8_t got = bus_read(&machine->bus, (uint16_t)(0xC100 + at));

            /* The status has the console's own number. */
            if ((at < 8 || at >= 36) && want != 0xFE) {
                want = (uint8_t)(want + i + 1);
            }
            if (got != want) {
                fprintf(stderr, "player %u byte %u: %02X, not %02X\n", i + 1, at,
                        got, want);
            }
            assert(got == want);
        }

        /* And the games had time for something else. */
        assert((machine->cpu.registers.d << 8 | machine->cpu.registers.e) >
               30000);
    }

    close_four(&four);
}

static Emulator *boot_quiet(unsigned player)
{
    (void)player;

    return boot_idle();
}

/* Players that say nothing stay, one that stops holds the others up, and one
 * that goes does not. */
static void test_four_players_wait(void)
{
    Four four;
    char address[32];
    char error[256];

    open_four(&four, boot_quiet);

    for (unsigned second = 0; second < 25; second++) {
        skipped_ms += 1000;
        run_four(&four, 2);
    }
    for (unsigned i = 1; i < 4; i++) {
        assert(link_is_up(four.links[i]));
    }

    uint64_t before = emulator_frame_count(four.machines[0]);

    for (unsigned i = 0; i < 40; i++) {
        for (unsigned at = 0; at < 3; at++) {
            (void)step_frame(four.links[at], 0);
        }
        link_idle(four.links[3]);
    }
    assert(emulator_frame_count(four.machines[0]) - before <= 3);

    link_close(four.links[3]);
    uint32_t start = real_ms();

    while (emulator_frame_count(four.machines[0]) - before < 20) {
        for (unsigned at = 0; at < 3; at++) {
            (void)step_frame(four.links[at], 0);
        }
        assert(real_ms() - start < 20000);
    }

    /* Its place is free for another. */
    snprintf(address, sizeof(address), "127.0.0.1:%u",
             link_port(four.links[0]));
    four.links[3] = link_open(LINK_DMG07, LINK_CONNECT, address,
                              four.machines[3], test_clock, error,
                              sizeof(error));
    assert(four.links[3] != NULL);
    settle(four.links[0], four.links[3]);
    run_four(&four, 5);
    close_four(&four);
}

/* Both games swap their bytes and get them right, on every kind of clock. The
 * consoles stay close together all the while. */
static void test_games(void)
{
    static const struct {
        LinkRom listener;
        LinkRom connector;
        EmulatorModel models[2];
    } pairs[] = {
        { { .internal_clock = true }, { .cgb = false },
          { EMULATOR_MODEL_DMG, EMULATOR_MODEL_DMG } },
        { { .cgb = false }, { .internal_clock = true },
          { EMULATOR_MODEL_DMG, EMULATOR_MODEL_CGB } },
        { { .internal_clock = true, .cgb = true, .double_speed = true },
          { .cgb = false }, { EMULATOR_MODEL_CGB, EMULATOR_MODEL_DMG } },
        { { .internal_clock = true, .cgb = true, .fast_clock = true },
          { .cgb = true }, { EMULATOR_MODEL_CGB, EMULATOR_MODEL_CGB } },
        { { .cgb = true, .double_speed = true },
          { .internal_clock = true, .cgb = true, .fast_clock = true,
            .double_speed = true },
          { EMULATOR_MODEL_CGB, EMULATOR_MODEL_CGB } }
    };

    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        Emulator *a = boot(pairs[i].listener, pairs[i].models[0]);
        Emulator *b = boot(pairs[i].connector, pairs[i].models[1]);
        Link *listener = open_link(LINK_LISTEN, "0", a);
        Link *connector = connect_to(listener, b);

        settle(listener, connector);

        uint64_t start_a = emulator_cycles(a);
        uint64_t start_b = emulator_cycles(b);
        unsigned frames_a = 0;
        unsigned frames_b = 0;

        while (frames_a < 40 || frames_b < 40) {
            frames_a += step_frame(listener, 0);
            frames_b += step_frame(connector, 0);

            /* A transfer's length and a few steps; the fast clock moves the
             * two apart a little with each byte. */
            if (!pairs[i].listener.fast_clock &&
                !pairs[i].connector.fast_clock) {
                int64_t apart = (int64_t)(emulator_cycles(a) - start_a) -
                                (int64_t)(emulator_cycles(b) - start_b);

                assert(apart < 4200 && apart > -4200);
            }
        }

        assert(link_rom_passed(a->cartridge.ram,
                               pairs[i].listener.internal_clock));
        assert(link_rom_passed(b->cartridge.ram,
                               pairs[i].connector.internal_clock));

        link_close(connector);
        link_close(listener);
        assert(a->serial.link == NULL && a->serial.output == NULL);
        emulator_destroy(a);
        emulator_destroy(b);
    }
}

/* With the usual clock both games end a transfer at the same moment. */
static void test_transfer_ends_together(void)
{
    Emulator *a = boot_idle();
    Emulator *b = boot_idle();
    Link *listener = open_link(LINK_LISTEN, "0", a);
    Link *connector = connect_to(listener, b);

    settle(listener, connector);

    uint64_t start_a = emulator_cycles(a);
    uint64_t start_b = emulator_cycles(b);

    for (unsigned i = 0; i < 100; i++) {
        step_frame(listener, 0);
        step_frame(connector, 0);
    }

    bus_write(&b->bus, SERIAL_SB_ADDRESS, 0x9C);
    bus_write(&b->bus, SERIAL_SC_ADDRESS, 0x80);
    bus_write(&a->bus, SERIAL_SB_ADDRESS, 0x36);
    bus_write(&a->bus, SERIAL_SC_ADDRESS, 0x81);

    uint64_t end = emulator_cycles(a) - start_a +
                   emulator_transfer_cycles_left(a);

    a->interrupts.interrupt_flag = b->interrupts.interrupt_flag = 0;

    /* The partner ends first, within a step of the time. */
    while ((b->interrupts.interrupt_flag & INTERRUPT_SERIAL) == 0) {
        assert((a->interrupts.interrupt_flag & INTERRUPT_SERIAL) == 0);
        step_frame(listener, 0);
        step_frame(connector, 0);
    }
    assert(serial_read(&b->serial, SERIAL_SB_ADDRESS) == 0x36);
    assert(emulator_cycles(b) - start_b >= end);
    assert(emulator_cycles(b) - start_b < end + 24);

    while ((a->interrupts.interrupt_flag & INTERRUPT_SERIAL) == 0) {
        step_frame(listener, 0);
        step_frame(connector, 0);
    }
    assert(serial_read(&a->serial, SERIAL_SB_ADDRESS) == 0x9C);

    link_close(connector);
    link_close(listener);
    emulator_destroy(a);
    emulator_destroy(b);
}

/* Two games that both take the internal clock do not wait for each other
 * forever, and each reads ones as in the core. */
static void test_both_internal_clocks(void)
{
    LinkRom clock = { .internal_clock = true };
    Emulator *a = boot(clock, EMULATOR_MODEL_DMG);
    Emulator *b = boot(clock, EMULATOR_MODEL_DMG);
    Link *listener = open_link(LINK_LISTEN, "0", a);
    Link *connector = connect_to(listener, b);
    unsigned frames[2] = { 0, 0 };

    settle(listener, connector);

    while (frames[0] < 10 || frames[1] < 10) {
        frames[0] += step_frame(listener, 0);
        frames[1] += step_frame(connector, 0);
    }
    assert(link_is_up(listener) && link_is_up(connector));

    link_close(connector);
    link_close(listener);
    emulator_destroy(a);
    emulator_destroy(b);
}

/* A partner that pauses holds this side, without holding its caller; one that
 * leaves lets it go on alone, and may come back. */
static void test_pause_and_return(void)
{
    LinkRom clock = { .internal_clock = true };
    LinkRom other = { .internal_clock = false };
    Emulator *a = boot(clock, EMULATOR_MODEL_DMG);
    Emulator *b = boot(other, EMULATOR_MODEL_DMG);
    Link *listener = open_link(LINK_LISTEN, "0", a);
    Link *connector = connect_to(listener, b);

    settle(listener, connector);

    for (unsigned frames = 0; frames < 3;) {
        frames += step_frame(listener, 0);
        step_frame(connector, 0);
    }

    /* 30 seconds, which is not silence: a pause sends signs of life. */
    uint64_t before = emulator_cycles(a);

    for (unsigned i = 0; i < 60; i++) {
        skipped_ms += 500;
        step_frame(listener, 0);
        link_idle(connector);
    }
    assert(link_is_up(listener) && link_is_up(connector));
    assert(emulator_cycles(a) - before < 3 * 70224);

    uint32_t start = real_ms();

    assert(!step_frame(listener, 20));
    assert(real_ms() - start < 1000);

    /* Gone, in the middle of whatever it was doing. */
    link_close(connector);
    for (unsigned frames = 0; frames < 3;) {
        frames += step_frame(listener, 10);
    }
    assert(!link_is_up(listener));

    /* Back, with a game that starts over; the other one does, too. */
    skipped_ms += LINK_RETRY_MS;
    emulator_destroy(b);
    b = boot(other, EMULATOR_MODEL_DMG);
    connector = connect_to(listener, b);
    link_close(listener);
    emulator_destroy(a);

    /* And a listener that comes after its partner. */
    char address[16];
    LinkRom late = { .internal_clock = true };

    snprintf(address, sizeof(address), "%u", link_port(connector));
    for (unsigned i = 0; i < 5; i++) {
        step_frame(connector, 0);
        skipped_ms += LINK_RETRY_MS;
    }
    assert(!link_is_up(connector));
    a = boot(late, EMULATOR_MODEL_DMG);
    listener = open_link(LINK_LISTEN, address, a);
    skipped_ms += LINK_RETRY_MS;
    settle(listener, connector);

    for (unsigned frames = 0; frames < 40;) {
        frames += step_frame(listener, 0);
        step_frame(connector, 0);
    }
    assert(link_rom_passed(a->cartridge.ram, true));

    link_close(connector);
    link_close(listener);
    emulator_destroy(a);
    emulator_destroy(b);
}

/* A load in the middle of it all leaves both sides running. */
static void test_state_loaded_while_linked(void)
{
    static const char *state = "test_link.state";
    LinkRom clock = { .internal_clock = true };
    LinkRom other = { .internal_clock = false };
    Emulator *a = boot(clock, EMULATOR_MODEL_DMG);
    Emulator *b = boot(other, EMULATOR_MODEL_DMG);
    Link *listener = open_link(LINK_LISTEN, "0", a);
    Link *connector = connect_to(listener, b);

    settle(listener, connector);

    for (unsigned turn = 0; turn < 2000; turn++) {
        step_frame(listener, 0);

        if (turn % 100 == 50) {
            assert(emulator_save_state(a, state) == EMULATOR_OK);
        } else if (turn % 100 == 83) {
            assert(emulator_load_state(a, state) == EMULATOR_OK);
            link_machine_changed(listener);
        }

        step_frame(connector, 0);
    }
    assert(link_is_up(listener) && link_is_up(connector));
    assert(remove(state) == 0);

    /* Loaded where a transfer of the state waits for no answer. */
    unsigned frames = 0;

    for (unsigned turn = 0; turn < 100000 && frames < 5; turn++) {
        frames += step_frame(listener, 0);
        step_frame(connector, 0);
    }
    assert(frames == 5);

    link_close(connector);
    link_close(listener);
    emulator_destroy(a);
    emulator_destroy(b);
}

/* ---- One side against a bare socket ---- */

typedef struct Message {
    uint8_t bytes[LINK_MESSAGE_SIZE];
} Message;

static Message message(uint8_t type, uint8_t byte, uint64_t time)
{
    Message out = { .bytes = { type, byte } };

    for (unsigned i = 0; i < 8; i++) {
        out.bytes[8 + i] = (uint8_t)(time >> (8 * i));
    }

    return out;
}

/* From the side that connects. */
static Message hello_kind(LinkKind kind)
{
    Message out = message(LINK_MESSAGE_HELLO, LINK_VERSION, 2);

    memcpy(out.bytes + 2,
           kind == LINK_INFRARED ? "GBLITE"
           : kind == LINK_DMG07 ? "GB4PLR" : "GBLINK", 6);

    return out;
}

static Message hello(void)
{
    return hello_kind(LINK_CABLE);
}

static Socket dial(const Link *listener)
{
    struct sockaddr_in address = { .sin_family = AF_INET };
    Socket raw = socket(AF_INET, SOCK_STREAM, 0);

    assert(raw != TEST_NO_SOCKET);
#ifdef _WIN32
    BOOL on = TRUE;

    assert(setsockopt(raw, IPPROTO_TCP, TCP_NODELAY, (const char *)&on,
                      sizeof(on)) == 0);
#else
    int on = 1;

    assert(setsockopt(raw, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)) == 0);
#endif
    address.sin_port = htons((uint16_t)link_port(listener));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(connect(raw, (const struct sockaddr *)&address,
                   sizeof(address)) == 0);

    return raw;
}

static void send_raw(Socket raw, const void *data, size_t size)
{
#ifdef _WIN32
    assert(send(raw, data, (int)size, 0) == (int)size);
#else
    assert(send(raw, data, size, MSG_NOSIGNAL) == (ssize_t)size);
#endif
}

static void send_message(Socket raw, Message out)
{
    send_raw(raw, out.bytes, sizeof(out.bytes));
}

static Message receive_message(Socket raw)
{
    Message in;

#ifdef _WIN32
    assert(recv(raw, (char *)in.bytes, sizeof(in.bytes), MSG_WAITALL) ==
           (int)sizeof(in.bytes));
#else
    assert(recv(raw, in.bytes, sizeof(in.bytes), MSG_WAITALL) ==
           (ssize_t)sizeof(in.bytes));
#endif

    return in;
}

/* Runs the link for long enough to have read what was sent on loopback. */
static void turns(Link *link)
{
    for (unsigned i = 0; i < 5; i++) {
        step_frame(link, 5);
    }
}

typedef struct Fixture {
    Emulator *emulator;
    Link *link;
} Fixture;

static Fixture listen_kind(LinkKind kind)
{
    Fixture out;
    char error[256] = "";

    out.emulator = boot_idle();
    out.link = link_open(kind, LINK_LISTEN, "0", out.emulator, test_clock,
                         error, sizeof(error));
    assert(out.link != NULL);

    return out;
}

static Fixture listen_alone(void)
{
    return listen_kind(LINK_CABLE);
}

static void discard(Fixture fixture)
{
    link_close(fixture.link);
    emulator_destroy(fixture.emulator);
}

static void test_bad_greetings(void)
{
    Fixture side = listen_alone();
    Message bad[7];

    for (size_t i = 0; i < 7; i++) {
        bad[i] = hello();
    }
    bad[0].bytes[0] = LINK_MESSAGE_PROMISE;
    bad[1].bytes[1] = LINK_VERSION + 1;
    bad[2].bytes[2] = 'g';
    bad[3].bytes[8] = 1;            /* another listener */
    bad[4].bytes[15] = 1;
    memset(bad[5].bytes, 0, sizeof(bad[5].bytes));
    memcpy(bad[6].bytes, "GET / HTTP/1.1\r\n", 16);

    for (size_t i = 0; i < 7; i++) {
        Socket raw = dial(side.link);

        send_message(raw, bad[i]);
        turns(side.link);
        assert(!link_is_up(side.link));
        close_socket(raw);
        turns(side.link);
    }

    /* Half a greeting, then the other half. */
    Socket raw = dial(side.link);
    Message good = hello();

    send_raw(raw, good.bytes, 7);
    turns(side.link);
    assert(!link_is_up(side.link));
    send_raw(raw, good.bytes + 7, sizeof(good.bytes) - 7);
    turns(side.link);
    assert(link_is_up(side.link));
    assert(memcmp(receive_message(raw).bytes, "\x01\x01GBLINK\x01", 9) == 0);
    close_socket(raw);

    /* Half of one, and gone. */
    turns(side.link);
    raw = dial(side.link);
    send_raw(raw, good.bytes, 7);
    close_socket(raw);
    turns(side.link);
    assert(!link_is_up(side.link));

    /* One that says nothing keeps nobody out for long. */
    raw = dial(side.link);
    turns(side.link);
    skipped_ms += LINK_GREETING_MS;
    turns(side.link);
    Socket second = dial(side.link);
    send_message(second, good);
    turns(side.link);
    assert(link_is_up(side.link));
    close_socket(second);
    close_socket(raw);
    turns(side.link);

    /* One byte at a time does not reset the greeting timeout. */
    raw = dial(side.link);
    send_raw(raw, good.bytes, 7);
    turns(side.link);
    skipped_ms += 2000;
    turns(side.link);
    send_raw(raw, good.bytes + 7, 1);
    turns(side.link);
    skipped_ms += LINK_GREETING_MS - 2000;
    turns(side.link);
    second = dial(side.link);
    send_message(second, good);
    turns(side.link);
    assert(link_is_up(side.link));

    /* And a third is turned away while there is a partner. */
    Socket third = dial(side.link);
    char byte;

    turns(side.link);
    assert(recv(third, &byte, 1, 0) <= 0);
    assert(link_is_up(side.link));

    close_socket(third);
    close_socket(second);
    close_socket(raw);
    discard(side);
}

/* Messages that no partner sends end the connection, and nothing else. */
static void test_hostile_kind(LinkKind kind)
{
    const uint64_t much = UINT64_MAX;
    Message padded = message(LINK_MESSAGE_PROMISE, 0, 5000);

    padded.bytes[5] = 1;

    const struct {
        Message messages[2];
        size_t count;
        bool stays;
    } cases[] = {
        { { message(0, 0, 0) }, 1, false },
        { { message(6, 0, 0) }, 1, false },
        { { message(0xFF, 0xFF, much) }, 1, false },
        { { padded }, 1, false },
        { { hello_kind(kind) }, 1, false },
        { { message(LINK_MESSAGE_PROMISE, 1, 5000) }, 1, false },
        { { message(LINK_MESSAGE_PROMISE, 0, much) }, 1, false },
        { { message(LINK_MESSAGE_BYTE, 0, much) }, 1, false },
        { { message(LINK_MESSAGE_ANSWER, 0, 0) }, 1, false },
        { { message(LINK_MESSAGE_BYTE, 1, 900000),
            message(LINK_MESSAGE_BYTE, 2, 900000) }, 2, false },
        { { message(LINK_MESSAGE_LIGHT, 0, 0) }, 1, kind == LINK_INFRARED },
        { { message(LINK_MESSAGE_LIGHT, 2, 0) }, 1, false },
        { { message(LINK_MESSAGE_LIGHT, 1, (uint64_t)1 << 62) }, 1, false },
        /* Strange, but it can be lived with. */
        { { message(LINK_MESSAGE_PROMISE, 0, 5000),
            message(LINK_MESSAGE_PROMISE, 0, 0) }, 2, true },
        { { message(LINK_MESSAGE_BYTE, 1, 0) }, 1, kind == LINK_CABLE }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Fixture side = listen_kind(kind);
        Socket raw = dial(side.link);

        send_message(raw, hello_kind(kind));
        turns(side.link);
        assert(link_is_up(side.link));

        for (size_t j = 0; j < cases[i].count; j++) {
            send_message(raw, cases[i].messages[j]);
        }
        turns(side.link);
        assert(link_is_up(side.link) == cases[i].stays);
        close_socket(raw);
        turns(side.link);
        assert(!link_is_up(side.link));
        assert(step_frame(side.link, 0));
        discard(side);
    }
}

static void test_hostile_messages(void)
{
    test_hostile_kind(LINK_CABLE);
    test_hostile_kind(LINK_INFRARED);
}

/* Filling the light ring disconnects; link_machine_changed() restores the
 * received light. */
static void test_infrared_checks(void)
{
    enum { TEST_LIGHTS = (2 * 1920 + 4128) / 4 + 24 };
    uint8_t rom[0x8000];
    char error[256] = "";

    memset(rom, 0, sizeof(rom));
    rom[0x0100] = 0x18;
    rom[0x0101] = 0xFE;
    rom[0x0147] = 0xFF;
    Emulator *machine = boot_rom(rom, EMULATOR_MODEL_DMG);
    Link *link = link_open(LINK_INFRARED, LINK_LISTEN, "0", machine,
                           test_clock, error, sizeof(error));

    assert(link != NULL);
    Socket raw = dial(link);

    send_message(raw, hello_kind(LINK_INFRARED));
    turns(link);
    assert(link_is_up(link));

    /* A received light survives a machine change. */
    bus_write(&machine->bus, 0x0000, 0x0E);
    send_message(raw, message(LINK_MESSAGE_PROMISE, 0, 5000));
    send_message(raw, message(LINK_MESSAGE_LIGHT, 1, 0));
    turns(link);
    assert(cartridge_read_ram(&machine->cartridge, 0xA000) == 0xC1);
    emulator_set_infrared_light(machine, false);
    assert(cartridge_read_ram(&machine->cartridge, 0xA000) == 0xC0);
    link_machine_changed(link);
    assert(cartridge_read_ram(&machine->cartridge, 0xA000) == 0xC1);
    close_socket(raw);
    turns(link);

    /* Overflowing the ring drops the connection. */
    raw = dial(link);
    send_message(raw, hello_kind(LINK_INFRARED));
    while (!link_is_up(link)) {
        link_idle(link);
    }
    for (unsigned i = 0; i < TEST_LIGHTS + 1; i++) {
        send_message(raw, message(LINK_MESSAGE_LIGHT, (uint8_t)(i & 1), 1000));
        if (i % 32 == 31) {
            link_idle(link);
        }
    }
    for (unsigned i = 0; i < 64 && link_is_up(link); i++) {
        link_idle(link);
    }
    assert(!link_is_up(link));
    close_socket(raw);
    link_close(link);
    emulator_destroy(machine);
}

/* Random bytes, after a good greeting and without one. */
static void test_noise_kind(LinkKind kind)
{
    Fixture side = listen_kind(kind);
    uint32_t seed = 12345;

    for (unsigned round = 0; round < 200; round++) {
        Socket raw = dial(side.link);
        uint8_t noise[96];

        for (size_t i = 0; i < sizeof(noise); i++) {
            seed = seed * 1664525u + 1013904223u;
            noise[i] = (uint8_t)(seed >> 24);
        }
        if (round % 2 != 0) {
            send_message(raw, hello_kind(kind));
            noise[0] = (uint8_t)(1 + noise[0] % 5);
            memset(noise + 2, 0, 6);
            noise[15] = 0;
        }
        send_raw(raw, noise, 1 + seed % sizeof(noise));
        step_frame(side.link, 1);
        step_frame(side.link, 1);
        close_socket(raw);
    }

    turns(side.link);
    assert(!link_is_up(side.link));
    discard(side);
}

static void test_noise(void)
{
    test_noise_kind(LINK_CABLE);
    test_noise_kind(LINK_INFRARED);
    test_noise_kind(LINK_DMG07);
}

/* The other side plays by hand: the answer is the byte that waits, at the time
 * asked for, and no promise is passed. */
static void test_protocol_by_hand(void)
{
    Fixture side = listen_alone();
    Emulator *emulator = side.emulator;
    Socket raw = dial(side.link);

    send_message(raw, hello());

    while (!link_is_up(side.link)) {
        link_idle(side.link);
    }
    receive_message(raw);

    uint64_t start = emulator_cycles(emulator);

    /* No word yet: 1920 T-cycles are free, as one is promised in turn. */
    assert(!step_frame(side.link, 0));
    uint64_t now = emulator_cycles(emulator) - start;
    assert(now >= 1920 && now < 1920 + 24);

    send_message(raw, message(LINK_MESSAGE_PROMISE, 0, 10000));
    assert(!step_frame(side.link, 20));
    now = emulator_cycles(emulator) - start;
    assert(now >= 10000 && now < 10000 + 24);

    /* A transfer that ends at 12000. */
    bus_write(&emulator->bus, SERIAL_SB_ADDRESS, 0xB7);
    bus_write(&emulator->bus, SERIAL_SC_ADDRESS, 0x80);
    send_message(raw, message(LINK_MESSAGE_BYTE, 0x4D, 12000));
    assert(!step_frame(side.link, 20));
    now = emulator_cycles(emulator) - start;
    assert(now >= 12000 && now < 12000 + 24);

    uint64_t promised = 0;
    Message in;

    for (;;) {
        in = receive_message(raw);
        if (in.bytes[0] != LINK_MESSAGE_PROMISE) {
            break;
        }

        uint64_t time = 0;

        for (unsigned i = 0; i < 8; i++) {
            time |= (uint64_t)in.bytes[8 + i] << (8 * i);
        }
        assert(time > promised);
        promised = time;
    }
    assert(in.bytes[0] == LINK_MESSAGE_ANSWER && in.bytes[1] == 0xB7);
    assert(promised <= 12000 + 24 + 1920);

    /* This side's own transfer: it stops until the answer comes. */
    bus_write(&emulator->bus, SERIAL_SB_ADDRESS, 0x21);
    bus_write(&emulator->bus, SERIAL_SC_ADDRESS, 0x81);
    send_message(raw, message(LINK_MESSAGE_PROMISE, 0, 1000000));
    assert(!step_frame(side.link, 20));
    assert(emulator_transfer_cycles_left(emulator) > 3800);

    do {
        in = receive_message(raw);
    } while (in.bytes[0] == LINK_MESSAGE_PROMISE);
    assert(in.bytes[0] == LINK_MESSAGE_BYTE && in.bytes[1] == 0x21);

    send_message(raw, message(LINK_MESSAGE_ANSWER, 0xE6, 0));
    while (!step_frame(side.link, 20)) {
    }
    assert(emulator_transfer_cycles_left(emulator) == 0);
    assert(serial_read(&emulator->serial, SERIAL_SB_ADDRESS) == 0xE6);
    close_socket(raw);
    discard(side);
}

/* The game waits for a partner that is there but silent, the caller does not,
 * and after ten seconds the partner is given up. */
static void test_silent_partner(void)
{
    Fixture side = listen_alone();
    Socket raw = dial(side.link);

    send_message(raw, hello());
    turns(side.link);
    assert(link_is_up(side.link));

    uint32_t start = real_ms();

    for (unsigned i = 0; i < 10; i++) {
        assert(!step_frame(side.link, 10));
    }
    assert(real_ms() - start >= 50 && real_ms() - start < 2000);

    skipped_ms += LINK_SILENCE_MS;
    turns(side.link);
    assert(!link_is_up(side.link));
    assert(step_frame(side.link, 0));

    close_socket(raw);
    discard(side);
}

/* A long wait still sends signs of life along the way. */
static void test_keepalive_during_wait(void)
{
    Fixture side = listen_alone();
    Socket raw = dial(side.link);

    send_message(raw, hello());
    turns(side.link);
    assert(link_is_up(side.link));
    receive_message(raw);               /* HELLO */

    /* Drain the promises sent while reaching the limit. */
    for (;;) {
        fd_set set;
        struct timeval timeout = { 0 };

        FD_ZERO(&set);
        FD_SET(raw, &set);
        if (select((int)raw + 1, &set, NULL, NULL, &timeout) <= 0) {
            break;
        }
        (void)receive_message(raw);
    }

    assert(!step_frame(side.link, 2300));
    assert(link_is_up(side.link));

    unsigned promises = 0;

    for (unsigned i = 0; i < 8; i++) {
        fd_set set;
        struct timeval timeout = { 0 };

        FD_ZERO(&set);
        FD_SET(raw, &set);
        if (select((int)raw + 1, &set, NULL, NULL, &timeout) <= 0) {
            break;
        }

        Message in = receive_message(raw);

        if (in.bytes[0] == LINK_MESSAGE_PROMISE) {
            promises++;
        }
    }
    assert(promises >= 2);

    close_socket(raw);
    discard(side);
}

/* A partner that floods, or feeds one T-cycle at a time, cannot keep a call. */
static void test_calls_stay_short(void)
{
    Fixture side = listen_alone();
    Socket raw = dial(side.link);

    send_message(raw, hello());
    for (uint64_t i = 0; i < 4000; i++) {
        send_message(raw, message(LINK_MESSAGE_PROMISE, 0, 1920 + i));
    }

    uint32_t start = real_ms();

    for (unsigned i = 0; i < 20; i++) {
        step_frame(side.link, 5);
    }
    assert(link_is_up(side.link));
    assert(real_ms() - start < 2000);
    close_socket(raw);
    discard(side);
}

static void test_addresses(void)
{
    static const char *const bad[] = {
        "", ":", "host", "65536", "-1", "12x", " 12", "1.2.3.4:", ":12",
        "127.0.0.1:99999", "4294967297"
    };
    LinkRom kind = { .internal_clock = false };
    Emulator *emulator = boot(kind, EMULATOR_MODEL_DMG);
    char error[256];

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        error[0] = '\0';
        assert(link_open(LINK_CABLE, LINK_LISTEN, bad[i], emulator, test_clock, error,
                         sizeof(error)) == NULL);
        assert(error[0] != '\0');
    }

    /* A name is no address to listen on, and nobody connects to port 0. */
    assert(link_open(LINK_CABLE, LINK_LISTEN, "localhost:0", emulator, test_clock, error,
                     sizeof(error)) == NULL);
    assert(link_open(LINK_CABLE, LINK_CONNECT, "0", emulator, test_clock, error,
                     sizeof(error)) == NULL);

    Link *first = open_link(LINK_LISTEN, "127.0.0.1:0", emulator);
    char taken[16];

    assert(link_port(first) != 0);
    snprintf(taken, sizeof(taken), "%u", link_port(first));
    error[0] = '\0';
    assert(link_open(LINK_CABLE, LINK_LISTEN, taken, emulator, test_clock, error,
                     sizeof(error)) == NULL);
    assert(error[0] != '\0');
    link_close(first);
    link_close(NULL);
    emulator_destroy(emulator);
}

/* A caller that does not say hello is no player. */
static void test_four_players_strangers(void)
{
    Emulator *machine = boot_idle();
    char error[256];
    Link *link = link_open(LINK_DMG07, LINK_LISTEN, "0", machine, test_clock,
                           error, sizeof(error));

    assert(link != NULL);

    for (unsigned kind = 0; kind < 3; kind++) {
        uint8_t message[LINK_MESSAGE_SIZE] = {
            LINK_MESSAGE_HELLO, LINK_VERSION, 'G', 'B', 'L', 'I', 'N', 'K', 2
        };
        Socket raw = dial(link);

        if (kind == 1) {
            send_raw(raw, message, sizeof(message));
        } else if (kind == 2) {
            memcpy(message + 2, "GB4PLR", 6);
            message[8] = 1;
            send_raw(raw, message, sizeof(message));
        }
        for (unsigned i = 0; i < 20; i++) {
            assert(step_frame(link, 1));
            assert(!link_is_up(link));
        }
        close_socket(raw);
    }

    link_close(link);
    emulator_destroy(machine);
}

/* A raw listener on loopback, returning its socket and chosen port. */
static Socket raw_listen(unsigned *port)
{
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
    };
    socklen_t size = sizeof(address);
    Socket listener = socket(AF_INET, SOCK_STREAM, 0);

    assert(listener != TEST_NO_SOCKET);
    assert(bind(listener, (const struct sockaddr *)&address, size) == 0);
    assert(listen(listener, 4) == 0);
    assert(getsockname(listener, (struct sockaddr *)&address, &size) == 0);
    *port = ntohs(address.sin_port);

    return listener;
}

/* None of the three kinds accepts its own HELLO echoed back. */
static void test_echo_never_self_links(void)
{
    static const LinkKind kinds[] = { LINK_CABLE, LINK_INFRARED, LINK_DMG07 };

    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        unsigned port = 0;
        Socket listener = raw_listen(&port);
        Emulator *machine = boot_idle();
        char address[32];
        char error[256] = "";

        snprintf(address, sizeof(address), "127.0.0.1:%u", port);
        Link *link = link_open(kinds[i], LINK_CONNECT, address, machine,
                               test_clock, error, sizeof(error));

        assert(link != NULL);
        link_idle(link);
        Socket peer = accept(listener, NULL, NULL);

        assert(peer != TEST_NO_SOCKET);
        link_idle(link);

        Message echoed = receive_message(peer);

        send_message(peer, echoed);
        turns(link);
        assert(!link_is_up(link));

        close_socket(peer);
        close_socket(listener);
        link_close(link);
        emulator_destroy(machine);
    }
}

/* Loading a new ROM in player 1's window restarts the adapter into ping. */
static void test_four_players_rom_change(void)
{
    static const char reload_path[] = "test_dmg07_reload.gb";
    Four four;

    open_four(&four, boot_four_player);

    uint32_t start = real_ms();

    while (bus_read(&four.machines[0]->bus, 0xC108) != 0xCC) {
        for (unsigned i = 0; i < 4; i++) {
            (void)step_frame(four.links[i], 0);
        }
        assert(real_ms() - start < 20000);
    }

    /* Replace player 1 with a freshly booted ROM (same binary as boot_four_player). */
    FILE *file = fopen(reload_path, "wb");

    assert(file != NULL);
    assert(fwrite(four.machines[0]->cartridge.rom, 1,
                  four.machines[0]->cartridge.rom_size, file) ==
           four.machines[0]->cartridge.rom_size);
    assert(fclose(file) == 0);
    assert(emulator_load_rom(four.machines[0], reload_path) == EMULATOR_OK);
    assert(remove(reload_path) == 0);

    uint8_t before[4];

    for (unsigned i = 1; i < 4; i++) {
        before[i] = bus_read(&four.machines[i]->bus, 0xFF80);
    }
    link_rom_changed(four.links[0]);

    bool seen[4] = { false, false, false, false };

    start = real_ms();
    while (!seen[0] || !seen[1] || !seen[2] || !seen[3]) {
        for (unsigned i = 0; i < 4; i++) {
            (void)step_frame(four.links[i], 0);
        }
        seen[0] = bus_read(&four.machines[0]->bus, 0xC100) == 0xFE;
        for (unsigned i = 1; i < 4; i++) {
            uint8_t count = bus_read(&four.machines[i]->bus, 0xFF80);

            for (unsigned k = before[i]; k < count; k++) {
                if (bus_read(&four.machines[i]->bus,
                             (uint16_t)(0xC100 + k)) == 0xFE) {
                    seen[i] = true;
                }
            }
        }
        assert(real_ms() - start < 20000);
    }

    close_four(&four);
}

/* Hostile messages, timeouts and noise against DMG-07 host and client. */
static void test_four_players_hostile(void)
{
    Message bad_hello = hello_kind(LINK_DMG07);
    const struct {
        Message msg;
        bool stays;
    } host_cases[] = {
        { message(LINK_MESSAGE_ANSWER, 0, 0), false },
        { message(LINK_MESSAGE_BYTE, 1, 5000), false },
        { message(LINK_MESSAGE_LIGHT, 1, 0), false },
        { bad_hello, false },
        { message(LINK_MESSAGE_PROMISE, 1, 0), false },
        { message(6, 0, 0), false },
        { message(LINK_MESSAGE_PROMISE, 0, 0), true }
    };

    for (size_t i = 0; i < sizeof(host_cases) / sizeof(host_cases[0]); i++) {
        Fixture side = listen_kind(LINK_DMG07);
        Socket raw = dial(side.link);

        send_message(raw, bad_hello);
        while (!link_is_up(side.link)) {
            link_idle(side.link);
        }
        /* Answer the byte already under way so the next ANSWER is unrequested. */
        receive_message(raw);           /* HELLO */
        receive_message(raw);           /* BYTE */
        send_message(raw, message(LINK_MESSAGE_ANSWER, 0, 0));
        for (uint32_t t = real_ms(); real_ms() - t < 20;) {
            link_idle(side.link);
        }
        send_message(raw, host_cases[i].msg);
        for (uint32_t t = real_ms(); real_ms() - t < 20;) {
            link_idle(side.link);
        }
        assert(link_is_up(side.link) == host_cases[i].stays);
        close_socket(raw);
        discard(side);
    }

    /* Silent player is dropped after LINK_SILENCE_MS. */
    Fixture side = listen_kind(LINK_DMG07);
    Socket raw = dial(side.link);

    send_message(raw, bad_hello);
    turns(side.link);
    assert(link_is_up(side.link));
    skipped_ms += LINK_SILENCE_MS;
    turns(side.link);
    assert(!link_is_up(side.link));
    close_socket(raw);

    /* Three slowloris strangers lose their slots after LINK_GREETING_MS. */
    Socket strangers[3];

    for (unsigned i = 0; i < 3; i++) {
        strangers[i] = dial(side.link);
        send_raw(strangers[i], bad_hello.bytes, 7);
    }
    turns(side.link);
    skipped_ms += 2000;
    turns(side.link);
    for (unsigned i = 0; i < 3; i++) {
        send_raw(strangers[i], bad_hello.bytes + 7, 1);
    }
    turns(side.link);
    skipped_ms += LINK_GREETING_MS - 2000;
    turns(side.link);

    Socket honest = dial(side.link);

    send_message(honest, bad_hello);
    turns(side.link);
    assert(link_is_up(side.link));
    close_socket(honest);
    for (unsigned i = 0; i < 3; i++) {
        close_socket(strangers[i]);
    }
    discard(side);

    /* Client rejects bad greetings and hostile messages from a raw host. */
    Message host_hello = message(LINK_MESSAGE_HELLO, LINK_VERSION, 3);

    memcpy(host_hello.bytes + 2, "GB4PLR", 6);

    const uint64_t bad_times[] = { 2, 6 };

    for (size_t i = 0; i < sizeof(bad_times) / sizeof(bad_times[0]); i++) {
        unsigned port = 0;
        Socket listener = raw_listen(&port);
        Emulator *machine = boot_idle();
        char address[32];
        char error[256] = "";
        Message greeting = host_hello;

        greeting.bytes[8] = (uint8_t)bad_times[i];
        snprintf(address, sizeof(address), "127.0.0.1:%u", port);
        Link *client = link_open(LINK_DMG07, LINK_CONNECT, address, machine,
                                 test_clock, error, sizeof(error));

        assert(client != NULL);
        link_idle(client);
        Socket peer = accept(listener, NULL, NULL);

        assert(peer != TEST_NO_SOCKET);
        link_idle(client);
        send_message(peer, greeting);
        turns(client);
        assert(!link_is_up(client));
        close_socket(peer);
        close_socket(listener);
        link_close(client);
        emulator_destroy(machine);
    }

    const struct {
        Message msgs[2];
        size_t count;
        bool stays;
    } client_cases[] = {
        { { message(LINK_MESSAGE_LIGHT, 1, 0) }, 1, false },
        { { message(LINK_MESSAGE_BYTE, 1, 900000),
            message(LINK_MESSAGE_BYTE, 2, 900000) }, 2, false },
        { { message(LINK_MESSAGE_ANSWER, 0, 0) }, 1, false },
        { { message(LINK_MESSAGE_PROMISE, 1, 0) }, 1, false },
        { { host_hello }, 1, false },
        { { message(LINK_MESSAGE_BYTE, 0xFE, 5000) }, 1, true }
    };

    for (size_t i = 0; i < sizeof(client_cases) / sizeof(client_cases[0]);
         i++) {
        unsigned port = 0;
        Socket listener = raw_listen(&port);
        Emulator *machine = boot_idle();
        char address[32];
        char error[256] = "";

        snprintf(address, sizeof(address), "127.0.0.1:%u", port);
        Link *client = link_open(LINK_DMG07, LINK_CONNECT, address, machine,
                                 test_clock, error, sizeof(error));

        assert(client != NULL);
        link_idle(client);
        Socket peer = accept(listener, NULL, NULL);

        assert(peer != TEST_NO_SOCKET);
        link_idle(client);
        (void)receive_message(peer);
        send_message(peer, host_hello);
        turns(client);
        assert(link_is_up(client));
        for (size_t j = 0; j < client_cases[i].count; j++) {
            send_message(peer, client_cases[i].msgs[j]);
        }
        turns(client);
        assert(link_is_up(client) == client_cases[i].stays);
        close_socket(peer);
        close_socket(listener);
        link_close(client);
        emulator_destroy(machine);
    }

    /* Random noise fed to a DMG-07 client. */
    unsigned port = 0;
    Socket listener = raw_listen(&port);
    Emulator *machine = boot_idle();
    char address[32];
    char error[256] = "";
    uint32_t seed = 54321;

    snprintf(address, sizeof(address), "127.0.0.1:%u", port);
    Link *client = link_open(LINK_DMG07, LINK_CONNECT, address, machine,
                             test_clock, error, sizeof(error));

    assert(client != NULL);
    for (unsigned round = 0; round < 50; round++) {
        link_idle(client);
        Socket peer = accept(listener, NULL, NULL);

        assert(peer != TEST_NO_SOCKET);
        uint8_t noise[64];

        for (size_t j = 0; j < sizeof(noise); j++) {
            seed = seed * 1664525u + 1013904223u;
            noise[j] = (uint8_t)(seed >> 24);
        }
        if (round % 2 != 0) {
            send_message(peer, host_hello);
            noise[0] = (uint8_t)(1 + noise[0] % 5);
            memset(noise + 2, 0, 6);
            noise[15] = 0;
        }
        send_raw(peer, noise, 1 + seed % sizeof(noise));
        step_frame(client, 1);
        close_socket(peer);
        turns(client);
        skipped_ms += LINK_RETRY_MS;
    }
    close_socket(listener);
    link_close(client);
    emulator_destroy(machine);
}

int main(void)
{
#ifdef _WIN32
    WSADATA wsa;

    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
    test_addresses();
    test_games();
    test_infrared();
    test_infrared_gdma();
    test_four_players();
    test_four_players_wait();
    test_four_players_rom_change();
    test_transfer_ends_together();
    test_both_internal_clocks();
    test_pause_and_return();
    test_state_loaded_while_linked();
    test_bad_greetings();
    test_echo_never_self_links();
    test_four_players_strangers();
    test_four_players_hostile();
    test_hostile_messages();
    test_infrared_checks();
    test_noise();
    test_protocol_by_hand();
    test_silent_partner();
    test_keepalive_during_wait();
    test_calls_stay_short();

    printf("Link tests passed!\n");
#ifdef _WIN32
    WSACleanup();
#endif

    return 0;
}
