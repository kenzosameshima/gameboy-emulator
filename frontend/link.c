/* getaddrinfo() and the rest of POSIX, which -std=c23 leaves out. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#endif

#include "dmg07.h"
#include "link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* GCC's analyzer loses sight of a socket kept in a struct and calls it leaked;
 * disconnect() and link_close() close them all. */
#ifndef __clang__
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#endif

/*
 * The few differences between POSIX sockets and Winsock. All sockets are
 * non-blocking; only wait_for() waits, for as long as it is told to.
 */
#ifdef _WIN32

#include <winsock2.h>
#include <ws2tcpip.h>

typedef SOCKET Socket;

#define NO_SOCKET INVALID_SOCKET

static bool sockets_start(void)
{
    WSADATA data;

    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

static void sockets_stop(void)
{
    WSACleanup();
}

static void socket_close(Socket socket)
{
    closesocket(socket);
}

static bool set_non_blocking(Socket socket)
{
    u_long on = 1;

    /* FIONBIO is unsigned and the parameter is not. */
    return ioctlsocket(socket, (long)FIONBIO, &on) == 0;
}

/* Whether the last call failed only because it would have had to wait. */
static bool would_wait(void)
{
    int error = WSAGetLastError();

    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}

static bool set_flag(Socket socket, int level, int name)
{
    BOOL on = TRUE;

    return setsockopt(socket, level, name, (const char *)&on,
                      sizeof(on)) == 0;
}

/* Another program could otherwise take the same port. */
static bool set_listen_option(Socket socket)
{
    return set_flag(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE);
}

static int socket_send(Socket socket, const uint8_t *data, size_t size)
{
    return send(socket, (const char *)data, (int)size, 0);
}

static int socket_receive(Socket socket, uint8_t *data, size_t size)
{
    return recv(socket, (char *)data, (int)size, 0);
}

/* select() and not WSAPoll(), which did not report a refused connection before
 * Windows 10 2004. A refused one is in the third set. */
static bool wait_for(Socket socket, bool to_write, uint32_t wait_ms)
{
    fd_set set;
    fd_set failed;
    struct timeval time = {
        .tv_sec = (long)(wait_ms / 1000),
        .tv_usec = (long)(wait_ms % 1000 * 1000)
    };

    FD_ZERO(&set);
    FD_ZERO(&failed);
    FD_SET(socket, &set);
    FD_SET(socket, &failed);

    return select(0, to_write ? NULL : &set, to_write ? &set : NULL, &failed,
                  &time) > 0;
}

#else

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

typedef int Socket;

#define NO_SOCKET (-1)

/* A partner that is gone must be an error, not a signal. */
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static bool sockets_start(void)
{
    return true;
}

static void sockets_stop(void)
{
}

static void socket_close(Socket socket)
{
    close(socket);
}

static bool set_non_blocking(Socket socket)
{
    int flags = fcntl(socket, F_GETFL);

    return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}

static bool would_wait(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS ||
           errno == EINTR;
}

static bool set_flag(Socket socket, int level, int name)
{
    int on = 1;

    return setsockopt(socket, level, name, &on, sizeof(on)) == 0;
}

/* The port of a session that has just ended can be used again at once. */
static bool set_listen_option(Socket socket)
{
    return set_flag(socket, SOL_SOCKET, SO_REUSEADDR);
}

static int socket_send(Socket socket, const uint8_t *data, size_t size)
{
    return (int)send(socket, data, size, SEND_FLAGS);
}

static int socket_receive(Socket socket, uint8_t *data, size_t size)
{
    return (int)recv(socket, data, size, 0);
}

static bool wait_for(Socket socket, bool to_write, uint32_t wait_ms)
{
    struct pollfd poll_socket = {
        .fd = socket,
        .events = to_write ? POLLOUT : POLLIN
    };

    return poll(&poll_socket, 1, (int)wait_ms) > 0;
}

#endif

enum {
    /* The shortest transfer: from the SC write to the last of 16 clock edges
     * is more than 15 * 256 T-cycles of the CPU, in double speed half of that
     * in real ones. A DIV write or the fast clock can make it shorter; see
     * take_pending(). */
    LOOKAHEAD = 15 * 256 / 2,
    /* A promise is renewed each time it can move on by this much. */
    PROMISE_STEP = 512,
    /* What the longest usual step runs past the time it was meant to end at. */
    STEP_CYCLES = 24,
    /* A CGB general-purpose VRAM DMA of 2 KiB takes about 4124 T-cycles. */
    LONGEST_STEP = 4128,
    /* As emulator_run_frame() has it while the LCD is off. */
    FRAME_CYCLES = 70224,

    SIGN_OF_LIFE_MS = 1000,
    /* Read in one go at most, so that a flood cannot hold the caller. */
    MESSAGES_AT_ONCE = 64,
    /* Changes of light on their way: a partner can be a promise ahead, a
     * receiver can overshoot by a VRAM DMA, and each change is seen a promise
     * late. A store takes at least 4 T-cycles. */
    LIGHTS = (2 * LOOKAHEAD + LONGEST_STEP) / 4 + STEP_CYCLES
};

/* Times beyond this are nonsense: the game would have run for 34,000 years. */
#define LAST_TIME ((uint64_t)1 << 62)

static const char MAGIC[][6] = {
    [LINK_CABLE] = { 'G', 'B', 'L', 'I', 'N', 'K' },
    [LINK_INFRARED] = { 'G', 'B', 'L', 'I', 'T', 'E' },
    [LINK_DMG07] = { 'G', 'B', '4', 'P', 'L', 'R' }
};

typedef enum Connection {
    CONNECTION_NONE,
    CONNECTION_STARTING,        /* connect() is under way */
    CONNECTION_GREETING,        /* the partner's first message is to come */
    CONNECTION_UP
} Connection;

typedef struct Message {
    uint8_t type;
    uint8_t byte;
    uint64_t time;
} Message;

/* A console at the adapter, other than the one it is with. */
typedef struct Player {
    Socket socket;              /* NO_SOCKET for none */
    bool up;                    /* it has said hello */
    bool awaited;               /* its answer to the last byte is to come */
    uint32_t heard_at;
    uint32_t sent_at;
    uint8_t received[LINK_MESSAGE_SIZE];
    size_t received_size;
    uint64_t joined;            /* its time 0 in this console's */
} Player;

struct Link {
    LinkKind kind;
    LinkRole role;
    Emulator *emulator;
    LinkClockFn clock;

    struct sockaddr_in address;
    Socket listener;            /* NO_SOCKET for LINK_CONNECT */
    Socket partner;             /* NO_SOCKET for CONNECTION_NONE */
    Connection connection;

    uint32_t closed_at;         /* in the caller's milliseconds */
    uint32_t heard_at;
    uint32_t sent_at;

    uint8_t received[LINK_MESSAGE_SIZE];    /* the start of a message */
    size_t received_size;

    /* T-cycles of real time since the two were linked. */
    uint64_t now;
    uint64_t limit;             /* the partner's promise */
    uint64_t promised;          /* this console's */

    /* This console's transfer. */
    bool started;               /* and the partner has not been told */
    uint8_t started_byte;
    bool awaiting;              /* the answer; the machine stands still */
    bool answer_unwanted;       /* its transfer is gone */
    uint8_t answer;
    unsigned answer_bits;       /* of it still to be shifted in */

    /* The partner's transfer, until this console gets to its end. */
    bool pending;
    uint8_t pending_byte;
    uint64_t pending_end;

    /* Infrared. */
    bool light;                 /* what the receiver sees */
    bool led_sent;              /* what the partner knows */
    struct {
        uint64_t time;          /* to be seen at */
        bool on;
    } lights[LIGHTS];           /* the partner's changes: a ring */
    size_t first_light;
    size_t light_count;

    /* The 4-player adapter, with LINK_LISTEN. `players` is without this
     * console, which is player 1; `replies` is with it. */
    Dmg07 adapter;
    Player players[DMG07_PLAYERS - 1];
    uint8_t replies[DMG07_PLAYERS];
    uint64_t byte_end;          /* when the byte under way ends */
    bool byte_taken;            /* by this console */
    bool adapter_reset;         /* restart after the byte under way */

    /* The frame that link_run_frame() is in. */
    bool in_frame;
    uint64_t frame;             /* emulator_frame_count() at its start */
    uint64_t frame_cycles;
    EmulatorStatus status;
};

/* ---- The connection ---- */

static void set_light(Link *link, bool on)
{
    if (link->kind == LINK_INFRARED) {
        link->light = on;
        emulator_set_infrared_light(link->emulator, on);
    }
}

/* The console goes on alone. A transfer in progress takes in ones. */
static void disconnect(Link *link)
{
    if (link->partner != NO_SOCKET) {
        socket_close(link->partner);
        link->partner = NO_SOCKET;
    }

    link->connection = CONNECTION_NONE;
    link->closed_at = link->clock();
    link->awaiting = false;
    link->answer_bits = 0;
    link->pending = false;
    link->light_count = 0;
    set_light(link, false);
}

static bool has_adapter(const Link *link)
{
    return link->kind == LINK_DMG07 && link->role == LINK_LISTEN;
}

/*
 * A partner that keeps up never has more than a few messages waiting, far less
 * than a socket buffers. If they do not fit it has stopped reading, and is
 * given up.
 */
static bool send_to(const Link *link, Socket socket, Message message)
{
    uint8_t data[LINK_MESSAGE_SIZE] = { message.type, message.byte };

    if (message.type == LINK_MESSAGE_HELLO) {
        memcpy(data + 2, MAGIC[link->kind], sizeof(MAGIC[0]));
    }

    for (unsigned i = 0; i < 8; i++) {
        data[8 + i] = (uint8_t)(message.time >> (8 * i));
    }

    return socket_send(socket, data, sizeof(data)) == (int)sizeof(data);
}

static void send_message(Link *link, Message message)
{
    if (!send_to(link, link->partner, message)) {
        disconnect(link);
        return;
    }

    link->sent_at = link->clock();
}

static uint64_t role_number(LinkRole role)
{
    return role == LINK_LISTEN ? 1 : 2;
}

static void greet(Link *link)
{
    link->connection = CONNECTION_GREETING;
    link->heard_at = link->clock();
    link->received_size = 0;
    send_message(link, (Message){
        .type = LINK_MESSAGE_HELLO,
        .byte = LINK_VERSION,
        .time = role_number(link->role)
    });
}

/* Both sides count from here, and each may assume the other's first promise. */
static void linked(Link *link)
{
    link->connection = CONNECTION_UP;
    link->now = 0;
    link->limit = LOOKAHEAD;
    link->promised = LOOKAHEAD;
    link->started = false;
    link->awaiting = false;
    link->answer_unwanted = false;
    link->answer_bits = 0;
    link->pending = false;
    link->led_sent = false;
}

/* False for a message that no version of this kind of link sends. */
static bool read_message(const Link *link, const uint8_t *data,
                         Message *message)
{
    static const uint8_t nothing[sizeof(MAGIC[0])] = { 0 };

    *message = (Message){ .type = data[0], .byte = data[1] };

    for (unsigned i = 0; i < 8; i++) {
        message->time |= (uint64_t)data[8 + i] << (8 * i);
    }

    return message->time <= LAST_TIME &&
           memcmp(data + 2, message->type == LINK_MESSAGE_HELLO
                                ? (const void *)MAGIC[link->kind] : nothing,
                  sizeof(nothing)) == 0;
}

/*
 * Reads a message and does what it says. False for one that makes no sense,
 * at all or now.
 */
static bool handle_message(Link *link, const uint8_t *data)
{
    Message message;

    if (!read_message(link, data, &message)) {
        return false;
    }

    if (link->connection != CONNECTION_UP) {
        LinkRole other = link->role == LINK_LISTEN ? LINK_CONNECT
                                                   : LINK_LISTEN;

        if (message.type != LINK_MESSAGE_HELLO ||
            message.byte != LINK_VERSION ||
            !(link->kind == LINK_DMG07
                  ? message.time >= 3 && message.time <= DMG07_PLAYERS + 1
                  : message.time == role_number(other))) {
            return false;
        }

        linked(link);
        return true;
    }

    switch (message.type) {
        case LINK_MESSAGE_PROMISE:
            if (message.byte != 0) {
                return false;
            }
            break;

        case LINK_MESSAGE_BYTE:
            /* The partner stands still until the last one is answered. */
            if (link->kind == LINK_INFRARED || link->pending) {
                return false;
            }
            link->pending = true;
            link->pending_byte = message.byte;
            link->pending_end = message.time;
            break;

        case LINK_MESSAGE_ANSWER:
            if (!link->awaiting || message.time != 0) {
                return false;
            }
            link->awaiting = false;
            link->answer = message.byte;
            link->answer_bits = link->answer_unwanted ? 0 : 8;
            link->answer_unwanted = false;
            return true;

        case LINK_MESSAGE_LIGHT:
            if (link->kind != LINK_INFRARED || message.byte > 1 ||
                message.time > link->promised + LONGEST_STEP ||
                link->light_count == LIGHTS) {
                return false;
            }
            {
                size_t at = (link->first_light + link->light_count) % LIGHTS;

                link->lights[at].time = message.time + LOOKAHEAD;
                link->lights[at].on = message.byte != 0;
                link->light_count++;
            }
            return true;

        default:
            return false;
    }

    /* The start of a transfer promises that nothing comes before its end. */
    if (message.time > link->limit) {
        link->limit = message.time;
    }

    return true;
}

/* Whether a whole message is there. False with `*gone` set if there never will
 * be one. */
static bool receive(const Link *link, Socket socket, uint8_t *data,
                    size_t *data_size, uint32_t *heard_at, bool *gone)
{
    int size = socket_receive(socket, data + *data_size,
                              LINK_MESSAGE_SIZE - *data_size);

    *gone = size == 0 || (size < 0 && !would_wait());

    if (size <= 0) {
        return false;
    }

    *data_size = (*data_size + (size_t)size) % LINK_MESSAGE_SIZE;

    if (*data_size == 0) {
        *heard_at = link->clock();
    }

    return *data_size == 0;
}

static void receive_messages(Link *link)
{
    for (unsigned i = 0; i < MESSAGES_AT_ONCE; i++) {
        bool gone;
        bool whole = receive(link, link->partner, link->received,
                             &link->received_size, &link->heard_at, &gone);

        if (gone || (whole && !handle_message(link, link->received))) {
            disconnect(link);
            return;
        }

        if (!whole) {
            return;
        }
    }
}

/* Messages are small and waited for, so none is held back to be joined with
 * the next. */
static bool prepare(Socket socket)
{
#if !defined(_WIN32) && !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
    if (!set_flag(socket, SOL_SOCKET, SO_NOSIGPIPE)) {
        return false;
    }
#endif
    return set_non_blocking(socket) &&
           set_flag(socket, IPPROTO_TCP, TCP_NODELAY);
}

/* A link has two ends: others that come are turned away. */
static void accept_partner(Link *link)
{
    for (unsigned i = 0; i < 4; i++) {
        Socket caller = accept(link->listener, NULL, NULL);

        if (caller == NO_SOCKET) {
            return;
        }

        if (link->connection != CONNECTION_NONE || !prepare(caller)) {
            socket_close(caller);
            continue;
        }

        link->partner = caller;
        greet(link);
    }
}

static void call_partner(Link *link)
{
    link->partner = socket(AF_INET, SOCK_STREAM, 0);

    if (link->partner == NO_SOCKET || !prepare(link->partner)) {
        disconnect(link);
        return;
    }

    if (connect(link->partner, (const struct sockaddr *)&link->address,
                sizeof(link->address)) == 0) {
        greet(link);
    } else if (would_wait()) {
        link->connection = CONNECTION_STARTING;
        link->heard_at = link->clock();
    } else {
        disconnect(link);
    }
}

static void finish_call(Link *link)
{
    int error = 0;
    socklen_t size = sizeof(error);

    if (!wait_for(link->partner, true, 0)) {
        return;
    }

    if (getsockopt(link->partner, SOL_SOCKET, SO_ERROR, (void *)&error,
                   &size) != 0 || error != 0) {
        disconnect(link);
        return;
    }

    greet(link);
}

/* ---- The players at the adapter ---- */

static void drop_player(Player *player)
{
    if (player->socket != NO_SOCKET) {
        socket_close(player->socket);
    }

    *player = (Player){ .socket = NO_SOCKET };
}

static void send_to_player(Link *link, Player *player, Message message)
{
    player->sent_at = link->clock();

    if (!send_to(link, player->socket, message)) {
        drop_player(player);
    }
}

/* The byte under way. */
static void send_byte(Link *link, unsigned at)
{
    Player *player = &link->players[at];

    if (player->up) {
        player->awaited = true;
        /* The shortest adapter byte gap is 4257 T-cycles, above the longest
         * single step (about 4124 in a CGB VRAM DMA), so byte_end >= joined. */
        send_to_player(link, player, (Message){
            .type = LINK_MESSAGE_BYTE,
            .byte = dmg07_output(&link->adapter, at + 1),
            .time = link->byte_end - player->joined
        });
    }
}

/* A fourth caller is turned away. */
static void accept_players(Link *link)
{
    for (unsigned i = 0; i < 4; i++) {
        Socket caller = accept(link->listener, NULL, NULL);
        unsigned free = 0;

        if (caller == NO_SOCKET) {
            return;
        }

        while (free < DMG07_PLAYERS - 1 &&
               link->players[free].socket != NO_SOCKET) {
            free++;
        }

        if (free == DMG07_PLAYERS - 1 || !prepare(caller)) {
            socket_close(caller);
            continue;
        }

        link->players[free] = (Player){
            .socket = caller, .heard_at = link->clock()
        };
    }
}

/* False for a message that makes no sense, at all or now. */
static bool handle_player(Link *link, unsigned at)
{
    Player *player = &link->players[at];
    Message message;

    if (!read_message(link, player->received, &message)) {
        return false;
    }

    if (!player->up) {
        if (message.type != LINK_MESSAGE_HELLO ||
            message.byte != LINK_VERSION ||
            message.time != role_number(LINK_CONNECT)) {
            return false;
        }

        player->up = true;
        player->joined = link->now;
        send_to_player(link, player, (Message){
            .type = LINK_MESSAGE_HELLO,
            .byte = LINK_VERSION,
            .time = at + 3
        });

        /* It is in time for the byte under way, unless that has ended. */
        if (link->now < link->byte_end) {
            send_byte(link, at);
        }
        return true;
    }

    if (message.type == LINK_MESSAGE_ANSWER && player->awaited &&
        message.time == 0) {
        player->awaited = false;
        link->replies[at + 1] = message.byte;
        return true;
    }

    /* A sign of life. */
    return message.type == LINK_MESSAGE_PROMISE && message.byte == 0;
}

static void update_players(Link *link)
{
    accept_players(link);

    for (unsigned at = 0; at < DMG07_PLAYERS - 1; at++) {
        Player *player = &link->players[at];

        for (unsigned i = 0;
             i < MESSAGES_AT_ONCE && player->socket != NO_SOCKET; i++) {
            bool gone;
            bool whole = receive(link, player->socket, player->received,
                                 &player->received_size, &player->heard_at,
                                 &gone);

            if (gone || (whole && !handle_player(link, at))) {
                drop_player(player);
            } else if (!whole) {
                break;
            }
        }

        if (player->socket != NO_SOCKET &&
            link->clock() - player->heard_at >=
                (player->up ? LINK_SILENCE_MS : LINK_GREETING_MS)) {
            drop_player(player);
        }

        if (player->up && link->clock() - player->sent_at >= SIGN_OF_LIFE_MS) {
            send_to_player(link, player, (Message){
                .type = LINK_MESSAGE_PROMISE
            });
        }
    }
}

/* The first player whose answer is to come, or NULL. */
static const Player *awaited_player(const Link *link)
{
    for (unsigned at = 0; at < DMG07_PLAYERS - 1; at++) {
        if (link->players[at].awaited) {
            return &link->players[at];
        }
    }

    return NULL;
}

/* Does what there is to do on the network, without waiting. */
static void update(Link *link)
{
    if (has_adapter(link)) {
        update_players(link);
        return;
    }

    if (link->listener != NO_SOCKET) {
        accept_partner(link);
    } else if (link->connection == CONNECTION_NONE &&
               link->clock() - link->closed_at >= LINK_RETRY_MS) {
        call_partner(link);
    }

    if (link->connection == CONNECTION_STARTING) {
        finish_call(link);
    }

    if (link->connection == CONNECTION_GREETING ||
        link->connection == CONNECTION_UP) {
        receive_messages(link);
    }

    /* After reading, so that it is not this side's own silence. */
    uint32_t patience = link->connection == CONNECTION_GREETING
        ? LINK_GREETING_MS : LINK_SILENCE_MS;

    if (link->connection != CONNECTION_NONE &&
        link->clock() - link->heard_at >= patience) {
        disconnect(link);
    }

    if (link->connection == CONNECTION_UP &&
        link->clock() - link->sent_at >= SIGN_OF_LIFE_MS) {
        send_message(link, (Message){
            .type = LINK_MESSAGE_PROMISE,
            .time = link->promised
        });
    }
}

/* ---- The transfers ---- */

/* The emulator's serial output: called as a transfer starts. */
static void transfer_started(void *context, uint8_t byte)
{
    Link *link = context;

    link->started = true;
    link->started_byte = byte;
    link->answer_bits = 0;
}

/* The bits of the answer, highest first. Without one there is no partner, and
 * the line reads ones. */
static bool shift_answer(void *context, bool bit)
{
    Link *link = context;

    (void)bit;      /* the partner has the whole byte */

    if (link->answer_bits == 0) {
        return true;
    }

    link->answer_bits--;

    return (link->answer >> link->answer_bits & 1) != 0;
}

/* Tells the partner about a transfer that has just started. */
static void send_started(Link *link)
{
    if (!link->started) {
        return;
    }

    link->started = false;

    if (link->connection != CONNECTION_UP) {
        return;
    }

    link->awaiting = true;
    send_message(link, (Message){
        .type = LINK_MESSAGE_BYTE,
        .byte = link->started_byte,
        .time = link->now + emulator_transfer_cycles_left(link->emulator)
    });
}

/* Clocks a byte through the port. A console that does not listen gives 0. */
static uint8_t swap_byte(Emulator *emulator, uint8_t byte)
{
    uint8_t out = 0;

    for (unsigned bit = 8; bit-- > 0;) {
        out = (uint8_t)(out << 1 |
                        (emulator_link_clock(emulator, (byte >> bit & 1) != 0)
                             ? 1 : 0));
    }

    return out;
}

/*
 * Takes the partner's byte in, once this console is at the end of its transfer.
 * If it has started one itself it cannot get there, and does not have to: on
 * its own clock the port does not listen, whenever it is.
 */
static void take_pending(Link *link)
{
    if (!link->pending || (link->now < link->pending_end && !link->awaiting)) {
        return;
    }

    uint8_t answer = swap_byte(link->emulator, link->pending_byte);

    link->pending = false;

    /* Too late: this moment is the transfer's end from now on. What was
     * promised still holds for the partner, who only has less to wait. */
    if (link->now > link->pending_end + STEP_CYCLES) {
        link->now = link->pending_end;
    }

    send_message(link, (Message){
        .type = LINK_MESSAGE_ANSWER,
        .byte = answer
    });
}

/* The adapter: ends the byte under way, once this console is there and the
 * others have answered, and sends the next. */
static void clock_players(Link *link)
{
    if (link->now < link->byte_end) {
        return;
    }

    if (!link->byte_taken && !link->adapter_reset) {
        link->byte_taken = true;
        link->replies[0] = swap_byte(link->emulator,
                                     dmg07_output(&link->adapter, 0));
    }

    if (awaited_player(link) != NULL) {
        return;
    }

    if (link->adapter_reset) {
        link->adapter_reset = false;
        link->byte_end += dmg07_start(&link->adapter);
    } else {
        link->byte_end += dmg07_reply(&link->adapter, link->replies);
    }
    link->byte_taken = false;
    memset(link->replies, 0, sizeof(link->replies));

    for (unsigned at = 0; at < DMG07_PLAYERS - 1; at++) {
        send_byte(link, at);
    }
}

/* Tells the partner how far it can go, if that is `step` further than it knows. */
static void renew_promise(Link *link, uint64_t step)
{
    /* The adapter does not care. */
    if (link->kind == LINK_DMG07 || link->connection != CONNECTION_UP ||
        link->now + LOOKAHEAD < link->promised + step) {
        return;
    }

    link->promised = link->now + LOOKAHEAD;
    send_message(link, (Message){
        .type = LINK_MESSAGE_PROMISE,
        .time = link->promised
    });
}

/* The time the machine can run to by itself. */
static uint64_t next_stop(const Link *link)
{
    if (has_adapter(link)) {
        return link->byte_end;
    }

    if (link->connection != CONNECTION_UP) {
        return UINT64_MAX;
    }

    if (link->awaiting) {
        return link->now;
    }

    if (link->pending && link->pending_end < link->limit) {
        return link->pending_end;
    }

    return link->limit;
}

/* ---- The machine ---- */

static bool frame_is_over(const Link *link)
{
    return emulator_frame_count(link->emulator) != link->frame ||
           link->frame_cycles >= FRAME_CYCLES;
}

/* The partner's light, as this console gets to it. */
static void see_light(Link *link)
{
    while (link->light_count != 0 &&
           link->lights[link->first_light].time <= link->now) {
        set_light(link, link->lights[link->first_light].on);
        link->first_light = (link->first_light + 1) % LIGHTS;
        link->light_count--;
    }
}

/* Tells the partner if this console's light is not as it knows it. */
static void send_light(Link *link)
{
    bool led = emulator_infrared_led(link->emulator);

    if (link->kind == LINK_INFRARED && link->connection == CONNECTION_UP &&
        led != link->led_sent) {
        link->led_sent = led;
        send_message(link, (Message){
            .type = LINK_MESSAGE_LIGHT,
            .byte = led ? 1 : 0,
            .time = link->now
        });
    }
}

/* Runs until a stop, a transfer that starts, the end of the frame or the time
 * for a new promise. False if the machine cannot run at all. */
static bool run_machine(Link *link)
{
    Emulator *emulator = link->emulator;
    uint64_t stop = next_stop(link);

    if (stop > link->now + PROMISE_STEP) {
        stop = link->now + PROMISE_STEP;
    }

    while (link->now < stop && !link->started && !frame_is_over(link)) {
        see_light(link);

        uint64_t before = emulator_cycles(emulator);

        link->status = emulator_step(emulator);

        uint64_t passed = emulator_cycles(emulator) - before;

        link->now += passed;
        link->frame_cycles += passed;
        send_light(link);

        /* A locked CPU is all that can go wrong in a machine that runs. */
        if (link->status != EMULATOR_OK && !emulator_is_stalled(emulator)) {
            return false;
        }
    }

    return true;
}

bool link_run_frame(Link *link, uint32_t wait_ms, EmulatorStatus *status)
{
    uint32_t start = link->clock();

    if (!link->in_frame) {
        link->in_frame = true;
        link->frame = emulator_frame_count(link->emulator);
        link->frame_cycles = 0;
        link->status = EMULATOR_OK;
    }

    for (;;) {
        update(link);
        send_started(link);
        take_pending(link);

        if (has_adapter(link)) {
            clock_players(link);
        }

        bool runs = run_machine(link);

        if (!runs || frame_is_over(link)) {
            break;
        }

        send_started(link);

        if (link->now < next_stop(link)) {
            renew_promise(link, PROMISE_STEP);
            continue;
        }

        const Player *awaited = awaited_player(link);

        if (link->pending || (has_adapter(link) && awaited == NULL)) {
            continue;
        }

        /* The partner may be waiting, too, for the rest of this. */
        renew_promise(link, 1);

        uint32_t waited = link->clock() - start;

        if (waited >= wait_ms) {
            return false;
        }

        uint32_t wait = wait_ms - waited;

        if (wait > SIGN_OF_LIFE_MS) {
            wait = SIGN_OF_LIFE_MS;
        }

        if (awaited != NULL) {
            wait_for(awaited->socket, false, wait);
        } else if (link->connection == CONNECTION_UP) {
            wait_for(link->partner, false, wait);
        }
    }

    renew_promise(link, 1);
    link->in_frame = false;

    if (link->status == EMULATOR_OK && emulator_is_stalled(link->emulator)) {
        link->status = EMULATOR_STALLED;
    }

    *status = link->status;

    return true;
}

void link_idle(Link *link)
{
    update(link);
    renew_promise(link, 1);
}

void link_machine_changed(Link *link)
{
    set_light(link, link->light);
    link->started = false;
    link->answer_bits = 0;
    link->answer_unwanted = link->awaiting;
    link->in_frame = false;
}

void link_rom_changed(Link *link)
{
    link_machine_changed(link);

    if (has_adapter(link)) {
        link->adapter_reset = true;
    }
}

/* ---- Opening and closing ---- */

/* A whole number up to 65535, and nothing else. */
static bool parse_port(const char *text, unsigned *port)
{
    unsigned value = 0;

    if (*text == '\0') {
        return false;
    }

    for (; *text != '\0'; text++) {
        if (*text < '0' || *text > '9') {
            return false;
        }

        value = value * 10 + (unsigned)(*text - '0');

        if (value > 65535) {
            return false;
        }
    }

    *port = value;

    return true;
}

static bool find_address(Link *link, const char *text, char *error,
                         size_t error_size)
{
    char host[128] = "127.0.0.1";
    const char *colon = strrchr(text, ':');
    unsigned port = 0;
    bool valid = parse_port(colon == NULL ? text : colon + 1, &port) &&
                 (port != 0 || link->role == LINK_LISTEN);

    if (valid && colon != NULL) {
        size_t size = (size_t)(colon - text);

        valid = size != 0 && size < sizeof(host);

        if (valid) {
            memcpy(host, text, size);
            host[size] = '\0';
        }
    }

    if (!valid) {
        snprintf(error, error_size, "\"%s\" is not a port or an address and a "
                 "port", text);
        return false;
    }

    struct addrinfo wanted = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
        .ai_flags = link->role == LINK_LISTEN ? AI_NUMERICHOST : 0
    };
    struct addrinfo *found = NULL;

    if (getaddrinfo(host, NULL, &wanted, &found) != 0 || found == NULL) {
        snprintf(error, error_size, "there is no address \"%s\"", host);
        return false;
    }

    memcpy(&link->address, found->ai_addr, sizeof(link->address));
    link->address.sin_port = htons((uint16_t)port);
    freeaddrinfo(found);

    return true;
}

