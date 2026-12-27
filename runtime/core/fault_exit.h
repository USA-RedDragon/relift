#ifndef RELIFT_FAULT_EXIT_H
#define RELIFT_FAULT_EXIT_H

#include <unistd.h>
#if defined(_WIN32)
#include <windows.h>
#include "core.h"
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/stat.h>
#endif

static inline void rl_fault_write(const char *message, size_t length)
{
#if defined(_WIN32)
    HANDLE sink = GetStdHandle(STD_ERROR_HANDLE);
    if (GetFileType(sink) == FILE_TYPE_DISK) {
        DWORD written;
        (void)WriteFile(sink, message, (DWORD)length, &written, NULL);
    }
#elif defined(__linux__)
    int fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (fd < 0)
        return;
    struct stat st;
    int sink = -1;
    if (fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode)) {
        char path[sizeof "/proc/self/fd/" + 3 * sizeof fd];
        char *p = path + sizeof path;
        *--p = '\0';
        for (unsigned n = (unsigned)fd; n; n /= 10)
            *--p = '0' + n % 10;
        const char prefix[] = "/proc/self/fd/";
        for (size_t i = sizeof prefix - 1; i; --i)
            *--p = prefix[i - 1];
        sink = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    }
    close(fd);
    if (sink < 0)
        return;
    ssize_t ignored = write(sink, message, length);
    (void)ignored;
    close(sink);
#else
    (void)message;
    (void)length;
#endif
}

#if !defined(_WIN32)
extern void rl_signal_file(const char *text, size_t len) __attribute__((weak));
#endif

static inline _Noreturn void rl_fault_fatal(int status, const char *message, size_t length)
{
#if defined(_WIN32)
    if (status == 70) {
        char reason[512];
        size_t n = 0;
        while (n < length && n < sizeof reason - 1) {
            reason[n] = message[n];
            n++;
        }
        reason[n] = 0;
        rl_emergency_report(reason);
    }
#else
    if (status == 70 && rl_signal_file) {
        static const char header[] = "relift stop report 1\nkind: signal stop\nsummary: ";
        char text[512];
        size_t n = 0;
        while (n < sizeof header - 1) {
            text[n] = header[n];
            n++;
        }
        for (size_t i = 0; i < length && n < sizeof text - 1 && message[i] != '\n'; i++)
            text[n++] = message[i];
        text[n++] = '\n';
        rl_signal_file(text, n);
    }
#endif
    rl_fault_write(message, length);
#if defined(_WIN32)
    (void)TerminateProcess(GetCurrentProcess(), (UINT)status);
#endif
    _exit(status);
}

static inline _Noreturn void rl_signal_stop(const char *message, size_t length)
{
    rl_fault_fatal(70, message, length);
}

#endif