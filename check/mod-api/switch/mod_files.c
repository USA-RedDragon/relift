#include <relift/mod.h>

RL_PAD_FILTER(mod_files_registration) {
    (void)player;
    (void)pad;
}

rl_mod_file_result example_mod_files(const rl_mod_save_file *event, int save, uint8_t *value);

rl_mod_file_result example_mod_files(const rl_mod_save_file *event, int save, uint8_t *value)
{
    rl_mod_file_scope *scope;
    rl_mod_file_result result = event ? rl_mod_file_scope_from_save(RL_MOD_ID, event, &scope)
                                      : rl_mod_file_scope_open(RL_MOD_ID, &scope);
    if (result != RL_MOD_FILE_OK)
        return result;
    if (save) {
        result = rl_mod_file_write(scope, "mode.bin", value, 1);
    } else {
        size_t bytes;
        result = rl_mod_file_read(scope, "mode.bin", value, 1, &bytes);
        if (result == RL_MOD_FILE_OK && bytes != 1)
            result = RL_MOD_FILE_INVALID;
    }
    rl_mod_file_scope_close(scope);
    return result;
}