static bool start_listening(Link *link, char *error, size_t error_size)
{
    socklen_t size = sizeof(link->address);

    link->listener = socket(AF_INET, SOCK_STREAM, 0);

    if (link->listener != NO_SOCKET &&
        set_non_blocking(link->listener) &&
        set_listen_option(link->listener) &&
        bind(link->listener, (const struct sockaddr *)&link->address,
             size) == 0 &&
        listen(link->listener, DMG07_PLAYERS - 1) == 0 &&
        getsockname(link->listener, (struct sockaddr *)&link->address,
                    &size) == 0) {
        return true;
    }

    snprintf(error, error_size, "cannot listen on port %u; it may be in use",
             link_port(link));

    return false;
}

Link *link_open(
    LinkKind kind,
    LinkRole role,
    const char *address,
    Emulator *emulator,
    LinkClockFn clock,
    char *error,
    size_t error_size
)
{
    if (!sockets_start()) {
        snprintf(error, error_size, "there is no network");
        return NULL;
    }

    Link *link = calloc(1, sizeof(*link));

    if (link == NULL) {
        snprintf(error, error_size, "out of memory");
        sockets_stop();
        return NULL;
    }

    link->kind = kind;
    link->role = role;
    link->clock = clock;
    link->listener = NO_SOCKET;
    link->partner = NO_SOCKET;
    link->closed_at = clock() - LINK_RETRY_MS;      /* calls at once */
    link->byte_end = dmg07_start(&link->adapter);

    for (unsigned at = 0; at < DMG07_PLAYERS - 1; at++) {
        link->players[at].socket = NO_SOCKET;
    }

    if (!find_address(link, address, error, error_size) ||
        (role == LINK_LISTEN && !start_listening(link, error, error_size))) {
        link_close(link);
        return NULL;
    }

    link->emulator = emulator;
    if (kind == LINK_CABLE) {
        emulator_set_serial_output(emulator, transfer_started, link);
        emulator_set_link(emulator, shift_answer, link);
    }

    return link;
}

void link_close(Link *link)
{
    if (link == NULL) {
        return;
    }

    if (link->kind == LINK_CABLE) {
        emulator_set_serial_output(link->emulator, NULL, NULL);
        emulator_set_link(link->emulator, NULL, NULL);
    }
    disconnect(link);

    for (unsigned at = 0; at < DMG07_PLAYERS - 1; at++) {
        drop_player(&link->players[at]);
    }

    if (link->listener != NO_SOCKET) {
        socket_close(link->listener);
    }

    free(link);
    sockets_stop();
}

bool link_is_up(const Link *link)
{
    for (unsigned at = 0; at < DMG07_PLAYERS - 1; at++) {
        if (link->players[at].up) {
            return true;
        }
    }

    return link->connection == CONNECTION_UP;
}

unsigned link_port(const Link *link)
{
    return ntohs(link->address.sin_port);
}
