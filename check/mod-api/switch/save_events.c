#include <relift/mod.h>

#include <stdatomic.h>

static _Atomic uint64_t saved_generation;

static void on_save_commit(const rl_mod_save_file *file, void *userdata)
{
    (void)userdata;
    if (strcmp(file->name, "slot.dat") == 0 || strcmp(file->name, "slot.bak") == 0)
        atomic_store(&saved_generation, file->generation);
}

__attribute__((constructor)) static void start_save_tracking(void)
{
    rl_mod_save_on_commit(RL_MOD_ID, on_save_commit, NULL);
}

int example_loaded_slot(rl_mod_save_file *out);

int example_loaded_slot(rl_mod_save_file *out)
{
    const char *names[] = { "slot.dat", "slot.bak" };
    return rl_mod_save_last_read(NULL, names, 2, out);
}
