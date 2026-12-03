/**
 * @file control_int.h
 * @brief Inside the control bridge (relift/control.h): the protocol (control.c, no I/O) and the transport it runs on
 * (control_posix.c: a Unix socket; control_win.c: a named pipe).
 */
#ifndef RELIFT_CONTROL_INT_H
#define RELIFT_CONTROL_INT_H

#include <relift/control.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The values held, and the names of a client's watch list. */
#define RL_CTL_VALUES 256
#define RL_CTL_WATCH 32
/** @brief The longest request line (bytes). */
#define RL_CTL_LINE_MAX 65536
/** @brief The clients served at once. */
#define RL_CTL_CLIENTS 8
/** @brief The most a client may have unsent before it is dropped (bytes). */
#define RL_CTL_OUT_MAX (8u << 20)

/** @brief A growing text. */
typedef struct rl_ctl_buf {
    char *p;
    size_t n, cap;
    bool failed;
} rl_ctl_buf;

/** @brief What the protocol knows of one client: its subscription. */
typedef struct rl_ctl_client {
    bool subscribed, changed_only, first;
    uint32_t every;
    uint64_t last_frame, last_seq;
    char watch[RL_CTL_WATCH][(RL_CONTROL_NAME_MAX + 1)];
    uint32_t nwatch;
    uint32_t seen_gen[RL_CTL_VALUES];
} rl_ctl_client;

void rl_ctl_buf_free(rl_ctl_buf *b);

void rl_ctl_client_init(rl_ctl_client *c);

/**
 * @brief Handles one request line (n bytes, no line break) and appends the reply line, with its line break, to out.
 * Never fails: a bad line gets an error reply.
 */
void rl_ctl_handle(rl_ctl_client *c, const char *line, size_t n, rl_ctl_buf *out);

/** @brief The reply to a line that was over RL_CTL_LINE_MAX. */
void rl_ctl_too_long(rl_ctl_buf *out);

/**
 * @brief The subscription event due for c at frame, appended to out with its line break; false when none is due (not
 * subscribed, not yet n frames, or no watched value to tell).
 */
bool rl_ctl_event(rl_ctl_client *c, uint64_t frame, rl_ctl_buf *out);

/** @brief Whether c's subscription is due at frame and wants a value to be published (see relift_control_wants). */
bool rl_ctl_due(const rl_ctl_client *c, uint64_t frame);

/** @brief Tells the protocol how many clients are connected (the `status` reply says). */
void rl_ctl_set_clients(uint32_t n);

/** @brief Forgets every value (tests). */
void rl_ctl_reset_values(void);

/** @brief Turns a published value on without a socket (tests of the protocol alone). */
void rl_ctl_test_enable(bool on);

/* ---- the transport: client ids are 0 to RL_CTL_CLIENTS - 1 */

/** @brief Starts listening on path (a socket path; a pipe name on Windows). False with a reason in err. */
bool rl_ctl_io_open(const char *path, char *err, size_t err_size);
/** @brief A client that connected since the last call, or -1. */
int rl_ctl_io_accept(void);
/** @brief Up to n bytes a client sent: the count, 0 for none now, -1 when it has gone. */
long rl_ctl_io_read(int id, void *buf, size_t n);
/** @brief Sends all n bytes, waiting at most a second; false when the client has gone or is not reading. */
bool rl_ctl_io_write(int id, const void *buf, size_t n);
void rl_ctl_io_close_client(int id);
void rl_ctl_io_close(void);
/** @brief Sleeps up to ms, less when a client wrote or connected. */
void rl_ctl_io_wait(unsigned ms);

#endif
