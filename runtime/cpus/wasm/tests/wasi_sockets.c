#undef poll
#include <arpa/inet.h>
#include <assert.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "uvwasi.h"
#include "uv.h"

enum { FIRST = 3, SECOND = 4 };
static uvwasi_t wasi;
static _Thread_local uv_sem_t* waiting;

int wasi_socket_test_poll(struct pollfd* fds, nfds_t count, int timeout) {
  if (waiting != NULL && count == 1 && (fds[0].events & POLLIN) && timeout != 0) {
    uv_sem_post(waiting);
    waiting = NULL;
  }
  return poll(fds, count, timeout);
}

static void watchdog(int signal_number) {
  static const char message[] = "WASI socket case timed out\n";
  (void) signal_number;
  (void) write(STDERR_FILENO, message, sizeof(message) - 1);
  _exit(124);
}

static void check(uvwasi_errno_t got, uvwasi_errno_t want) {
  if (got != want) {
    fprintf(stderr, "got %s, expected %s\n", uvwasi_embedder_err_code_to_string(got),
            uvwasi_embedder_err_code_to_string(want));
    abort();
  }
}

static int listener(struct sockaddr_in* addr) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  socklen_t len = sizeof(*addr);
  assert(fd >= 0);
  *addr = (struct sockaddr_in) { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
  assert(bind(fd, (const struct sockaddr*) addr, len) == 0);
  assert(getsockname(fd, (struct sockaddr*) addr, &len) == 0);
  assert(listen(fd, 1) == 0);
  return fd;
}

static uvwasi_errno_t init(uvwasi_preopen_socket_t* endpoints, uvwasi_size_t count) {
  uvwasi_options_t options;
  uvwasi_options_init(&options);
  options.preopen_socketc = count;
  options.preopen_sockets = endpoints;
  return uvwasi_init(&wasi, &options);
}

static void connected(int* peers, uvwasi_size_t count) {
  int servers[2];
  uvwasi_preopen_socket_t endpoints[2];
  assert(count <= 2);
  for (uvwasi_size_t i = 0; i < count; ++i) {
    struct sockaddr_in addr;
    servers[i] = listener(&addr);
    endpoints[i] = (uvwasi_preopen_socket_t) { "127.0.0.1", ntohs(addr.sin_port), 1 };
  }
  check(init(endpoints, count), UVWASI_ESUCCESS);
  for (uvwasi_size_t i = 0; i < count; ++i) {
    peers[i] = accept(servers[i], NULL, NULL);
    assert(peers[i] >= 0);
    assert(close(servers[i]) == 0);
  }
}

static void recv_case(const char* name) {
  int peer;
  connected(&peer, 1);
  char a[3] = "--", b[5] = "----";
  uvwasi_iovec_t v[] = {{NULL, 0}, {a, 2}, {b, 4}};
  uvwasi_size_t n = 99;
  uvwasi_roflags_t flags = 99;
  if (strcmp(name, "scatter") == 0) {
    assert(send(peer, "abcdef", 6, 0) == 6);
    check(uvwasi_sock_recv(&wasi, FIRST, v + 1, 2, UVWASI_SOCK_RECV_WAITALL, &n, &flags), UVWASI_ESUCCESS);
    assert(n == 6 && flags == 0 && strcmp(a, "ab") == 0 && strcmp(b, "cdef") == 0);
  } else if (strcmp(name, "peek") == 0) {
    assert(send(peer, "abcde", 5, 0) == 5);
    assert(shutdown(peer, SHUT_WR) == 0);
    check(uvwasi_sock_recv(&wasi, FIRST, v, 3, UVWASI_SOCK_RECV_PEEK | UVWASI_SOCK_RECV_WAITALL,
                           &n, &flags), UVWASI_ESUCCESS);
    assert(n == 5 && flags == 0 && strcmp(a, "ab") == 0 && strcmp(b, "cde-") == 0);
    memset(a, '-', 2);
    memset(b, '-', 4);
    check(uvwasi_sock_recv(&wasi, FIRST, v, 3, UVWASI_SOCK_RECV_WAITALL, &n, &flags), UVWASI_ESUCCESS);
    assert(n == 5 && flags == 0 && strcmp(a, "ab") == 0 && strcmp(b, "cde-") == 0);
  } else if (strcmp(name, "eof") == 0) {
    assert(shutdown(peer, SHUT_WR) == 0);
    check(uvwasi_sock_recv(&wasi, FIRST, v + 1, 2, 0, &n, &flags), UVWASI_ESUCCESS);
    assert(n == 0 && flags == 0 && strcmp(a, "--") == 0 && strcmp(b, "----") == 0);
    check(uvwasi_sock_recv(&wasi, FIRST, v + 1, 2, 0, &n, &flags), UVWASI_ESUCCESS);
    assert(n == 0 && flags == 0);
  } else {
    assert(strcmp(name, "flags") == 0);
    check(uvwasi_sock_recv(&wasi, FIRST, v, 3, 0x80, &n, &flags), UVWASI_EINVAL);
    assert(n == 99 && flags == 99);
    check(uvwasi_sock_recv(&wasi, FIRST, v, 1, 0, &n, &flags), UVWASI_ESUCCESS);
    assert(n == 0 && flags == 0);
  }
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  assert(close(peer) == 0);
}

