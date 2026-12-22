#ifndef RELIFT_HOST_CODE_LOCK_H
#define RELIFT_HOST_CODE_LOCK_H

static int g_patch_lock;

static void patch_lock(void)
{
    while (__atomic_exchange_n(&g_patch_lock, 1, __ATOMIC_ACQUIRE))
        ;
}

static void patch_unlock(void) { __atomic_store_n(&g_patch_lock, 0, __ATOMIC_RELEASE); }
#endif
