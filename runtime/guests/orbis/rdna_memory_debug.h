/** @file rdna_memory_debug.h
 * @brief Diagnose VM reentry before a private backend can deadlock on its own lock. */
static _Thread_local bool rdna_private_active;

static void rdna_check_access(void)
{
    if (rdna_private_active) {
        fputs("RDNA private guest access\n", stderr);
        rl_check_fail("orbis-rdna-memory", "RDNA private guest access");
    }
}

#define g_vm (*(rdna_check_access(), &g_vm))
#define g_lock (*(rdna_check_access(), &g_lock))