static void send_case(void) {
  int peer;
  connected(&peer, 1);
  check(uvwasi_fd_fdstat_set_rights(&wasi, FIRST, UVWASI_RIGHT_FD_WRITE, 0), UVWASI_ESUCCESS);
  uvwasi_ciovec_t v[] = {{"ab", 2}, {NULL, 0}, {"cdef", 4}};
  uvwasi_size_t n = 99;
  char bytes[6];
  check(uvwasi_sock_send(&wasi, FIRST, v, 3, 1, &n), UVWASI_EINVAL);
  assert(n == 99);
  check(uvwasi_sock_send(&wasi, FIRST, v, 3, 0, &n), UVWASI_ESUCCESS);
  assert(n == sizeof(bytes));
  assert(recv(peer, bytes, sizeof(bytes), MSG_WAITALL) == sizeof(bytes));
  assert(memcmp(bytes, "abcdef", sizeof(bytes)) == 0);
  check(uvwasi_sock_shutdown(&wasi, FIRST, UVWASI_SHUT_WR), UVWASI_ENOTCAPABLE);
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  assert(close(peer) == 0);
}

static void send_byte(uvwasi_fd_t fd, int peer, char byte) {
  uvwasi_ciovec_t v = {&byte, 1};
  uvwasi_size_t n = 99;
  char got = '-';
  check(uvwasi_sock_send(&wasi, fd, &v, 1, 0, &n), UVWASI_ESUCCESS);
  assert(n == 1 && recv(peer, &got, 1, 0) == 1 && got == byte);
}

static void shutdown_case(void) {
  int peer;
  connected(&peer, 1);
  char byte = '-';
  const uvwasi_ciovec_t v = {"a", 1};
  uvwasi_size_t n = 99;
  check(uvwasi_sock_shutdown(&wasi, FIRST, 0), UVWASI_EINVAL);
  check(uvwasi_sock_shutdown(&wasi, FIRST, 0x80), UVWASI_EINVAL);
  check(uvwasi_sock_shutdown(&wasi, FIRST, UVWASI_SHUT_RD), UVWASI_ESUCCESS);
  send_byte(FIRST, peer, 'a');
  check(uvwasi_sock_shutdown(&wasi, FIRST, UVWASI_SHUT_RD | UVWASI_SHUT_WR), UVWASI_ESUCCESS);
  assert(recv(peer, &byte, 1, 0) == 0);
  check(uvwasi_sock_send(&wasi, FIRST, &v, 1, 0, &n), UVWASI_EPIPE);
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  assert(close(peer) == 0);
}

