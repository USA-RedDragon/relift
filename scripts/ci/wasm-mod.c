#include <relift/mod.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RL_HOOK(HOOK_SITE) {
    static const unsigned char expected[] = {0x00, 0x61, 0x80, 0xff};
    static const char name[] = "fixture.bin";
    unsigned char bytes[sizeof expected];
    size_t size;
    rl_mod_file_scope *scope = NULL;
    rl_mod_file_result result = rl_mod_file_scope_open(RL_MOD_ID, &scope);
    if (result != RL_MOD_FILE_OK) {
        fprintf(stderr, "mod file scope: %d\n", result);
        exit(30 + result);
    }
    result = rl_mod_file_read(scope, name, bytes, sizeof bytes, &size);
    if (result == RL_MOD_FILE_NOT_FOUND) {
        result = rl_mod_file_write(scope, name, expected, sizeof expected);
        if (result != RL_MOD_FILE_OK)
            goto fail;
        rl_mod_file_scope_close(scope);
        scope = NULL;
        result = rl_mod_file_scope_open(RL_MOD_ID, &scope);
        if (result != RL_MOD_FILE_OK)
            goto fail;
        result = rl_mod_file_read(scope, name, bytes, sizeof bytes, &size);
        if (result == RL_MOD_FILE_OK && size == sizeof expected && !memcmp(bytes, expected, size)) {
            rl_mod_file_scope_close(scope);
            exit(21);
        }
    } else if (result == RL_MOD_FILE_OK && size == sizeof expected && !memcmp(bytes, expected, size)) {
        rl_mod_file_scope_close(scope);
        exit(22);
    }
fail:
    fprintf(stderr, "mod file read/write: %d\n", result);
    rl_mod_file_scope_close(scope);
    exit(40 + result);
}