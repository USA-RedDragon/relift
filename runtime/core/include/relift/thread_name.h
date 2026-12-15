/**
 * @file thread_name.h
 * @brief Name host workers from their entry points, before they start work or spawn children.
 */
#ifndef RELIFT_THREAD_NAME_H
#define RELIFT_THREAD_NAME_H

#include <pthread.h>
#include <stdio.h>

/** @brief Best effort. Linux task names have room for 15 bytes and a terminator. */
static inline void rl_thread_name(const char *name)
{
#if defined(__linux__)
    (void)pthread_setname_np(pthread_self(), name);
#elif defined(__APPLE__)
    (void)pthread_setname_np(name);
#else
    (void)name;
#endif
}

/** @brief Number workers in a pool, keeping the suffix visible in a Linux trace. */
static inline void rl_thread_number(const char *role, unsigned id)
{
    char name[16];
    snprintf(name, sizeof name, "%.9s-%05u", role, id % 100000);
    rl_thread_name(name);
}

#endif