static void accept_case(void) {
  struct sockaddr_in addr;
  uvwasi_errno_t err = UVWASI_EADDRINUSE;
  for (unsigned i = 0; i < 16 && err == UVWASI_EADDRINUSE; ++i) {
    int reserved = listener(&addr);
    uvwasi_preopen_socket_t endpoint = { "127.0.0.1", ntohs(addr.sin_port), 0 };
    assert(close(reserved) == 0);
    err = init(&endpoint, 1);
  }
  check(err, UVWASI_ESUCCESS);
  uvwasi_fd_t accepted = 99;
  uvwasi_fdstat_t stat;
  check(uvwasi_sock_accept(&wasi, FIRST, UVWASI_FDFLAG_APPEND, &accepted), UVWASI_EINVAL);
  check(uvwasi_sock_accept(&wasi, FIRST, UVWASI_FDFLAG_NONBLOCK, &accepted), UVWASI_EAGAIN);
  assert(accepted == 99);
  int peer = socket(AF_INET, SOCK_STREAM, 0);
  assert(peer >= 0 && connect(peer, (const struct sockaddr*) &addr, sizeof(addr)) == 0);
  check(uvwasi_sock_accept(&wasi, FIRST, UVWASI_FDFLAG_NONBLOCK, &accepted), UVWASI_ESUCCESS);
  check(uvwasi_fd_fdstat_get(&wasi, accepted, &stat), UVWASI_ESUCCESS);
  assert(stat.fs_filetype == UVWASI_FILETYPE_SOCKET_STREAM);
  assert(stat.fs_flags == UVWASI_FDFLAG_NONBLOCK);
  char byte = '-';
  uvwasi_iovec_t v = {&byte, 1};
  uvwasi_size_t n = 99;
  uvwasi_roflags_t flags = 99;
  check(uvwasi_sock_recv(&wasi, accepted, &v, 1, 0, &n, &flags), UVWASI_EAGAIN);
  assert(n == 99 && flags == 99 && byte == '-');
  uvwasi_fd_t unused = 99;
  check(uvwasi_sock_accept(&wasi, accepted, UVWASI_FDFLAG_NONBLOCK, &unused), UVWASI_EINVAL);
  assert(unused == 99);
  send_byte(accepted, peer, 'a');
  check(uvwasi_fd_close(&wasi, accepted), UVWASI_ESUCCESS);
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  assert(close(peer) == 0);
}

struct reader {
  uv_thread_t thread;
  uv_sem_t parked;
  uv_sem_t done;
  uvwasi_fd_t fd;
  uvwasi_errno_t err;
  uvwasi_size_t n;
  uvwasi_roflags_t flags;
  char byte;
};

static void receive(void* arg) {
  struct reader* reader = arg;
  uvwasi_iovec_t v = {&reader->byte, 1};
  waiting = &reader->parked;
  reader->err = uvwasi_sock_recv(&wasi, reader->fd, &v, 1, 0, &reader->n, &reader->flags);
  waiting = NULL;
  uv_sem_post(&reader->done);
}

static void start_reader(struct reader* reader, uvwasi_fd_t fd) {
  reader->fd = fd;
  reader->n = 99;
  reader->flags = 99;
  reader->byte = '-';
  assert(uv_sem_init(&reader->parked, 0) == 0);
  assert(uv_sem_init(&reader->done, 0) == 0);
  assert(uv_thread_create(&reader->thread, receive, reader) == 0);
  uv_sem_wait(&reader->parked);
  assert(uv_sem_trywait(&reader->done) == UV_EAGAIN);
}

static void join_reader(struct reader* reader, uvwasi_errno_t err, uvwasi_size_t n, char byte) {
  assert(uv_thread_join(&reader->thread) == 0);
  check(reader->err, err);
  assert(reader->n == n && reader->flags == (err == UVWASI_ESUCCESS ? 0 : 99) && reader->byte == byte);
  uv_sem_destroy(&reader->done);
  uv_sem_destroy(&reader->parked);
}

static void progress_case(int same) {
  struct reader reader;
  int peers[2];
  connected(peers, 2);
  start_reader(&reader, FIRST);
  send_byte(same ? FIRST : SECOND, peers[same ? 0 : 1], 'w');
  assert(uv_sem_trywait(&reader.done) == UV_EAGAIN);
  assert(send(peers[0], "r", 1, 0) == 1);
  join_reader(&reader, UVWASI_ESUCCESS, 1, 'r');
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  check(uvwasi_fd_close(&wasi, SECOND), UVWASI_ESUCCESS);
  assert(close(peers[0]) == 0 && close(peers[1]) == 0);
}

static void concurrent_shutdown_case(void) {
  struct reader reader;
  int peer;
  connected(&peer, 1);
  start_reader(&reader, FIRST);
  check(uvwasi_sock_shutdown(&wasi, FIRST, UVWASI_SHUT_RD), UVWASI_ESUCCESS);
  join_reader(&reader, UVWASI_ESUCCESS, 0, '-');
  send_byte(FIRST, peer, 'w');
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  assert(close(peer) == 0);
}

static void concurrent_close_case(void) {
  struct reader reader;
  uvwasi_fdstat_t stat;
  int peer;
  connected(&peer, 1);
  start_reader(&reader, FIRST);
  check(uvwasi_fd_close(&wasi, FIRST), UVWASI_ESUCCESS);
  check(uvwasi_fd_fdstat_get(&wasi, FIRST, &stat), UVWASI_EBADF);
  join_reader(&reader, UVWASI_EBADF, 99, '-');
  char byte;
  assert(recv(peer, &byte, 1, 0) == 0);
  assert(close(peer) == 0);
}

static void concurrent_renumber_case(void) {
  struct reader source, target;
  uvwasi_fdstat_t stat;
  int peers[2];
  connected(peers, 2);
  start_reader(&source, FIRST);
  start_reader(&target, SECOND);
  check(uvwasi_fd_renumber(&wasi, FIRST, SECOND), UVWASI_ESUCCESS);
  check(uvwasi_fd_fdstat_get(&wasi, FIRST, &stat), UVWASI_EBADF);
  join_reader(&target, UVWASI_EBADF, 99, '-');
  char byte;
  assert(recv(peers[1], &byte, 1, 0) == 0);
  send_byte(SECOND, peers[0], 'w');
  assert(uv_sem_trywait(&source.done) == UV_EAGAIN);
  assert(send(peers[0], "r", 1, 0) == 1);
  join_reader(&source, UVWASI_ESUCCESS, 1, 'r');
  check(uvwasi_fd_close(&wasi, SECOND), UVWASI_ESUCCESS);
  assert(close(peers[0]) == 0 && close(peers[1]) == 0);
}

int main(int argc, char** argv) {
  struct sigaction action = {0};
  sigset_t signals;
  assert(argc == 2);
  action.sa_handler = watchdog;
  assert(sigemptyset(&action.sa_mask) == 0 && sigaction(SIGALRM, &action, NULL) == 0);
  assert(sigemptyset(&signals) == 0 && sigaddset(&signals, SIGALRM) == 0);
  assert(sigprocmask(SIG_UNBLOCK, &signals, NULL) == 0);
  alarm(5);
  if (strcmp(argv[1], "send") == 0)
    send_case();
  else if (strcmp(argv[1], "shutdown") == 0)
    shutdown_case();
  else if (strcmp(argv[1], "accept") == 0)
    accept_case();
  else if (strcmp(argv[1], "unrelated-progress") == 0)
    progress_case(0);
  else if (strcmp(argv[1], "same-fd-progress") == 0)
    progress_case(1);
  else if (strcmp(argv[1], "concurrent-shutdown") == 0)
    concurrent_shutdown_case();
  else if (strcmp(argv[1], "concurrent-close") == 0)
    concurrent_close_case();
  else if (strcmp(argv[1], "concurrent-renumber") == 0)
    concurrent_renumber_case();
  else
    recv_case(argv[1]);
  uvwasi_destroy(&wasi);
  alarm(0);
  printf("%s passed\n", argv[1]);
  return 0;
}
